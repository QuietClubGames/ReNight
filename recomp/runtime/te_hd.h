/* ReNight: what the software Triangle Engine (te.cpp) records for the graphics-card renderer (hd_te.cpp).
 *
 * Every triangle the game draws is kept with the TE settings in force for it (one HdState per run of triangles
 * that share them) and its texture already turned into colours (HdTex: exactly the texels get_texel() would
 * fetch). hd_te.cpp then draws the same triangles at the screen's resolution following the same rules. */
#pragma once
#include "ppc_ctx.h"
#include <memory>
#include <vector>

struct HdVtx { float x, y, r, g, b, a, w, uw, vw; };

/* a texture as the TE would sample it: w x h texels, each r | ssb << 8, g, b, a (16 bits each) */
struct HdTex {
    u64 key = 0;
    int w = 0, h = 0;
    std::vector<u16> texels;   /* 4 per texel */
};

/* Flags in HdState::flags */
enum : u32 {
    HDF_SHADE = 1,        /* the triangle has colours (vertex flag) */
    HDF_DO_SHADE = 2,     /* shading on (GC master bit 2 clear) */
    HDF_TEX = 4,          /* textured */
    HDF_PERSP = 8,        /* texture coordinates divided by w */
    HDF_BILINEAR = 16,    /* bilinear texture filter */
};

struct HdState {
    u32 dst, zbuf, srcbase;                 /* frame buffer, z buffer and blend source addresses */
    u32 flags;
    s32 tex;                                /* index into HdFrame::tex, -1 = none */
    u32 umask, vmask, umax, vmax;           /* texel addressing (umax/vmax already masked) */
    u32 tab, tconst2, tconst3;              /* texture blend */
    u32 master, usergen, supergen, txtmult, srcmult, alu, srcalpha, dstalpha, discard, zcntl, ssbdsb;
    u32 constin, txtconst0, txtconst1, srcconst0, srcconst1, dstaconst;
    u32 fbclip, xwin, ywin;
    bool operator==(const HdState &o) const { return memcmp(this, &o, sizeof *this) == 0; }
};

struct HdTri { HdVtx v[3]; u32 state; };

/* everything drawn since the last frame was shown */
struct HdFrame {
    std::vector<HdTri> tris;
    std::vector<HdState> states;
    std::vector<std::shared_ptr<const HdTex>> tex;
    void clear() { tris.clear(); states.clear(); tex.clear(); }
};

/* te.cpp: hands over what was recorded since the last call (and starts a new list) */
void te_hd_take(HdFrame &out);
extern bool te_hd_recording;    /* hd_te.cpp: on while the graphics-card renderer is in use */
/* te.cpp: false = don't draw with the CPU at all (the graphics card draws every frame) */
extern bool te_software;
/* te.cpp: the game made a texture from one of its frame buffers (then the CPU keeps drawing every frame) */
extern bool te_fb_texture_seen;

/* hd_te.cpp */
void hd_te_install();                       /* hooks into the front end's presenter */
/* before each frame is shown: which buffer is on screen, ReNight's sights to draw over it (w x h, 0xFF000000 =
   nothing) and whether the CPU's own picture is wanted too (frame dumps) */
void hd_te_frame(u32 shown_buf, u32 w, u32 h, const u32 *overlay, bool need_cpu, u32 frame);
/* menu art (menu_art.cpp): when the game's frame `frame` (or a later one) is drawn, it is drawn again at 8 times
   the arcade's size without anti-aliasing, and `done` gets the figures in it cut out: what the game drew with
   depth (anything at the depth most of the picture has is background), halved in size so the edges are
   smooth, 0xAARRGGBB not premultiplied, cropped to the figures. (nullptr, 0, 0) if that fails. */
void hd_te_capture(u32 frame, void (*done)(const u32 *argb, int w, int h));
bool hd_te_drew_last_frame();
