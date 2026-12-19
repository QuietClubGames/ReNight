/* ReNight: the Portfolio OS calls the game makes (kernel, C library, filesystem), done on the PC side.
 * Structure offsets (M2 Portfolio): ItemNode is 36 bytes (n_Item @24); Message: msg_ReplyPort @36,
 * msg_Result @40, msg_DataPtr @44, msg_DataSize @48; IOReq: io_Dev @44, io_CallBack @48, io_Info @52
 * (36 bytes), io_Actual @88, io_Flags @92, io_Error @96. */
#include "rt.h"
#include "te.h"
#include <ctime>
#include "game_funcs.h"
#include "sound_funcs.h"
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <windows.h>
#include <cmath>
#include <deque>
#include <algorithm>
#include "netplay.h"
#include "rtstate.h"

#define HLE(name) extern "C" void HLE_##name(ppc_ctx *c)

static std::map<std::string, int> stub_counts;
void hle_stub(ppc_ctx *c, const char *name) {
    if (stub_counts[name]++ < 3)
        rt_log("[OS call %s not done yet: r3=%08x r4=%08x r5=%08x r6=%08x, from %08x]\n", name, ARG(0), ARG(1), ARG(2), ARG(3), c->lr);
    RET(0);
}

/* ================================================================ compiler helpers */
/* Diab's register save/restore helpers. r11 points at the top of the save area; floating-point
   registers are saved as singles (the 602 has no double hardware). The _l forms also save LR at 4(r11)
   and, on restore, return to the caller's caller (r1 = r11). */
#define SAVEGPRS(n)  HLE(_savegprs_##n##_l) { for (int k = n; k < 32; k++) W32(c->r[11] - 4 * (32 - k), c->r[k]); W32(c->r[11] + 4, c->r[0]); }
#define RESTGPRS(n)  HLE(_restgprs_##n##_l) { for (int k = n; k < 32; k++) c->r[k] = R32(c->r[11] - 4 * (32 - k)); c->r[0] = R32(c->r[11] + 4); c->lr = c->r[0]; c->r[1] = c->r[11]; }
#define SAVEGPR(n)   HLE(_savegpr_##n) { for (int k = n; k < 32; k++) W32(c->r[11] - 4 * (32 - k), c->r[k]); }
#define RESTGPR(n)   HLE(_restgpr_##n) { for (int k = n; k < 32; k++) c->r[k] = R32(c->r[11] - 4 * (32 - k)); }
#define SAVEFPRS(n)  HLE(_savefprs_##n##_l) { for (int k = n; k < 32; k++) WF32(c->r[11] - 4 * (32 - k), (float)c->f[k]); W32(c->r[11] + 4, c->r[0]); }
#define RESTFPRS(n)  HLE(_restfprs_##n##_l) { for (int k = n; k < 32; k++) c->f[k] = RF32(c->r[11] - 4 * (32 - k)); c->r[0] = R32(c->r[11] + 4); c->lr = c->r[0]; c->r[1] = c->r[11]; }
SAVEGPRS(14) SAVEGPRS(17) SAVEGPRS(19) SAVEGPRS(21) SAVEGPRS(22) SAVEGPRS(23) SAVEGPRS(24) SAVEGPRS(25) SAVEGPRS(26) SAVEGPRS(27)
RESTGPRS(14) RESTGPRS(17) RESTGPRS(19) RESTGPRS(21) RESTGPRS(22) RESTGPRS(23) RESTGPRS(24) RESTGPRS(25) RESTGPRS(26) RESTGPRS(27)
SAVEGPR(14) SAVEGPR(17) SAVEGPR(21) SAVEGPR(22) SAVEGPR(23) SAVEGPR(24) SAVEGPR(25) SAVEGPR(26) SAVEGPR(27)
RESTGPR(14) RESTGPR(17) RESTGPR(21) RESTGPR(22) RESTGPR(23) RESTGPR(24) RESTGPR(25) RESTGPR(26) RESTGPR(27)
SAVEFPRS(16) SAVEFPRS(17) SAVEFPRS(18) SAVEFPRS(21) SAVEFPRS(22) SAVEFPRS(23) SAVEFPRS(24) SAVEFPRS(25) SAVEFPRS(26) SAVEFPRS(27) SAVEFPRS(28)
RESTFPRS(16) RESTFPRS(17) RESTFPRS(18) RESTFPRS(21) RESTFPRS(22) RESTFPRS(23) RESTFPRS(24) RESTFPRS(25) RESTFPRS(26) RESTFPRS(27) RESTFPRS(28)

HLE(__itof) { c->f[1] = (double)(float)(s32)ARG(0); }
HLE(__utof) { c->f[1] = (double)(float)ARG(0); }

/* va_list (EABI): u8 gpr, u8 fpr, u16 pad, u32 overflow_arg_area, u32 reg_save_area.
   __va_arg(ap, type) returns the address of the next argument: 1 int/pointer, 2 long long, 3 double. */
HLE(__va_arg) {
    u32 ap = ARG(0), type = ARG(1);
    u32 gpr = R8(ap), fpr = R8(ap + 1), ovf = R32(ap + 4), save = R32(ap + 8), at;
    if (type == 3) {
        if (fpr < 8) { at = save + 32 + fpr * 8; W8(ap + 1, fpr + 1); }
        else { ovf = (ovf + 7) & ~7u; at = ovf; W32(ap + 4, ovf + 8); }
    } else if (type == 2) {
        gpr = (gpr + 1) & ~1u;
        if (gpr < 7) { at = save + gpr * 4; W8(ap, gpr + 2); }
        else { W8(ap, 8); ovf = (ovf + 7) & ~7u; at = ovf; W32(ap + 4, ovf + 8); }
    } else {
        if (gpr < 8) { at = save + gpr * 4; W8(ap, gpr + 1); }
        else { at = ovf; W32(ap + 4, ovf + 4); }
    }
    RET(at);
}

/* ================================================================ C library */
HLE(memset) { if (guest_ok(ARG(0), ARG(2))) memset(ppc_mem + ARG(0), (int)ARG(1), ARG(2)); }
HLE(memmove) { if (guest_ok(ARG(0), ARG(2)) && guest_ok(ARG(1), ARG(2))) memmove(ppc_mem + ARG(0), ppc_mem + ARG(1), ARG(2)); }
HLE(strlen) { RET(guest_str(ARG(0), 1u << 20).size()); }
HLE(strncpy) {
    u32 d = ARG(0), s = ARG(1), n = ARG(2), i = 0;
    for (; i < n && R8(s + i); i++) W8(d + i, R8(s + i));
    for (; i < n; i++) W8(d + i, 0);
    RET(d);
}
HLE(toupper) { u32 ch = ARG(0); RET(ch >= 'a' && ch <= 'z' ? ch - 32 : ch); }
HLE(tolower) { u32 ch = ARG(0); RET(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch); }
HLE(strcpy) { u32 d = ARG(0), s = ARG(1), i = 0; do W8(d + i, R8(s + i)); while (R8(s + i++)); RET(d); }
HLE(strcasecmp) { RET((u32)_stricmp(guest_str(ARG(0)).c_str(), guest_str(ARG(1)).c_str())); }

/* __tagCall_N: the glue behind the "...VA" calls (CreateInstrumentVA and so on). r0 holds the real function;
   the first N arguments are passed as they are, the rest are tag/value pairs (in registers, then on the
   caller's stack) ended by tag 0. The glue lays the pairs out as a TagArg array and passes its address as
   argument N+1. */
static void tag_call(ppc_ctx *c, int n) {
    u32 fn = c->r[0], words[130]; int k = 0;
    for (int r = 3 + n; r <= 10 && k < 128; r++) words[k++] = c->r[r];
    for (u32 a = c->r[1] + 8; k < 128; a += 4) words[k++] = R32(a);
    int len = 0;
    while (len + 1 < k && words[len] != 0) len += 2;
    words[len] = 0; words[len + 1] = 0;
    u32 old_sp = c->r[1], area = (old_sp - 16 - 4 * (len + 2)) & ~15u, sp = area - 64;
    for (int i = 0; i < len + 2; i++) W32(area + 4 * i, words[i]);
    W32(sp, old_sp);        /* back chain */
    c->r[1] = sp;
    c->r[3 + n] = area;
    u32 lr = c->lr;
    ppc_call(c, fn);
    c->r[1] = old_sp;
    c->lr = lr;
}
HLE(__tagCall_1) { tag_call(c, 1); }
HLE(__tagCall_2) { tag_call(c, 2); }
HLE(__ctype) { rt_fatal(c, "__ctype is data, not a function"); }

/* printf-style formatting with PowerPC EABI arguments: integers from r[first] up to r10, then the
   stack (caller's r1 + 8); floats from f1 to f8 (only when the caller set CR bit 6). */
struct GuestArgs {
    ppc_ctx *c; int g; int f; u32 stack;
    u32 next() { return g <= 10 ? c->r[g++] : (stack += 4, R32(stack - 4)); }
    double nextd() {
        if (f <= 8) return c->f[f++];
        stack = (stack + 7) & ~7u; u64 v = R64(stack); stack += 8; double d; memcpy(&d, &v, 8); return d;
    }
};
std::string guest_format(u32 fmt, GuestArgs a) {
    std::string out;
    std::string f = guest_str(fmt, 65536);
    for (size_t i = 0; i < f.size(); i++) {
        if (f[i] != '%') { out += f[i]; continue; }
        std::string spec = "%";
        size_t j = i + 1;
        while (j < f.size() && strchr("-+ #0", f[j])) spec += f[j++];
        if (j < f.size() && f[j] == '*') { spec += std::to_string((s32)a.next()); j++; }
        else while (j < f.size() && isdigit((u8)f[j])) spec += f[j++];
        if (j < f.size() && f[j] == '.') {
            spec += f[j++];
            if (j < f.size() && f[j] == '*') { spec += std::to_string((s32)a.next()); j++; }
            else while (j < f.size() && isdigit((u8)f[j])) spec += f[j++];
        }
        int longs = 0;
        while (j < f.size() && strchr("hlLqz", f[j])) { if (f[j] == 'l' || f[j] == 'L' || f[j] == 'q') longs++; j++; }
        if (j >= f.size()) break;
        char conv = f[j];
        char buf[512];
        switch (conv) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'c':
            if (longs >= 2) { a.g += (a.g & 1) ? 0 : 1; u64 hi = a.next(), lo = a.next(); snprintf(buf, sizeof buf, (spec + "ll" + conv).c_str(), (hi << 32) | lo); }
            else snprintf(buf, sizeof buf, (spec + conv).c_str(), a.next());
            out += buf; break;
        case 'p': snprintf(buf, sizeof buf, "%08x", a.next()); out += buf; break;
        case 's': { std::string s = guest_str(a.next(), 65536); snprintf(buf, sizeof buf, (spec + 's').c_str(), s.c_str()); out += buf; break; }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G':
            snprintf(buf, sizeof buf, (spec + conv).c_str(), a.nextd()); out += buf; break;
        case '%': out += '%'; break;
        default: out += spec + conv; break;
        }
        i = j;
    }
    return out;
}

HLE(printf) {
    std::string s = guest_format(ARG(0), GuestArgs{c, 4, 1, c->r[1] + 8});
    rt_log("%s", s.c_str());
    RET(s.size());
}
HLE(sprintf) {
    std::string s = guest_format(ARG(1), GuestArgs{c, 5, 1, c->r[1] + 8});
    if (guest_ok(ARG(0), (u32)s.size() + 1)) memcpy(ppc_mem + ARG(0), s.c_str(), s.size() + 1);
    RET(s.size());
}
HLE(PrintfSysErr) { rt_log("[game error code %08x, from %08x]\n", ARG(0), c->lr); RET(0); }
HLE(exit) { rt_fatal(c, "the game called exit(%d)", (s32)ARG(0)); }

/* ================================================================ memory */
HLE(AllocMem) {
    u32 size = ARG(0), flags = ARG(1);
    u32 a = mem_alloc(size, 32, false);
    if (a) memset(ppc_mem + a, (flags & 0x100) ? (flags & 0xff) : 0, size);
    TRACE("AllocMem(%u, %08x) = %08x  [from %08x]\n", size, flags, a, c->lr);
    RET(a);
}
HLE(AllocMemMasked) {
    u32 size = ARG(0), flags = ARG(2);
    u32 a = mem_alloc(size, 32, false);
    if (a) memset(ppc_mem + a, (flags & 0x100) ? (flags & 0xff) : 0, size);
    TRACE("AllocMemMasked(%u, %08x, %08x) = %08x\n", size, ARG(1), flags, a);
    RET(a);
}
HLE(FreeMem) { TRACE("FreeMem(%08x, %d)\n", ARG(0), (s32)ARG(1)); if (ARG(0)) mem_free(ARG(0)); }
HLE(FlushDCache) {}
HLE(FlushDCacheAll) {}
HLE(GetCacheInfo) {
    /* CacheInfo: cinfo_Flags, ICacheSize, ICacheLineSize, ICacheSetSize, DCacheSize, DCacheLineSize, DCacheSetSize */
    u32 p = ARG(0);
    if (guest_ok(p, 28)) { W32(p, 0); W32(p + 4, 4096); W32(p + 8, 32); W32(p + 12, 2); W32(p + 16, 4096); W32(p + 20, 32); W32(p + 24, 2); }
    RET(0);
}

/* ================================================================ threads and signals */
static GThread *thread_of(u32 item) {
    if (item == 0) return cur_thread;
    Item *it = item_get(item);
    return it && it->type == IT_TASK ? (GThread *)it->obj : nullptr;
}

HLE(CreateThread) {
    /* CreateThread(code, name, pri, stackSize, tags) */
    std::string name = guest_str(ARG(1));
    /* priority 0: the same as the thread creating it (the sound program asks for that) */
    int pri = (int)ARG(2) ? (int)ARG(2) : cur_thread->pri;
    GThread *t = thread_create(name.c_str(), pri, ARG(0), ARG(3), 0, 0);
    RET(t->item->id);
}
HLE(IsMasterCPU) { RET(1); }
HLE(AllocSignal) {
    GThread *t = cur_thread;
    u32 want = ARG(0), got = 0;
    if (want) { if (!(t->sig_alloc & want)) got = want; }
    else for (int b = 8; b < 31; b++) if (!(t->sig_alloc & (1u << b))) { got = 1u << b; break; }
    t->sig_alloc |= got;
    t->sig_recv &= ~got;
    TRACE("AllocSignal(%08x) = %08x [%s]\n", want, got, t->name.c_str());
    RET(got);
}
HLE(SendSignal) {
    GThread *t = thread_of(ARG(0));
    TRACE("SendSignal(%x, %08x) from %s\n", ARG(0), ARG(1), cur_thread->name.c_str());
    if (!t) { RET(-1); return; }
    RET(0);
    thread_send_signal(t, ARG(1));
}
HLE(WaitSignal) {
    u32 mask = ARG(0);
    TRACE("WaitSignal(%08x) [%s]\n", mask, cur_thread->name.c_str());
    thread_wait_signals(mask);
    u32 got = cur_thread->sig_recv & mask;
    cur_thread->sig_recv &= ~got;
    RET(got);
}

/* Spin locks: with one thread running at a time they never spin. */
HLE(CreateSpinLock) { u32 p = ARG(0); Item *it = item_new(IT_SPINLOCK, "spinlock", 48); if (guest_ok(p, 4)) W32(p, it->guest); RET(0); }
HLE(DeleteSpinLock) { RET(0); }
HLE(ObtainSpinLock) { TRACE("ObtainSpinLock(%x) from %08x\n", ARG(0), c->lr); RET(1); }
HLE(ReleaseSpinLock) { RET(0); }

/* ================================================================ items */
HLE(LookupItem) { Item *it = item_get(ARG(0)); RET(it ? it->guest : 0); }
HLE(CheckItem) {
    Item *it = item_get(ARG(0));
    u32 type = (ARG(1) << 8) | (ARG(2) & 0xff);
    RET(it && it->type == type ? it->guest : 0);
}
HLE(FindNamedItem) {
    std::string name = guest_str(ARG(1));
    Item *it = item_find(ARG(0), name.c_str());
    TRACE("FindNamedItem(%x, \"%s\") = %x\n", ARG(0), name.c_str(), it ? it->id : 0);
    RET(it ? it->id : (u32)-1);
}
HLE(FindItem) {
    TRACE("FindItem(%x, tags %08x) from %08x\n", ARG(0), ARG(1), c->lr);
    if (ARG(0) == IT_TASK && ARG(1) == 0) { RET(cur_thread->item->id); return; }   /* the calling task */
    Item *it = item_find(ARG(0), nullptr);
    if (!it) it = item_new(ARG(0), "found", 64);
    RET(it->id);
}
HLE(DeleteItem) { TRACE("DeleteItem(%x)\n", ARG(0)); item_delete(ARG(0)); RET(0); }

/* ================================================================ messages */
struct Port { std::deque<u32> queue; GThread *owner = nullptr; u32 signal = 0; std::function<void(u32 msg)> host_handler; };

Item *port_create(const char *name, GThread *owner) {
    Item *it = item_new(IT_MSGPORT, name, 64);
    Port *p = new Port;
    p->owner = owner;
    if (owner) {
        for (int b = 8; b < 31; b++) if (!(owner->sig_alloc & (1u << b))) { p->signal = 1u << b; break; }
        owner->sig_alloc |= p->signal;
    }
    W32(it->guest + 36, p->signal);   /* mp_Signal */
    it->obj = p;
    return it;
}

static void port_put(Item *pit, u32 msg_item) {
    Port *p = (Port *)pit->obj;
    if (p->host_handler) { p->host_handler(msg_item); return; }
    p->queue.push_back(msg_item);
    if (p->owner) thread_send_signal(p->owner, p->signal);
}

void msg_reply(u32 msg_item, s32 result, u32 data_ptr, u32 data_size) {
    Item *m = item_get(msg_item);
    if (!m) return;
    W32(m->guest + 40, result);
    W32(m->guest + 44, data_ptr);
    W32(m->guest + 48, data_size);
    Item *rp = item_get(R32(m->guest + 36));
    if (rp && rp->type == IT_MSGPORT) port_put(rp, msg_item);
}

HLE(CreateMsgPort) {
    std::string name = ARG(0) ? guest_str(ARG(0)) : "";
    Item *it = port_create(name.c_str(), cur_thread);
    TRACE("CreateMsgPort(\"%s\") = %x\n", name.c_str(), it->id);
    RET(it->id);
}
HLE(CreateSmallMsg) {
    /* CreateSmallMsg(name, pri, replyPort) */
    Item *it = item_new(IT_MESSAGE, ARG(0) ? guest_str(ARG(0)).c_str() : "", 64);
    W32(it->guest + 36, ARG(2));
    RET(it->id);
}
HLE(SendSmallMsg) {
    /* SendSmallMsg(port, msg, val1, val2) */
    Item *p = item_get(ARG(0)), *m = item_get(ARG(1));
    TRACE("SendSmallMsg(%x, %x, %08x, %08x)\n", ARG(0), ARG(1), ARG(2), ARG(3));
    if (!p || !m || p->type != IT_MSGPORT) { RET(-1); return; }
    W32(m->guest + 44, ARG(2));
    W32(m->guest + 48, ARG(3));
    RET(0);
    port_put(p, m->id);
}
HLE(WaitPort) {
    /* WaitPort(port, msg): wait for msg (or any message if 0); returns the message item */
    Item *pit = item_get(ARG(0));
    if (!pit || pit->type != IT_MSGPORT) { RET(-1); return; }
    Port *p = (Port *)pit->obj;
    u32 want = ARG(1);
    TRACE("WaitPort(%x, %x) [%s]\n", ARG(0), want, cur_thread->name.c_str());
    for (;;) {
        for (auto it = p->queue.begin(); it != p->queue.end(); ++it)
            if (!want || *it == want) { u32 m = *it; p->queue.erase(it); RET(m); return; }
        thread_wait_signals(p->signal);
        cur_thread->sig_recv &= ~p->signal;
    }
}

/* ================================================================ modules and tasks */
/* The game starts one other program from the disc: "sound" (the sound driver, translated like the game into
   work/gen/sound). It runs as its own task and answers on a message port called "SoundPort". */
HLE(OpenModule) {
    std::string name = guest_str(ARG(0));
    Item *it = item_new(IT_MODULE, name.c_str(), 64);
    rt_log("[OpenModule \"%s\" = %x]\n", name.c_str(), it->id);
    RET(it->id);
}
HLE(CreateTask) {
    Item *mod = item_get(ARG(0));
    std::string name = guest_str(ARG(1));
    rt_log("[CreateTask \"%s\" from module \"%s\"]\n", name.c_str(), mod ? mod->name.c_str() : "?");
    if (mod && mod->name == "sound" && sound_load()) {
        GThread *t = thread_create("sound", 120, SOUND_ENTRY, 0x10000, 1, 0);
        u32 argv0 = guest_strdup("sound"), argvp = mem_alloc(8);
        W32(argvp, argv0); W32(argvp + 4, 0);
        t->c.r[4] = argvp;
        RET(t->item->id);
        return;
    }
    Item *t = item_new(IT_TASK, name.c_str(), 256);
    RET(t->id);
}
HLE(FindCurrentModule) { static Item *self = item_new(IT_MODULE, "launchMe", 64); RET(self->id); }
HLE(UnimportByName) { RET(0); }
HLE(SetItemPri) { RET(0); }
HLE(ClearRawFileError) { RET(0); }
HLE(ImportByName) {
    rt_log("[ImportByName(%x, \"%s\")]\n", ARG(0), guest_str(ARG(1)).c_str());
    RET(0);
}

/* ================================================================ devices and I/O */
/* Device stacks: the game opens the Konami I/O board ("kacio") by name. Its own library code
   (OpenNamedDeviceStack at f_0017B420) is replaced by OVR_OpenNamedDeviceStack. */
struct Device {
    std::string name;
    std::function<s32(ppc_ctx *c, u32 ioreq)> io;   /* runs one request; returns io_Error */
};
static Item *device_new(const char *name, std::function<s32(ppc_ctx *, u32)> io) {
    Item *it = item_new(IT_DEVICE, name, 96);
    it->obj = new Device{name, std::move(io)};
    return it;
}

/* Konami I/O board (guns, coins, buttons). Commands seen so far: 0x02001005 returns a 32-bit "sum". */
static s32 kacio_io(ppc_ctx *c, u32 io) {
    u32 cmd = R32(io + 52), rbuf = R32(io + 52 + 24), rlen = R32(io + 52 + 28);
    u32 sbuf = R32(io + 52 + 16), slen = R32(io + 52 + 20);
    TRACE("kacio cmd %08x send %08x/%u recv %08x/%u\n", cmd, sbuf, slen, rbuf, rlen);
    (void)c;
    if (guest_ok(rbuf, rlen)) memset(ppc_mem + rbuf, 0, rlen);
    /* 0x02001005: the mask ROM checksum; the boot MASK ROM CHECK (8Q) wants its low 16 bits to be A599 */
    if (cmd == 0x02001005 && rlen >= 4) W32(rbuf, 0x0000a599);
    /* 0x02001001, 18 bytes: guns. u16 X[3] (screen x * 2, 0-639), pad, u16 Y[3] (0-239), pad, then a byte of
       triggers (bits 0-2) and gun switches (bits 4-6). X = Y = 0 means "no reading" (the game keeps the last). */
    InputState in = input_get();
    if (cmd == 0x02001001 && rlen >= 17) {
        for (int p = 0; p < 3; p++) {
            if (!in.gun[p].seen) continue;
            W16(rbuf + 2 * p, (u32)in.gun[p].x);
            W16(rbuf + 8 + 2 * p, (u32)in.gun[p].y);
        }
        u32 b = 0;
        for (int p = 0; p < 3; p++) { if (in.gun[p].trigger) b |= 1u << p; if (in.gun[p].sw) b |= 0x10u << p; }
        W8(rbuf + 16, b);
    }
    /* command 1, 12 bytes: switches as u16 words. +0 bit 0x80 start 1 (0x04 start 3, 0x08 coin 3), +2 bit 0x80
       start 2, +10: 0x01 coin 1,
       0x02 coin 2, 0x10 service, 0x400 test (all 1 = pressed). Found from the game's own I/O CHECK screen. */
    if (cmd == 0x00000001 && rlen >= 12) {
        if (in.start[0]) W16(rbuf + 0, 0x80);
        if (in.start[1]) W16(rbuf + 2, 0x80);
        /* +0 also: 0x04 start 3, 0x08 coin 3 (found 2026-12-04 by trying each bit in a game; the I/O CHECK
           screen's third coin row reads 0x08) */
        W16(rbuf + 0, R16(rbuf + 0) | (in.start[2] ? 0x04 : 0) | (in.coin[2] ? 0x08 : 0));
        W16(rbuf + 10, (in.coin[0] ? 0x01 : 0) | (in.coin[1] ? 0x02 : 0) | (in.service ? 0x10 : 0) | (in.test ? 0x400 : 0));
    }
    W32(io + 88, rlen);
    return 0;
}

s32 reddonor_io(ppc_ctx *c, u32 io);   /* audio.cpp: the gun board's YMZ280B */
/* the battery-backed memories (rtc, knvram): their contents and file */
struct NvMem { std::vector<u8> data; std::string file; };
static NvMem *g_knvram;
/* renight_fe.cpp (the menu's operator settings): bytes written into knvram as the game's own write would */
extern bool g_nv_scratch;
void knvram_store(u32 off, const u8 *p, u32 len) {
    if (!g_knvram) return;
    for (u32 k = 0; k < len; k++) if (off + k < g_knvram->data.size()) g_knvram->data[off + k] = p[k];
    if (netplay_keep_files() && !g_nv_scratch) if (FILE *f = fopen(g_knvram->file.c_str(), "wb")) { fwrite(g_knvram->data.data(), 1, g_knvram->data.size(), f); fclose(f); }
}
/* --make-menu-art (menu_art.cpp): the game starts as a new machine (empty saved memory, as the first start)
   and writes nothing, so every run of it plays the same frames and the player's files are left alone */
RT_HOST bool g_nv_scratch = false;
static bool nv_files(void) { return netplay_keep_files() && !g_nv_scratch; }
/* the saved memory as the game will see it: the file, or online the host's */
static std::vector<u8> nv_load(const std::string &name) {
    std::vector<u8> d(0x2000, 0);
    if (g_nv_scratch) return d;
    if (FILE *f = fopen((std::string(rt_nv_dir()) + "/" + name + ".bin").c_str(), "rb")) { fread(d.data(), 1, d.size(), f); fclose(f); }
    std::vector<u8> nd; if (netplay_saved_data(name.c_str(), nd)) d = nd;
    return d;
}
/* whether the saved memory is worth keeping: the clock chip's memory exists and the 112-byte settings block at
   knvram 0 is whole (its checksum, as f_001448E8: the byte sum with +0 = 0 and +2 = 0xFFFF, agrees). Files made
   before knvram counted in 16-bit words hold only its first 56 bytes and fail, so the game sets them up again. */
static bool nv_good(void) {
    if (g_nv_scratch) return false;
    std::vector<u8> nd;
    const bool online = netplay_saved_data("rtc", nd);
    if (!online && GetFileAttributesA((std::string(rt_nv_dir()) + "/rtc.bin").c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    const std::vector<u8> k = nv_load("knvram");
    if (k.size() < 112) return false;
    u32 sum = 0xff + 0xff;
    for (u32 i = 4; i < 112; i++) sum += k[i];
    sum &= 0xffff;
    const u32 stored = (u32)(k[0] << 8 | k[1]), comp = (u32)(k[2] << 8 | k[3]);
    return stored == sum && comp == 0xffff - sum;
}
extern "C" void OVR_OpenNamedDeviceStack(ppc_ctx *c) {
    std::string name = guest_str(ARG(0));
    Item *d = item_find(IT_DEVICE, name.c_str());
    if (!d && name == "kacio") d = device_new("kacio", kacio_io);
    if (!d && name == "reddonor") d = device_new("reddonor", reddonor_io);
    if (!d && (name == "rtc" || name == "knvram")) {
        /* battery-backed memory (timekeeper / NVRAM): 195 reads a block, 196 writes one, at ioi_Offset.
           Kept in <rt_nv_dir>/<name>.bin so settings survive between runs. */
        NvMem *m = new NvMem;
        if (name == "knvram") g_knvram = m;
        CreateDirectoryA(rt_nv_dir(), nullptr);
        m->file = std::string(rt_nv_dir()) + "/" + name + ".bin";
        m->data = nv_load(name);   /* (online: the host's) */
        d = device_new(name.c_str(), [m, name](ppc_ctx *, u32 io) -> s32 {
            u32 cmd = R32(io + 52), off = R32(io + 64);
            u32 sbuf = R32(io + 68), slen = R32(io + 72), rbuf = R32(io + 76), rlen = R32(io + 80);
            /* knvram counts in 16-bit words: the game reads and writes its 112-byte settings block (operator
               settings and three numbers after them) as "56", and its checksum covers all 112 (found 2026-12-05) */
            const u32 unit = name == "knvram" ? 2 : 1;
            off *= unit; slen *= unit; rlen *= unit;
            if (cmd == 195) {
                for (u32 k = 0; k < rlen; k++) W8(rbuf + k, off + k < m->data.size() ? m->data[off + k] : 0xff);
                W32(io + 88, rlen / unit);
            } else if (cmd == 196) {
                for (u32 k = 0; k < slen; k++) if (off + k < m->data.size()) m->data[off + k] = (u8)R8(sbuf + k);
                W32(io + 88, slen / unit);
                if (nv_files()) if (FILE *f = fopen(m->file.c_str(), "wb")) { fwrite(m->data.data(), 1, m->data.size(), f); fclose(f); }
            } else if (cmd == 0x02005000 || cmd == 0x02005001) {
                /* the timekeeper clock as a C struct tm (sec, min, hour, mday, mon, year-1900, wday, yday, isdst):
                   0x02005000 reads it into the receive buffer, 0x02005001 sets it from the send buffer
                   (kept as an offset from the PC's clock, for this run only) */
                static long long offset = 0;
                time_t now = rt_wall_time() + offset;
                if (cmd == 0x02005000) {
                    struct tm t;
                    rt_wall_tm(now, &t);
                    int f[9] = {t.tm_sec, t.tm_min, t.tm_hour, t.tm_mday, t.tm_mon, t.tm_year, t.tm_wday, t.tm_yday, 0};
                    for (int k = 0; k < 9; k++) W32(rbuf + 4 * k, (u32)f[k]);
                    W32(io + 88, 36);
                } else {
                    struct tm t{};
                    t.tm_sec = (s32)R32(sbuf); t.tm_min = (s32)R32(sbuf + 4); t.tm_hour = (s32)R32(sbuf + 8);
                    t.tm_mday = (s32)R32(sbuf + 12); t.tm_mon = (s32)R32(sbuf + 16); t.tm_year = (s32)R32(sbuf + 20);
                    t.tm_isdst = -1;
                    time_t want = rt_wall_mktime(&t);
                    if (want != (time_t)-1) offset = (long long)want - (long long)rt_wall_time();
                    W32(io + 88, 36);
                }
            } else if (cmd == 0x02003000 || cmd == 0x02003001) {
                /* the 93C46 serial EEPROM (128 bytes) behind knvram: 0x02003001 writes, 0x02003000 reads */
                static std::vector<u8> ee;
                static const std::string eefile = std::string(rt_nv_dir()) + "/eeprom.bin";
                if (ee.empty()) {
                    ee.assign(128, 0xff);
                    if (!g_nv_scratch) if (FILE *f = fopen(eefile.c_str(), "rb")) { fread(ee.data(), 1, ee.size(), f); fclose(f); }
                    { std::vector<u8> nd; if (netplay_saved_data("eeprom", nd)) ee = nd; }
                }
                /* always 16 bytes (the game leaves the length fields stale; its read buffer is 16 bytes) */
                slen = rlen = 16;
                if (cmd == 0x02003001) {
                    for (u32 k = 0; k < slen; k++) if (off + k < ee.size()) ee[off + k] = (u8)R8(sbuf + k);
                    W32(io + 88, slen);
                    if (nv_files()) if (FILE *f = fopen(eefile.c_str(), "wb")) { fwrite(ee.data(), 1, ee.size(), f); fclose(f); }
                } else {
                    for (u32 k = 0; k < rlen; k++) W8(rbuf + k, off + k < ee.size() ? ee[off + k] : 0xff);
                    W32(io + 88, rlen);
                }
            } else {
                static std::map<std::string, int> seen;
                if (seen[name + std::to_string(cmd)]++ < 2) rt_log("[%s command %08x offset %u not done]\n", name.c_str(), cmd, off);
            }
            TRACE("%s cmd %u offset %u send %u recv %u\n", name.c_str(), cmd, off, slen, rlen);
            return 0;
        });
    }
    if (!d && name == "sio") {
        /* Konami 003461 serial chip (11K). Nothing is attached; like MAME, its data register echoes back
           the last byte written. The boot DEVICE CHECK writes a string and reads it back.
           Commands: 2 status (3 = the saved memory is good), 196 write the send buffer, 1 read one value (4 bytes). */
        d = device_new("sio", [](ppc_ctx *, u32 io) -> s32 {
            static std::deque<u32> echo;
            static u32 last = 0;
            u32 cmd = R32(io + 52), sbuf = R32(io + 68), slen = R32(io + 72), rbuf = R32(io + 76);
            if (cmd == 196) {
                for (u32 k = 0; k < slen && guest_ok(sbuf + k); k++) { last = R8(sbuf + k); echo.push_back(last); }
                W32(io + 88, slen);
            } else if (cmd == 1) {
                u32 v = last;
                if (!echo.empty()) { v = echo.front(); echo.pop_front(); }
                if (guest_ok(rbuf, 4)) W32(rbuf, v);
                W32(io + 88, 4);
            } else if (cmd == 0x02004000) {
                /* clock request: the board answers "M" YY MM DD hh mm ss w CC "\r\n" (w = weekday 0-6,
                   CC = last two digits of the sum of the seven fields), from the PC's local time */
                time_t now = rt_wall_time();
                struct tm lt;
                rt_wall_tm(now, &lt);
                int f[7] = {lt.tm_year % 100, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min, lt.tm_sec, lt.tm_wday};
                int sum = f[0] + f[1] + f[2] + f[3] + f[4] + f[5] + f[6];
                char msg[32];
                snprintf(msg, sizeof msg, "M%02d%02d%02d%02d%02d%02d%d%d%d\r\n", f[0], f[1], f[2], f[3], f[4], f[5], f[6], (sum / 10) % 10, sum % 10);
                echo.clear();
                for (char *p = msg; *p; p++) echo.push_back((u8)*p);
            } else if (cmd == 2) {
                /* status: the game's start-up (f_00144F60) wipes and sets up the clock chip's memory and the
                   operator settings unless the low two bits are set; 0 here lost every setting at each start
                   (found 2026-12-05: the screen said RTC INITIALIZE COMPLETE every time). So 3 once the saved
                   memory is good (nv_good), 0 the first time. */
                static const u32 status = nv_good() ? 3 : 0;   /* (read once, at the start) */
                if (guest_ok(rbuf, 4)) W32(rbuf, status);
                W32(io + 88, 4);
            } else {
                static std::map<u32, int> seen;
                if (seen[cmd]++ < 2) rt_log("[sio command %08x, option %u]\n", cmd, R32(io + 56));
            }
            return 0;
        });
    }
    if (!d) d = device_new(name.c_str(), [name](ppc_ctx *, u32 io) {
        static std::map<u32, int> seen;
        u32 cmd = R32(io + 52);
        if (seen[cmd]++ < 2) rt_log("[I/O to device %s: command %08x, send %u bytes, receive %u bytes]\n", name.c_str(), cmd, R32(io + 72), R32(io + 80));
        return 0;
    });
    rt_log("[OpenNamedDeviceStack(\"%s\") = %x]\n", name.c_str(), d->id);
    RET(d->id);
}

HLE(CreateIOReq) {
    /* CreateIOReq(name, pri, dev, msgPort) */
    Item *it = item_new(IT_IOREQ, ARG(0) ? guest_str(ARG(0)).c_str() : "", 128);
    W32(it->guest + 44, ARG(2));
    it->obj = (void *)(uintptr_t)ARG(3);
    TRACE("CreateIOReq(dev %x, port %x) = %x\n", ARG(2), ARG(3), it->id);
    RET(it->id);
}

static s32 run_io(ppc_ctx *c, u32 ioreq, u32 info) {
    Item *r = item_get(ioreq);
    if (!r) return -1;
    if (guest_ok(info, 36)) memcpy(ppc_mem + r->guest + 52, ppc_mem + info, 36);
    Item *d = item_get(R32(r->guest + 44));
    s32 err = 0;
    if (d && d->obj) err = ((Device *)d->obj)->io(c, r->guest);
    W32(r->guest + 96, err);
    return err;
}
HLE(DoIO) { RET(run_io(c, ARG(0), ARG(1))); }
HLE(SendIO) {
    s32 err = run_io(c, ARG(0), ARG(1));
    if (cur_thread) thread_send_signal(cur_thread, 4);   /* SIGF_IODONE */
    RET(err);
}
HLE(WaitIO) { Item *r = item_get(ARG(0)); RET(r ? (s32)R32(r->guest + 96) : -1); }

HLE(CreateDeviceStack) { hle_stub(c, "CreateDeviceStack"); }
HLE(CreateDeviceStackList) { hle_stub(c, "CreateDeviceStackList"); }
HLE(DeleteDeviceStack) { hle_stub(c, "DeleteDeviceStack"); }
HLE(AppendDeviceStackDDF) { hle_stub(c, "AppendDeviceStackDDF"); }
HLE(AppendDeviceStackHW) { hle_stub(c, "AppendDeviceStackHW"); }
HLE(FindDDF) { hle_stub(c, "FindDDF"); }
HLE(DDFCanManage) { hle_stub(c, "DDFCanManage"); }
HLE(NextHWResource) { RET(-1); }
HLE(CloseDeviceStack) { RET(0); }

/* ================================================================ files */
/* Raw files are read from the game disc, unpacked into data/files by tools/import. The handle given to the game is a
   small guest structure; the PC side keeps the path and where the game is in the file (that's in save states),
   and opens the file when it reads (a few are kept open: host_file). */
struct RawFile { std::string path; u32 size; u64 pos; };
static std::map<u32, RawFile *> raw_files;
struct HostFile { char path[300]; FILE *f; };
RT_HOST static HostFile host_files[8];
RT_HOST static unsigned host_file_next;
static FILE *host_file(const std::string &path) {
    for (auto &h : host_files) if (h.f && path == h.path) return h.f;
    HostFile &h = host_files[host_file_next++ % 8];
    if (h.f) fclose(h.f);
    h.f = fopen(path.c_str(), "rb");
    snprintf(h.path, sizeof h.path, "%s", path.c_str());
    return h.f;
}

static std::string disc_path(std::string p) {
    /* the game uses paths like "/remote/...", "$boot/..." or plain names relative to the boot folder */
    for (auto &ch : p) if (ch == '\\') ch = '/';
    size_t k;
    if (!p.empty() && p[0] == '$' && (k = p.find('/')) != std::string::npos) p = p.substr(k + 1);
    while (!p.empty() && p[0] == '/') {
        size_t s = p.find('/', 1);
        p = s == std::string::npos ? "" : p.substr(s + 1);
    }
    return disc_dir + "/" + p;
}

HLE(OpenRawFile) {
    /* Err OpenRawFile(RawFile **file, const char *path, FileOpenModes mode) */
    std::string name = guest_str(ARG(1));
    std::string path = disc_path(name);
    FILE *f = host_file(path);
    if (!f) {
        rt_log("[OpenRawFile \"%s\": not found (%s)]\n", name.c_str(), path.c_str());
        RET(-1);
        return;
    }
    RawFile *rf = new RawFile{path, 0, 0};
    _fseeki64(f, 0, SEEK_END); rf->size = (u32)_ftelli64(f);
    u32 h = mem_alloc(32);
    raw_files[h] = rf;
    if (guest_ok(ARG(0), 4)) W32(ARG(0), h);
    TRACE("OpenRawFile(\"%s\") = %08x, %u bytes\n", name.c_str(), h, rf->size);
    RET(0);
}
HLE(CloseRawFile) {
    auto f = raw_files.find(ARG(0));
    if (f != raw_files.end()) { delete f->second; raw_files.erase(f); mem_free(ARG(0)); }
    RET(0);
}
HLE(ReadRawFile) {
    auto f = raw_files.find(ARG(0));
    if (f == raw_files.end() || !guest_ok(ARG(1), ARG(2))) { RET(-1); return; }
    RawFile *rf = f->second;
    FILE *hf = host_file(rf->path);
    size_t got = 0;
    if (hf && _fseeki64(hf, (long long)rf->pos, SEEK_SET) == 0) got = fread(ppc_mem + ARG(1), 1, ARG(2), hf);
    rf->pos += got;
    TRACE("ReadRawFile(%s, %08x, %u) = %u\n", f->second->path.c_str(), ARG(1), ARG(2), (u32)got);
    RET(got);
}
HLE(GetRawFileInfo) {
    /* FileInfo as the game reads it: +8 is the byte count. Guessed for the rest: +0 file type,
       +4 block size, +12 block count. */
    auto f = raw_files.find(ARG(0));
    u32 p = ARG(1), n = ARG(2);
    if (f == raw_files.end() || !guest_ok(p, n)) { RET(-1); return; }
    memset(ppc_mem + p, 0, n);
    RawFile *rf = f->second;
    if (n >= 16) { W32(p + 4, 2048); W32(p + 8, rf->size); W32(p + 12, (rf->size + 2047) / 2048); }
    TRACE("GetRawFileInfo(%s) size %u\n", rf->path.c_str(), rf->size);
    RET(0);
}
HLE(FileSystemMountedOn) { hle_stub(c, "FileSystemMountedOn"); }

/* ================================================================ set-up */
extern std::vector<std::function<void(double)>> rt_tickers;

void hle_init() {
    /* __ctype is a data import: its slot holds a pointer to a 256-entry table.
       Flags as the game tests them: 0x20 digit, 0x10 upper case, 0x08 lower case. */
    std::vector<u32> ctype_slots;
    for (unsigned k = 0; k < game_import_count; k++) if (!strcmp(game_imports[k].name, "__ctype")) ctype_slots.push_back(game_imports[k].addr);
    for (unsigned k = 0; k < sound_import_count; k++) if (!strcmp(sound_imports[k].name, "__ctype")) ctype_slots.push_back(sound_imports[k].addr);
    for (u32 slot : ctype_slots) {
        u32 table = mem_alloc(260);
        W32(slot, table);
        for (int ch = 0; ch < 256; ch++) {
            u8 v = 0;
            if (ch >= '0' && ch <= '9') v |= 0x20 | 0x40;
            if (ch >= 'A' && ch <= 'Z') v |= 0x10;
            if (ch >= 'a' && ch <= 'z') v |= 0x08;
            if ((ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')) v |= 0x40;
            if (ch == ' ' || (ch >= 9 && ch <= 13)) v |= 0x01;
            if (ch < 32 || ch == 127) v |= 0x02;
            if (ch > 32 && ch < 127 && !isalnum(ch)) v |= 0x04;
            if (ch == ' ') v |= 0x80;
            W8(table + ch, v);
        }
    }
}

/* ================================================================ device stack lists and the timer */
/* CreateDeviceStackListVA(List **result, attribute tags...) is the game's own library code; we answer it
   directly. The list we hand back is: +4 the first node, +8 the end marker (as the game checks); the node
   stands for one device, which OpenDeviceStack turns into a device item. */
static std::map<u32, std::string> stack_nodes;   /* node address -> device name */
static double vbl_rate = 59.94;

static s32 timer_io(ppc_ctx *c, u32 io) {
    u32 cmd = R32(io + 52), off = R32(io + 52 + 12);
    (void)c;
    switch (cmd) {
    case 0x00040005: {   /* wait for vblanks */
        double now = rt_time();
        double target = (floor(now * vbl_rate) + (off ? off : 1)) / vbl_rate;
        thread_sleep(target - now);
        return 0;
    }
    }
    rt_log("[timer command %08x offset %u not done]\n", cmd, off);
    return 0;
}

extern "C" void OVR_CreateDeviceStackListVA(ppc_ctx *c) {
    GuestArgs a{c, 4, 1, c->r[1] + 8};
    std::string dev;
    std::string seen;
    for (int k = 0; k < 24; k++) {
        u32 v = a.next();
        if ((v >= GAME_TEXT_BASE && v < GAME_END) || (v >= SOUND_TEXT_BASE && v < SOUND_END)) {
            std::string s = guest_str(v, 64);
            if (s.size() >= 3 && std::all_of(s.begin(), s.end(), [](char ch) { return ch >= 32 && ch < 127; })) {
                seen += "\"" + s + "\" ";
                if (s.find("acio") != std::string::npos) dev = "kacio";
                if (s.find("atapi") != std::string::npos) dev = "atapi";
            }
        } else if ((v & 0xffff0000u) == 0x00040000u && dev.empty()) dev = "timer";
        if (v >= 0x10 && v < 0x00100000 && v != 0x00040000) seen += std::to_string(v) + " ";
    }
    if (dev.empty()) dev = "unknown";
    u32 list = mem_alloc(32), node = mem_alloc(64);
    W32(list + 0, 0); W32(list + 4, node); W32(list + 8, 0);
    W32(node + 0, list + 8); W32(node + 4, list + 4);
    stack_nodes[node] = dev;
    if (guest_ok(ARG(0), 4)) W32(ARG(0), list);
    rt_log("[CreateDeviceStackListVA -> %s (%s)]\n", dev.c_str(), seen.c_str());
    RET(0);
}

s32 cd_io(ppc_ctx *c, u32 io);   /* audio.cpp */
HLE(OpenDeviceStack) {
    auto f = stack_nodes.find(ARG(0));
    if (f == stack_nodes.end()) { rt_log("[OpenDeviceStack(%08x): unknown node]\n", ARG(0)); RET(-1); return; }
    const std::string &name = f->second;
    Item *d = item_find(IT_DEVICE, name.c_str());
    if (!d) {
        if (name == "kacio") d = device_new("kacio", kacio_io);
        else if (name == "timer") d = device_new("timer", timer_io);
        else if (name == "atapi") d = device_new("atapi", cd_io);
        else d = device_new(name.c_str(), [name](ppc_ctx *, u32 io) { rt_log("[I/O to device %s: %08x]\n", name.c_str(), R32(io + 52)); return 0; });
    }
    RET(d->id);
}
HLE(DeleteDeviceStackList) { RET(0); }

/* ================================================================ diagnostics: text the game draws */
static void log_text(int x, int y, u32 s) {
    static std::map<std::pair<int, int>, std::string> shown;
    std::string t = guest_str(s, 200);
    auto &old = shown[{x, y}];
    if (old != t) { old = t; rt_log("[screen text at %d,%d: %s]\n", x, y, t.c_str()); }
}
extern "C" void OVR_DrawText(ppc_ctx *c) { log_text((s32)ARG(0), (s32)ARG(1), ARG(2)); f_00138168_orig(c); }
extern "C" void OVR_DrawText2(ppc_ctx *c) { log_text((s32)ARG(0), (s32)ARG(1), ARG(3)); f_00138250_orig(c); }
