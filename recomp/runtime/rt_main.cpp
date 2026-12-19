/* ReNight runtime: guest memory, calls into translated code, threads, start-up. */
#include "rt.h"
#include "te.h"
#include "game_funcs.h"
#include "sound_funcs.h"
#include <unordered_map>
#include <windows.h>
#include <cstdio>
#include <cstdarg>
#include <cstdlib>
#include <algorithm>
#include "savestate.h"
#include "netplay.h"
#include "menu_art.h"
#include "frontend/frontend.h"
#include "rtstate.h"
#include "product.h"
/* --make-title-picture: the frame of a new machine's attract with the title screen and its logo (found 2026-12-05) */
#define TITLE_FRAME 1800   /* --make-title-picture looks for the title from here (display.cpp) */

/* (this run's own: where things are on this PC, the log) */
RT_HOST u8 *ppc_mem;
RT_HOST bool rt_trace;
/* Installed by Setup, the game's files are next to the exe (data\: the disc, music, gun-board ROM and the two
   program images; nvram\: the saved memory) and the program works from that folder whatever folder it was
   started from. In the dev tree (work\build\renight.exe, started from the ReNight folder) they are under work\. */
RT_HOST bool rt_installed;
const char *rt_nv_dir(void) { return rt_installed ? "nvram" : "work/nvram"; }
static void find_install(void) {
    wchar_t exe[MAX_PATH];
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    if (wchar_t *s = wcsrchr(exe, L'\\')) *s = 0;
    const std::wstring image = std::wstring(exe) + L"\\data\\game_image.bin";
    if (GetFileAttributesW(image.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    rt_installed = SetCurrentDirectoryW(exe) != 0;
}
RT_HOST std::string disc_dir = "data/files";   /* the game disc, unpacked from the player's CHD by tools/import */
RT_HOST static FILE *log_file;

void rt_log(const char *fmt, ...) {
    char buf[4096];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    fputs(buf, stderr);
    if (log_file) { fputs(buf, log_file); fflush(log_file); }
}

static void dump_ctx(ppc_ctx *c) {
    if (!c) return;
    for (int i = 0; i < 32; i += 4)
        rt_log("  r%-2d %08x  r%-2d %08x  r%-2d %08x  r%-2d %08x\n", i, c->r[i], i + 1, c->r[i + 1], i + 2, c->r[i + 2], i + 3, c->r[i + 3]);
    rt_log("  lr %08x ctr %08x cr %08x\n", c->lr, c->ctr, c->cr);
    /* walk the stack frames: each frame's back chain is at 0(r1), the saved LR at 4(back chain) */
    u32 sp = c->r[1];
    rt_log("  call chain:");
    for (int n = 0; n < 16 && guest_ok(sp, 8); n++) {
        u32 back = R32(sp);
        if (!guest_ok(back, 8) || back <= sp) break;
        rt_log(" %08x", R32(back + 4));
        sp = back;
    }
    rt_log("\n");
}

void rt_fatal(ppc_ctx *c, const char *fmt, ...) {
    char buf[2048];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    rt_log("\n*** FATAL (thread %s): %s\n", cur_thread ? cur_thread->name.c_str() : "?", buf);
    dump_ctx(c);
    if (log_file) fclose(log_file);
    ExitProcess(1);
}

/* ---------------------------------------------------------------- memory */
/* The game's image sits at 0x00100000..GAME_END, the sound program's at SOUND_TEXT_BASE..SOUND_END (top of
   memory). Everything else the OS hands out (AllocMem, thread stacks, item structures) comes from one heap
   between them. */
static const u32 HEAP_BASE = 0x00c00000, HEAP_END = SOUND_TEXT_BASE;
static_assert(GAME_END <= HEAP_BASE && SOUND_END <= PPC_MEM_SIZE, "memory layout");
static std::map<u32, u32> free_blocks;   /* addr -> size */
static std::map<u32, u32> used_blocks;   /* addr -> size */
static u32 heap_used, heap_peak;

static void heap_init() { free_blocks[HEAP_BASE] = HEAP_END - HEAP_BASE; }

u32 mem_alloc(u32 size, u32 align, bool clear) {
    if (size == 0) size = 4;
    size = (size + 31) & ~31u;
    if (align < 32) align = 32;
    for (auto it = free_blocks.begin(); it != free_blocks.end(); ++it) {
        u32 a = (it->first + align - 1) & ~(align - 1);
        u32 end = it->first + it->second;
        if (a + size > end) continue;
        u32 bstart = it->first;
        free_blocks.erase(it);
        if (a > bstart) free_blocks[bstart] = a - bstart;
        if (a + size < end) free_blocks[a + size] = end - (a + size);
        used_blocks[a] = size;
        heap_used += size; heap_peak = std::max(heap_peak, heap_used);
        if (clear) memset(ppc_mem + a, 0, size);
        return a;
    }
    rt_log("mem_alloc: out of guest memory (%u bytes asked, %u in use)\n", size, heap_used);
    return 0;
}

void mem_free(u32 addr) {
    auto it = used_blocks.find(addr);
    if (it == used_blocks.end()) { rt_log("mem_free: %08x was not allocated\n", addr); return; }
    u32 size = it->second;
    used_blocks.erase(it);
    heap_used -= size;
    auto nx = free_blocks.lower_bound(addr);
    if (nx != free_blocks.end() && nx->first == addr + size) { size += nx->second; free_blocks.erase(nx); }
    auto pv = free_blocks.lower_bound(addr);
    if (pv != free_blocks.begin()) {
        --pv;
        if (pv->first + pv->second == addr) { pv->second += size; return; }
    }
    free_blocks[addr] = size;
}

u32 mem_size(u32 addr) { auto it = used_blocks.find(addr); return it == used_blocks.end() ? 0 : it->second; }

u32 guest_strdup(const char *s) {
    u32 n = (u32)strlen(s) + 1, a = mem_alloc(n);
    memcpy(ppc_mem + a, s, n);
    return a;
}

std::string guest_str(u32 addr, u32 max) {
    std::string s;
    if (!addr) return "(null)";
    for (u32 i = 0; i < max && guest_ok(addr + i); i++) { char ch = (char)ppc_mem[addr + i]; if (!ch) break; s += ch; }
    return s;
}

/* ---------------------------------------------------------------- calls */
static std::unordered_map<u32, ppc_func> import_at;   /* guest address of an OS call's slot -> its function */
static u32 host_next = 0x000f0000;                     /* host functions get slots from here (below the game) */
u32 ppc_tail_lr;   /* see PPC_BLR in ppc_ctx.h */

static void call_in(const ppc_func_entry *t, u32 n, ppc_ctx *c, u32 addr) {
    u32 lo = 0, hi = n;   /* binary search the function table */
    while (lo < hi) { u32 mid = (lo + hi) / 2; if (t[mid].addr < addr) lo = mid + 1; else hi = mid; }
    if (lo < n && t[lo].addr == addr) { t[lo].fn(c); return; }
    rt_fatal(c, "call to %08x, which is not the start of a known function", addr);
}

void ppc_call(ppc_ctx *c, u32 addr) {
    if (addr >= GAME_TEXT_BASE && addr < GAME_DATA_BASE) { call_in(game_funcs, game_func_count, c, addr); return; }
    if (addr >= SOUND_TEXT_BASE && addr < SOUND_DATA_BASE) { call_in(sound_funcs, sound_func_count, c, addr); return; }
    auto f = import_at.find(addr);
    if (f != import_at.end() && f->second) { ppc_tail_lr = 0; f->second(c); return; }   /* OS calls don't take a passed-along return address */
    rt_fatal(c, "call to %08x, outside the game's code", addr);
}

/* host functions the game calls through pointers (e.g. the GState's list-full callback) get a slot of their own */
u32 rt_host_func(ppc_func f) {
    u32 a = host_next; host_next += 0x400;
    import_at[a] = f;
    return a;
}

/* the sound program: its image goes in when the game starts it */
bool sound_load() {
    static bool done;
    if (done) return true;
    const char *path = rt_installed ? "data/sound_image.bin" : "work/gen/sound/sound_image.bin";
    FILE *f = fopen(path, "rb");
    if (!f) { rt_log("can't open %s\n", path); return false; }
    size_t got = fread(ppc_mem + SOUND_TEXT_BASE, 1, SOUND_IMAGE_SIZE, f);
    fclose(f);
    if (got != SOUND_IMAGE_SIZE) { rt_log("sound_image.bin is short\n"); return false; }
    memset(ppc_mem + SOUND_BSS_BASE, 0, SOUND_BSS_SIZE);
    done = true;
    return true;
}

void guest_call(ppc_ctx *c, u32 func) {
    u32 lr = c->lr;
    c->lr = 0;
    ppc_call(c, func);
    c->lr = lr;
}

void ppc_illegal(ppc_ctx *c, u32 addr, u32 word) { rt_fatal(c, "untranslatable instruction %08x at %08x", word, addr); }
void ppc_unhandled(ppc_ctx *c, u32 addr) { rt_fatal(c, "unhandled branch at %08x", addr); }
void ppc_sc(ppc_ctx *c, u32 addr) { rt_fatal(c, "system call instruction at %08x", addr); }
void ppc_trap(ppc_ctx *c, u32 addr) { rt_fatal(c, "trap at %08x", addr); }
void ppc_rfi(ppc_ctx *c) { rt_fatal(c, "rfi"); }
u32 ppc_mfmsr(ppc_ctx *c) { (void)c; return 0x2032; }
void ppc_mtmsr(ppc_ctx *c, u32 v) { (void)c; (void)v; }

RT_HOST static LARGE_INTEGER qpf, qpc0;
double rt_real_time() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return double(t.QuadPart - qpc0.QuadPart) / double(qpf.QuadPart); }
RT_HOST static double time_held;
/* Repeatable play (online play, RENIGHT_DETERMINISTIC=1): the game's clock isn't the PC's but counts the game's
   own work, so the same controls give the same game on every PC. It moves on by DET_SLICE each time the game's
   loops have gone round PPC_LOOP's budget, a little at each time-base read, and when every thread is waiting it
   jumps to the next one's wake-up. It lives in the game's memory, so save states (and rollback) carry it.
   Pacing to real time is left to the front end (one shown frame per 1/59.94 s). */
RT_HOST bool rt_det;
RT_HOST static double DET_SLICE = 0.0005;
double det_clock;
u64 rt_preempts;   /* (how often PPC_LOOP's budget ran out: the log's frame-rate line, for tuning DET_SLICE) */
void rt_time_skip(double seconds) { time_held += seconds; }
/* (repeatable play with a window: the game's clock is held back to real time when every thread waits; headless
   test runs go as fast as they can) */
RT_HOST bool det_paced;
RT_HOST static double det_lag;   /* real time - the game's clock */
static void det_pace(double next) {
    if (!det_paced || netplay_replaying()) return;
    double ahead = next - (rt_real_time() - time_held - det_lag);
    if (ahead > 0.25 || ahead < -0.25) { det_lag = rt_real_time() - time_held - next; return; }   /* (start, a load, a slow patch: start again from here) */
    while (ahead > 0.0015) {
        Sleep(1);
        ahead = next - (rt_real_time() - time_held - det_lag);
    }
}
void rt_time_set(double seconds) { if (rt_det) det_clock = seconds; else time_held = rt_real_time() - seconds; }
double rt_time() { return rt_det ? det_clock : rt_real_time() - time_held; }
void audio_advance();
/* the date and time the game sees: the PC's, or in repeatable play a fixed date moved on by the game's clock (UTC,
   so PCs in different time zones agree) */
time_t rt_det_date = 1767225600;   /* (1 January 2026; online play takes the host's) */
time_t rt_wall_time() { return rt_det ? rt_det_date + (time_t)det_clock : time(nullptr); }
void rt_wall_tm(time_t t, struct tm *out) { if (rt_det) gmtime_s(out, &t); else localtime_s(out, &t); }
time_t rt_wall_mktime(struct tm *t) { return rt_det ? _mkgmtime(t) : mktime(t); }

u32 ppc_mfspr(ppc_ctx *c, u32 spr) {
    /* time base: the 602's runs at bus clock / 4 (33.33 MHz / 4) */
    if (rt_det && (spr == 268 || spr == 269)) det_clock += 2e-7;
    u64 tb = (u64)(rt_time() * (33333333.0 / 4.0));
    switch (spr) {
    case 268: return (u32)tb;          /* TBL */
    case 269: return (u32)(tb >> 32);  /* TBU */
    case 287: return 0x00050200;       /* PVR: 602 */
    case 1023: return c->cpu;          /* PIR-style CPU number */
    }
    rt_log("mfspr %u at lr %08x\n", spr, c->lr);
    return 0;
}
void ppc_mtspr(ppc_ctx *c, u32 spr, u32 v) { rt_log("mtspr %u = %08x at lr %08x\n", spr, v, c->lr); }

/* ---------------------------------------------------------------- items */
static std::map<u32, Item *> items;
static u32 next_item = 0x1001;

Item *item_new(u32 type, const char *name, u32 guest_size) {
    Item *it = new Item;
    it->id = next_item++;
    it->type = type;
    if (name) it->name = name;
    if (guest_size < 40) guest_size = 40;
    it->guest = mem_alloc(guest_size);
    /* ItemNode: n_SubsysType @8, n_Type @9, n_Size @12, n_Name @16, n_Item @24 */
    W8(it->guest + 8, type >> 8);
    W8(it->guest + 9, type & 0xff);
    W32(it->guest + 12, guest_size);
    if (name) W32(it->guest + 16, guest_strdup(name));
    W32(it->guest + 24, it->id);
    W32(it->guest + 28, cur_thread && cur_thread->item ? cur_thread->item->id : 0);
    items[it->id] = it;
    return it;
}
Item *item_get(u32 id) { auto f = items.find(id); return f == items.end() ? nullptr : f->second; }
Item *item_find(u32 type, const char *name) {
    for (auto &kv : items)
        if (kv.second->type == type && (!name || !_stricmp(kv.second->name.c_str(), name))) return kv.second;
    return nullptr;
}
void item_delete(u32 id) {
    auto f = items.find(id);
    if (f == items.end()) return;
    if ((f->second->type >> 8) == 4) { void audio_delete_item(u32 id); audio_delete_item(id); }   /* (audio.cpp) */
    if (f->second->guest) mem_free(f->second->guest);
    delete f->second;
    items.erase(f);
}

/* ---------------------------------------------------------------- threads */
/* Guest threads run one at a time (cooperative): a thread runs until it waits for a signal, a message or I/O,
   or sleeps. Then the scheduler picks the highest-priority thread that can run.
   Each thread has a PC stack of its own in the save state area (arena.h), and rn_swap switches between them
   (the callee-saved registers are pushed on the stack being left, and its stack pointer kept): so a save
   state holds every thread exactly where it stopped. (Windows fibers kept their stacks and registers where a
   save couldn't reach them.) The scheduler runs on the program's own stack. */
extern "C" void rn_swap(void **save_sp, void *load_sp);
extern "C" void rn_start();
asm(".text\n"
    ".globl rn_swap\n.def rn_swap; .scl 2; .type 32; .endef\n"
    "rn_swap:\n"
    "  pushq %rbp\n  pushq %rbx\n  pushq %rdi\n  pushq %rsi\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
    "  subq $168, %rsp\n"
    "  movaps %xmm6, 0(%rsp)\n  movaps %xmm7, 16(%rsp)\n  movaps %xmm8, 32(%rsp)\n  movaps %xmm9, 48(%rsp)\n"
    "  movaps %xmm10, 64(%rsp)\n  movaps %xmm11, 80(%rsp)\n  movaps %xmm12, 96(%rsp)\n  movaps %xmm13, 112(%rsp)\n"
    "  movaps %xmm14, 128(%rsp)\n  movaps %xmm15, 144(%rsp)\n"
    "  movq %rsp, (%rcx)\n"
    "  movq %rdx, %rsp\n"
    "  movaps 0(%rsp), %xmm6\n  movaps 16(%rsp), %xmm7\n  movaps 32(%rsp), %xmm8\n  movaps 48(%rsp), %xmm9\n"
    "  movaps 64(%rsp), %xmm10\n  movaps 80(%rsp), %xmm11\n  movaps 96(%rsp), %xmm12\n  movaps 112(%rsp), %xmm13\n"
    "  movaps 128(%rsp), %xmm14\n  movaps 144(%rsp), %xmm15\n"
    "  addq $168, %rsp\n"
    "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rsi\n  popq %rdi\n  popq %rbx\n  popq %rbp\n"
    "  ret\n"
    ".globl rn_start\n.def rn_start; .scl 2; .type 32; .endef\n"
    "rn_start:\n"                       /* a new thread's first switch lands here, its GThread in r12 */
    "  movq %r12, %rcx\n"
    "  andq $-16, %rsp\n"
    "  subq $32, %rsp\n"
    "  callq rn_thread_entry\n"
    "  ud2\n");

GThread *cur_thread;
static std::vector<GThread *> threads;
RT_HOST static void *sched_sp;                          /* the scheduler's stack pointer while a thread runs */
RT_HOST static void *main_stack_base, *main_stack_limit, *main_stack_dealloc;
static const size_t THREAD_STACK = 1u << 20;
static const u64 STACK_CANARY = 0x5245535441434b21ull;

/* Windows wants to know where the running stack is (stack probes, exception handling) */
static void teb_stack(void *base, void *limit, void *dealloc) {
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    tib->StackBase = base; tib->StackLimit = limit;
    *(void **)((u8 *)NtCurrentTeb() + 0x1478) = dealloc;   /* TEB DeallocationStack */
}
static void switch_to(GThread *t) {
    teb_stack(t->stack_mem + t->stack_bytes, t->stack_mem, t->stack_mem);
    rn_swap(&sched_sp, t->sp);
    teb_stack(main_stack_base, main_stack_limit, main_stack_dealloc);
    if (*(u64 *)t->stack_mem != STACK_CANARY) rt_fatal(&t->c, "thread %s ran out of PC stack", t->name.c_str());
}

static bool runnable(GThread *t, double now) {
    if (t->dead) return false;
    if (t->wake_at > 0 && now >= t->wake_at) return true;
    if (t->sig_wait) return (t->sig_recv & t->sig_wait) != 0;
    return t->wake_at == 0;
}

extern "C" void rn_thread_entry(GThread *t) {
    if (t->host_body) t->host_body();
    else {
        t->c.lr = 0;
        ppc_call(&t->c, t->entry);
        TRACE("[thread %s returned]\n", t->name.c_str());
    }
    t->dead = true;
    rn_swap(&t->sp, sched_sp);
}

static GThread *thread_alloc(const char *name, int pri) {
    GThread *t = new GThread;
    t->name = name ? name : "?";
    t->pri = pri;
    t->item = item_new(IT_TASK, name, 256);
    t->item->obj = t;
    /* its PC stack, laid out as rn_swap leaves a stack: the saved registers (r12 = the thread), then
       rn_start as the return address */
    t->stack_bytes = THREAD_STACK;
    t->stack_mem = new u8[THREAD_STACK]();
    *(u64 *)t->stack_mem = STACK_CANARY;
    u8 *ret = t->stack_mem + THREAD_STACK - 72;
    *(void **)ret = (void *)rn_start;
    u8 *sp = ret - 232;
    *(GThread **)(sp + 192) = t;            /* r12 */
    t->sp = sp;
    threads.push_back(t);
    return t;
}

GThread *thread_create(const char *name, int pri, u32 entry, u32 stack_size, u32 arg0, u32 arg1) {
    GThread *t = thread_alloc(name, pri);
    t->entry = entry;
    if (stack_size < 0x4000) stack_size = 0x4000;   /* generous: PC-side helpers may push more */
    t->stack_size = stack_size;
    t->stack = mem_alloc(stack_size, 64);
    t->c.r[1] = t->stack + stack_size - 64;
    W32(t->c.r[1], 0);
    t->c.r[3] = arg0; t->c.r[4] = arg1;
    t->c.cpu = 0;
    t->c.thread = t;
    rt_log("[thread %s created: entry %08x pri %d stack %u]\n", t->name.c_str(), entry, pri, stack_size);
    return t;
}

GThread *thread_create_host(const char *name, int pri, std::function<void()> body) {
    GThread *t = thread_alloc(name, pri);
    t->host_body = std::move(body);
    t->c.thread = t;
    return t;
}

static void to_scheduler() {
    { static int told; if (!arena_on_here() && told++ < 5) rt_log("[arena: thread %s leaves with HostAlloc on, from %08x]\n", cur_thread->name.c_str(), cur_thread->c.lr); }
    rn_swap(&cur_thread->sp, sched_sp);
}

void thread_wait_signals(u32 mask) {
    GThread *t = cur_thread;
    t->sig_wait = mask;
    t->last_wait = rt_time(); t->warned = false;
    while (!(t->sig_recv & mask)) to_scheduler();
    t->sig_wait = 0;
}

void thread_send_signal(GThread *t, u32 mask) {
    t->sig_recv |= mask;
    /* Portfolio is preemptive by priority: a woken thread with higher priority runs at once */
    if (cur_thread && t != cur_thread && t->pri > cur_thread->pri && t->sig_wait && (t->sig_recv & t->sig_wait))
        thread_yield();
}

void thread_yield() {
    GThread *t = cur_thread;
    t->wake_at = rt_time();    /* runnable straight away, but lets others go first */
    to_scheduler();
    t->wake_at = 0;
}

void thread_sleep(double seconds) {
    GThread *t = cur_thread;
    t->wake_at = rt_time() + seconds;
    t->last_wait = rt_time(); t->warned = false;
    u32 w = t->sig_wait; t->sig_wait = 0;
    while (rt_time() < t->wake_at) { t->sig_wait = 0; to_scheduler(); }
    t->sig_wait = w;
    t->wake_at = 0;
}

std::vector<std::function<void(double)>> rt_tickers;

int ppc_loop_budget = 20000;

void ppc_preempt(ppc_ctx *c, u32 addr) {
    (void)c;
    ppc_loop_budget = 20000;
    GThread *t = cur_thread;
    if (!t) return;
    t->last_loop = addr;
    rt_preempts++;
    if (rt_det) { det_clock += DET_SLICE; audio_advance(); }
    double now = rt_time();
    for (auto &f : rt_tickers) f(now);
    if (now - t->last_wait > 2.0 && !t->warned) {
        t->warned = true;
        rt_log("[thread %s has run for 2 s without waiting; latest loop at %08x]\n", t->name.c_str(), addr);
    }
    /* like Portfolio: a higher-priority thread that can run takes over; equal priority shares in slices */
    for (GThread *o : threads)
        if (o != t && runnable(o, now) && (o->pri > t->pri || (o->pri == t->pri && now - t->slice_start > 0.015))) {
            thread_yield();
            return;
        }
}   /* called by the scheduler (timers, vblank) */

static void scheduler_loop() {
    size_t rr = 0;
    for (;;) {
        savestate_service();   /* save states are made and loaded here, while no thread is running */
        netplay_service();     /* (online: snapshots and rollbacks at frame boundaries, also between threads) */
        if (rt_det) audio_advance();
        double now = rt_time();
        for (auto &f : rt_tickers) f(now);
        GThread *best = nullptr;
        size_t n = threads.size();
        for (size_t k = 0; k < n; k++) {
            GThread *t = threads[(rr + k) % n];
            if (runnable(t, now) && (!best || t->pri > best->pri)) best = t;
        }
        if (best) {
            rr = (std::find(threads.begin(), threads.end(), best) - threads.begin()) + 1;
            cur_thread = best;
            best->slice_start = now;
            switch_to(best);
            cur_thread = nullptr;
            if (best->dead && best->name == "main") { rt_log("[main thread ended]\n"); return; }
            continue;
        }
        bool any = false;
        for (GThread *t : threads) if (!t->dead) any = true;
        if (!any) return;
        if (rt_det) {   /* (repeatable play: on to the next wake-up at once) */
            double next = 0;
            for (GThread *t : threads) if (!t->dead && t->wake_at > 0 && (next == 0 || t->wake_at < next)) next = t->wake_at;
            next = next > det_clock ? next : det_clock + 0.001;
            det_pace(next);
            det_clock = next;
            continue;
        }
        Sleep(1);   /* everyone is waiting: let time pass for timers and vblank */
    }
}

/* ---------------------------------------------------------------- start-up */
extern void hle_init();

/* a crash: where it was (renight.log), for reports and for us (addresses are fixed: llvm-addr2line -e renight.exe) */
RT_HOST u32 g_watch_lo, g_watch_hi;   /* tests (display.cpp, RENIGHT_WATCH): guest bytes whose first write is reported */
static LONG CALLBACK crash_report(EXCEPTION_POINTERS *e) {
    const DWORD code = e->ExceptionRecord->ExceptionCode;
    if (g_watch_hi) {   /* (a write trap: step over writes elsewhere on the page) */
        static thread_local bool stepping;
        const u64 page = (u64)ppc_mem + (g_watch_lo & ~0xfffu);
        if (code == EXCEPTION_SINGLE_STEP && stepping) {
            DWORD old; VirtualProtect((void *)page, 4096, PAGE_READONLY, &old);
            stepping = false;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (code == EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->ExceptionInformation[0] == 1) {
            const u64 at = e->ExceptionRecord->ExceptionInformation[1];
            if (at >= page && at < page + 4096) {
                const u32 g = (u32)(at - (u64)ppc_mem);
                if (g < g_watch_lo || g >= g_watch_hi) {
                    DWORD old; VirtualProtect((void *)page, 4096, PAGE_READWRITE, &old);
                    e->ContextRecord->EFlags |= 0x100;
                    stepping = true;
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
                rt_log("[watch: write to %08x]\n", g);
            }
        }
    }
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_STACK_OVERFLOW && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_PRIV_INSTRUCTION) return EXCEPTION_CONTINUE_SEARCH;
    static volatile LONG once;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT *x = e->ContextRecord;
    rt_log("[crash %08lx at %016llx (data %016llx), thread %s, guest lr %08x sp %08x]\n", code, (unsigned long long)x->Rip,
           (unsigned long long)(e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0),
           cur_thread ? cur_thread->name.c_str() : "(scheduler)", cur_thread ? cur_thread->c.lr : 0, cur_thread ? cur_thread->c.r[1] : 0);
    /* return addresses on the stack that point into the program (a rough call chain) */
    /* the call chain, unwound from the crash with Windows' unwind tables */
    CONTEXT u = *x;
    rt_log("[crash calls:");
    for (int n = 0; n < 24 && u.Rip; n++) {
        rt_log(" %llx", (unsigned long long)u.Rip);
        DWORD64 base = 0;
        RUNTIME_FUNCTION *fn = RtlLookupFunctionEntry(u.Rip, &base, nullptr);
        if (!fn) { u.Rip = *(DWORD64 *)u.Rsp; u.Rsp += 8; continue; }   /* (a leaf function) */
        void *hd = nullptr; DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, u.Rip, fn, &u, &hd, &frame, nullptr);
    }
    rt_log("]\n");
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char **argv) {
    AddVectoredExceptionHandler(1, crash_report);
    QueryPerformanceFrequency(&qpf); QueryPerformanceCounter(&qpc0);
    if (const char *d = getenv("RENIGHT_DETERMINISTIC")) { rt_det = *d && *d != '0'; if (atof(d) > 1) DET_SLICE = atof(d) * 1e-6; det_paced = rt_det && !getenv("RENIGHT_NOWINDOW") && !getenv("RENIGHT_FAST"); }   /* (=N > 1: N microseconds a slice) */
    timeBeginPeriod(1);
    find_install();
    if (!getenv("RENIGHT_LOG")) MoveFileExA(LOG_NAME, LOG_OLD_NAME, MOVEFILE_REPLACE_EXISTING);   /* (the run before, for reports) */
    log_file = fopen(getenv("RENIGHT_LOG") ? getenv("RENIGHT_LOG") : LOG_NAME, "w");   /* (RENIGHT_LOG: tests running two copies) */
    const char *tr = getenv("RENIGHT_TRACE");
    rt_trace = tr && *tr == '1';
    /* the command line: [disc folder] [--netplay-host PORT | --netplay-join ADDRESS[:PORT]] [--netplay-delay N]
       (the Online page restarts the program with these) */
    NetplayOptions net;
    bool online = false, make_art = false, make_title = false;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        if (a == "--netplay-host" && i + 1 < argc) { online = true; net.host = true; net.port = atoi(argv[++i]); }
        else if (a == "--netplay-join" && i + 1 < argc) { online = true; net.join = argv[++i]; }
        else if (a == "--netplay-delay" && i + 1 < argc) net.delay = atoi(argv[++i]);
        else if (a == "--make-menu-art") { make_art = true; rt_det = true; det_paced = false; }   /* (menu_art.cpp) */
        else if (a == "--make-title-picture") { make_title = true; rt_det = true; det_paced = false; }   /* (display.cpp: Setup's icon) */
        else if (a.rfind("--", 0) != 0) disc_dir = a;
    }

    /* the game's memory and the save state area at fixed addresses (arena.h); from here on the main thread's
       allocations go to the area */
    if (arena_init()) ppc_mem = (u8 *)fixed_alloc(GUEST_MEM_BASE, PPC_MEM_SIZE);
    if (!ppc_mem) {
        rt_log("[the fixed addresses for save states aren't free: save states are off]\n");
        ppc_mem = (u8 *)VirtualAlloc(nullptr, PPC_MEM_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        savestate_disable();
    }
    if (!ppc_mem) { rt_log("can't reserve guest memory\n"); return 1; }
    arena_main_thread_on();
    const char *image = rt_installed ? "data/game_image.bin" : "work/gen/game/game_image.bin";
    FILE *f = fopen(image, "rb");
    if (!f) { rt_log("can't open %s\n", image); return 1; }
    size_t got = fread(ppc_mem + GAME_TEXT_BASE, 1, GAME_IMAGE_SIZE, f);
    fclose(f);
    if (got != GAME_IMAGE_SIZE) { rt_log("game_image.bin is short\n"); return 1; }
    heap_init();

    for (unsigned k = 0; k < game_import_count; k++) import_at[game_imports[k].addr] = game_imports[k].fn;
    for (unsigned k = 0; k < sound_import_count; k++) import_at[sound_imports[k].addr] = sound_imports[k].fn;
    if (make_art) menu_art_make();
    if (make_title) {   /* the title screen as title_picture.png next to the exe, from a new machine (Setup makes the icon from it) */
        extern bool g_nv_scratch, g_title_exact; extern u32 g_title_shot;
        g_nv_scratch = true;
        g_title_exact = getenv("RENIGHT_TITLE_FRAME") != nullptr;
        g_title_shot = g_title_exact ? (u32)atoi(getenv("RENIGHT_TITLE_FRAME")) : TITLE_FRAME;
        _putenv("RENIGHT_NOWINDOW=1"); _putenv("RENIGHT_NOSOUND=1"); _putenv("RENIGHT_NO_SAVE=1");
    }
    hle_init();
    display_init();
    if (online) {   /* online play: both PCs start the game together, from here */
        net.seat = getenv("RENIGHT_NET_SEAT") ? atoi(getenv("RENIGHT_NET_SEAT")) - 1 : fe_seat();
        const char *why = "";
        if (!netplay_start(net, &why)) {
            rt_log("[netplay] not started: %s]\n", *why ? why : "cancelled");
            if (!fe_window_active()) return 1;
            if (*why) while (!fe_dialog_frame("ONLINE PLAY", why, "Enter", "Back to ordinary play")) {}
            fe_relaunch("");
        }
    }

    {
        NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
        main_stack_base = tib->StackBase; main_stack_limit = tib->StackLimit;
        main_stack_dealloc = *(void **)((u8 *)NtCurrentTeb() + 0x1478);
    }
    GThread *m = thread_create("main", 100, GAME_ENTRY, 0x40000, 1, 0);
    u32 argv0 = guest_strdup("launchMe"), argvp = mem_alloc(8);
    W32(argvp, argv0); W32(argvp + 4, 0);
    m->c.r[4] = argvp;
    rt_log("ReNight: game image loaded (%u functions, %u OS imports); starting at %08x\n", game_func_count, game_import_count, GAME_ENTRY);
    scheduler_loop();
    rt_log("heap: %u bytes in use, peak %u\n", heap_used, heap_peak);
    return 0;
}
