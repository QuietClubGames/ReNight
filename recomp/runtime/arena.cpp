/* ReNight: the game side's memory area and the program's operator new / delete (see arena.h).
 *
 * The allocator keeps its own bookkeeping inside the area (Header at ARENA_BASE), so putting the area back
 * from a save puts the bookkeeping back with it. Blocks: 16 bytes of header (the size class), then the
 * caller's bytes, 16-aligned. Small sizes come from free lists by size class; big blocks (over 256 KB) from a
 * first-fit list; anything else from the top of the area, which only grows. Memory is committed in 4 MB steps
 * as the top passes it. One lock: the sound thread allocates here too. */
#include "arena.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdlib>
#include <cstring>
#include <new>

namespace {

constexpr int NSMALL = 64;                      /* 16, 32, ... 1024 */
constexpr int NPOW = 8;                         /* 2K, 4K, ... 256K */
constexpr size_t COMMIT_STEP = 4u << 20;
constexpr uint64_t MAGIC = 0x52454e4152454e41ull;
constexpr uint64_t LARGE = ~0ull;

struct Block { uint64_t cls, size; };          /* before each block's bytes */
struct FreeLarge { FreeLarge *next; uint64_t size; };
struct Header {
    uint64_t magic, top;                        /* top: bytes in use from ARENA_BASE */
    void *small[NSMALL + NPOW];
    FreeLarge *large;
};

bool g_ready;
size_t g_committed;                             /* (this run's, not saved) */
SRWLOCK g_lock = SRWLOCK_INIT;
thread_local bool t_arena;

Header *hdr() { return (Header *)ARENA_BASE; }

bool commit_to(size_t used) {
    if (used <= g_committed) return true;
    size_t want = (used + COMMIT_STEP - 1) / COMMIT_STEP * COMMIT_STEP;
    if (want > ARENA_RESERVE) return false;
    if (!VirtualAlloc((void *)(ARENA_BASE + g_committed), want - g_committed, MEM_COMMIT, PAGE_READWRITE)) return false;
    g_committed = want;
    return true;
}

int class_of(size_t n, size_t &cap) {
    if (n <= 1024) { cap = (n + 15) & ~(size_t)15; if (!cap) cap = 16; return (int)(cap / 16) - 1; }
    for (int k = 0; k < NPOW; k++) { cap = (size_t)2048 << k; if (n <= cap) return NSMALL + k; }
    cap = (n + 0xffff) & ~(size_t)0xffff;
    return -1;
}

void *bump(size_t total) {
    Header *h = hdr();
    uint64_t at = h->top;
    if (!commit_to(at + total)) return nullptr;
    h->top = at + total;
    return (void *)(ARENA_BASE + at);
}

void *arena_alloc(size_t n) {
    size_t cap;
    const int cls = class_of(n, cap);
    AcquireSRWLockExclusive(&g_lock);
    Header *h = hdr();
    Block *b = nullptr;
    if (cls >= 0) {
        if (void *f = h->small[cls]) { h->small[cls] = *(void **)f; b = (Block *)f - 1; }
        else if ((b = (Block *)bump(sizeof(Block) + cap))) { b->cls = (uint64_t)cls; b->size = cap; }
    } else {
        for (FreeLarge **p = &h->large; *p; p = &(*p)->next)
            if ((*p)->size >= cap) {
                FreeLarge *f = *p;
                const uint64_t have = f->size;
                *p = f->next;
                b = (Block *)f - 1;
                if (have - cap >= (1u << 20)) {   /* keep the rest for later */
                    Block *rest = (Block *)((uint8_t *)(b + 1) + cap);
                    rest->cls = LARGE; rest->size = have - cap - sizeof(Block);
                    FreeLarge *rf = (FreeLarge *)(rest + 1);
                    rf->size = rest->size; rf->next = h->large; h->large = rf;
                    b->size = cap;
                } else b->size = have;
                b->cls = LARGE;
                break;
            }
        if (!b && (b = (Block *)bump(sizeof(Block) + cap))) { b->cls = LARGE; b->size = cap; }
    }
    ReleaseSRWLockExclusive(&g_lock);
    return b ? (void *)(b + 1) : nullptr;
}

void arena_free(void *p) {
    Block *b = (Block *)p - 1;
    AcquireSRWLockExclusive(&g_lock);
    Header *h = hdr();
    if (b->cls == LARGE) {
        FreeLarge *f = (FreeLarge *)p;
        f->size = b->size; f->next = h->large; h->large = f;
    } else if (b->cls < (uint64_t)(NSMALL + NPOW)) {
        *(void **)p = h->small[b->cls];
        h->small[b->cls] = p;
    }
    ReleaseSRWLockExclusive(&g_lock);
}

bool in_arena(const void *p) { return (uintptr_t)p >= ARENA_BASE && (uintptr_t)p < ARENA_BASE + ARENA_RESERVE; }

void *alloc(size_t n) {
    void *p = (t_arena && g_ready) ? arena_alloc(n) : malloc(n ? n : 1);
    if (!p) { OutputDebugStringA("ReNight: out of memory\n"); abort(); }
    return p;
}
void release(void *p) {
    if (!p) return;
    if (in_arena(p)) arena_free(p);
    else free(p);
}
/* over-aligned: room for the alignment, and the block's own address just below what is handed out */
void *alloc_aligned(size_t n, size_t align) {
    if (align <= 16) return alloc(n);
    uint8_t *raw = (uint8_t *)alloc(n + align + sizeof(void *));
    uint8_t *p = (uint8_t *)(((uintptr_t)raw + sizeof(void *) + align - 1) & ~(uintptr_t)(align - 1));
    ((void **)p)[-1] = raw;
    return p;
}
void release_aligned(void *p, size_t align) {
    if (!p) return;
    if (align <= 16) { release(p); return; }
    release(((void **)p)[-1]);
}

} // namespace

bool arena_init() {
    if (g_ready) return true;
    if (!VirtualAlloc((void *)ARENA_BASE, ARENA_RESERVE, MEM_RESERVE | MEM_WRITE_WATCH, PAGE_READWRITE)) return false;   /* (write watch: online play's snapshots copy only the pages written) */
    if (!commit_to(sizeof(Header))) return false;
    Header *h = hdr();
    memset(h, 0, sizeof *h);
    h->magic = MAGIC;
    h->top = (sizeof(Header) + 15) & ~(size_t)15;
    g_ready = true;
    return true;
}
bool arena_ready() { return g_ready; }
void *fixed_alloc(uintptr_t at, size_t size) {
    void *p = VirtualAlloc((void *)at, size, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    return p == (void *)at ? p : nullptr;
}
size_t arena_committed() { return g_committed; }
size_t arena_used() { return g_ready ? (size_t)hdr()->top : 0; }
bool arena_commit(size_t used) { return commit_to(used); }
void arena_main_thread_on() { if (!getenv("RENIGHT_NOARENA")) t_arena = true; }   /* (test: RENIGHT_NOARENA keeps everything in the C heap) */
bool arena_on_here() { return t_arena && g_ready; }
void arena_lock() { AcquireSRWLockExclusive(&g_lock); }
void arena_unlock() { ReleaseSRWLockExclusive(&g_lock); }

HostAlloc::HostAlloc() : was(t_arena) { t_arena = false; }
HostAlloc::~HostAlloc() { t_arena = was; }
GameAlloc::GameAlloc() : was(t_arena) { t_arena = true; }
GameAlloc::~GameAlloc() { t_arena = was; }

/* ---- the program's operator new and delete ---- */
void *operator new(size_t n) { return alloc(n); }
void *operator new[](size_t n) { return alloc(n); }
void *operator new(size_t n, const std::nothrow_t &) noexcept { return alloc(n); }
void *operator new[](size_t n, const std::nothrow_t &) noexcept { return alloc(n); }
void *operator new(size_t n, std::align_val_t a) { return alloc_aligned(n, (size_t)a); }
void *operator new[](size_t n, std::align_val_t a) { return alloc_aligned(n, (size_t)a); }
void *operator new(size_t n, std::align_val_t a, const std::nothrow_t &) noexcept { return alloc_aligned(n, (size_t)a); }
void *operator new[](size_t n, std::align_val_t a, const std::nothrow_t &) noexcept { return alloc_aligned(n, (size_t)a); }
void operator delete(void *p) noexcept { release(p); }
void operator delete[](void *p) noexcept { release(p); }
void operator delete(void *p, size_t) noexcept { release(p); }
void operator delete[](void *p, size_t) noexcept { release(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { release(p); }
void operator delete[](void *p, const std::nothrow_t &) noexcept { release(p); }
void operator delete(void *p, std::align_val_t a) noexcept { release_aligned(p, (size_t)a); }
void operator delete[](void *p, std::align_val_t a) noexcept { release_aligned(p, (size_t)a); }
void operator delete(void *p, size_t, std::align_val_t a) noexcept { release_aligned(p, (size_t)a); }
void operator delete[](void *p, size_t, std::align_val_t a) noexcept { release_aligned(p, (size_t)a); }
void operator delete(void *p, std::align_val_t a, const std::nothrow_t &) noexcept { release_aligned(p, (size_t)a); }
void operator delete[](void *p, std::align_val_t a, const std::nothrow_t &) noexcept { release_aligned(p, (size_t)a); }
