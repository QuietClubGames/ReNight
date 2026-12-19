/* ReNight: software Triangle Engine (the 3DO M2 3D chip), drawing the game's command lists into its frame
 * buffer in guest memory, the way the hardware does.
 *
 * Reference for the command format, registers and pixel pipeline: MAME's src/mame/konami/3dom2_te.cpp
 * (BSD-3-Clause, Philip Bennett). This is a separate implementation that follows the same rules; the
 * per-pixel blend steps keep MAME's order and integer maths so results match.
 *
 * Command words: 0x1nnn_oooo writes n+1 registers at byte offset o (from 0x40000; bits 11-12 of o select
 * write/set/clear); 0x20ff_cccc sends c+1 vertices (flags: 0x10000 shade, 0x20000 texture, 0x40000
 * perspective, 0x80000 new triangle, 0x100000 fan). Vertex words are floats: x y [r g b a] [w] [u*w v*w].
 * Jumps, texture loads and pauses are register writes to TEDCntl. */
#include "rt.h"
#include "te.h"
#include "te_hd.h"
#include <unordered_map>
#include <cmath>
#include <algorithm>
#include "hw.h"
#include "rtstate.h"
#include "frontend/frontend.h"

bool te_dump;
RT_HOST bool te_hd_recording;   /* hd_te.cpp turns it on while the graphics card draws */
RT_HOST bool te_software = true;
RT_HOST bool te_skip_drawing;   /* online play, playing frames again after a rollback: no pixels (netplay.cpp) */
static const bool te_state_log = getenv("RENIGHT_TESTATE") != nullptr;
#include <map>
#include <string>
static std::map<std::string, u64> te_state_counts;
void te_state_write() {
    if (!te_state_log) return;
    FILE *f = fopen("work/te_states.txt", "w");
    if (!f) return;
    for (auto &kv : te_state_counts) fprintf(f, "%10llu  %s\n", (unsigned long long)kv.second, kv.first.c_str());
    fclose(f);
}
extern u32 gs_frame_count;   /* hle_gfx.cpp */
namespace {

/* the drawer's own memory accesses: addresses come from the game's registers, and a stray one (the board would
   just read nothing) must not crash the PC. The first few are logged. */
void te_stray(u32 a, const char *what) {
    static int n;
    if (n < 5) { n++; rt_log("[TE: %s at %08x is outside memory (frame %u); ignored]\n", what, a, hw_frame_number()); }
}
inline u32 TR8(u32 a, const char *w) { if (!guest_ok(a, 1)) { te_stray(a, w); return 0; } return R8(a); }
inline u32 TR16(u32 a, const char *w) { if (!guest_ok(a, 2)) { te_stray(a, w); return 0; } return R16(a); }
inline u32 TR32(u32 a, const char *w) { if (!guest_ok(a, 4)) { te_stray(a, w); return 0; } return R32(a); }
inline void TW16(const char *w, u32 a, u32 v) { if (!guest_ok(a, 2)) { te_stray(a, w); return; } W16(a, v); }
inline void TW32(const char *w, u32 a, u32 v) { if (!guest_ok(a, 4)) { te_stray(a, w); return; } W32(a, v); }

extern bool hd_tex_dirty;

/* register blocks (word index = byte offset / 4 within the block) */
enum { GC_MASTER = 0, GC_ICNTLDATA = 2, GC_ICNTL = 3, GC_DCNTLDATA = 4, GC_DCNTL = 5, GC_IWP = 6, GC_IRP = 7 };
enum { ES_CNTL = 0 };
enum { TM_CNTL = 0, TM_LDCNTL, TM_ADDRCNTL, TM_PIPCNTL, TM_TABCNTL, TM_LODBASE0, TM_LODBASE1, TM_LODBASE2, TM_LODBASE3,
       TM_LDSRC, TM_COUNT, TM_UVMAX, TM_UVMASK, TM_SRCTYPE01, TM_SRCTYPE23, TM_EXPTYPE,
       TM_CONST0, TM_CONST1, TM_CONST2, TM_CONST3, TM_SRCEXP };
enum { DB_SNOOP = 0, DB_SUPERGEN, DB_USERGEN, DB_DISCARD, DB_STATUS, DB_INTCNTL, DB_FBCLIP, DB_XWINCLIP, DB_YWINCLIP,
       DB_DSTCNTL, DB_DSTBASE, DB_DSTXSTRIDE, DB_SRCCNTL, DB_SRCBASE, DB_SRCXSTRIDE, DB_SRCOFFS, DB_ZCNTL, DB_ZBASE,
       DB_ZOFFS, DB_ZCLIP, DB_SSBDSB, DB_CONSTIN, DB_TXTMULT, DB_TXTCONST0, DB_TXTCONST1, DB_SRCMULT, DB_SRCCONST0,
       DB_SRCCONST1, DB_ALU, DB_SRCALPHA, DB_DSTALPHA, DB_DSTACONST, DB_DITHA, DB_DITHB };

struct Vtx { float x, y, r, g, b, a, w, uw, vw; };
struct RGBA { u32 r, g, b, a; };

struct TE {
    u32 gc[16]{}, es[64]{}, tm[32]{}, db[48]{};
    u32 pip[256]{};
    u32 tram[4096]{};
    Vtx v[3]{};
    int vcnt = 0;
    int order[3] = {0, 1, 2};   /* oldest .. newest, for strips and fans */
    u32 stats_tris = 0, stats_px = 0, stats_loads = 0, stats_bad = 0;
};
TE te;

inline u32 sext12(u32 v) { return (v & 0x800) ? (v | 0xfffff000u) : v; }

/* ------------------------------------------------------------------ texture memory */
inline u32 tram_bits(u32 bitaddr, u32 n) {   /* read n bits, MSB first, from TRAM bit address */
    u32 v = 0;
    for (u32 k = 0; k < n; k++, bitaddr++) {
        u32 w = te.tram[(bitaddr >> 5) & 4095];
        v = (v << 1) | ((w >> (31 - (bitaddr & 31))) & 1);
    }
    return v;
}
inline void tram_put(u32 bitaddr, u32 n, u32 val) {
    for (u32 k = 0; k < n; k++, bitaddr++) {
        u32 bit = (val >> (n - 1 - k)) & 1;
        u32 &w = te.tram[(bitaddr >> 5) & 4095];
        u32 m = 1u << (31 - (bitaddr & 31));
        w = bit ? (w | m) : (w & ~m);
    }
}
inline u32 mem_bits(u32 byteaddr, u32 bitoff, u32 n) {   /* read n bits MSB first from guest memory */
    u32 v = 0;
    u32 bitaddr = bitoff;
    for (u32 k = 0; k < n; k++, bitaddr++) {
        u32 b = TR8(byteaddr + (bitaddr >> 3), "texture data");
        v = (v << 1) | ((b >> (7 - (bitaddr & 7))) & 1);
    }
    return v;
}

u32 texel_bits(u32 fmt) {
    u32 cd = fmt & 15, ad = (fmt >> 4) & 15, n = 0;
    if (fmt & 0x400) n += (fmt & 0x1000) ? cd * 3 : cd;
    if (fmt & 0x800) n += ad;
    if (fmt & 0x200) n += 1;
    return n;
}

/* the frame buffers drawn into so far (start, end): a texture loaded from one needs the CPU's picture */
std::vector<std::pair<u32, u32>> fb_ranges;
void note_fb_texture(u32 src) {
    if (te_fb_texture_seen) return;
    for (auto &r : fb_ranges)
        if (src >= r.first && src < r.second) {
            te_fb_texture_seen = true;
            rt_log("[TE: a texture is loaded from the frame buffer at %08x; the CPU keeps drawing every frame]\n", r.first);
            return;
        }
}

void load_texture() {
    u32 ld = te.tm[TM_LDCNTL];
    te.stats_loads++;
    hd_tex_dirty = true;
    note_fb_texture(te.tm[TM_LDSRC]);
    switch (ld & 0x300) {
    case 0x000: {   /* texel load: source bitstream -> TRAM in TRAM format */
        u32 src = te.tm[TM_LDSRC], bit = ld & 7;
        u32 dst = (te.tm[TM_LODBASE0] & 0x3ffc) << 3;
        u32 dfmt = te.tm[TM_EXPTYPE], dbits = texel_bits(dfmt);
        s32 texels = (s32)(te.tm[TM_COUNT] & 0x0fffffff);
        if (!dbits) return;
        if (!(ld & 0x400)) {   /* uncompressed: copy texels as they are */
            for (s32 k = 0; k < texels; k++) { tram_put(dst, dbits, mem_bits(src, bit, dbits)); dst += dbits; bit += dbits; }
            return;
        }
        int guard = 0;
        while (texels > 0 && guard++ < 1 << 20) {
            u32 cntl = mem_bits(src, bit, 8); bit += 8;
            u32 type = cntl >> 6;
            u32 st = type < 2 ? te.tm[TM_SRCTYPE01] : te.tm[TM_SRCTYPE23];
            if (type & 1) st >>= 16;
            st &= 0xffff;
            u32 cnst = te.tm[TM_CONST0 + type];
            u32 sbits = texel_bits(st);
            bool transparent = st & 0x100;
            u32 cnt = transparent ? (cntl & 0x3f) + 1 : (cntl & 0x1f) + 1;
            bool string = !transparent && (cntl & 0x20);
            u32 val = transparent ? cnst : 0;
            for (u32 k = 0; k < cnt && texels > 0; k++, texels--) {
                if (!transparent && (string || k == 0)) {
                    val = mem_bits(src, bit, sbits); bit += sbits;
                    if (!(st & 0x1000) && (st & 0x400)) {   /* indexed: add the constant's index offset */
                        u32 id = st & 15, idx = (val & ((1u << id) - 1)) + (cnst & 0xff);
                        val = (val & ~((1u << id) - 1)) | (idx & ((1u << id) - 1));
                    }
                }
                tram_put(dst, dbits, val); dst += dbits;
            }
        }
        return;
    }
    case 0x100: {   /* memory to TRAM / PIP copy */
        u32 src = te.tm[TM_LDSRC], dst = te.tm[TM_LODBASE0], n = te.tm[TM_COUNT] & 0x0fffffff;
        /* TxtCntl picks TRAM (4) or PIP (8). This game never sets it (the M2 OS presumably does at start-up),
         * so with neither bit set the copy goes to TRAM. */
        if ((te.tm[TM_CNTL] & 4) || !(te.tm[TM_CNTL] & 8)) for (u32 k = 0; k < n; k++) tram_put((dst + k) * 8, 8, TR8(src + k, "texture copy"));
        else if (te.tm[TM_CNTL] & 8) for (u32 k = 0; k < n; k += 4) te.pip[((dst + k) >> 2) & 255] = TR32(src + k, "texture copy");
        return;
    }
    case 0x200: {   /* PIP load */
        u32 src = te.tm[TM_LDSRC], dst = te.tm[TM_LODBASE0], n = te.tm[TM_COUNT] & 0x0fffffff;
        for (u32 k = 0; k < n; k += 4) te.pip[((dst + k) >> 2) & 255] = TR32(src + k, "PIP load");
        return;
    }
    }
}

/* ------------------------------------------------------------------ texel fetch */
inline u32 expand(u32 v, u32 bits) {
    if (bits == 0) return 0;
    if (bits >= 8) return v & 0xff;
    u32 r = v << (8 - bits);
    for (u32 s = bits; s < 8; s += bits) r |= r >> s;   /* repeat the bits to fill 8 */
    return r & 0xff;
}

void get_texel(s32 u, s32 v, RGBA &t, u32 &ssb) {   /* u, v: whole texels */
    u32 umask = (te.tm[TM_UVMASK] >> 16) & 0x3ff, vmask = te.tm[TM_UVMASK] & 0x3ff;
    u32 umax = (te.tm[TM_UVMAX] >> 16) & 0x3ff, vmax = te.tm[TM_UVMAX] & 0x3ff;
    u32 u0 = (u32)u & umask, v0 = (u32)v & vmask;
    umax &= umask; vmax &= vmask;
    u0 = std::min(u0, umax); v0 = std::min(v0, vmax);
    u32 fmt = te.tm[TM_EXPTYPE], tbits = texel_bits(fmt);
    u32 bitaddr = ((te.tm[TM_LODBASE0] & 0x3ffc) << 3) + (v0 * (umax + 1) + u0) * tbits;
    u32 texel = tbits ? tram_bits(bitaddr, tbits) : 0;

    u32 cd = fmt & 15, ad = (fmt >> 4) & 15;
    u32 rt = 0, gt = 0, bt = 0, at = 0, st = 0;
    u32 rp = 0, gp = 0, bp = 0, ap = 0, sp = 0;
    if (fmt & 0x400) {
        if (fmt & 0x1000) {   /* literal colour: B lowest, then G, then R */
            u32 m = (1u << cd) - 1;
            bt = expand(texel & m, cd); texel >>= cd;
            gt = expand(texel & m, cd); texel >>= cd;
            rt = expand(texel & m, cd); texel >>= cd;
        } else {              /* index into the PIP */
            u32 idx = texel & ((1u << cd) - 1);
            u32 pv = te.pip[((te.tm[TM_PIPCNTL] & 0xff) + idx) & 0xff];
            bp = pv & 0xff; gp = (pv >> 8) & 0xff; rp = (pv >> 16) & 0xff;
            ap = (pv >> 24) & 0x7f; ap = (ap << 1) | (ap >> 6);
            sp = pv >> 31;
            texel >>= cd;
        }
    }
    if (fmt & 0x800) {   /* alpha: to 7 bits, then 8 */
        u32 a = texel & ((1u << ad) - 1);
        if (ad == 4) a = (a << 3) | (a >> 1);
        at = ((a << 1) | (a >> 6)) & 0xff;
        texel >>= ad;
    }
    if (fmt & 0x200) st = texel & 1;

    u32 pc = te.tm[TM_PIPCNTL];
    u32 csel = (pc >> 8) & 7, asel = (pc >> 11) & 7, ssel = (pc >> 14) & 7;
    /* the SSB first: from a constant, the texel or the PIP. It then chooses the constant for colour and alpha */
    switch (ssel) {
    case 0: ssb = (st ? te.tm[TM_CONST1] : te.tm[TM_CONST0]) >> 31; break;
    case 1: ssb = st; break;
    default: ssb = sp; break;
    }
    u32 k = ssb ? te.tm[TM_CONST1] : te.tm[TM_CONST0];
    switch (csel) {
    case 0: t.r = (k >> 16) & 0xff; t.g = (k >> 8) & 0xff; t.b = k & 0xff; break;
    case 1: t.r = rt; t.g = gt; t.b = bt; break;
    default: t.r = rp; t.g = gp; t.b = bp; break;
    }
    switch (asel) {
    case 0: { u32 a = (k >> 24) & 0x7f; t.a = (a << 1) | (a >> 6); break; }
    case 1: t.a = at; break;
    default: t.a = ap; break;
    }
}

void texture_color(float u, float v, RGBA &t, u32 &ssb) {
    /* u, v in texels; the filter is chosen in TxtAddrCntl */
    u32 filter = (te.tm[TM_ADDRCNTL] >> 4) & 3;
    s32 ui = (s32)floorf(u * 16.0f + 1.0f / 64), vi = (s32)floorf(v * 16.0f + 1.0f / 64);   /* 10.4 like the hardware */
    if (filter < 2) { get_texel(ui >> 4, vi >> 4, t, ssb); return; }
    RGBA c[4]; u32 s[4];
    get_texel(ui >> 4, vi >> 4, c[0], s[0]);
    get_texel((ui + 16) >> 4, vi >> 4, c[1], s[1]);
    get_texel(ui >> 4, (vi + 16) >> 4, c[2], s[2]);
    get_texel((ui + 16) >> 4, (vi + 16) >> 4, c[3], s[3]);
    u32 uf = (ui & 15) << 4, vf = (vi & 15) << 4;
    auto bl = [&](u32 a, u32 b, u32 cc, u32 d) {
        u32 top = (a * (256 - uf) + b * uf) >> 8, bot = (cc * (256 - uf) + d * uf) >> 8;
        return (top * (256 - vf) + bot * vf) >> 8;
    };
    t.r = bl(c[0].r, c[1].r, c[2].r, c[3].r); t.g = bl(c[0].g, c[1].g, c[2].g, c[3].g);
    t.b = bl(c[0].b, c[1].b, c[2].b, c[3].b); t.a = bl(c[0].a, c[1].a, c[2].a, c[3].a);
    /* see-through or not goes with the greater part of the four texels, like their colours (what the chip does here
       isn't known; MAME has a guess too) */
    ssb = ((s[0] * (256 - uf) + s[1] * uf) * (256 - vf) + (s[2] * (256 - uf) + s[3] * uf) * vf) >= 32768 ? 1 : 0;
}

/* ------------------------------------------------------------------ texture application (TAB) */
inline u32 lerp8(u32 a, u32 b, u32 t) { if (t == 255) return b; if (t == 0) return a; return (((255 - t) * a) >> 8) + ((t * b) >> 8); }
inline u32 mul8(u32 a, u32 b) { if (b == 255) return a; if (a == 255) return b; return (a * b) >> 8; }

void sel_lerp(u32 sel, const RGBA &i, const RGBA &t, u32 ssbt, u32 &r, u32 &g, u32 &b) {
    u32 k = ssbt ? te.tm[TM_CONST3] : te.tm[TM_CONST2];
    switch (sel) {
    case 0: r = g = b = i.a; break;
    case 1: r = i.r; g = i.g; b = i.b; break;
    case 2: r = g = b = t.a; break;
    case 3: r = t.r; g = t.g; b = t.b; break;
    case 4: { u32 a = (k >> 24) & 0x7f; r = g = b = (a << 1) | (a >> 6); break; }
    case 5: r = (k >> 16) & 0xff; g = (k >> 8) & 0xff; b = k & 0xff; break;
    default: r = g = b = 0; break;
    }
}
u32 sel_mul(u32 sel, u32 ai, u32 at, u32 ssbt) {
    u32 k = ssbt ? te.tm[TM_CONST3] : te.tm[TM_CONST2];
    switch (sel) {
    case 0: return ai;
    case 1: return at;
    case 2: { u32 a = (k >> 24) & 0x7f; return (a << 1) | (a >> 6); }
    }
    return 0;
}

RGBA texture_blend(const RGBA &i, const RGBA &t, u32 ssbt) {
    u32 c = te.tm[TM_TABCNTL];
    u32 ar, ag, ab, br, bg, bb, tr, tg, tb, rb = 0, gb = 0, bbl = 0, abl = 0;
    sel_lerp(c & 7, i, t, ssbt, ar, ag, ab);
    sel_lerp((c >> 3) & 7, i, t, ssbt, br, bg, bb);
    sel_lerp((c >> 6) & 7, i, t, ssbt, tr, tg, tb);
    if (!(c & 0x20000)) { rb = lerp8(ar, br, tr); gb = lerp8(ag, bg, tg); bbl = lerp8(ab, bb, tb); }
    else {
        u32 aa = sel_mul((c >> 11) & 3, i.a, t.a, ssbt), ba = sel_mul((c >> 13) & 3, i.a, t.a, ssbt);
        rb = mul8(ar, br); gb = mul8(ag, bg); bbl = mul8(ab, bb); abl = mul8(aa, ba);
    }
    RGBA o{};
    switch ((c >> 9) & 3) {
    case 0: o.r = i.r; o.g = i.g; o.b = i.b; break;
    case 1: o.r = t.r; o.g = t.g; o.b = t.b; break;
    case 2: o.r = rb; o.g = gb; o.b = bbl; break;
    }
    switch ((c >> 15) & 3) {
    case 0: o.a = i.a; break;
    case 1: o.a = t.a; break;
    case 2: o.a = abl; break;
    }
    return o;
}

/* ------------------------------------------------------------------ destination blender */
struct DB {
    u32 x, y, w;
    RGBA ti, src{}, srcpath{}, texpath{}, blend{}, dst{};
    u32 ssb, dsb;
};

u32 alu_calc(u32 a, u32 b) {
    s32 result = 0;
    u32 carry = 0, borrow = 0;
    u32 cntl = (te.db[DB_ALU] & 0xf8) >> 5;
    if (!(cntl & 8)) {
        if (!(cntl & 4)) result = a + b;
        else if (cntl & 2) { result = (s32)b - (s32)a; if (result < 0) borrow = 1; }
        else { result = (s32)a - (s32)b; if (result < 0) borrow = 1; }
    } else {
        for (int i = 0; i < 8; ++i) {
            int j = (a & 1) * 2 + (b & 1);
            result >>= 1;
            result |= (cntl >> j & 1) ? 0x80 : 0;
            a >>= 1; b >>= 1;
        }
    }
    result &= 0x1ff;
    u32 out;
    switch (te.db[DB_ALU] & 7) {
    case 1: out = result << 1; break;
    case 2: out = result << 2; break;
    case 3: out = result << 3; break;
    case 7: out = result >> 1; break;
    case 6: out = result >> 2; break;
    case 5: out = result >> 3; break;
    default: out = result; break;
    }
    if (out > 255) carry = 1;
    if (!(cntl & 8)) {
        if (!(cntl & 1) || (cntl & 2)) { out = carry ? 255 : out; out = borrow ? 0 : out; }
    }
    return out & 0xff;
}

u32 coef(u32 cntl, u32 constsel_src, DB &d, u32 cother, u32 k0, u32 k1, bool tex) {
    u32 sel = 0;
    u32 cc = (cntl >> 2) & 3;
    if (cc == 0) sel = d.ssb; else if (cc == 1) sel = d.dsb;
    (void)constsel_src;
    u32 k = sel ? k1 : k0, c = 0;
    switch ((cntl >> 4) & 3) {
    case 0: c = d.texpath.a; break;
    case 1: c = d.srcpath.a; break;
    case 2: c = k; break;
    case 3: c = cother; break;
    }
    (void)tex;
    if (cntl & 2) c = (~c) & 0xff;
    return c;
}

u32 color_blend(DB &d, u32 ct, u32 cti, u32 cs, u32 csrc, u32 dm10, u32 dm11, u32 dm20, u32 dm21) {
    u32 tc = coef(te.db[DB_TXTMULT], 0, d, csrc, dm10, dm11, true);
    u32 sc = coef(te.db[DB_SRCMULT], 0, d, cti, dm20, dm21, false);
    u32 tmv = tc == 255 ? ct : (ct == 255 ? tc : (tc * ct) >> 8);
    u32 smv = sc == 255 ? cs : (cs == 255 ? sc : (sc * cs) >> 8);
    return alu_calc(tmv, smv);
}

inline u32 dither(u32 in, u32 dv) {
    s32 s = (dv & 8) ? -8 + (s32)(dv & 7) : (s32)dv;
    s32 r = (s32)in + s;
    return (u32)std::clamp(r, 0, 255);
}

void dest_pixel(u32 x, u32 y, u32 w16, const RGBA &ti, u32 ssb) {
    const u32 *db = te.db;
    u32 ug = db[DB_USERGEN];
    bool blend_on = (ug & 0x40) && !(te.gc[GC_MASTER] & 8);
    DB d{};
    d.x = x; d.y = y; d.w = w16; d.ti = ti; d.ssb = ssb;

    /* clipping */
    u32 xclip = (db[DB_FBCLIP] >> 16) & 0x7ff, yclip = db[DB_FBCLIP] & 0x7ff;
    if (x >= xclip || y >= yclip) return;
    u32 xmin = (db[DB_XWINCLIP] >> 16) & 0x7ff, xmax = db[DB_XWINCLIP] & 0x7ff;
    u32 ymin = (db[DB_YWINCLIP] >> 16) & 0x7ff, ymax = db[DB_YWINCLIP] & 0x7ff;
    bool inside = x >= xmin && x < xmax && y >= ymin && y < ymax;
    if (((ug & 0x100) && inside) || ((ug & 0x80) && !inside)) return;

    /* source pixel (what is already in a frame buffer) */
    if ((ug & 0x20) && blend_on) {
        s32 xo = (s32)sext12((db[DB_SRCOFFS] >> 16) & 0xfff) + (s32)x, yo = (s32)sext12(db[DB_SRCOFFS] & 0xfff) + (s32)y;
        u32 a = (u32)(yo * (s32)db[DB_SRCXSTRIDE] + xo);
        if (db[DB_SRCCNTL] & 1) {
            u32 sv = TR32(db[DB_SRCBASE] + a * 4, "source pixel");
            d.src.a = ((sv >> 24) & 0x7f) << 1; d.src.r = (sv >> 16) & 0xff; d.src.g = (sv >> 8) & 0xff; d.src.b = sv & 0xff;
            if (db[DB_SRCCNTL] & 2) d.src.a |= (d.src.a >> 6) & 1;
            d.dsb = sv >> 31;
        } else {
            u32 sv = TR16(db[DB_SRCBASE] + a * 2, "source pixel");
            d.src.r = ((sv >> 10) & 0x1f) << 3; d.src.g = ((sv >> 5) & 0x1f) << 3; d.src.b = (sv & 0x1f) << 3; d.src.a = 0;
            d.dsb = sv >> 15;
            if (db[DB_SRCCNTL] & 2) { d.src.r |= d.src.r >> 5; d.src.g |= d.src.g >> 5; d.src.b |= d.src.b >> 5; }
        }
    }
    u32 sm = db[DB_SRCMULT];
    switch ((sm >> 6) & 3) {
    case 0: d.srcpath.r = d.src.r; d.srcpath.g = d.src.g; d.srcpath.b = d.src.b; break;
    case 1: d.srcpath.r = (db[DB_CONSTIN] >> 16) & 0xff; d.srcpath.g = (db[DB_CONSTIN] >> 8) & 0xff; d.srcpath.b = db[DB_CONSTIN] & 0xff; break;
    case 2: d.srcpath.r = ~ti.r & 0xff; d.srcpath.g = ~ti.g & 0xff; d.srcpath.b = ~ti.b & 0xff; break;
    case 3: d.srcpath.r = d.srcpath.g = d.srcpath.b = d.src.a; break;
    }
    if (sm & 1) { d.srcpath.r >>= 3; d.srcpath.g >>= 3; d.srcpath.b >>= 3; }
    d.srcpath.a = d.src.a;

    /* texture path */
    u32 sac = db[DB_SRCALPHA], ac = ti.a == 0 ? (sac >> 4) & 3 : ti.a == 255 ? sac & 3 : (sac >> 2) & 3;
    d.texpath.a = ac == 0 ? ti.a : ac == 1 ? 255 : ac == 2 ? 0 : ti.a;
    u32 tmc = db[DB_TXTMULT];
    switch ((tmc >> 6) & 3) {
    case 0: d.texpath.r = ti.r; d.texpath.g = ti.g; d.texpath.b = ti.b; break;
    case 1: d.texpath.r = (db[DB_CONSTIN] >> 16) & 0xff; d.texpath.g = (db[DB_CONSTIN] >> 8) & 0xff; d.texpath.b = db[DB_CONSTIN] & 0xff; break;
    case 2: d.texpath.r = ~d.src.r & 0xff; d.texpath.g = ~d.src.g & 0xff; d.texpath.b = ~d.src.b & 0xff; break;
    case 3: d.texpath.r = d.texpath.g = d.texpath.b = ti.a; break;
    }
    if (tmc & 1) { d.texpath.r >>= 3; d.texpath.g >>= 3; d.texpath.b >>= 3; }

    /* colour blend */
    if (blend_on) {
        u32 t0 = db[DB_TXTCONST0], t1 = db[DB_TXTCONST1], s0 = db[DB_SRCCONST0], s1 = db[DB_SRCCONST1];
        d.blend.b = color_blend(d, d.texpath.b, ti.b, d.srcpath.b, d.src.b, t0 & 0xff, t1 & 0xff, s0 & 0xff, s1 & 0xff);
        d.blend.g = color_blend(d, d.texpath.g, ti.g, d.srcpath.g, d.src.g, (t0 >> 8) & 0xff, (t1 >> 8) & 0xff, (s0 >> 8) & 0xff, (s1 >> 8) & 0xff);
        d.blend.r = color_blend(d, d.texpath.r, ti.r, d.srcpath.r, d.src.r, (t0 >> 16) & 0xff, (t1 >> 16) & 0xff, (s0 >> 16) & 0xff, (s1 >> 16) & 0xff);
    } else { d.blend.r = ti.r; d.blend.g = ti.g; d.blend.b = ti.b; }

    /* destination alpha and DSB */
    if (blend_on) {
        u32 dac = db[DB_DSTALPHA], sel = 0;
        switch ((dac >> 2) & 3) { case 0: sel = d.ssb; break; case 1: sel = d.dsb; break; }
        u32 aconst = sel ? db[DB_DSTACONST] & 0xff : (db[DB_DSTACONST] >> 16) & 0xff;
        switch (dac & 3) {
        case 0: d.dst.a = d.texpath.a; break;
        case 1: d.dst.a = aconst; break;
        case 2: d.dst.a = d.srcpath.a; break;
        case 3: d.dst.a = d.blend.r; break;
        }
        switch (db[DB_SSBDSB] & 3) {
        case 0: d.dsb = d.ssb; break;
        case 1: d.dsb = (db[DB_SSBDSB] >> 2) & 1; break;
        default: break;
        }
    } else { d.dst.a = d.texpath.a; d.dsb = d.ssb; }

    if (ug & 0x10) {
        u32 dy = y & 3, mtx = (dy & 2) ? db[DB_DITHB] : db[DB_DITHA];
        u32 idx = 7 ^ (((dy & 1) << 2) | (x & 3)), dv = (mtx >> (idx * 4)) & 0xf;
        d.dst.r = dither(d.blend.r, dv); d.dst.g = dither(d.blend.g, dv); d.dst.b = dither(d.blend.b, dv);
    } else { d.dst.r = d.blend.r; d.dst.g = d.blend.g; d.dst.b = d.blend.b; }

    /* depth */
    bool zpixout = true, zbufout = false, zclip = false;
    u32 zaddr = 0;
    bool zon = !(te.gc[GC_MASTER] & 0x10) && (ug & 0x400);
    if (zon) {
        s32 xo = (s32)sext12((db[DB_ZOFFS] >> 16) & 0xfff) + (s32)x, yo = (s32)sext12(db[DB_ZOFFS] & 0xfff) + (s32)y;
        u32 xc = (db[DB_ZCLIP] >> 16) & 0x7ff, yc = db[DB_ZCLIP] & 0x7ff;
        zclip = xo < 0 || yo < 0 || (u32)xo >= xc || (u32)yo >= yc;
        zaddr = db[DB_ZBASE] + (u32)(xo + yo * (s32)db[DB_DSTXSTRIDE]) * 2;
        if (zclip && (db[DB_DISCARD] & 8)) return;
        if (!zclip) {
            s32 zd = (s32)w16 - (s32)TR16(zaddr, "z buffer");
            u32 zc = db[DB_ZCNTL];
            if (zd > 0) { zpixout = zc & 1; zbufout = zc & 2; }
            else if (zd == 0) { zpixout = zc & 4; zbufout = zc & 8; }
            else { zpixout = zc & 0x10; zbufout = zc & 0x20; }
        }
    }

    {   /* tests: RENIGHT_TE_PROBE=x,y,frame logs what is drawn at one pixel */
        static int px = -1, py = -1, pf = -1;
        static bool init;
        if (!init) { init = true; if (const char *e = getenv("RENIGHT_TE_PROBE")) sscanf(e, "%d,%d,%d", &px, &py, &pf); }
        if ((int)x == px && (int)y == py && (int)hw_frame_number() + 1 >= pf && (int)hw_frame_number() <= pf)
            rt_log("[probe f%u] ti %u %u %u %u ssb %u tex %u -> %u %u %u a %u | ug %x sm %x tm %x tab %x dc %x z %x zpix %d w16 %x master %x sg %x const %x\n",
                   hw_frame_number(), ti.r, ti.g, ti.b, ti.a, ssb, te.tm[TM_ADDRCNTL], d.dst.r, d.dst.g, d.dst.b, d.dst.a, ug, db[DB_SRCMULT],
                   db[DB_TXTMULT], te.tm[TM_TABCNTL], db[DB_DISCARD], db[DB_ZCNTL], zpixout, w16, te.gc[GC_MASTER], db[DB_SUPERGEN], db[DB_CONSTIN]);
    }
    /* discards */
    u32 dc = db[DB_DISCARD];
    if ((dc & 4) && d.ssb == 0) return;
    if ((dc & 1) && d.dst.a == 0) return;
    if ((dc & 2) && d.dst.r == 0 && d.dst.g == 0 && d.dst.b == 0) return;

    if (zon && !zclip && zbufout && (ug & 0x200)) TW16("z buffer", zaddr, w16 & 0xffff);
    if (!(zpixout && (db[DB_SUPERGEN] & 1))) return;

    /* write: DESTOUT bits choose which fields come from the new pixel */
    u32 mask = ug & 15;
    u32 base = db[DB_DSTBASE], stride = db[DB_DSTXSTRIDE];
    if (db[DB_DSTCNTL] & 1) {
        u32 a = base + (y * stride + x) * 4, old = TR32(a, "frame buffer"), out = 0;
        if (!guest_ok(a, 4)) {   /* (diagnostics) */
            static int n;
            if (n < 2) { n++; rt_log("[TE: stray pixel x %u y %u: base %08x stride %u fbclip %08x dstcntl %x]\n", x, y, base, stride, db[DB_FBCLIP], db[DB_DSTCNTL]); }
        }
        out |= (mask & 8 ? ((d.dsb << 7) | (d.dst.a >> 1)) : (old >> 24)) << 24;
        out |= (mask & 4 ? d.dst.r : (old >> 16) & 0xff) << 16;
        out |= (mask & 2 ? d.dst.g : (old >> 8) & 0xff) << 8;
        out |= mask & 1 ? d.dst.b : old & 0xff;
        TW32("frame buffer", a, out);
    } else {
        u32 a = base + (y * stride + x) * 2, old = TR16(a, "frame buffer"), out = 0;
        out |= (mask & 8 ? d.dsb & 1 : old >> 15) << 15;
        out |= (mask & 4 ? d.dst.r >> 3 : (old >> 10) & 0x1f) << 10;
        out |= (mask & 2 ? d.dst.g >> 3 : (old >> 5) & 0x1f) << 5;
        out |= mask & 1 ? d.dst.b >> 3 : old & 0x1f;
        TW16("frame buffer", a, out);
    }
    te.stats_px++;
}

/* ------------------------------------------------------------------ recording for the graphics card (te_hd.h) */
/* (all of this is for the graphics card, kept in the C runtime's heap and not in save states: te_hd_reset) */
RT_HOST HdFrame hd_rec;
RT_HOST bool hd_tex_dirty = true;       /* TRAM, PIP or texture registers changed since the last texture was made */
RT_HOST s32 hd_cur_tex = -1;
RT_HOST u32 hd_frame_stamp;

inline u64 mix64(u64 h, u64 v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }

/* textures already made, by what they were made from (kept while used; old ones dropped now and then) */
struct TexCacheEnt { std::shared_ptr<const HdTex> tex; u32 used; };
RT_HOST std::unordered_map<u64, TexCacheEnt> hd_tex_cache;

s32 hd_texture() {
    if (!hd_tex_dirty) return hd_cur_tex;
    hd_tex_dirty = false;
    u32 umask = (te.tm[TM_UVMASK] >> 16) & 0x3ff, vmask = te.tm[TM_UVMASK] & 0x3ff;
    u32 umax = (te.tm[TM_UVMAX] >> 16) & 0x3ff & umask, vmax = te.tm[TM_UVMAX] & 0x3ff & vmask;
    u32 w = umax + 1, h = vmax + 1;
    u32 fmt = te.tm[TM_EXPTYPE], tbits = texel_bits(fmt);
    /* what the texels depend on: the format, the TRAM bits they come from, the PIP and the constants */
    u64 k = 0x1234567;
    k = mix64(k, fmt); k = mix64(k, te.tm[TM_LODBASE0] & 0x3ffc); k = mix64(k, (u64)w << 32 | h);
    k = mix64(k, te.tm[TM_PIPCNTL]); k = mix64(k, (u64)te.tm[TM_CONST0] << 32 | te.tm[TM_CONST1]);
    u32 bit0 = (te.tm[TM_LODBASE0] & 0x3ffc) << 3, nbits = w * h * tbits;
    for (u32 a = bit0 >> 5, e = (bit0 + nbits + 31) >> 5; a < e; a++) k = mix64(k, te.tram[a & 4095]);
    for (u32 i = 0; i < 256; i += 2) k = mix64(k, (u64)te.pip[i] << 32 | te.pip[i + 1]);
    auto f = hd_tex_cache.find(k);
    std::shared_ptr<const HdTex> tex;
    if (f != hd_tex_cache.end()) { f->second.used = hd_frame_stamp; tex = f->second.tex; }
    else {
        auto t = std::make_shared<HdTex>();
        t->key = k; t->w = (int)w; t->h = (int)h;
        t->texels.resize((size_t)w * h * 4);
        for (u32 y = 0; y < h; y++)
            for (u32 x = 0; x < w; x++) {
                RGBA c; u32 ssb;
                get_texel((s32)x, (s32)y, c, ssb);
                u16 *p = &t->texels[((size_t)y * w + x) * 4];
                p[0] = (u16)(c.r | ssb << 8); p[1] = (u16)c.g; p[2] = (u16)c.b; p[3] = (u16)c.a;
            }
        tex = t;
        hd_tex_cache[k] = TexCacheEnt{tex, hd_frame_stamp};
    }
    hd_rec.tex.push_back(tex);
    hd_cur_tex = (s32)hd_rec.tex.size() - 1;
    return hd_cur_tex;
}

/* Corners before rounding. The game's 3D code moves every corner to a whole pixel of the arcade's 320x240 picture
   just before it writes it into the list. At a PC screen's resolution that shows: pillars and people wobble as the
   camera moves, and surfaces that should meet miss each other by a fraction of a pixel. So where the game rounds
   (the HOOK_ lines in tools/ppcrecomp/overrides_game.txt), the exact position is noted here, found again by the
   rounded x and y and the full-precision w that go into the list. Only the graphics-card picture uses it: the
   game's memory, and the Original picture, are the same with and without. */
struct ExactPos { float rx, ry, w, x, y; u32 used; };
RT_HOST ExactPos (*exact_tab)[4];          /* 32768 sets of 4 */
RT_HOST u32 exact_clock;
inline ExactPos *exact_set(float rx, float ry, float w) {
    u32 a, b, k;
    memcpy(&a, &rx, 4); memcpy(&b, &ry, 4); memcpy(&k, &w, 4);
    u64 h = (((u64)a << 32 | b) ^ (u64)k * 0x9e3779b97f4a7c15ull) * 0xff51afd7ed558ccdull;
    return exact_tab[(h >> 40) & 0x7fff];
}
void exact_note(double rx, double ry, double w, double x, double y) {
    if (!te_hd_recording || !(fabs(x - rx) <= 0.501) || !(fabs(y - ry) <= 0.501)) return;
    if (!exact_tab) { HostAlloc host; exact_tab = new ExactPos[1 << 15][4](); }
    const float frx = (float)rx, fry = (float)ry, fw = (float)w;
    ExactPos *e = exact_set(frx, fry, fw), *to = e;
    for (int k = 0; k < 4; k++) {
        if (e[k].rx == frx && e[k].ry == fry && e[k].w == fw) { to = &e[k]; break; }
        if (exact_clock - e[k].used > exact_clock - to->used) to = &e[k];
    }
    *to = ExactPos{frx, fry, fw, (float)x, (float)y, ++exact_clock};
}
/* The game leaves out surfaces that face away, judging by the rounded corners; one seen nearly edge-on (the side of
   a nose, of a step) can round to nothing and be left out although its exact corners still show a sliver of it, and
   what is behind would show through there. So the corners of such a surface stay on their whole pixels, and its
   neighbours meet across it as they do on the arcade. (v: the three records x, y, w; flip: the facing is reversed;
   equal: whether the game draws one of no area) */
void exact_facing(const float v[3][3], bool flip, bool equal) {
    if (!te_hd_recording || !exact_tab) return;
    ExactPos *e[3] = {};
    double x[3], y[3];
    for (int i = 0; i < 3; i++) {
        x[i] = v[i][0]; y[i] = v[i][1];
        ExactPos *s = exact_set(v[i][0], v[i][1], v[i][2]);
        for (int k = 0; k < 4; k++) if (s[k].used && s[k].rx == v[i][0] && s[k].ry == v[i][1] && s[k].w == v[i][2]) e[i] = &s[k];
    }
    auto facing = [&] { return (x[2] - x[0]) * (y[1] - y[0]) - (x[1] - x[0]) * (y[2] - y[0]); };
    const double r = facing();
    if (r == 0 ? equal : (r > 0) != flip) return;      /* (the game draws it) */
    for (int i = 0; i < 3; i++) if (e[i]) { x[i] = e[i]->x; y[i] = e[i]->y; }
    const double q = facing();
    if (q == 0 || (q > 0) == flip) return;             /* (facing away either way) */
    for (ExactPos *p : e) if (p) { p->x = p->rx; p->y = p->ry; }
}
RT_HOST u32 exact_hits, exact_misses;
void exact_find(HdVtx &v) {
    if (!exact_tab) return;
    const ExactPos *e = exact_set(v.x, v.y, v.w);
    for (int k = 0; k < 4; k++)
        if (e[k].used && e[k].rx == v.x && e[k].ry == v.y && e[k].w == v.w) { v.x = e[k].x; v.y = e[k].y; exact_hits++; return; }
    exact_misses++;
}

void hd_record(const Vtx &a, const Vtx &b, const Vtx &c, u32 vflags) {
    HostAlloc host;
    bool text = vflags & 0x20000, prsp = vflags & 0x40000;
    HdTri t;
    const Vtx *src[3] = {&a, &b, &c};
    for (int i = 0; i < 3; i++) t.v[i] = HdVtx{src[i]->x, src[i]->y, src[i]->r, src[i]->g, src[i]->b, src[i]->a, src[i]->w, src[i]->uw, src[i]->vw};
    static const bool no_exact = getenv("RENIGHT_HD_NOEXACT") != nullptr;
    if (prsp && !no_exact) for (HdVtx &v : t.v) exact_find(v);
    /* (nothing to draw? judged by the exact corners: a surface seen nearly edge-on, such as the side of a nose, can
       round to nothing on the arcade's pixels and still be needed here to close the gap between its neighbours) */
    const float area = (t.v[1].x - t.v[0].x) * (t.v[2].y - t.v[0].y) - (t.v[2].x - t.v[0].x) * (t.v[1].y - t.v[0].y);
    if (area == 0.0f || !std::isfinite(area)) return;
    HdState s;
    memset(&s, 0, sizeof s);
    const u32 *db = te.db;
    s.dst = db[DB_DSTBASE]; s.zbuf = db[DB_ZBASE]; s.srcbase = db[DB_SRCBASE];
    bool do_tex = text && !(te.gc[GC_MASTER] & 2) && (te.tm[TM_ADDRCNTL] & 0x2000);
    s.flags = ((vflags & 0x10000) ? HDF_SHADE : 0) | (!(te.gc[GC_MASTER] & 4) ? HDF_DO_SHADE : 0) | (do_tex ? HDF_TEX : 0) |
              ((prsp && !(te.es[ES_CNTL] & 4)) ? HDF_PERSP : 0) | ((((te.tm[TM_ADDRCNTL] >> 4) & 3) >= 2) ? HDF_BILINEAR : 0);
    s.tex = -1;
    if (do_tex) {
        s.tex = hd_texture();
        s.umask = (te.tm[TM_UVMASK] >> 16) & 0x3ff; s.vmask = te.tm[TM_UVMASK] & 0x3ff;
        s.umax = (te.tm[TM_UVMAX] >> 16) & 0x3ff & s.umask; s.vmax = te.tm[TM_UVMAX] & 0x3ff & s.vmask;
    }
    s.tab = te.tm[TM_TABCNTL]; s.tconst2 = te.tm[TM_CONST2]; s.tconst3 = te.tm[TM_CONST3];
    s.master = te.gc[GC_MASTER]; s.usergen = db[DB_USERGEN]; s.supergen = db[DB_SUPERGEN];
    s.txtmult = db[DB_TXTMULT]; s.srcmult = db[DB_SRCMULT]; s.alu = db[DB_ALU]; s.srcalpha = db[DB_SRCALPHA];
    s.dstalpha = db[DB_DSTALPHA]; s.discard = db[DB_DISCARD]; s.zcntl = db[DB_ZCNTL]; s.ssbdsb = db[DB_SSBDSB];
    s.constin = db[DB_CONSTIN]; s.txtconst0 = db[DB_TXTCONST0]; s.txtconst1 = db[DB_TXTCONST1];
    s.srcconst0 = db[DB_SRCCONST0]; s.srcconst1 = db[DB_SRCCONST1]; s.dstaconst = db[DB_DSTACONST];
    s.fbclip = db[DB_FBCLIP]; s.xwin = db[DB_XWINCLIP]; s.ywin = db[DB_YWINCLIP];
    if (hd_rec.states.empty() || !(hd_rec.states.back() == s)) hd_rec.states.push_back(s);
    t.state = (u32)hd_rec.states.size() - 1;
    hd_rec.tris.push_back(t);
}

/* ------------------------------------------------------------------ the background, and the flash for the guns */
/* Each frame starts with a plain 320x240 sheet behind everything, nearly always black. On the frame of a shot the game
   (f_00106338) draws one of 512x384 instead, in the operator menu's FLASH BRIGHTNESS colour (three floats at 0x2B72D8,
   normally 0.75 0.75 1): the cabinet's light guns need light from the dark parts of the screen too. On a PC nothing
   does, and wherever the background shows, such as the dark end of a corridor, it is a pale blue flicker with every
   shot. So Picture > Gun flash can draw the usual background instead. Only the pictures change, never the game. */
RT_HOST float back_rgb[3];
bool plain_sheet(const Vtx *const v[3], float w, float h) {
    float mx = 0, my = 0;
    for (int i = 0; i < 3; i++) {
        if ((v[i]->x != 0 && v[i]->x != w) || (v[i]->y != 0 && v[i]->y != h)) return false;
        mx = std::max(mx, v[i]->x); my = std::max(my, v[i]->y);
    }
    return mx == w && my == h;
}
/* true: this is the flash */
bool gun_flash(const Vtx *const v[3], u32 flags) {
    if ((flags & 0x70000) != 0x10000 || (te.db[DB_USERGEN] & 0x7ff) != 0x8f) return false;
    if (plain_sheet(v, 320, 240)) { back_rgb[0] = v[0]->r; back_rgb[1] = v[0]->g; back_rgb[2] = v[0]->b; return false; }
    if (!plain_sheet(v, 512, 384)) return false;
    float f[3];
    for (int i = 0; i < 3; i++) { const u32 b = R32(0x2B72D8 + 4 * i); memcpy(&f[i], &b, 4); }
    return v[0]->r == f[0] && v[0]->g == f[1] && v[0]->b == f[2];
}

/* At the graveyard boss a shot's frame is the flash and nothing else (after the full-screen z clear): drawn in the
   background colour it would be a black frame with one shot in five or so, so display.cpp shows the frame before
   again. Kept by frame buffer, since the game starts on the next frame before this one is shown: the buffer whose
   latest picture is only the flash, left out (for the graphics card and for the CPU's picture). */
RT_HOST u32 te_flash_buf_hd = ~0u, te_flash_buf_sw = ~0u;
/* What decides it: there the game clears the z buffer to a depth that every triangle of the scene after it fails
   (each frame starts with a full-screen 320x240 sheet that sets the z buffer), so the frame is the flash alone. A
   triangle can only show if, at some depth between its corners', the z test (DB_ZCNTL: draw or not when nearer,
   equal or farther) lets it draw over the cleared depth. */
RT_HOST u32 zclear_base = ~0u, zclear_w16;
bool z_on() { return !(te.gc[GC_MASTER] & 0x10) && (te.db[DB_USERGEN] & 0x400); }
u32 w16_of(const Vtx &p, u32 flags) {
    const double w = (flags & 0x40000) ? p.w : 0.0;
    return (u32)std::clamp(w * 65536.0, 0.0, 65535.0);
}
bool can_show(const Vtx *const v[3], u32 flags) {
    if (!z_on() || te.db[DB_ZBASE] != zclear_base) return true;
    u32 lo = 65535, hi = 0;
    for (int i = 0; i < 3; i++) { const u32 w = w16_of(*v[i], flags); lo = std::min(lo, w); hi = std::max(hi, w); }
    const u32 zc = te.db[DB_ZCNTL], c = zclear_w16;
    return (hi > c && (zc & 1)) || (lo <= c && c <= hi && (zc & 4)) || (lo < c && (zc & 0x10));
}
/* ------------------------------------------------------------------ triangles */
void draw_triangle(const Vtx &a0, const Vtx &b0, const Vtx &c0, u32 flags) {
    te.stats_tris++;
    Vtx v[3] = {a0, b0, c0};
    const Vtx *const all[3] = {&a0, &b0, &c0};
    const bool is_flash = gun_flash(all, flags);
    const int flash_set = is_flash ? fe_gun_flash() : 2;
    {
        const u32 dst = te.db[DB_DSTBASE];
        if (is_flash) { if (flash_set < 2) te_flash_buf_hd = dst; if (flash_set < 1) te_flash_buf_sw = dst; }
        else if (plain_sheet(all, 320, 240)) {   /* the background, or the full-screen z clear: its depth is kept */
            if (z_on() && (te.db[DB_USERGEN] & 0x200)) { zclear_base = te.db[DB_ZBASE]; zclear_w16 = w16_of(a0, flags); }
        } else if ((dst == te_flash_buf_hd || dst == te_flash_buf_sw) && can_show(all, flags)) {
            if (dst == te_flash_buf_hd) te_flash_buf_hd = ~0u;
            if (dst == te_flash_buf_sw) te_flash_buf_sw = ~0u;
        }
    }
    auto unlit = [&] { for (Vtx &p : v) { p.r = back_rgb[0]; p.g = back_rgb[1]; p.b = back_rgb[2]; } };
    if (te_hd_recording) {
        if (flash_set < 2) { unlit(); hd_record(v[0], v[1], v[2], flags); v[0] = a0; v[1] = b0; v[2] = c0; }
        else hd_record(a0, b0, c0, flags);
    }
    if (!te_software || te_skip_drawing) return;
    if (flash_set < 1) unlit();
    for (auto &p : v) {   /* whole pixels, and 8-bit colours at the corners */
        if (!(fabsf(p.x) < 16384.0f) || !(fabsf(p.y) < 16384.0f)) return;
        p.x = truncf(p.x); p.y = truncf(p.y);
        if (flags & 0x10000) { p.r = truncf(p.r * 255.0f); p.g = truncf(p.g * 255.0f); p.b = truncf(p.b * 255.0f); p.a = truncf(p.a * 255.0f); }
    }
    const double area = ((double)v[1].x - v[0].x) * ((double)v[2].y - v[0].y) - ((double)v[2].x - v[0].x) * ((double)v[1].y - v[0].y);
    if (area == 0.0) return;
    bool shade = flags & 0x10000, text = flags & 0x20000, prsp = flags & 0x40000;
    bool persp_div = prsp && !(te.es[ES_CNTL] & 4);
    bool do_tex = text && !(te.gc[GC_MASTER] & 2) && (te.tm[TM_ADDRCNTL] & 0x2000);
    bool do_shade = !(te.gc[GC_MASTER] & 4);
    if (te_dump && do_tex) {   /* save each texture as sampled */
        static u32 saved_at = ~0u, n = 0;
        if (saved_at != te.stats_loads) {
            saved_at = te.stats_loads;
            u32 tw = ((te.tm[TM_UVMAX] >> 16) & (te.tm[TM_UVMASK] >> 16) & 0x3ff) + 1, th = (te.tm[TM_UVMAX] & te.tm[TM_UVMASK] & 0x3ff) + 1;
            std::vector<u32> img(tw * th);
            for (u32 yy = 0; yy < th; yy++) for (u32 xx = 0; xx < tw; xx++) { RGBA t; u32 s; get_texel(xx, yy, t, s); img[yy * tw + xx] = (t.r << 16) | (t.g << 8) | t.b; }
            char nm[64]; snprintf(nm, sizeof nm, "work/shots/tex_%02u.png", n++);
            png_write(nm, img.data(), (int)tw, (int)th);
            rt_log("[saved %s %ux%u fmt %x lodbase %x tab %x]\n", nm, tw, th, te.tm[TM_EXPTYPE], te.tm[TM_LODBASE0], te.tm[TM_TABCNTL]);
        }
    }
    static bool shown; if (te_dump && text && !shown) { shown = true; rt_log("[TE tex: master %x tm", te.gc[GC_MASTER]); for (int k = 0; k < 21; k++) rt_log(" %x", te.tm[k]); rt_log(" | db"); for (int k = 0; k < 34; k++) rt_log(" %x", te.db[k]); u32 nz = 0; for (u32 w : te.tram) nz += w != 0; rt_log(" | tram nonzero words %u pip0 %08x %08x]\n", nz, te.pip[0], te.pip[1]); }

    if (te_state_log) {   /* which pipeline settings the game uses (planning the graphics-card renderer) */
        char k[256];
        snprintf(k, sizeof k, "m%x ug%x tm%x sm%x alu%x sa%x da%x dc%x z%x sc%x dst%x sd%x tab%x pip%x addr%x f%x esc%x tx%d",
                 te.gc[GC_MASTER], te.db[DB_USERGEN], te.db[DB_TXTMULT], te.db[DB_SRCMULT], te.db[DB_ALU], te.db[DB_SRCALPHA],
                 te.db[DB_DSTALPHA], te.db[DB_DISCARD], te.db[DB_ZCNTL], te.db[DB_SRCCNTL], te.db[DB_DSTCNTL], te.db[DB_SSBDSB],
                 te.tm[TM_TABCNTL], te.tm[TM_PIPCNTL] & ~0xffu, te.tm[TM_ADDRCNTL], flags, te.es[ES_CNTL], do_tex ? 1 : 0);
        te_state_counts[k]++;
    }
    /* Which pixels: rows from the top corner down to, not including, the bottom one; in a row, from the left edge
       up to, not including, the right edge, both taken at the pixel's own whole position (x, y). So surfaces that
       share an edge meet exactly, with no gap and nothing drawn twice. (What the chip's edge walker comes to: see
       setup_triangle and walk_edges in MAME.) */
    struct IV { s32 x, y; } t[3] = {{(s32)v[0].x, (s32)v[0].y}, {(s32)v[1].x, (s32)v[1].y}, {(s32)v[2].x, (s32)v[2].y}};
    std::sort(t, t + 3, [](const IV &p, const IV &q) { return p.y < q.y; });
    const s32 xclip = (te.db[DB_FBCLIP] >> 16) & 0x7ff, yclip = te.db[DB_FBCLIP] & 0x7ff;
    auto cross = [](const IV &p, const IV &q, s32 y) {     /* the first whole x at or right of the edge p-q on row y */
        const s64 dy = q.y - p.y, n = (s64)(q.x - p.x) * (y - p.y);
        return p.x + (s32)(n >= 0 ? (n + dy - 1) / dy : -((-n) / dy));
    };
    /* every value is a flat plane over the triangle: its value at corner 0 and its change per pixel */
    struct Plane { double at0, dx, dy; } P[9];
    const double ia = 1.0 / area, x10 = v[1].x - v[0].x, y10 = v[1].y - v[0].y, x20 = v[2].x - v[0].x, y20 = v[2].y - v[0].y;
    static constexpr float Vtx::*field[9] = {&Vtx::r, &Vtx::g, &Vtx::b, &Vtx::a, &Vtx::w, &Vtx::uw, &Vtx::vw, nullptr, nullptr};
    for (int k = 0; k < 7; k++) {
        const double f0 = v[0].*field[k], d1 = v[1].*field[k] - f0, d2 = v[2].*field[k] - f0;
        P[k] = {f0, (d1 * y20 - d2 * y10) * ia, (d2 * x10 - d1 * x20) * ia};
    }
    for (s32 y = std::max(0, t[0].y); y < std::min(yclip, t[2].y); y++) {
        const s32 e0 = cross(t[0], t[2], y), e1 = y < t[1].y ? cross(t[0], t[1], y) : cross(t[1], t[2], y);
        const s32 x0 = std::max(0, std::min(e0, e1)), x1 = std::min(xclip, std::max(e0, e1));
        for (s32 x = x0; x < x1; x++) {
            auto I = [&](int k) { return P[k].at0 + P[k].dx * (x - v[0].x) + P[k].dy * (y - v[0].y); };
            const double w = prsp ? I(4) : 0.0;
            const u32 w16 = (u32)std::clamp(w * 65536.0, 0.0, 65535.0);
            RGBA it{255, 255, 255, 255};
            if (do_shade) {
                if (shade) {
                    auto C = [&](int k) { return (u32)std::clamp(I(k) + 1.0 / 4096, 0.0, 255.0); };
                    it = RGBA{C(0), C(1), C(2), C(3)};
                } else it = RGBA{0, 0, 0, 0};
            }
            RGBA tx{0, 0, 0, 0};
            u32 ssbt = 0;
            if (do_tex) {
                double u = I(5), vv = I(6);
                if (persp_div && w > 0) { u /= w; vv /= w; }
                texture_color((float)u, (float)vv, tx, ssbt);
            }
            RGBA out = texture_blend(it, tx, ssbt);
            dest_pixel((u32)x, (u32)y, w16, out, ssbt);
        }
    }
}

void add_vertex(const Vtx &p, u32 flags) {
    if (flags & 0x80000) te.vcnt = 0;
    if (te.vcnt < 3) {
        te.v[te.vcnt] = p;
        te.order[te.vcnt] = te.vcnt;
        te.vcnt++;
        if (te.vcnt < 3) return;
    } else if (flags & 0x100000) {
        /* fan: keep the first vertex, replace the older of the other two */
        int first = te.order[0], older = te.order[1], newer = te.order[2];
        te.v[older] = p;
        te.order[1] = newer; te.order[2] = older; te.order[0] = first;
    } else {
        /* strip: replace the oldest */
        int oldest = te.order[0];
        te.v[oldest] = p;
        te.order[0] = te.order[1]; te.order[1] = te.order[2]; te.order[2] = oldest;
    }
    draw_triangle(te.v[0], te.v[1], te.v[2], flags);
}

/* ------------------------------------------------------------------ registers and the list */
void reg_write(u32 off, u32 data, u32 &irp) {
    u32 unit = (off >> 13) & 7, mode = (off >> 11) & 3, reg = (off >> 2) & 0x1ff;
    u32 *r = nullptr;
    switch (unit) {
    case 0: if (reg < 16) r = &te.gc[reg]; break;
    case 1: return;   /* setup engine vertex registers: written by the hardware itself */
    case 2: if (reg < 64) r = &te.es[reg]; break;
    case 3:
        hd_tex_dirty = true;
        if (reg < 256) { te.pip[reg] = data; return; }
        if (reg - 256 < 32) r = &te.tm[reg - 256];
        break;
    case 4: if (reg < 48) r = &te.db[reg]; break;
    }
    if (!r) { te.stats_bad++; return; }
    switch (mode) {
    case 0: *r = data; break;
    case 2: *r |= data; break;
    case 3: *r &= ~data; break;
    default: return;
    }
    if (unit == 4 && reg == DB_DSTBASE && te.db[reg] < 0x1000) {   /* (diagnostics: a list aims the drawing at nothing) */
        static int n;
        if (n < 3) { n++; rt_log("[TE: the list at %08x sets the frame buffer to %08x (mode %u, data %08x), frame %u]\n", irp, te.db[reg], mode, data, hw_frame_number()); }
    }
    if (unit == 0 && reg == GC_DCNTL) {
        u32 v = te.gc[GC_DCNTL];
        if (v & 0x20) {}                                   /* sync */
        else if (v & 0x10) {}                              /* pause */
        else if (v & 0x08) {}                              /* interrupt */
        else if (v & 0x04) irp += te.gc[GC_DCNTLDATA];     /* relative jump */
        else if (v & 0x02) irp = te.gc[GC_DCNTLDATA];      /* absolute jump */
        else if (v & 0x01) load_texture();
    }
}

}  // namespace

/* display.cpp, for each frame shown: true if that buffer's picture was only the guns' flash, left out (above) */
bool te_take_flash_only_frame(bool hd, u32 buf) {
    u32 &f = hd ? te_flash_buf_hd : te_flash_buf_sw;
    if (f != buf) return false;
    f = ~0u;
    return true;
}

/* two corners at once (x = f2 and f11, y = f0 and f9, times 1/depth f1 and f10; rounded: f26 f28, f27 f29) */
extern "C" void HOOK_VtxPair(ppc_ctx *c) {
    exact_note(c->f[26], c->f[28], c->f[1], c->f[2] * c->f[1], c->f[0] * c->f[1]);
    exact_note(c->f[27], c->f[29], c->f[10], c->f[11] * c->f[10], c->f[9] * c->f[10]);
}
/* a corner made by cutting a triangle at the edge of the view (r29: its record, not yet changed) */
extern "C" void HOOK_VtxClip(ppc_ctx *c) {
    float x, y;
    const u32 xb = R32(c->r[29]), yb = R32(c->r[29] + 4);
    memcpy(&x, &xb, 4); memcpy(&y, &yb, 4);
    exact_note(c->f[19], c->f[20], c->f[21], x * c->f[21], y * c->f[21]);
}

/* the game's facing test: three corners' records (x, y, 1/depth) in r12-r14, or a cut triangle's first three by the
   list at r25 (crossing the edge of the view) */
static void face_test(ppc_ctx *c, const u32 rec[3], bool equal) {
    float v[3][3];
    for (int i = 0; i < 3; i++)
        for (int k = 0; k < 3; k++) { const u32 b = R32(rec[i] + 4 * k); memcpy(&v[i][k], &b, 4); }
    exact_facing(v, CRBIT(16) != CRBIT(29), equal);
}
extern "C" void HOOK_FaceTest(ppc_ctx *c) { const u32 r[3] = {c->r[12], c->r[13], c->r[14]}; face_test(c, r, false); }
extern "C" void HOOK_FaceTestEq(ppc_ctx *c) { const u32 r[3] = {c->r[12], c->r[13], c->r[14]}; face_test(c, r, true); }
extern "C" void HOOK_FaceClip(ppc_ctx *c) { const u32 l = c->r[25], r[3] = {R32(l), R32(l + 4), R32(l + 8)}; face_test(c, r, CRBIT(16) != CRBIT(29)); }

void te_run(u32 start, u32 end) {
    if (te_dump) rt_log("[TE list %08x-%08x]\n", start, end);
    u32 irp = start;
    u64 guard = 0;
    while (irp != end && guard++ < 4000000) {
        if (!guest_ok(irp, 4)) { rt_log("[TE: list address %08x is outside memory]\n", irp); return; }
        u32 inst = R32(irp); irp += 4;
        switch (inst & 0xf0000000u) {
        case 0x10000000u: {
            u32 offs = inst & 0xffff;
            s32 cnt = (inst >> 16) & 0xff;
            while (cnt-- >= 0) {
                u32 data = R32(irp); irp += 4;
                u32 before = irp;
                if (te_dump) rt_log("  reg %05x <- %08x (mode %u)\n", 0x40000 + offs, data, (inst >> 11) & 3);
                reg_write(offs, data, irp);
                offs += 4;
                if (irp != before) break;   /* a jump ends the write */
            }
            break;
        }
        case 0x20000000u: {
            s32 cnt = inst & 0xffff;
            u32 flags = inst & 0x001f0000;
            while (cnt-- >= 0) {
                Vtx p{};
                auto F = [&]() { u32 v = R32(irp); irp += 4; float f; memcpy(&f, &v, 4); return f; };
                p.x = F(); p.y = F();
                if (flags & 0x10000) { p.r = F(); p.g = F(); p.b = F(); p.a = F(); }
                if (flags & 0x40000) p.w = F();
                if (flags & 0x20000) { p.uw = F(); p.vw = F(); }
                if (te_dump) rt_log("  vtx %08x: %.2f %.2f rgba %.3f %.3f %.3f %.3f w %.4f uv %.2f %.2f\n", flags, p.x, p.y, p.r, p.g, p.b, p.a, p.w, p.uw, p.vw);
                add_vertex(p, flags);
                flags &= ~0x80000u;
            }
            break;
        }
        default: {
            te.stats_bad++;   /* (the rest of the list is lost: a fault in the list, see hle_gfx.cpp) */
            static int warned = 0;
            if (warned++ < 5) rt_log("[TE: unknown instruction %08x at %08x]\n", inst, irp - 4);
            return;
        }
        }
    }
}

void te_set_dest(u32 buf, u32 width, u32 height, bool bpp32, u32 zbuf) {
    te.db[DB_DSTBASE] = buf;
    te.db[DB_DSTXSTRIDE] = width;
    te.db[DB_DSTCNTL] = bpp32 ? 1 : 0;
    te.db[DB_FBCLIP] = (width << 16) | height;
    te.db[DB_SUPERGEN] |= 1;
    std::pair<u32, u32> r{buf, buf + width * height * (bpp32 ? 4 : 2)};
    if (std::find(fb_ranges.begin(), fb_ranges.end(), r) == fb_ranges.end()) fb_ranges.push_back(r);
    if (zbuf) {
        te.db[DB_ZBASE] = zbuf;
        te.db[DB_ZCLIP] = (width << 16) | height;
    }
}

void te_stats(u32 &tris, u32 &px, u32 &loads, u32 &bad) {
    tris = te.stats_tris; px = te.stats_px; loads = te.stats_loads; bad = te.stats_bad;
    te.stats_tris = te.stats_px = te.stats_loads = te.stats_bad = 0;
    if (getenv("RENIGHT_TRACE_AT")) { rt_log("[exact corners: %u found, %u not]\n", exact_hits, exact_misses); exact_hits = exact_misses = 0; }
}

/* a save state was loaded: what was recorded belongs to the game before it */
void te_hd_reset() {
    HostAlloc host;
    hd_rec.clear();
    hd_tex_dirty = true;
    hd_cur_tex = -1;
}

void te_hd_take(HdFrame &out) {
    HostAlloc host;
    out.tris.swap(hd_rec.tris); out.states.swap(hd_rec.states); out.tex.swap(hd_rec.tex);
    hd_rec.clear();
    hd_tex_dirty = true;   /* (the next frame's list starts its own texture table) */
    hd_cur_tex = -1;
    if (++hd_frame_stamp % 300 == 0)   /* textures not used for 10 seconds or so are dropped */
        for (auto it = hd_tex_cache.begin(); it != hd_tex_cache.end();)
            it = hd_frame_stamp - it->second.used > 600 ? hd_tex_cache.erase(it) : std::next(it);
}
