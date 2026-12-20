/* ReNight: the graphics-card renderer ("Enhanced" graphics). Redraws every triangle the game sent to the M2's
 * Triangle Engine (recorded by te.cpp, see te_hd.h) at the screen's resolution with Direct3D 11.
 *
 * It follows the software Triangle Engine's rules (te.cpp): the same texels (already decoded by get_texel), the
 * same texture blend (TABCNTL), the same destination blend (fog-like blends toward CONSTIN, alpha blends with the
 * frame buffer), the same see-through rule (texel SSB), the same window clip and the same depth test. What changes
 * is the resolution, anti-aliasing, a finer depth buffer, textures that are averaged when they are far away instead
 * of sparkling, and filled-in hairline gaps between the game's surfaces (see grow_triangle). Each of the game's frame buffers is a render target here that
 * persists from frame to frame (the game clears them itself by drawing), and the one on screen is shown.
 *
 * Blends that read the frame buffer use dual-source blending: the shader works out the part of the result that
 * doesn't depend on what's already there, and the factor the old pixel is multiplied by. Evil Night only ever
 * adds the two (ALU 0); anything else the game might ask for is noted in the log once and drawn approximately.
 *
 * Quality (Display menu) and the Auto steps, GPU timers and video-memory fallback come from ReBusters 2nd's
 * hd3d.cpp. Env RENIGHT_HD=0 turns this renderer off; RENIGHT_HD_CPU=1 keeps the software renderer running
 * too (normally it stops while the graphics card draws). */
#include "rt.h"
#include "te_hd.h"
#include "product.h"
#include "frontend/hd_hook.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

extern u32 gs_frame_count;   /* hle_gfx.cpp */
bool te_fb_texture_seen;    /* te.cpp: the game made a texture out of a frame buffer (needs the CPU's picture) */

namespace {

template <class T> void release(T *&p) { if (p) { p->Release(); p = nullptr; } }

ID3D11Device *g_dev = nullptr;
ID3D11DeviceContext *g_ctx = nullptr;
bool g_failed = false;

/* ---- what the shader gets per run of triangles (the same layout as GS in the shader) ---- */
struct GState {
    u32 flags, umask, vmask, umax, vmax, tab, tconst2, tconst3;
    u32 usergen, txtmult, srcmult, alu, srcalpha, dstalpha, discard, ssbdsb;
    u32 constin, txtconst0, txtconst1, srcconst0, srcconst1, dstaconst, xwin, ywin;
    u32 master, fbclip, dual, pad;
};
static_assert(sizeof(GState) == 112, "GState layout");

struct GVtx { float x, y, r, g, b, a, w, uw, vw; u32 state; float e[4]; };   /* e: the texels it may use (edge_range) */

struct Consts { float gw, gh, sx, sy; u32 dbg, pad[3]; };
u32 g_dbg = getenv("RENIGHT_HD_DEBUG") ? (u32)atoi(getenv("RENIGHT_HD_DEBUG")) : 0;   /* tests: 1 no depth test, 2 no discards */

const char *kShader = R"(
struct GS {
    uint flags, umask, vmask, umax, vmax, tab, tconst2, tconst3;
    uint usergen, txtmult, srcmult, alu, srcalpha, dstalpha, discard_, ssbdsb;
    uint constin, txtconst0, txtconst1, srcconst0, srcconst1, dstaconst, xwin, ywin;
    uint master, fbclip, dual, pad;
};
StructuredBuffer<GS> states : register(t0);
Texture2D<uint4> tex : register(t1);
Texture2D<float4> texs : register(t2);          // the same texture in smaller and smaller sizes, for far surfaces
SamplerState sfar : register(s0);
cbuffer C : register(b0) { float gw, gh, sx, sy; uint dbg, cp0, cp1, cp2; };

struct VI { float2 p : P; float4 c : COL; float3 w : WUV; uint s : ST; float4 e : EDGE; };
// (centroid: at a surface's edge, colour and texture are taken inside the surface, never beyond it. FINE: worked out
// for every anti-aliasing sample instead: lettering, sprites and cut-outs, whose edges are in their textures)
#ifdef FINE
#define AT sample
#else
#define AT centroid
#endif
struct VO { float4 pos : SV_Position; AT float4 c : COL; AT float3 w : WUV; float3 wl : WUVL; nointerpolation uint s : ST; nointerpolation float4 e : EDGE; };

VO vs(VI i) {
    VO o;
    // w = 1: every attribute is interpolated straight across the screen, as the software renderer does.
    // The depth is the chip's own (its w, bigger = nearer), worked out by the graphics card for every sample
    o.pos = float4(i.p.x / gw * 2.0 - 1.0, 1.0 - i.p.y / gh * 2.0, i.w.x, 1.0);
    o.c = i.c; o.w = i.w; o.wl = i.w; o.s = i.s; o.e = i.e;
    return o;
}

uint4 texel(GS s, int u, int v, out uint ssb) {
    uint u0 = min((uint)u & s.umask, s.umax), v0 = min((uint)v & s.vmask, s.vmax);
    uint4 t = tex.Load(int3(u0, v0, 0));
    ssb = t.r >> 8;
    return uint4(t.r & 255, t.g, t.b, t.a);
}

uint lerp8(uint a, uint b, uint t) { if (t == 255) return b; if (t == 0) return a; return (((255 - t) * a) >> 8) + ((t * b) >> 8); }
uint mul8(uint a, uint b) { if (b == 255) return a; if (a == 255) return b; return (a * b) >> 8; }
uint a7(uint k) { uint a = (k >> 24) & 0x7f; return (a << 1) | (a >> 6); }

uint3 sel_lerp(GS s, uint sel, uint4 i, uint4 t, uint ssbt) {
    uint k = ssbt ? s.tconst3 : s.tconst2;
    switch (sel) {
    case 0: return uint3(i.a, i.a, i.a);
    case 1: return i.rgb;
    case 2: return uint3(t.a, t.a, t.a);
    case 3: return t.rgb;
    case 4: { uint a = a7(k); return uint3(a, a, a); }
    case 5: return uint3((k >> 16) & 255, (k >> 8) & 255, k & 255);
    }
    return uint3(0, 0, 0);
}
uint sel_mul(GS s, uint sel, uint ai, uint at, uint ssbt) {
    uint k = ssbt ? s.tconst3 : s.tconst2;
    if (sel == 0) return ai;
    if (sel == 1) return at;
    if (sel == 2) return a7(k);
    return 0;
}

uint alu_calc(GS s, uint a, uint b) {
    int result = 0;
    uint borrow = 0;
    uint cntl = (s.alu & 0xf8) >> 5;
    if (!(cntl & 8)) {
        if (!(cntl & 4)) result = (int)(a + b);
        else if (cntl & 2) { result = (int)b - (int)a; if (result < 0) borrow = 1; }
        else { result = (int)a - (int)b; if (result < 0) borrow = 1; }
    } else {
        for (int k = 0; k < 8; ++k) {
            uint j = (a & 1) * 2 + (b & 1);
            result >>= 1;
            result |= ((cntl >> j) & 1) ? 0x80 : 0;
            a >>= 1; b >>= 1;
        }
    }
    uint r = (uint)result & 0x1ff, o;
    switch (s.alu & 7) {
    case 1: o = r << 1; break;
    case 2: o = r << 2; break;
    case 3: o = r << 3; break;
    case 7: o = r >> 1; break;
    case 6: o = r >> 2; break;
    case 5: o = r >> 3; break;
    default: o = r; break;
    }
    if (!(cntl & 8) && (!(cntl & 1) || (cntl & 2))) { if (o > 255) o = 255; if (borrow) o = 0; }
    return o & 255;
}

// TE coefficient (te.cpp coef): which of texpath alpha, srcpath alpha, a constant or the other colour
uint coef(uint cntl, uint ssb, uint ta, uint sa, uint cother, uint k0, uint k1) {
    uint cc = (cntl >> 2) & 3, sel = cc == 0 ? ssb : 0;   // (cc 1 = the old pixel's DSB: taken as 0)
    uint k = sel ? k1 : k0, c = 0;
    switch ((cntl >> 4) & 3) {
    case 0: c = ta; break;
    case 1: c = sa; break;
    case 2: c = k; break;
    case 3: c = cother; break;
    }
    if (cntl & 2) c = (~c) & 255;
    return c;
}

struct PO { float4 c0 : SV_Target0; float4 c1 : SV_Target1; };

PO ps(VO i) {
    GS s = states[i.s];
    uint ug = s.usergen;
    float2 g = i.pos.xy / float2(sx, sy);          // where in the game's own picture (pixels; per sample if FINE)

    // clipping: the frame buffer's size and the window
    if (g.x >= (float)((s.fbclip >> 16) & 0x7ff) || g.y >= (float)(s.fbclip & 0x7ff)) discard;
    float xmin = (s.xwin >> 16) & 0x7ff, xmax = s.xwin & 0x7ff, ymin = (s.ywin >> 16) & 0x7ff, ymax = s.ywin & 0x7ff;
    bool inside = g.x >= xmin && g.x < xmax && g.y >= ymin && g.y < ymax;
    if (((ug & 0x100) && inside) || ((ug & 0x80) && !inside)) discard;

    // iterated colour
    uint4 it = uint4(255, 255, 255, 255);
    if (s.flags & 2) {
        if (s.flags & 1) it = (uint4)clamp(i.c * 255.0, 0.0, 255.0);
        else it = uint4(0, 0, 0, 0);
    }
    // texture
    uint4 tx = uint4(0, 0, 0, 0);
    uint ssbt = 0;
    if (s.flags & 4) {
        float u = i.w.y, v = i.w.z;
        bool persp = (s.flags & 8) && i.w.x > 0;
        if (persp) { u /= i.w.x; v /= i.w.x; }
        // the texels this surface may use (see edge_range): the smoothing must not reach round to the far edge
        float2 uvw = float2(u, v);
        u = clamp(u, i.e.x, i.e.y); v = clamp(v, i.e.z, i.e.w);
        // how many texels one pixel steps over, across and down the screen
        float3 gx = ddx(i.wl), gy = ddy(i.wl);
        float2 tx_x = gx.yz, tx_y = gy.yz;
        if (persp) { tx_x = (gx.yz - uvw * gx.x) / i.w.x; tx_y = (gy.yz - uvw * gy.x) / i.w.x; }
        float step2 = max(dot(tx_x, tx_x), dot(tx_y, tx_y));
        if (s.flags & 16) {
            // bilinear, with a finer fraction than the chip's 4 bits (the picture is bigger)
            int ui = (int)floor(u * 256.0), vi = (int)floor(v * 256.0);
            int x0 = ui >> 8, y0 = vi >> 8;
            uint uf = ui & 255, vf = vi & 255, s1, s2, s3;
            uint4 c0 = texel(s, x0, y0, ssbt), c1 = texel(s, x0 + 1, y0, s1), c2 = texel(s, x0, y0 + 1, s2), c3 = texel(s, x0 + 1, y0 + 1, s3);
            uint4 top = (c0 * (256 - uf) + c1 * uf) >> 8, bot = (c2 * (256 - uf) + c3 * uf) >> 8;
            tx = (top * (256 - vf) + bot * vf) >> 8;
            // see-through or not: the same average, so cut-outs have smooth outlines rather than blocks
            if (s.pad & 2) ssbt = ((ssbt * (256 - uf) + s1 * uf) * (256 - vf) + (s2 * (256 - uf) + s3 * uf) * vf) >= 32768 ? 1 : 0;
            // far away, a pixel covers several texels: average them (fading in from 1 to 1.5 texels a pixel)
            if ((s.pad & 1) && step2 > 1.0) {
                float2 sz = float2(s.umax + 1, s.vmax + 1);
                float2 in_ = min(max(max(abs(tx_x), abs(tx_y)) * 0.5 - 0.5, 0.0), (i.e.yw - i.e.xz) * 0.5);   // (the smaller sizes' texels are wider)
                float2 fuv = clamp(float2(u, v), i.e.xz + in_, i.e.yw - in_);
                float4 far = texs.SampleGrad(sfar, (fuv + 0.5) / sz, tx_x / sz, tx_y / sz) * 255.0;
                tx = (uint4)(lerp((float4)tx, far, saturate((sqrt(step2) - 1.0) * 2.0)) + 0.5);
            }
        } else {
            tx = texel(s, (int)floor(u), (int)floor(v), ssbt);
        }
    }
    // texture blend (TABCNTL)
    uint c = s.tab;
    uint3 A = sel_lerp(s, c & 7, it, tx, ssbt), B = sel_lerp(s, (c >> 3) & 7, it, tx, ssbt), T = sel_lerp(s, (c >> 6) & 7, it, tx, ssbt);
    uint3 rb; uint abl = 0;
    if (!(c & 0x20000)) rb = uint3(lerp8(A.r, B.r, T.r), lerp8(A.g, B.g, T.g), lerp8(A.b, B.b, T.b));
    else {
        uint aa = sel_mul(s, (c >> 11) & 3, it.a, tx.a, ssbt), ba = sel_mul(s, (c >> 13) & 3, it.a, tx.a, ssbt);
        rb = uint3(mul8(A.r, B.r), mul8(A.g, B.g), mul8(A.b, B.b));
        abl = mul8(aa, ba);
    }
    uint4 ti = uint4(0, 0, 0, 0);
    switch ((c >> 9) & 3) { case 0: ti.rgb = it.rgb; break; case 1: ti.rgb = tx.rgb; break; case 2: ti.rgb = rb; break; }
    switch ((c >> 15) & 3) { case 0: ti.a = it.a; break; case 1: ti.a = tx.a; break; case 2: ti.a = abl; break; }

    // destination blend. What's already in the frame buffer is unknown here (0); when the blend uses it
    // (s.dual), the old pixel times factor `f` is added by the graphics card's blender.
    bool blend_on = (ug & 0x40) && !(s.master & 8);
    uint sm = s.srcmult;
    uint3 srcpath = uint3(0, 0, 0);
    switch ((sm >> 6) & 3) {
    case 1: srcpath = uint3((s.constin >> 16) & 255, (s.constin >> 8) & 255, s.constin & 255); break;
    case 2: srcpath = (~ti.rgb) & 255; break;
    }
    if (sm & 1) srcpath >>= 3;
    uint sac = s.srcalpha, ac = ti.a == 0 ? (sac >> 4) & 3 : ti.a == 255 ? sac & 3 : (sac >> 2) & 3;
    uint tpa = ac == 1 ? 255 : ac == 2 ? 0 : ti.a;
    uint tm = s.txtmult;
    uint3 texpath = ti.rgb;
    switch ((tm >> 6) & 3) {
    case 1: texpath = uint3((s.constin >> 16) & 255, (s.constin >> 8) & 255, s.constin & 255); break;
    case 2: texpath = uint3(255, 255, 255); break;     // ~old pixel (taken as 0)
    case 3: texpath = uint3(ti.a, ti.a, ti.a); break;
    }
    if (tm & 1) texpath >>= 3;

    uint3 blend = ti.rgb;
    float3 f = float3(0, 0, 0);
    if (blend_on) {
        uint3 t0 = uint3((s.txtconst0 >> 16) & 255, (s.txtconst0 >> 8) & 255, s.txtconst0 & 255);
        uint3 t1 = uint3((s.txtconst1 >> 16) & 255, (s.txtconst1 >> 8) & 255, s.txtconst1 & 255);
        uint3 k0 = uint3((s.srcconst0 >> 16) & 255, (s.srcconst0 >> 8) & 255, s.srcconst0 & 255);
        uint3 k1 = uint3((s.srcconst1 >> 16) & 255, (s.srcconst1 >> 8) & 255, s.srcconst1 & 255);
        [unroll] for (int ch = 0; ch < 3; ch++) {
            uint tc = coef(s.txtmult, ssbt, tpa, 0, 0, t0[ch], t1[ch]);
            uint sc = coef(s.srcmult, ssbt, tpa, 0, ti[ch], k0[ch], k1[ch]);
            uint ct = texpath[ch], cs = srcpath[ch];
            uint tmv = tc == 255 ? ct : (ct == 255 ? tc : (tc * ct) >> 8);
            uint smv = sc == 255 ? cs : (cs == 255 ? sc : (sc * cs) >> 8);
            blend[ch] = alu_calc(s, tmv, s.dual ? 0 : smv);
            if (s.dual) f[ch] = (sc == 255 ? 1.0 : sc / 256.0) / ((sm & 1) ? 8.0 : 1.0);
        }
    }
    uint dsta = tpa;
    if (blend_on) {
        uint dac = s.dstalpha, sel = ((dac >> 2) & 3) == 0 ? ssbt : 0;
        uint aconst = sel ? s.dstaconst & 255 : (s.dstaconst >> 16) & 255;
        switch (dac & 3) { case 1: dsta = aconst; break; case 2: dsta = 0; break; case 3: dsta = blend.r; break; }
    }

    // discards
    uint dc = (dbg & 2) ? 0 : s.discard_;
    if ((dc & 4) && ssbt == 0) discard;
    if ((dc & 1) && dsta == 0) discard;
    if ((dc & 2) && !s.dual && all(blend == 0)) discard;

    PO o;
    o.c0 = float4(blend / 255.0, dsta / 255.0);
    if (dbg & 4) o.c0 = (s.flags & 4) ? float4(1, 0, 1, 1) : o.c0;
    o.c1 = float4(f, 0);
    return o;
}
)";

const char *kShaderComp = R"(
Texture2D<float4> pic : register(t0);
Texture2D<float4> over : register(t1);
SamplerState sl : register(s0);
SamplerState sp : register(s1);
struct VO { float4 pos : SV_Position; float2 uv : UV; };
VO vs(uint id : SV_VertexID) {
    VO o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.uv = uv;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}
float4 ps(VO i) : SV_Target {
    float4 o = over.Sample(sp, i.uv);          // ReNight's own sights, at the arcade's resolution
    if (o.a > 0.5) return float4(o.rgb, 1);
    return float4(pic.Sample(sl, i.uv).rgb, 1);
}
)";

typedef HRESULT(WINAPI *D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);
D3DCompileFn g_compile = nullptr;

ID3DBlob *compile(const char *src, const char *entry, const char *target, bool fine = false) {
    if (!g_compile) {
        HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
        if (m) g_compile = (D3DCompileFn)(void *)GetProcAddress(m, "D3DCompile");
        if (!g_compile) { rt_log("[hd] d3dcompiler_47.dll not available\n"); return nullptr; }
    }
    ID3DBlob *code = nullptr, *err = nullptr;
    const D3D_SHADER_MACRO defs[2] = {{"FINE", "1"}, {nullptr, nullptr}};
    HRESULT hr = g_compile(src, strlen(src), "hd_te", fine ? defs : nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr)) {
        rt_log("[hd] shader %s failed: %s\n", entry, err ? (const char *)err->GetBufferPointer() : "?");
        release(err);
        return nullptr;
    }
    release(err);
    return code;
}

ID3D11VertexShader *g_vs = nullptr;  ID3D11PixelShader *g_ps = nullptr, *g_ps_fine = nullptr;  ID3D11InputLayout *g_il = nullptr;
ID3D11VertexShader *g_vsc = nullptr; ID3D11PixelShader *g_psc = nullptr;
ID3D11Buffer *g_vb = nullptr; size_t g_vb_cap = 0;
ID3D11Buffer *g_sb = nullptr; ID3D11ShaderResourceView *g_sb_srv = nullptr; size_t g_sb_cap = 0;
ID3D11Buffer *g_cb = nullptr;
ID3D11RasterizerState *g_rs = nullptr;
ID3D11DepthStencilState *g_dss[32] = {};
ID3D11BlendState *g_bs[32] = {};
ID3D11SamplerState *g_samp_linear = nullptr, *g_samp_point = nullptr;
ID3D11SamplerState *g_samp_far[4] = {};     // far textures: bit 0 = repeats across, bit 1 = repeats down
ID3D11Texture2D *g_over = nullptr; ID3D11ShaderResourceView *g_over_srv = nullptr; int g_over_w = 0, g_over_h = 0;
ID3D11Texture2D *g_notex = nullptr; ID3D11ShaderResourceView *g_notex_srv = nullptr;

/* one render target per frame buffer the game draws into, and one depth buffer per z buffer */
struct Target {
    u32 addr = 0;
    ID3D11Texture2D *ms = nullptr; ID3D11RenderTargetView *rtv = nullptr;
    ID3D11Texture2D *res = nullptr; ID3D11ShaderResourceView *srv = nullptr;
    bool drawn = false;
    u32 zaddr = 0;      // the depth buffer last drawn with into it (menu art)
};
struct Depth { u32 addr = 0; ID3D11Texture2D *tex = nullptr; ID3D11DepthStencilView *dsv = nullptr; };
std::vector<Target> g_targets;
std::vector<Depth> g_depths;
int g_rt_w = 0, g_rt_h = 0, g_rt_samples = 0;

/* textures on the graphics card, by HdTex::key */
struct GpuTex {
    ID3D11Texture2D *tex = nullptr; ID3D11ShaderResourceView *srv = nullptr;       // the texels, exactly
    ID3D11Texture2D *avg = nullptr; ID3D11ShaderResourceView *avg_srv = nullptr;   // averaged smaller sizes
    bool holes = false;                                                            // has see-through texels
    bool join_u = true, join_v = true;                                             // left meets right, top meets bottom
    u32 used = 0;
};
void tex_release(GpuTex &t) { release(t.srv); release(t.tex); release(t.avg_srv); release(t.avg); }
std::unordered_map<u64, GpuTex> g_texs;
u32 g_flushes;

void targets_release() {
    for (Target &t : g_targets) { release(t.rtv); release(t.ms); release(t.srv); release(t.res); }
    for (Depth &d : g_depths) { release(d.dsv); release(d.tex); }
    g_targets.clear(); g_depths.clear();
    g_rt_w = g_rt_h = g_rt_samples = 0;
}

void timers_release();
void release_all() {
    timers_release();
    targets_release();
    for (auto &kv : g_texs) tex_release(kv.second);
    g_texs.clear();
    release(g_vs); release(g_ps); release(g_ps_fine); release(g_il); release(g_vsc); release(g_psc);
    release(g_vb); g_vb_cap = 0; release(g_sb_srv); release(g_sb); g_sb_cap = 0; release(g_cb); release(g_rs);
    for (auto &d : g_dss) release(d);
    for (auto &b : g_bs) release(b);
    release(g_samp_linear); release(g_samp_point);
    for (auto &f : g_samp_far) release(f);
    release(g_over_srv); release(g_over); g_over_w = g_over_h = 0;
    release(g_notex_srv); release(g_notex);
    g_dev = nullptr; g_ctx = nullptr;
}

bool init_once() {
    if (g_dev && g_dev != fe_d3d_device()) { release_all(); g_failed = false; }   // Direct3D was restarted
    if (g_dev) return true;
    if (g_failed) return false;
    g_failed = true;   // until everything below succeeds
    g_dev = fe_d3d_device();
    g_ctx = fe_d3d_context();
    if (!g_dev || !g_ctx) return false;

    ID3DBlob *b = compile(kShader, "vs", "vs_5_0");
    if (!b || FAILED(g_dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_vs))) return false;
    D3D11_INPUT_ELEMENT_DESC il[] = {
        {"P", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COL", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"WUV", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"ST", 0, DXGI_FORMAT_R32_UINT, 0, 36, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"EDGE", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 40, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    if (FAILED(g_dev->CreateInputLayout(il, 5, b->GetBufferPointer(), b->GetBufferSize(), &g_il))) return false;
    release(b);
    b = compile(kShader, "ps", "ps_5_0");
    if (!b || FAILED(g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_ps))) return false;
    release(b);
    b = compile(kShader, "ps", "ps_5_0", true);
    if (!b || FAILED(g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_ps_fine))) return false;
    release(b);
    b = compile(kShaderComp, "vs", "vs_5_0");
    if (!b || FAILED(g_dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_vsc))) return false;
    release(b);
    b = compile(kShaderComp, "ps", "ps_5_0");
    if (!b || FAILED(g_dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &g_psc))) return false;
    release(b);

    D3D11_BUFFER_DESC cbd = {sizeof(Consts), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
    if (FAILED(g_dev->CreateBuffer(&cbd, nullptr, &g_cb))) return false;
    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = FALSE;
    rd.ScissorEnable = FALSE; rd.MultisampleEnable = TRUE;
    if (FAILED(g_dev->CreateRasterizerState(&rd, &g_rs))) return false;
    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(g_dev->CreateSamplerState(&sd, &g_samp_linear))) return false;
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    if (FAILED(g_dev->CreateSamplerState(&sd, &g_samp_point))) return false;
    for (int k = 0; k < 4; k++) {
        sd.Filter = D3D11_FILTER_ANISOTROPIC; sd.MaxAnisotropy = 16;
        sd.AddressU = (k & 1) ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.AddressV = (k & 2) ? D3D11_TEXTURE_ADDRESS_WRAP : D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(g_dev->CreateSamplerState(&sd, &g_samp_far[k]))) return false;
    }
    {   // a 1x1 texture bound when a triangle has none
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = d.Height = 1; d.MipLevels = d.ArraySize = 1; d.Format = DXGI_FORMAT_R16G16B16A16_UINT;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        u16 zero[4] = {};
        D3D11_SUBRESOURCE_DATA s = {zero, 8, 0};
        if (FAILED(g_dev->CreateTexture2D(&d, &s, &g_notex)) || FAILED(g_dev->CreateShaderResourceView(g_notex, nullptr, &g_notex_srv))) return false;
    }
    g_failed = false;
    rt_log("[hd] graphics-card renderer ready\n");
    return true;
}

/* blend state: which channels are written, and whether the old pixel is added (times the shader's 2nd output) */
ID3D11BlendState *blend_state(u32 mask, bool dual) {
    u32 key = (mask & 15) | (dual ? 16 : 0);
    if (g_bs[key]) return g_bs[key];
    D3D11_BLEND_DESC bd = {};
    D3D11_RENDER_TARGET_BLEND_DESC &r = bd.RenderTarget[0];
    r.RenderTargetWriteMask = (UINT8)mask;
    if ((mask & 15) == 0) {
        // No colour at all (the game's depth clears). Some drivers then skip the depth written by the pixel
        // shader too (seen on an RTX 5070 Ti), so write every channel with a blend that keeps the old colour.
        r.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        r.BlendEnable = TRUE;
        r.SrcBlend = D3D11_BLEND_ZERO; r.DestBlend = D3D11_BLEND_ONE; r.BlendOp = D3D11_BLEND_OP_ADD;
        r.SrcBlendAlpha = D3D11_BLEND_ZERO; r.DestBlendAlpha = D3D11_BLEND_ONE; r.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    } else if (dual) {
        r.BlendEnable = TRUE;
        r.SrcBlend = D3D11_BLEND_ONE; r.DestBlend = D3D11_BLEND_SRC1_COLOR; r.BlendOp = D3D11_BLEND_OP_ADD;
        r.SrcBlendAlpha = D3D11_BLEND_ONE; r.DestBlendAlpha = D3D11_BLEND_ZERO; r.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    }
    g_dev->CreateBlendState(&bd, &g_bs[key]);
    return g_bs[key];
}

/* depth: the chip says, for "nearer", "same" and "farther", whether the pixel is drawn and whether the depth is
   written (ZCNTL). D3D writes depth only where the pixel passes, which is what Evil Night asks for. */
const D3D11_COMPARISON_FUNC k_func[8] = {
    D3D11_COMPARISON_NEVER, D3D11_COMPARISON_GREATER, D3D11_COMPARISON_EQUAL, D3D11_COMPARISON_GREATER_EQUAL,
    D3D11_COMPARISON_LESS, D3D11_COMPARISON_NOT_EQUAL, D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_ALWAYS};
ID3D11DepthStencilState *depth_state(bool on, u32 func, bool write) {
    u32 key = on ? 1 + (func & 7) * 2 + (write ? 16 : 0) : 0;
    if (g_dss[key]) return g_dss[key];
    D3D11_DEPTH_STENCIL_DESC dd = {};
    dd.DepthEnable = on; dd.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = k_func[func & 7];
    g_dev->CreateDepthStencilState(&dd, &g_dss[key]);
    return g_dss[key];
}

Target *target_for(u32 addr, bool create) {
    for (Target &t : g_targets) if (t.addr == addr) return &t;
    if (!create || g_rt_w <= 0) return nullptr;
    Target t;
    t.addr = addr;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = g_rt_w; d.Height = g_rt_h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = g_rt_samples; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &t.ms)) || FAILED(g_dev->CreateRenderTargetView(t.ms, nullptr, &t.rtv))) {
        release(t.rtv); release(t.ms); return nullptr;
    }
    d.SampleDesc.Count = 1; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &t.res)) || FAILED(g_dev->CreateShaderResourceView(t.res, nullptr, &t.srv))) {
        release(t.rtv); release(t.ms); release(t.srv); release(t.res); return nullptr;
    }
    const FLOAT black[4] = {0, 0, 0, 0};
    g_ctx->ClearRenderTargetView(t.rtv, black);
    g_targets.push_back(t);
    return &g_targets.back();
}

ID3D11DepthStencilView *depth_for(u32 addr) {
    if (!addr) return nullptr;
    for (Depth &d : g_depths) if (d.addr == addr) return d.dsv;
    Depth z;
    z.addr = addr;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = g_rt_w; d.Height = g_rt_h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_D32_FLOAT;
    d.SampleDesc.Count = g_rt_samples; d.Usage = D3D11_USAGE_DEFAULT; d.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &z.tex)) || FAILED(g_dev->CreateDepthStencilView(z.tex, nullptr, &z.dsv))) {
        release(z.dsv); release(z.tex); return nullptr;
    }
    g_ctx->ClearDepthStencilView(z.dsv, D3D11_CLEAR_DEPTH, 0.0f, 0);
    g_depths.push_back(z);
    return z.dsv;
}

/* the texture and, for surfaces far away, its smaller sizes: each texel the average of four, see-through ones left
   out of the average so their colour doesn't bleed into the edges */
bool make_far(const HdTex &t, GpuTex &g) {
    std::vector<std::vector<u32>> lev;
    std::vector<D3D11_SUBRESOURCE_DATA> sd;
    int w = t.w, h = t.h;
    std::vector<float> cur((size_t)w * h * 5);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const u16 *p = &t.texels[i * 4];
        const float k = (p[0] >> 8) & 1 ? 1.0f : 0.0f;
        cur[i * 5] = (float)(p[0] & 255); cur[i * 5 + 1] = p[1]; cur[i * 5 + 2] = p[2]; cur[i * 5 + 3] = p[3]; cur[i * 5 + 4] = k;
    }
    for (;;) {
        std::vector<u32> out((size_t)w * h);
        for (size_t i = 0; i < out.size(); i++) {
            auto q = [&](int c) { return (u32)std::clamp(cur[i * 5 + c] + 0.5f, 0.0f, 255.0f); };
            out[i] = q(0) | q(1) << 8 | q(2) << 16 | q(3) << 24;
        }
        lev.push_back(std::move(out));
        sd.push_back({nullptr, (UINT)(w * 4), 0});
        if (w == 1 && h == 1) break;
        const int nw = std::max(1, w / 2), nh = std::max(1, h / 2);
        std::vector<float> nx((size_t)nw * nh * 5);
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                float sum[4] = {}, all[4] = {}, ws = 0;
                for (int k = 0; k < 4; k++) {
                    const int sx = std::min(x * 2 + (k & 1), w - 1), sy = std::min(y * 2 + (k >> 1), h - 1);
                    const float *p = &cur[((size_t)sy * w + sx) * 5];
                    for (int c = 0; c < 4; c++) { sum[c] += p[c] * p[4]; all[c] += p[c]; }
                    ws += p[4];
                }
                float *o = &nx[((size_t)y * nw + x) * 5];
                for (int c = 0; c < 4; c++) o[c] = ws > 0 ? sum[c] / ws : all[c] / 4;
                o[4] = ws / 4;
            }
        cur.swap(nx);
        w = nw; h = nh;
    }
    for (size_t i = 0; i < lev.size(); i++) sd[i].pSysMem = lev[i].data();
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = t.w; d.Height = t.h; d.MipLevels = (UINT)lev.size(); d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(g_dev->CreateTexture2D(&d, sd.data(), &g.avg)) || FAILED(g_dev->CreateShaderResourceView(g.avg, nullptr, &g.avg_srv))) {
        release(g.avg_srv); release(g.avg); return false;
    }
    return true;
}
/* Does the picture repeat without a join? Its opposite edges are then about as alike as neighbours in it are. */
void edges_join(const HdTex &t, GpuTex &g) {
    auto diff = [&](int x0, int y0, int x1, int y1) {
        const u16 *a = &t.texels[((size_t)y0 * t.w + x0) * 4], *b = &t.texels[((size_t)y1 * t.w + x1) * 4];
        return abs((a[0] & 255) - (b[0] & 255)) + abs(a[1] - b[1]) + abs(a[2] - b[2]) + (((a[0] ^ b[0]) >> 8) & 1) * 64;
    };
    if (t.texels.size() < (size_t)t.w * t.h * 4) return;
    if (t.w > 2) {
        int over = 0, in = 0;
        for (int y = 0; y < t.h; y++) { over += 2 * diff(t.w - 1, y, 0, y); in += diff(0, y, 1, y) + diff(t.w - 2, y, t.w - 1, y); }
        g.join_u = over <= in + in / 4 + 2 * t.h;
    }
    if (t.h > 2) {
        int over = 0, in = 0;
        for (int x = 0; x < t.w; x++) { over += 2 * diff(x, t.h - 1, x, 0); in += diff(x, 0, x, 1) + diff(x, t.h - 2, x, t.h - 1); }
        g.join_v = over <= in + in / 4 + 2 * t.w;
    }
}
/* The artists left one dot of the see-through marker colour in a corner of some solid pictures (the snake boss's skin
   has a cyan one): it would show as a coloured speck where the surface reaches that corner. Such a lone dot becomes
   the average of the dots beside it. Returns false if the picture has none. */
bool drop_corner_mark(const HdTex &t, HdTex &out) {
    if (t.w < 8 || t.h < 8 || t.texels.size() < (size_t)t.w * t.h * 4) return false;
    size_t at = 0;
    int n = 0;
    for (size_t i = 0; i < (size_t)t.w * t.h; i++)
        if (!((t.texels[i * 4] >> 8) & 1)) { at = i; if (++n > 1) return false; }
    const int x = (int)(at % t.w), y = (int)(at / t.w);
    if (n != 1 || (x != 0 && x != t.w - 1) || (y != 0 && y != t.h - 1)) return false;
    out.key = t.key; out.w = t.w; out.h = t.h; out.texels = t.texels;
    const size_t a = (size_t)y * t.w + (x ? x - 1 : 1), b = (size_t)(y ? y - 1 : 1) * t.w + x;
    for (int c = 0; c < 4; c++) {
        const u32 va = t.texels[a * 4 + c] & (c ? 0xffff : 255), vb = t.texels[b * 4 + c] & (c ? 0xffff : 255);
        out.texels[at * 4 + c] = (u16)((va + vb + 1) / 2 | (c ? 0 : 0x100));
    }
    return true;
}
const GpuTex *gpu_texture(const HdTex &src) {
    auto f = g_texs.find(src.key);
    if (f != g_texs.end()) { f->second.used = g_flushes; return &f->second; }
    HdTex mended;
    static const bool no_edge = getenv("RENIGHT_HD_NOEDGE") != nullptr;   /* (tests) */
    const HdTex &t = !no_edge && drop_corner_mark(src, mended) ? mended : src;
    GpuTex g;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = t.w; d.Height = t.h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R16G16B16A16_UINT;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA s = {t.texels.data(), (UINT)(t.w * 8), 0};
    if (FAILED(g_dev->CreateTexture2D(&d, &s, &g.tex)) || FAILED(g_dev->CreateShaderResourceView(g.tex, nullptr, &g.srv))) {
        release(g.srv); release(g.tex); return nullptr;
    }
    for (size_t i = 0; i + 3 < t.texels.size() && !g.holes; i += 4) g.holes = !((t.texels[i] >> 8) & 1);
    edges_join(t, g);
    make_far(t, g);
    g.used = g_flushes;
    return &(g_texs[t.key] = g);
}

/* ---- graphics-card timing, and Auto quality (from ReBusters 2nd's hd3d.cpp) ---- */
struct GpuTimer { ID3D11Query *disjoint = nullptr; ID3D11Query *t0 = nullptr; ID3D11Query *t1 = nullptr; bool pending = false; };
GpuTimer g_timer[4];
int g_timer_next = 0;
bool g_timer_ok = true;
float g_last_gpu_ms = -1.0f;

void timers_release() {
    for (GpuTimer &t : g_timer) { release(t.disjoint); release(t.t0); release(t.t1); t.pending = false; }
    g_timer_next = 0;
    g_timer_ok = true;
}
void timers_collect() {
    g_last_gpu_ms = -1.0f;
    for (int k = 0; k < 4; k++) {
        GpuTimer &t = g_timer[(g_timer_next + k) % 4];
        if (!t.pending) continue;
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
        UINT64 a, b;
        if (g_ctx->GetData(t.disjoint, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (g_ctx->GetData(t.t0, &a, sizeof a, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        if (g_ctx->GetData(t.t1, &b, sizeof b, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) continue;
        t.pending = false;
        if (!dj.Disjoint && dj.Frequency && b >= a) g_last_gpu_ms = (float)((double)(b - a) * 1000.0 / (double)dj.Frequency);
    }
}
GpuTimer *timer_begin() {
    if (!g_timer_ok) return nullptr;
    GpuTimer &t = g_timer[g_timer_next];
    if (t.pending) return nullptr;
    if (!t.disjoint) {
        D3D11_QUERY_DESC d = {D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        D3D11_QUERY_DESC s = {D3D11_QUERY_TIMESTAMP, 0};
        if (FAILED(g_dev->CreateQuery(&d, &t.disjoint)) || FAILED(g_dev->CreateQuery(&s, &t.t0)) ||
            FAILED(g_dev->CreateQuery(&s, &t.t1))) { g_timer_ok = false; return nullptr; }
    }
    g_ctx->Begin(t.disjoint);
    g_ctx->End(t.t0);
    return &t;
}
void timer_end(GpuTimer *t) {
    if (!t) return;
    g_ctx->End(t->t1);
    g_ctx->End(t->disjoint);
    t->pending = true;
    g_timer_next = (g_timer_next + 1) % 4;
}

struct AutoStep { float size; int samples; };
const AutoStep k_auto_steps[] = {{1.0f, 4}, {1.0f, 2}, {1.0f, 1}, {0.75f, 1}, {0.5f, 1}};
const int k_auto_count = (int)(sizeof k_auto_steps / sizeof k_auto_steps[0]);
int g_auto_step = 0;
struct { int frames, late, gpu_n; double gpu; LARGE_INTEGER last; } g_auto;

void auto_step_down(const char *why) {
    if (g_auto_step + 1 >= k_auto_count) return;
    g_auto_step++;
    const AutoStep &a = k_auto_steps[g_auto_step];
    rt_log("[hd] Auto quality: %s; now %d%% of the screen's resolution, %s\n", why, (int)(a.size * 100 + 0.5f),
           a.samples > 1 ? (a.samples == 2 ? "2x anti-aliasing" : "4x anti-aliasing") : "no anti-aliasing");
    memset(&g_auto, 0, sizeof g_auto);
}
/* Every 2 seconds with Auto quality: step down if the graphics card is why frames are late (see ReBusters). */
void auto_step_tick() {
    LARGE_INTEGER now, freq;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const double ms = g_auto.last.QuadPart ? (double)(now.QuadPart - g_auto.last.QuadPart) * 1000.0 / (double)freq.QuadPart : 0;
    g_auto.last = now;
    if (ms > 1000.0) { memset(&g_auto, 0, sizeof g_auto); g_auto.last = now; return; }
    if (++g_auto.frames <= 60) return;
    if (ms > 50.0) g_auto.late++;             // Evil Night shows 30 frames a second (33 ms): late = 1.5 frames or more
    if (g_last_gpu_ms >= 0) { g_auto.gpu += g_last_gpu_ms; g_auto.gpu_n++; }
    if (g_auto.frames < 60 + 120) return;
    const double gpu = g_auto.gpu_n ? g_auto.gpu / g_auto.gpu_n : -1.0;
    char why[160];
    if (gpu > 12.5 || (gpu > 8.0 && g_auto.late >= 6)) {
        snprintf(why, sizeof why, "the graphics card needed %.1f ms a frame (%d of 120 frames late)", gpu, g_auto.late);
        auto_step_down(why);
    } else if (gpu < 0 && g_auto.late >= 12) {
        snprintf(why, sizeof why, "%d of 120 frames late", g_auto.late);
        auto_step_down(why);
    } else {
        const LARGE_INTEGER keep = g_auto.last;
        memset(&g_auto, 0, sizeof g_auto);
        g_auto.last = keep;
        g_auto.frames = 60;
    }
}

/* ---- what the game drew, waiting to be drawn here ---- */
HdFrame g_pending;
bool g_pending_full;            // g_pending holds a frame not drawn yet (kept afterwards for redrawing)

bool ensure_size(int w, int h, int samples) {
    if (samples > 1) {
        UINT q = 0;
        if (FAILED(g_dev->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, samples, &q)) || q == 0) samples = 1;
        else if (FAILED(g_dev->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT, samples, &q)) || q == 0) samples = 1;
    }
    if (w == g_rt_w && h == g_rt_h && samples == g_rt_samples) return true;
    targets_release();
    g_pending_full = true;   // draw the last frame again at the new size
    g_rt_w = w; g_rt_h = h; g_rt_samples = samples;
    // try making one target now, so a size the card can't do is found out here
    Target *t = target_for(0xffffffffu, true);
    if (!t) { targets_release(); return false; }
    release(t->rtv); release(t->ms); release(t->srv); release(t->res);
    g_targets.clear();
    return true;
}

u32 g_shown = 0, g_gw = ARCADE_W, g_gh = ARCADE_H;
std::vector<u32> g_overlay;     // ReNight's sights over the picture (0xFF000000 = nothing)
bool g_overlay_changed;
std::vector<GVtx> g_verts;
std::vector<GState> g_gstates;

void note_unsupported(const char *what, u32 v) {
    static std::vector<std::string> seen;
    char k[96];
    snprintf(k, sizeof k, "%s %x", what, v);
    if (std::find(seen.begin(), seen.end(), k) != seen.end()) return;
    seen.push_back(k);
    rt_log("[hd] the game asked for something drawn approximately: %s\n", k);
}

/* The game's walls are cut round the pillars and other things in front of them, and the cut edges don't always
   meet the near object's edge exactly: hairline gaps a fraction of an arcade pixel wide, through which the black
   the game cleared the screen to shows. At 320x240 they come and go as a broken line; at a PC screen's resolution
   they are a sharp black line crawling along the pillar as the camera moves. So before each solid 3D surface, a copy
   grown outward by half an arcade pixel is drawn behind everything (its depth squashed to almost nothing): whatever
   the game really draws at a pixel, before or after, covers it, and only a gap nothing else fills takes it. Effects,
   fades and the score display come after it in the game's own order. RENIGHT_HD_NOGROW=1 turns it off (tests). */
static bool reads_old(const HdState &s) { return (s.usergen & 0x40) && !(s.master & 8) && (s.usergen & 0x20); }
static bool g_no_fill;                 // (while a picture for the menu is cut out: the figures' own outlines)
static bool getenv_nogrow(void) { static const bool off = getenv("RENIGHT_HD_NOGROW") != nullptr; return off || g_no_fill; }
std::vector<u32> g_fill_at;            // grown copies: triangle i's is at g_fill_at[i] in g_verts, up to g_fill_at[i + 1]
const float FILL_DEPTH = 1.0f / 131072.0f;

/* the graphics card's settings a state needs: depth on, its test, depth written, which colour channels */
struct Pipe { bool zon, zwrite; u32 func, mask; };
static Pipe pipe_of(const HdState &s, bool dual) {
    Pipe p;
    p.zon = !(s.master & 0x10) && (s.usergen & 0x400) && s.zbuf && !(g_dbg & 1);
    const u32 zc = s.zcntl;
    const u32 pix = (zc & 1) | ((zc >> 1) & 2) | ((zc >> 2) & 4), buf = ((zc >> 1) & 1) | ((zc >> 2) & 2) | ((zc >> 3) & 4);
    bool color = (s.supergen & 1) != 0;
    p.func = 7;
    p.zwrite = false;
    if (p.zon) {
        p.zwrite = (s.usergen & 0x200) && buf;
        if (pix) p.func = pix;
        else { p.func = buf; color = false; }
        if (!pix && !buf) p.func = 0;
        // Shot flashes are glows added to the picture, all at the same depth. On the board the first one drawn keeps
        // its pixels, so the dying ring of the last shot cuts black specks out of the next flash. Here they add up.
        if (p.func == 1 && dual && (s.usergen & 0x40) && s.srcmult == 0x20 && (s.srcconst0 & s.srcconst1 & 0xffffff) == 0xffffff &&
            (s.alu & 0xff) == 0) p.func = 3;
    }
    const u32 ug = s.usergen;
    p.mask = color ? (((ug & 4) ? 1u : 0u) | ((ug & 2) ? 2u : 0u) | ((ug & 1) ? 4u : 0u) | ((ug & 8) ? 8u : 0u)) : 0u;
    return p;
}
/* which triangles get a grown copy: textured 3D (perspective) surfaces that are depth-tested with a "nearer" test,
   write depth and colour, don't blend with what's there and have no see-through texels (the HUD's letters and
   numbers, sprites, 2D screens and effects are left as they are) */
static bool fill_ok(const HdState &s, const Pipe &p, const GpuTex *tex) {
    if (!(p.zon && p.zwrite && (p.func == 1 || p.func == 3) && (p.mask & 7) == 7 && !reads_old(s) &&
          (s.flags & HDF_TEX) && (s.flags & HDF_PERSP) && tex)) return false;
    if (s.discard & 3) return false;                            // pixels dropped by their alpha or colour
    return !(s.discard & 4) || !tex->holes;                     // see-through texels: letters, sprites
}
static bool grow_triangle(HdVtx v[3], bool persp) {
    const float d = 0.5f;
    const float area = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
    if (fabsf(area) < 1e-4f) return false;
    const float sgn = area > 0 ? 1.0f : -1.0f;
    float nx[3], ny[3];                        // outward unit normal of edge k (from vertex k to k+1)
    for (int k = 0; k < 3; k++) {
        const HdVtx &a = v[k], &b = v[(k + 1) % 3];
        float ex = b.x - a.x, ey = b.y - a.y, len = sqrtf(ex * ex + ey * ey);
        if (len < 1e-6f) return false;
        nx[k] = sgn * ey / len; ny[k] = -sgn * ex / len;
    }
    float px[3], py[3];
    for (int k = 0; k < 3; k++) {              // vertex k: where edges k-1 and k, each moved out by d, meet
        const int j = (k + 2) % 3;
        const float c = 1.0f + nx[j] * nx[k] + ny[j] * ny[k];
        float ox = (nx[j] + nx[k]), oy = (ny[j] + ny[k]);
        if (c < 1e-3f) { ox = oy = 0; } else { ox *= d / c; oy *= d / c; }
        const float ol = sqrtf(ox * ox + oy * oy);
        if (ol > 1.5f * d) { ox *= 1.5f * d / ol; oy *= 1.5f * d / ol; }   // a sharp corner: no spike past the outline
        px[k] = v[k].x + ox; py[k] = v[k].y + oy;
    }
    const HdVtx o[3] = {v[0], v[1], v[2]};
    const float inv = 1.0f / area;
    for (int k = 0; k < 3; k++) {              // the new corner's values: the triangle's own planes, carried on
        const float b0 = ((o[1].x - px[k]) * (o[2].y - py[k]) - (o[2].x - px[k]) * (o[1].y - py[k])) * inv;
        const float b1 = ((o[2].x - px[k]) * (o[0].y - py[k]) - (o[0].x - px[k]) * (o[2].y - py[k])) * inv;
        const float b2 = 1.0f - b0 - b1;
        auto I = [&](float HdVtx::*f) { return b0 * (o[0].*f) + b1 * (o[1].*f) + b2 * (o[2].*f); };
        v[k].x = px[k]; v[k].y = py[k];
        v[k].r = I(&HdVtx::r); v[k].g = I(&HdVtx::g); v[k].b = I(&HdVtx::b); v[k].a = I(&HdVtx::a);
        v[k].w = I(&HdVtx::w); v[k].uw = I(&HdVtx::uw); v[k].vw = I(&HdVtx::vw);
        // ... kept within the triangle's own range: carried on past a small sprite's edge, the texture would
        // reach the texels beside it in the game's texture (stray lines along bullet casings and HUD letters)
        auto keep = [&](float HdVtx::*f) {
            const float lo = std::min({o[0].*f, o[1].*f, o[2].*f}), hi = std::max({o[0].*f, o[1].*f, o[2].*f});
            v[k].*f = std::clamp(v[k].*f, lo, hi);
        };
        keep(&HdVtx::r); keep(&HdVtx::g); keep(&HdVtx::b); keep(&HdVtx::a);
        if (!persp) { keep(&HdVtx::uw); keep(&HdVtx::vw); }
        else if (v[k].w > 0 && o[0].w > 0 && o[1].w > 0 && o[2].w > 0) {
            float ulo = 1e30f, uhi = -1e30f, vlo = 1e30f, vhi = -1e30f;
            for (const HdVtx &q : o) { ulo = std::min(ulo, q.uw / q.w); uhi = std::max(uhi, q.uw / q.w); vlo = std::min(vlo, q.vw / q.w); vhi = std::max(vhi, q.vw / q.w); }
            v[k].uw = std::clamp(v[k].uw / v[k].w, ulo, uhi) * v[k].w;
            v[k].vw = std::clamp(v[k].vw / v[k].w, vlo, vhi) * v[k].w;
        } else { v[k] = o[k]; }
    }
    return true;
}

/* The texels a triangle may use. One that shows its picture from edge to edge (the game mirrors many pictures at a
   seam: the snake's skin, steps, walls) reaches half a texel past the last one, where the bilinear filter mixes in
   the picture's opposite edge: too thin to see at 320x240, a thin line of the wrong colour on a big screen. */
static void edge_range(const HdVtx v[3], const HdState &s, const GpuTex *tex, float e[4]) {
    e[0] = e[2] = -1e30f; e[1] = e[3] = 1e30f;
    if (!tex || !(s.flags & HDF_BILINEAR)) return;
    const bool persp = (s.flags & HDF_PERSP) != 0;
    if (persp && !(v[0].w > 0 && v[1].w > 0 && v[2].w > 0)) return;
    for (int k = 0; k < 2; k++) {
        const u32 mask = k ? s.vmask : s.umask, last = k ? s.vmax : s.umax;
        if (last < 2 || (mask == last && (k ? tex->join_v : tex->join_u))) continue;
        float lo = 1e30f, hi = -1e30f;
        for (int n = 0; n < 3; n++) {
            const float t = (k ? v[n].vw : v[n].uw) / (persp ? v[n].w : 1.0f);
            lo = std::min(lo, t); hi = std::max(hi, t);
        }
        const float size = (float)mask + 1.0f, at = floorf(((lo + hi) * 0.5f + 0.5f) / size) * size;
        if (lo < at - 1.05f || hi > at + (float)last + 1.05f) continue;      // it repeats across this surface
        e[2 * k] = at; e[2 * k + 1] = at + (float)last;
    }
}

GState gstate_of(const HdState &s, const HdTex *tex) {
    GState g = {};
    g.flags = s.flags; g.umask = s.umask; g.vmask = s.vmask; g.umax = s.umax; g.vmax = s.vmax;
    g.tab = s.tab; g.tconst2 = s.tconst2; g.tconst3 = s.tconst3;
    g.usergen = s.usergen; g.txtmult = s.txtmult; g.srcmult = s.srcmult; g.alu = s.alu; g.srcalpha = s.srcalpha;
    g.dstalpha = s.dstalpha; g.discard = s.discard; g.ssbdsb = s.ssbdsb; g.constin = s.constin;
    g.txtconst0 = s.txtconst0; g.txtconst1 = s.txtconst1; g.srcconst0 = s.srcconst0; g.srcconst1 = s.srcconst1;
    g.dstaconst = s.dstaconst; g.xwin = s.xwin; g.ywin = s.ywin; g.master = s.master; g.fbclip = s.fbclip;
    if (!tex) g.flags &= ~(u32)HDF_TEX;
    const bool blend_on = (s.usergen & 0x40) && !(s.master & 8);
    const bool reads_old = blend_on && (s.usergen & 0x20);
    g.dual = reads_old && ((s.srcmult >> 6) & 3) == 0;
    if (reads_old) {
        if (((s.txtmult >> 6) & 3) == 2) note_unsupported("texture path from the old pixel", s.txtmult);
        if (((s.srcmult >> 6) & 3) == 3) note_unsupported("source path = old alpha", s.srcmult);
        if (((s.txtmult >> 4) & 3) == 1 || ((s.srcmult >> 4) & 3) == 1) note_unsupported("old alpha as a factor", s.srcmult);
        if (((s.txtmult >> 4) & 3) == 3) note_unsupported("old colour as a factor", s.txtmult);
        if (g.dual && (s.alu & 0xff) != 0) note_unsupported("blend operation", s.alu);
        if (s.srcbase != s.dst) note_unsupported("blend source buffer", s.srcbase);
    }
    if (s.usergen & 0x10) note_unsupported("dither", s.usergen);
    return g;
}

/* Draw everything the game drew since the last time into the render targets. */
void flush(float sx, float sy) {
    if (!g_pending_full) return;
    g_pending_full = false;
    g_flushes++;
    const HdFrame &F = g_pending;
    if (F.tris.empty()) { return; }

    {   /* tests: RENIGHT_TE_PROBE=x,y,frame: the triangles over that pixel */
        static int px = -1, py = -1, pf = -1;
        static bool init;
        if (!init) { init = true; if (const char *e = getenv("RENIGHT_TE_PROBE")) sscanf(e, "%d,%d,%d", &px, &py, &pf); }
        if (px >= 0 && (int)gs_frame_count + 1 >= pf && (int)gs_frame_count <= pf + 1)
            for (size_t i = 0; i < F.tris.size(); i++) {
                const HdVtx *v = F.tris[i].v;
                const float X = px + 0.5f, Y = py + 0.5f;
                float ar = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[2].x - v[0].x) * (v[1].y - v[0].y);
                float w0 = ((v[1].x - X) * (v[2].y - Y) - (v[2].x - X) * (v[1].y - Y)) / ar;
                float w1 = ((v[2].x - X) * (v[0].y - Y) - (v[0].x - X) * (v[2].y - Y)) / ar;
                float w2 = 1 - w0 - w1;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                const HdState &s = F.states[F.tris[i].state];
                rt_log("[hd probe f%u shown %08x] tri %zu dst %08x z %08x ug %x zc %x sm %x flags %x tex %d w16 %x col %.3f %.3f %.3f %.3f\n",
                       gs_frame_count, g_shown, i, s.dst, s.zbuf, s.usergen, s.zcntl, s.srcmult, s.flags, s.tex,
                       (unsigned)(65536 * (w0 * v[0].w + w1 * v[1].w + w2 * v[2].w)), v[0].r, v[0].g, v[0].b, v[0].a);
                if (!(s.flags & HDF_TEX))
                    rt_log("    (%.2f %.2f w %g) (%.2f %.2f w %g) (%.2f %.2f w %g) win %x %x fbclip %x\n", v[0].x, v[0].y, v[0].w,
                           v[1].x, v[1].y, v[1].w, v[2].x, v[2].y, v[2].w, s.xwin, s.ywin, s.fbclip);
            }
    }
    static const bool no_far = getenv("RENIGHT_HD_NOFAR") != nullptr;
    g_gstates.resize(F.states.size());
    std::vector<const GpuTex *> gtex(F.states.size(), nullptr);   // (std::unordered_map: these stay put)
    std::vector<u8> fill(F.states.size(), 0), fine(F.states.size(), 0);
    for (size_t i = 0; i < F.states.size(); i++) {
        const HdState &s = F.states[i];
        const HdTex *tx = (s.flags & HDF_TEX) && s.tex >= 0 && s.tex < (s32)F.tex.size() ? F.tex[s.tex].get() : nullptr;
        g_gstates[i] = gstate_of(s, tx);
        gtex[i] = tx ? gpu_texture(*tx) : nullptr;
        if (gtex[i] && gtex[i]->avg_srv && !no_far) g_gstates[i].pad |= 1;
        if (gtex[i] && gtex[i]->holes && (s.discard & 4)) g_gstates[i].pad |= 2;
        fine[i] = gtex[i] && (!(s.flags & HDF_BILINEAR) || (gtex[i]->holes && (s.discard & 4)));
        fill[i] = !getenv_nogrow() && fill_ok(s, pipe_of(s, g_gstates[i].dual != 0), gtex[i]);
    }
    g_verts.resize(F.tris.size() * 3);
    static const bool no_edge = getenv("RENIGHT_HD_NOEDGE") != nullptr;   /* (tests) */
    for (size_t i = 0; i < F.tris.size(); i++) {
        const u32 st = F.tris[i].state;
        float e[4];
        edge_range(F.tris[i].v, F.states[st], no_edge ? nullptr : gtex[st], e);
        for (int k = 0; k < 3; k++) {
            const HdVtx &v = F.tris[i].v[k];
            g_verts[i * 3 + k] = GVtx{v.x, v.y, v.r, v.g, v.b, v.a, v.w, v.uw, v.vw, st, {e[0], e[1], e[2], e[3]}};
        }
    }
    // the grown copies (see grow_triangle) follow the triangles themselves
    g_fill_at.resize(F.tris.size() + 1);
    for (size_t i = 0; i < F.tris.size(); i++) {
        g_fill_at[i] = (u32)g_verts.size();
        const u32 st = F.tris[i].state;
        if (!fill[st]) continue;
        HdVtx v[3] = {F.tris[i].v[0], F.tris[i].v[1], F.tris[i].v[2]};
        if (!grow_triangle(v, true)) continue;
        float e[4];
        memcpy(e, g_verts[i * 3].e, sizeof e);      // (the same texels as the triangle itself)
        for (int k = 0; k < 3; k++) g_verts.push_back(GVtx{v[k].x, v[k].y, v[k].r, v[k].g, v[k].b, v[k].a, v[k].w, v[k].uw, v[k].vw, st, {e[0], e[1], e[2], e[3]}});
    }
    g_fill_at[F.tris.size()] = (u32)g_verts.size();

    // upload
    D3D11_MAPPED_SUBRESOURCE m;
    const size_t vbytes = g_verts.size() * sizeof(GVtx);
    if (vbytes > g_vb_cap) {
        release(g_vb);
        g_vb_cap = vbytes * 2;
        D3D11_BUFFER_DESC d = {(UINT)g_vb_cap, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0};
        if (FAILED(g_dev->CreateBuffer(&d, nullptr, &g_vb))) { g_vb_cap = 0; return; }
    }
    if (FAILED(g_ctx->Map(g_vb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, g_verts.data(), vbytes);
    g_ctx->Unmap(g_vb, 0);
    if (g_gstates.size() > g_sb_cap) {
        release(g_sb_srv); release(g_sb);
        g_sb_cap = g_gstates.size() * 2;
        D3D11_BUFFER_DESC d = {(UINT)(g_sb_cap * sizeof(GState)), D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE,
                               D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, sizeof(GState)};
        if (FAILED(g_dev->CreateBuffer(&d, nullptr, &g_sb))) { g_sb_cap = 0; return; }
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format = DXGI_FORMAT_UNKNOWN; sv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        sv.Buffer.FirstElement = 0; sv.Buffer.NumElements = (UINT)g_sb_cap;
        if (FAILED(g_dev->CreateShaderResourceView(g_sb, &sv, &g_sb_srv))) { release(g_sb); g_sb_cap = 0; return; }
    }
    if (FAILED(g_ctx->Map(g_sb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, g_gstates.data(), g_gstates.size() * sizeof(GState));
    g_ctx->Unmap(g_sb, 0);
    Consts c = {(float)g_gw, (float)g_gh, sx, sy, g_dbg, {}};
    if (SUCCEEDED(g_ctx->Map(g_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) { memcpy(m.pData, &c, sizeof c); g_ctx->Unmap(g_cb, 0); }

    // pipeline
    D3D11_VIEWPORT vp = {0, 0, (float)g_rt_w, (float)g_rt_h, 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->RSSetState(g_rs);
    g_ctx->IASetInputLayout(g_il);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    UINT stride = sizeof(GVtx), off = 0;
    g_ctx->IASetVertexBuffers(0, 1, &g_vb, &stride, &off);
    g_ctx->VSSetShader(g_vs, nullptr, 0);
    g_ctx->PSSetShader(g_ps, nullptr, 0);
    g_ctx->VSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->PSSetConstantBuffers(0, 1, &g_cb);
    g_ctx->PSSetShaderResources(0, 1, &g_sb_srv);

    // one draw per run of triangles that need the same targets, texture, blend and depth settings
    u32 cur_dst = ~0u, cur_z = ~0u;
    ID3D11ShaderResourceView *cur_tex = nullptr;
    ID3D11SamplerState *cur_samp = nullptr;
    bool cur_fine = false;
    ID3D11BlendState *cur_bs = nullptr;
    ID3D11DepthStencilState *cur_ds = nullptr;
    size_t i = 0;
    const size_t n = F.tris.size();
    while (i < n) {
        const HdState &s = F.states[F.tris[i].state];
        // the pipeline this state needs
        const bool dual = g_gstates[F.tris[i].state].dual != 0;
        const Pipe pp = pipe_of(s, dual);
        const bool zon = pp.zon;
        const u32 func = pp.func, mask = pp.mask;
        ID3D11BlendState *bs = blend_state(mask, dual);
        ID3D11DepthStencilState *ds = depth_state(zon, func, pp.zwrite);
        const GpuTex *gt = gtex[F.tris[i].state];
        ID3D11ShaderResourceView *tsrv = gt ? gt->srv : g_notex_srv;
        ID3D11SamplerState *samp = g_samp_far[(s.umask == s.umax ? 1 : 0) | (s.vmask == s.vmax ? 2 : 0)];
        const u32 zaddr = zon ? s.zbuf : 0;
        // how far the same pipeline goes
        size_t j = i + 1;
        for (u32 last = F.tris[i].state; j < n; j++) {
            const u32 st = F.tris[j].state;
            if (st == last) continue;
            const HdState &o = F.states[st];
            if (o.dst != s.dst || o.zbuf != s.zbuf || o.tex != s.tex || o.master != s.master || o.usergen != s.usergen ||
                o.supergen != s.supergen || o.zcntl != s.zcntl || o.flags != s.flags || g_gstates[st].dual != (u32)dual ||
                o.umask != s.umask || o.vmask != s.vmask || fill[st] != fill[F.tris[i].state] || fine[st] != fine[F.tris[i].state] ||
                pipe_of(o, dual).func != func) break;
            last = st;
        }
        if (!bs || !ds) { note_unsupported(!bs ? "blend state failed" : "depth state failed", !bs ? mask : func); i = j; continue; }
        if (s.dst != cur_dst || zaddr != cur_z) {
            Target *t = target_for(s.dst, true);
            if (!t) { i = j; continue; }
            ID3D11DepthStencilView *dsv = zaddr ? depth_for(zaddr) : (g_depths.empty() ? nullptr : g_depths[0].dsv);
            if (zon && !dsv) { note_unsupported("no depth buffer", zaddr); i = j; continue; }
            g_ctx->OMSetRenderTargets(1, &t->rtv, dsv);
            t->drawn = true;
            if (zaddr) t->zaddr = zaddr;
            cur_dst = s.dst; cur_z = zaddr;
        }
        if (bs != cur_bs) { g_ctx->OMSetBlendState(bs, nullptr, 0xffffffff); cur_bs = bs; }
        if (ds != cur_ds) { g_ctx->OMSetDepthStencilState(ds, 0); cur_ds = ds; }
        if (tsrv != cur_tex) {
            ID3D11ShaderResourceView *both[2] = {tsrv, gt ? gt->avg_srv : nullptr};
            g_ctx->PSSetShaderResources(1, 2, both);
            cur_tex = tsrv;
        }
        if ((fine[F.tris[i].state] != 0) != cur_fine) { cur_fine = !cur_fine; g_ctx->PSSetShader(cur_fine ? g_ps_fine : g_ps, nullptr, 0); }
        if (samp != cur_samp) { g_ctx->PSSetSamplers(0, 1, &samp); cur_samp = samp; }
        if (g_fill_at[j] > g_fill_at[i]) {      // the grown copies, behind everything
            D3D11_VIEWPORT back = vp;
            back.MaxDepth = FILL_DEPTH;
            g_ctx->RSSetViewports(1, &back);
            g_ctx->Draw((UINT)(g_fill_at[j] - g_fill_at[i]), (UINT)g_fill_at[i]);
            g_ctx->RSSetViewports(1, &vp);
        }
        g_ctx->Draw((UINT)((j - i) * 3), (UINT)(i * 3));
        i = j;
    }
    ID3D11ShaderResourceView *none[3] = {nullptr, nullptr, nullptr};
    g_ctx->PSSetShaderResources(0, 3, none);
    g_ctx->OMSetRenderTargets(0, nullptr, nullptr);

    // textures not used for a while are dropped
    if (g_flushes % 300 == 0)
        for (auto it = g_texs.begin(); it != g_texs.end();) {
            if (g_flushes - it->second.used > 600) { tex_release(it->second); it = g_texs.erase(it); }
            else ++it;
        }
}

/* ---- menu art (hd_te_capture) ---- */
u32 g_pending_frame;                                    // the game's frame number of g_pending
u32 g_cap_frame = ~0u;
void (*g_cap_done)(const u32 *, int, int);

template <class T> T *staging_copy(ID3D11Resource *from, int w, int h, DXGI_FORMAT fmt, D3D11_MAPPED_SUBRESOURCE &m, ID3D11Texture2D *&tex) {
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1; d.Format = fmt;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &tex))) return nullptr;
    g_ctx->CopyResource(tex, from);
    if (FAILED(g_ctx->Map(tex, 0, D3D11_MAP_READ, 0, &m))) { release(tex); return nullptr; }
    return (T *)m.pData;
}

void capture() {
    void (*done)(const u32 *, int, int) = g_cap_done;
    g_cap_done = nullptr;
    const int S = 8;
    std::vector<u32> out;
    int ow = 0, oh = 0;
    if (ensure_size((int)g_gw * S, (int)g_gh * S, 1)) {
        g_pending_full = true;
        g_no_fill = true;
        flush((float)S, (float)S);
        g_no_fill = false;
        Target *t = target_for(g_shown, false);
        Depth *z = nullptr;
        if (t) for (Depth &d : g_depths) if (d.addr == t->zaddr) z = &d;
        ID3D11Texture2D *ct = nullptr, *zt = nullptr;
        D3D11_MAPPED_SUBRESOURCE cm = {}, zm = {};
        const u8 *col = t && t->drawn && z ? staging_copy<const u8>(t->ms, g_rt_w, g_rt_h, DXGI_FORMAT_R8G8B8A8_UNORM, cm, ct) : nullptr;
        const u8 *dep = col ? staging_copy<const u8>(z->tex, g_rt_w, g_rt_h, DXGI_FORMAT_D32_FLOAT, zm, zt) : nullptr;
        if (col && dep) {
            const int W = g_rt_w, H = g_rt_h;
            auto zbits = [&](int x, int y) { u32 v; memcpy(&v, dep + (size_t)y * zm.RowPitch + (size_t)x * 4, 4); return v; };
            // the background: the depth most of the picture has
            std::unordered_map<u32, u32> count;
            for (int y = 0; y < H; y += 7) for (int x = 0; x < W; x += 7) count[zbits(x, y)]++;
            u32 bg = 0, best = 0;
            for (auto &kv : count) if (kv.second > best) { best = kv.second; bg = kv.first; }
            ow = W / 2; oh = (int)((u64)H * 226 / 240) / 2;   // (the game's CREDIT(S) line below row 226 has depth too)
            out.assign((size_t)ow * oh, 0);
            int x0 = ow, y0 = oh, x1 = -1, y1 = -1;
            for (int y = 0; y < oh; y++)
                for (int x = 0; x < ow; x++) {
                    u32 n = 0, r = 0, g = 0, b = 0;
                    for (int k = 0; k < 4; k++) {
                        const int sx = x * 2 + (k & 1), sy = y * 2 + (k >> 1);
                        if (zbits(sx, sy) == bg) continue;
                        const u8 *c = col + (size_t)sy * cm.RowPitch + (size_t)sx * 4;
                        n++; r += c[0]; g += c[1]; b += c[2];
                    }
                    if (!n) continue;
                    out[(size_t)y * ow + x] = (n * 255 / 4) << 24 | (r / n) << 16 | (g / n) << 8 | (b / n);
                    x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
                }
            if (x1 >= x0 + 16 && y1 >= y0 + 16) {   // cropped to the figures, with a little room
                x0 = std::max(0, x0 - 4); y0 = std::max(0, y0 - 4); x1 = std::min(ow - 1, x1 + 4); y1 = std::min(oh - 1, y1 + 4);
                std::vector<u32> crop((size_t)(x1 - x0 + 1) * (y1 - y0 + 1));
                for (int y = y0; y <= y1; y++)
                    memcpy(&crop[(size_t)(y - y0) * (x1 - x0 + 1)], &out[(size_t)y * ow + x0], (size_t)(x1 - x0 + 1) * 4);
                out.swap(crop); ow = x1 - x0 + 1; oh = y1 - y0 + 1;
            } else { out.clear(); ow = oh = 0; }
        }
        if (ct) { g_ctx->Unmap(ct, 0); release(ct); }
        if (zt) { g_ctx->Unmap(zt, 0); release(zt); }
        g_pending_full = true;   // and once more at the window's size
    }
    rt_log("[hd] menu art from frame %u: %dx%d\n", g_pending_frame, ow, oh);
    done(out.empty() ? nullptr : out.data(), ow, oh);
}

bool hd_draw_frame(ID3D11RenderTargetView *target, int vx, int vy, int vw, int vh) {
    if (!init_once()) return false;
    if (g_gw == 0 || g_gh == 0) return false;
    if (g_cap_done && g_pending_full && g_pending_frame >= g_cap_frame) capture();

    // size: Auto = the picture area of the window (stepping down if the graphics card can't keep up),
    // presets = a whole multiple of the arcade's own picture, Low = the arcade's own picture
    static int scale_limit = 8;
    int q = fe_setting_quality_scale();
    if (q > scale_limit) q = scale_limit;
    const bool automatic = q == 0;
    if (automatic) auto_step_tick();
    else g_auto_step = 0;
    const int samples = automatic ? k_auto_steps[g_auto_step].samples : (q == 1 ? 1 : 4);
    int rw, rh;
    for (;;) {
        if (automatic) {
            const float size = k_auto_steps[g_auto_step].size;
            rh = std::max((int)g_gh, (int)(vh * size + 0.5f));
            rw = (int)((float)vw * rh / vh + 0.5f);
        } else {
            rw = (int)g_gw * q;
            rh = (int)g_gh * q;
        }
        if (rw < 64 || rh < 64) return false;
        if (ensure_size(rw, rh, samples)) break;
        if (automatic && g_auto_step + 1 < k_auto_count) { auto_step_down("not enough video memory"); continue; }
        if (q <= 2) return false;
        q = q > 4 ? q - 2 : q - 1;
        scale_limit = q;
        rt_log("[hd] not enough video memory for that quality; using %dx\n", q);
    }

    timers_collect();
    GpuTimer *timer = timer_begin();
    flush((float)g_rt_w / g_gw, (float)g_rt_h / g_gh);

    Target *t = target_for(g_shown, false);
    if (!t || !t->drawn) { timer_end(timer); return false; }    // nothing drawn at this size yet: the normal picture
    if (g_rt_samples > 1) g_ctx->ResolveSubresource(t->res, 0, t->ms, 0, DXGI_FORMAT_R8G8B8A8_UNORM);
    else g_ctx->CopyResource(t->res, t->ms);

    // the sights, at the arcade's resolution
    if (!g_over || g_over_w != (int)g_gw || g_over_h != (int)g_gh) {
        release(g_over_srv); release(g_over);
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = g_gw; d.Height = g_gh; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_DYNAMIC; d.BindFlags = D3D11_BIND_SHADER_RESOURCE; d.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &g_over)) || FAILED(g_dev->CreateShaderResourceView(g_over, nullptr, &g_over_srv))) {
            release(g_over); timer_end(timer); return false;
        }
        g_over_w = (int)g_gw; g_over_h = (int)g_gh;
        g_overlay_changed = true;
    }
    if (g_overlay_changed && g_overlay.size() == (size_t)g_gw * g_gh) {
        D3D11_MAPPED_SUBRESOURCE m;
        if (SUCCEEDED(g_ctx->Map(g_over, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
            for (u32 y = 0; y < g_gh; y++) {
                u32 *row = (u32 *)((u8 *)m.pData + (size_t)y * m.RowPitch);
                for (u32 x = 0; x < g_gw; x++) {
                    const u32 p = g_overlay[(size_t)y * g_gw + x];
                    row[x] = p == 0xFF000000u ? 0 : (p | 0xFF000000u);
                }
            }
            g_ctx->Unmap(g_over, 0);
        }
        g_overlay_changed = false;
    }

    // into the picture area of the window
    D3D11_VIEWPORT vp = {(float)vx, (float)vy, (float)vw, (float)vh, 0, 1};
    g_ctx->RSSetViewports(1, &vp);
    g_ctx->RSSetState(g_rs);
    g_ctx->OMSetRenderTargets(1, &target, nullptr);
    g_ctx->OMSetDepthStencilState(depth_state(false, 0, false), 0);
    g_ctx->OMSetBlendState(blend_state(15, false), nullptr, 0xffffffff);
    g_ctx->IASetInputLayout(nullptr);
    g_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    g_ctx->VSSetShader(g_vsc, nullptr, 0);
    g_ctx->PSSetShader(g_psc, nullptr, 0);
    ID3D11ShaderResourceView *srvs[2] = {t->srv, g_over_srv};
    g_ctx->PSSetShaderResources(0, 2, srvs);
    ID3D11SamplerState *samps[2] = {g_samp_linear, g_samp_point};
    g_ctx->PSSetSamplers(0, 2, samps);
    g_ctx->Draw(3, 0);
    ID3D11ShaderResourceView *none[2] = {nullptr, nullptr};
    g_ctx->PSSetShaderResources(0, 2, none);
    timer_end(timer);
    fe_perf_note_hd(g_rt_w, g_rt_h, g_rt_samples, g_last_gpu_ms);
    return true;
}

bool g_hd_drew = false;
bool g_keep_cpu_env = false, g_keep_cpu = false;
bool hd_draw(ID3D11RenderTargetView *target, int vx, int vy, int vw, int vh) {
    g_hd_drew = hd_draw_frame(target, vx, vy, vw, vh);
    // the software renderer can rest while the graphics card draws (unless something needs its picture)
    if (g_hd_drew && !g_keep_cpu && !te_fb_texture_seen) te_software = false;
    return g_hd_drew;
}

} // namespace

bool hd_te_drew_last_frame() { return g_hd_drew; }

void hd_te_install() {
    const char *e = getenv("RENIGHT_HD");
    if (e && *e == '0') { rt_log("[hd] graphics-card renderer off (RENIGHT_HD=0)\n"); return; }
    g_keep_cpu_env = getenv("RENIGHT_HD_CPU") != nullptr;
    te_hd_recording = true;
    fe_set_hd_draw(hd_draw);
}

void hd_te_capture(u32 frame, void (*done)(const u32 *argb, int w, int h)) {
    g_cap_frame = frame; g_cap_done = done;
}

void hd_te_frame(u32 shown_buf, u32 w, u32 h, const u32 *overlay, bool need_cpu, u32 frame) {
    if (!te_hd_recording) return;
    g_pending_frame = frame;
    // a frame that was never drawn (window hidden, Original graphics) is dropped: the game draws everything
    // again each frame
    te_hd_take(g_pending);
    g_pending_full = true;
    g_shown = shown_buf; g_gw = w; g_gh = h;
    if (overlay) {
        const size_t n = (size_t)w * h;
        if (g_overlay.size() != n || memcmp(g_overlay.data(), overlay, n * 4) != 0) {
            g_overlay.assign(overlay, overlay + n);
            g_overlay_changed = true;
        }
    }
    g_hd_drew = false;
    // until the graphics card has shown this frame, the next one is drawn by the CPU too
    te_software = true;
    g_keep_cpu = g_keep_cpu_env || need_cpu;
}
