/* ReNight: the graphics OS calls (gstate: Triangle Engine command lists, graphics: views).
 * Command lists are drawn by te.cpp when the game sends them (GS_SendList).
 * GState as the game uses it: +8 is the write pointer into the current command list. */
#include "rt.h"
#include "te.h"
#include <cstdio>
#include <cstring>
#include "rtstate.h"

#define HLE(name) extern "C" void HLE_##name(ppc_ctx *c)
void hle_stub(ppc_ctx *c, const char *name);

enum : u32 { IT_BITMAP = 0x201, IT_VIEW = 0x202 };

struct GS {
    u32 guest = 0;
    u32 lists[2] = {0, 0};
    u32 list_size = 0;
    int cur = 0;
    u32 vid_signal = 0;
    GThread *owner = nullptr;
    u32 dest = 0, zbuf = 0;
    u32 frames = 0;
    u32 longest = 0;                /* the longest list so far (bytes) */
};
static std::map<u32, GS *> gstates;
static std::map<u32, u32> bmp_bpp;   /* bitmap item -> bytes per pixel */
u32 gs_frame_count;   /* frames shown so far (for debug logs) */
static GS *gs_of(u32 g) { auto f = gstates.find(g); return f == gstates.end() ? nullptr : f->second; }

/* Room in each list. The game asks for 71,000 bytes and, on the board, a full list is sent to the Triangle Engine
   and the next buffer carries on. Busy scenes go over that (three players and a few enemies). Here the list just
   gets more room and stays in one piece, because the game writes back into it: at the start of a frame it leaves
   a gap for its background quad and fills it in near the end. ReNight used to copy a full list aside and start
   again at the same address, so that late write landed on top of new commands: everything after it was lost, and
   the score display and some of the enemies blinked off for a frame, several times a second.
   (It also writes a batch of commands before checking for a full list: the stage after GAME OVER once ran past 4 KB
   of slack into the screen bitmap's record and crashed.) */
static const u32 LIST_ROOM = 2u << 20, LIST_SLACK = 256 * 1024;
static u32 gs_full_cb;   /* guest address of gs_list_full */
static void gs_start_list(GS *g) {
    u32 base = g->lists[g->cur];
    W32(g->guest + 0, gs_full_cb);   /* GState +0: called (r3 = GState) when the list is full; Mercury uses it */
    W32(g->guest + 4, base + g->list_size);
    W32(g->guest + 8, base);
}

static void te_dest(GS *g);
/* the list is full: let it go on to the end of its room (4 KB is kept back for the batch being written) */
static void gs_more_room(GS *g) {
    const u32 base = g->lists[g->cur], used = R32(g->guest + 8) - base;
    TRACE("[gs list %08x: %u bytes used, more room]\n", base, used);
    if (used < LIST_ROOM - 4096) { W32(g->guest + 4, base + LIST_ROOM); return; }
    /* (2 MB of commands in one frame: nothing in the game comes near it. Draw them now and start again.) */
    static bool told;
    if (!told) { told = true; rt_log("[gfx: a command list used all its room (%u bytes); drawn early]\n", used); }
    te_dest(g);
    te_run(base, base + used);
    gs_start_list(g);
}
static void gs_list_full(ppc_ctx *c) { GS *g = gs_of(c->r[3]); if (g) gs_more_room(g); c->r[3] = 0; }

HLE(GS_Create) {
    if (!gs_full_cb) gs_full_cb = rt_host_func(gs_list_full);
    GS *g = new GS;
    g->guest = mem_alloc(256);
    g->owner = cur_thread;
    gstates[g->guest] = g;
    rt_log("[GS_Create = %08x]\n", g->guest);
    RET(g->guest);
}
HLE(GS_AllocLists) {
    /* GS_AllocLists(gs, count, sizeBytes) */
    GS *g = gs_of(ARG(0));
    if (!g) { RET(-1); return; }
    g->list_size = ARG(2);
    for (int k = 0; k < 2; k++) g->lists[k] = mem_alloc(LIST_ROOM + LIST_SLACK);
    gs_start_list(g);
    rt_log("[GS_AllocLists(%u, %u bytes)]\n", ARG(1), ARG(2));
    RET(0);
}
HLE(GS_AllocBitmaps) {
    /* GS_AllocBitmaps(Item *bitmaps, xres, yres, bmType, numFrameBufs, useZ) */
    u32 out = ARG(0), w = ARG(1), h = ARG(2), type = ARG(3), n = ARG(4), z = ARG(5);
    /* Portfolio bitmap types: 1 = 16-bit, 2 = 32-bit (the blender reads the screen back as 32-bit); z is 16-bit */
    u32 bpp = type == 2 ? 4 : 2;
    for (u32 k = 0; k < n + (z ? 1 : 0); k++) {
        Item *it = item_new(IT_BITMAP, k < n ? "framebuffer" : "zbuffer", 128);
        u32 buf = mem_alloc(w * h * (k < n ? bpp : 2), 4096);
        bmp_bpp[it->id] = k < n ? bpp : 2;
        W32(it->guest + 36, w); W32(it->guest + 40, h);
        W32(it->guest + 76, buf);
        W32(out + 4 * k, it->id);
    }
    rt_log("[GS_AllocBitmaps %ux%u type %u, %u buffers, z %u]\n", w, h, type, n, z);
    RET(0);
}
HLE(GS_SetDestBuffer) { GS *g = gs_of(ARG(0)); TRACE("GS_SetDestBuffer(%x)\n", ARG(1)); if (g) g->dest = ARG(1); RET(0); }
HLE(GS_GetDestBuffer) { GS *g = gs_of(ARG(0)); RET(g ? g->dest : 0); }
HLE(GS_SetZBuffer) { GS *g = gs_of(ARG(0)); TRACE("GS_SetZBuffer(%x)\n", ARG(1)); if (g) g->zbuf = ARG(1); RET(0); }
HLE(GS_SetVidSignal) { GS *g = gs_of(ARG(0)); if (g) { g->vid_signal = ARG(1); g->owner = cur_thread; } RET(0); }
HLE(GS_SetView) { RET(0); }
HLE(GS_IsLowLatency) { RET(0); }
HLE(GS_GetCurListStart) { GS *g = gs_of(ARG(0)); RET(g ? g->lists[g->cur] : 0); }

static bool bitmap_info(u32 id, u32 &buf, u32 &w, u32 &h) {
    Item *it = item_get(id);
    if (!it || it->type != IT_BITMAP) return false;
    buf = R32(it->guest + 76); w = R32(it->guest + 36); h = R32(it->guest + 40);
    return true;
}
static void te_dest(GS *g) {
    u32 buf, w, h, zb = 0, zw, zh;
    if (!bitmap_info(g->dest, buf, w, h)) return;
    if (!bitmap_info(g->zbuf, zb, zw, zh)) zb = 0;
    te_set_dest(buf, w, h, bmp_bpp[g->dest] == 4, zb);
}

HLE(GS_Reserve) {
    /* GS_Reserve(gs, words): make sure this many words fit */
    GS *g = gs_of(ARG(0));
    if (g && R32(g->guest + 8) + ARG(1) * 4 > R32(g->guest + 4)) gs_more_room(g);
    RET(0);
}
extern bool te_dump;
static void gs_submit(GS *g) {
    static int dump_at = getenv("RENIGHT_TEDUMP") ? atoi(getenv("RENIGHT_TEDUMP")) : -1;
    te_dump = (int)g->frames == dump_at;
    const u32 base = g->lists[g->cur], end = R32(g->guest + 8);
    TRACE("[gs_submit list %08x-%08x dest %x, by %s at %.5f]\n", base, end, g->dest, cur_thread->name.c_str(), rt_time());
    if (end - base > g->longest) g->longest = end - base;
    te_dest(g);
    te_run(base, end);
    g->cur ^= 1;
    gs_start_list(g);
}
HLE(GS_SendList) { TRACE("GS_SendList from %08x\n", c->lr); GS *g = gs_of(ARG(0)); if (g) gs_submit(g); RET(0); }
HLE(GS_SendIO) { TRACE("GS_SendIO(%x,%x) from %08x\n", ARG(1), ARG(2), c->lr); GS *g = gs_of(ARG(0)); if (g) gs_submit(g); RET(0); }
HLE(GS_BeginFrame) { TRACE("GS_BeginFrame\n"); RET(0); }
HLE(GS_EndFrame) {
    TRACE("GS_EndFrame from %08x by %s at %.5f\n", c->lr, cur_thread->name.c_str(), rt_time());
    GS *g = gs_of(ARG(0));
    if (g) {
        g->frames++;
        gs_frame_count = g->frames;
        if (g->frames % 300 == 1) {
            u32 t, px, ld, bad; te_stats(t, px, ld, bad);
            te_state_write();
            rt_log("[frame %u: %u triangles, %u pixels, %u texture loads, %u unknown commands so far, longest list %u bytes]\n", g->frames, t, px, ld, bad, g->longest);
        }
        u32 buf, w, h;
        {   /* (diagnostics: the screen bitmaps' records must keep their size; log the first time one doesn't) */
            static bool told;
            if (!told && bitmap_info(g->dest, buf, w, h) && (w != 320 || h != 240)) {
                told = true;
                Item *it = item_get(g->dest);
                rt_log("[gfx: bitmap %x's record at %08x changed: %ux%u at %08x (frame %u)]\n", g->dest, it ? it->guest : 0, w, h, buf, g->frames);
            }
        }
        if (bitmap_info(g->dest, buf, w, h)) display_frame(buf, w, h, bmp_bpp[g->dest] == 4);
        /* the display signal is sent when the frame has been shown */
        if (g->vid_signal && g->owner) thread_send_signal(g->owner, g->vid_signal);
    }
    RET(0);
}
HLE(AddViewToViewList) { RET(0); }

/* online play's memory comparison leaves the screen and z buffers out (what's drawn there depends on the
   renderer, and frames played again after a rollback aren't drawn) */
void gfx_bitmaps(std::vector<std::pair<u32, u32>> &out) {
    out.clear();
    for (auto &kv : bmp_bpp) {
        u32 buf, w, h;
        if (bitmap_info(kv.first, buf, w, h)) out.push_back({buf, w * h * kv.second});
    }
}

/* Triangle Engine read/write pointers (kernel calls used by gstate's list chaining) */
HLE(GetTEReadPointer) { RET(0); }
HLE(SetTEWritePointer) { RET(0); }

/* CreateItemVA(type, tags...) and CreateItem(type, tags): audio items go to audio.cpp */
bool audio_create_item(ppc_ctx *c, u32 type, u32 tags, u32 &id);
HLE(CreateItemVA) {
    u32 type = ARG(0);
    /* the tag pairs follow in r4..r10, then on the caller's stack: lay them out as a TagArg array */
    static u32 scratch;
    if (!scratch) scratch = mem_alloc(1024);
    int k = 0;
    for (int r = 4; r <= 10; r++) W32(scratch + 4 * k++, c->r[r]);
    for (u32 a = c->r[1] + 8; k < 254; a += 4) W32(scratch + 4 * k++, R32(a));
    u32 id;
    if (audio_create_item(c, type, scratch, id)) { RET(id); return; }
    Item *it = item_new(type, type == IT_VIEW ? "view" : "item", 128);
    rt_log("[CreateItemVA(%x) = %x, from %08x]\n", type, it->id, c->lr);
    RET(it->id);
}
HLE(CreateItem) {
    u32 type = ARG(0), id;
    if (audio_create_item(c, type, ARG(1), id)) { RET(id); return; }
    Item *it = item_new(type, "item", 128);
    rt_log("[CreateItem(%x) = %x, from %08x]\n", type, it->id, c->lr);
    RET(it->id);
}
