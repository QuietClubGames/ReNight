/* ReNight: the CPU state and helpers that the translated PowerPC code (tools/ppcrecomp) uses.
 * Guest memory is one block: guest address A lives at ppc_mem + A. PowerPC is big-endian,
 * so every load and store swaps bytes. */
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
typedef int8_t s8; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;

typedef struct ppc_ctx {
    u32 r[32];
    double f[32];
    u32 cr;          /* bit 31 of this word is PowerPC's CR bit 0 */
    u32 lr, ctr;
    u32 xer_ca, xer_so, xer_bc;
    u32 fpscr;
    u32 cpu;         /* 0 = master CPU, 1 = slave (the M2 has two 602s) */
    void *thread;    /* the runtime's thread record */
} ppc_ctx;

typedef void (*ppc_func)(ppc_ctx *c);
typedef struct { u32 addr; ppc_func fn; } ppc_func_entry;
typedef struct { u32 addr; const char *module; const char *name; u32 ordinal; ppc_func fn; } ppc_import_entry;

extern u8 *ppc_mem;
#define PPC_MEM_SIZE 0x04000000u   /* 64 MB guest space */

/* ---- memory ---- */
static inline u32 BSWAP32(u32 v) { return __builtin_bswap32(v); }
static inline u32 BSWAP16(u32 v) { return __builtin_bswap16((u16)v); }
static inline u32 R8(u32 a)  { return ppc_mem[a]; }
static inline u32 R16(u32 a) { u16 v; memcpy(&v, ppc_mem + a, 2); return __builtin_bswap16(v); }
static inline s32 R16S(u32 a) { return (s32)(s16)R16(a); }
static inline u32 R32(u32 a) { u32 v; memcpy(&v, ppc_mem + a, 4); return __builtin_bswap32(v); }
static inline u64 R64(u32 a) { u64 v; memcpy(&v, ppc_mem + a, 8); return __builtin_bswap64(v); }
static inline void W8(u32 a, u32 v)  { ppc_mem[a] = (u8)v; }
static inline void W16(u32 a, u32 v) { u16 x = __builtin_bswap16((u16)v); memcpy(ppc_mem + a, &x, 2); }
static inline void W32(u32 a, u32 v) { u32 x = __builtin_bswap32(v); memcpy(ppc_mem + a, &x, 4); }
static inline void W64(u32 a, u64 v) { u64 x = __builtin_bswap64(v); memcpy(ppc_mem + a, &x, 8); }
static inline float RF32(u32 a) { u32 v = R32(a); float f; memcpy(&f, &v, 4); return f; }
static inline void WF32(u32 a, float f) { u32 v; memcpy(&v, &f, 4); W32(a, v); }
static inline void DCBZ(u32 a) { memset(ppc_mem + (a & ~31u), 0, 32); }

/* ---- floating-point registers as raw 64-bit patterns (lfd/stfd/fmr/fctiwz) ---- */
#define GETF64(n) ppc_getf64(c, n)
#define SETF64(n, v) ppc_setf64(c, n, v)
static inline u64 ppc_getf64(ppc_ctx *c, int n) { u64 v; memcpy(&v, &c->f[n], 8); return v; }
static inline void ppc_setf64(ppc_ctx *c, int n, u64 v) { memcpy(&c->f[n], &v, 8); }

/* ---- condition register ---- */
#define CRBIT(n) ((c->cr >> (31 - (n))) & 1u)
#define SETCRBIT(n, v) (c->cr = (c->cr & ~(1u << (31 - (n)))) | ((u32)((v) ? 1 : 0) << (31 - (n))))
#define GETCRF(f) ((c->cr >> (28 - 4 * (f))) & 15u)
#define SETCRF(f, v) (c->cr = (c->cr & ~(15u << (28 - 4 * (f)))) | (((u32)(v) & 15u) << (28 - 4 * (f))))
#define CMPS(f, a, b) do { s32 _a = (a), _b = (b); SETCRF(f, (_a < _b ? 8 : _a > _b ? 4 : 2) | (c->xer_so & 1)); } while (0)
#define CMPU(f, a, b) do { u32 _a = (a), _b = (b); SETCRF(f, (_a < _b ? 8 : _a > _b ? 4 : 2) | (c->xer_so & 1)); } while (0)
#define SET_CR0(v) CMPS(0, (s32)(v), 0)
#define FCMP(f, a, b) do { double _a = (a), _b = (b); \
    SETCRF(f, (_a != _a || _b != _b) ? 1 : _a < _b ? 8 : _a > _b ? 4 : 2); } while (0)

/* ---- integer helpers ---- */
static inline u32 ROTL(u32 v, u32 n) { n &= 31; return n ? (v << n) | (v >> (32 - n)) : v; }
static inline u32 CNTLZW(u32 v) { return v ? (u32)__builtin_clz(v) : 32; }
static inline u32 DIVW(u32 a, u32 b) { s32 x = (s32)a, y = (s32)b; return (y == 0 || (x == INT32_MIN && y == -1)) ? 0 : (u32)(x / y); }
static inline u32 DIVWU(u32 a, u32 b) { return b ? a / b : 0; }
static inline u32 SRAWI(ppc_ctx *c, u32 v, u32 sh) {
    s32 s = (s32)v; u32 r = sh ? (u32)(s >> sh) : v;
    c->xer_ca = (s < 0 && sh && (v & ((1u << sh) - 1))) ? 1 : 0; return r; }
static inline u32 SRAW(ppc_ctx *c, u32 v, u32 b) {
    u32 sh = b & 63; s32 s = (s32)v;
    if (sh >= 32) { c->xer_ca = s < 0; return s < 0 ? 0xffffffffu : 0; }
    return SRAWI(c, v, sh); }
static inline s32 FCTIWZ(double d) { if (d != d) return INT32_MIN; if (d >= 2147483647.0) return INT32_MAX; if (d <= -2147483648.0) return INT32_MIN; return (s32)d; }
static inline s32 FCTIW(double d) { return FCTIWZ(nearbyint(d)); }
static inline void LSWI(ppc_ctx *c, u32 ea, int rd, int n) {
    int r = rd - 1, i = 0; while (n > 0) { if (i == 0) { r = (r + 1) & 31; c->r[r] = 0; }
        c->r[r] |= R8(ea) << (24 - i); ea++; n--; i = (i + 8) & 31; } }
static inline void STSWI(ppc_ctx *c, u32 ea, int rs, int n) {
    int r = rs - 1, i = 0; while (n > 0) { if (i == 0) r = (r + 1) & 31;
        W8(ea, c->r[r] >> (24 - i)); ea++; n--; i = (i + 8) & 31; } }

/* ---- provided by the runtime ---- */
void ppc_call(ppc_ctx *c, u32 addr);                 /* indirect call through the function table */

/* blr as a jump. Hand-written code (the Mercury 3D pipeline) chains stages with "mtlr rX; blr". A function
 * that sets LR remembers the return address it was entered with (entry_lr); at blr it returns if LR still
 * holds that, otherwise it runs the code at LR, passing entry_lr along so the stage that finally does
 * "mtlr <saved>; blr" returns up the C stack to the right caller. */
extern u32 ppc_tail_lr;
static inline u32 ppc_take_tail_lr(void) { u32 t = ppc_tail_lr; ppc_tail_lr = 0; return t; }
#define PPC_ENTRY_LR() (ppc_tail_lr ? ppc_take_tail_lr() : c->lr)
#define PPC_BLR(entry) do { if (c->lr != (entry)) { ppc_tail_lr = (entry); ppc_call(c, c->lr); } return; } while (0)
void ppc_illegal(ppc_ctx *c, u32 addr, u32 word);
void ppc_unhandled(ppc_ctx *c, u32 addr);
void ppc_sc(ppc_ctx *c, u32 addr);
void ppc_trap(ppc_ctx *c, u32 addr);
void ppc_rfi(ppc_ctx *c);
u32 ppc_mfspr(ppc_ctx *c, u32 spr);
void ppc_mtspr(ppc_ctx *c, u32 spr, u32 v);
u32 ppc_mfmsr(ppc_ctx *c);
void ppc_mtmsr(ppc_ctx *c, u32 v);

/* Every backward branch (a loop) counts down; at zero the runtime may switch to another thread,
   which is how a thread that spins waiting for another one gets unstuck. */
extern int ppc_loop_budget;
void ppc_preempt(ppc_ctx *c, u32 addr);
#define PPC_LOOP(addr) do { if (--ppc_loop_budget < 0) ppc_preempt(c, addr); } while (0)

#ifdef __cplusplus
}
#endif
