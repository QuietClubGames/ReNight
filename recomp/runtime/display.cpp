/* ReNight: the game's frames and the players' controls, through the shared PC front end (frontend/, from
 * ReBusters 2nd: window, Direct3D 11, the pause menu, settings, keyboard, controllers through SDL, mice and
 * light guns). Also a PNG writer for frame dumps (RENIGHT_SHOTS=n saves every n-th frame to work/shots/).
 *
 * Guns: each player's gun is a mouse or light gun (frontend/fe_mice.cpp gives them out by first trigger pull),
 * or the direction controls / a stick moving a sight. Shooting at the edge of the picture or outside it is an
 * off-screen shot, which is how the game reloads (as on the cabinet). The reload button sends an off-screen
 * shot for you. Evil Night draws no sight of its own, so ReNight draws one for every player not aiming with a
 * light gun.
 *
 * RENIGHT_AUTOPLAY="frame+len:what,..." presses things by frame number for unattended tests;
 * what = coin1 coin2 start1 start2 trig1 reload1 sw1 test service, or gun1=x;y (screen pixels, 320x240), or
 * play1 (player 1 plays by itself: sweeps the screen shooting, reloads, and presses Start now and then).
 * RENIGHT_SHOTDIR=folder: where the test pictures go (work/shots). RENIGHT_FAST=1: a repeatable run with a window
 * isn't held to real time. */
#include "rt.h"
#include "te.h"
#include "netplay.h"
void te_hd_reset();   /* te.cpp: forget what was recorded for the graphics card */
#include "te_hd.h"
#include "arena.h"
#include "hw.h"
#include "product.h"
#include "frontend/frontend.h"
#include <windows.h>
#include <cstdio>
#include <cmath>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

static int shot_every;
static std::string shot_dir = "work/shots";
static u32 shot_lo = 0, shot_hi = 0xFFFFFFFFu;   /* (RENIGHT_SHOTS="n@from-to") */
static u32 frame_no __attribute__((section(".rtbss")));   /* (in save states: online play and the tests count frames from it) */
static bool headless;
u32 g_title_shot;   /* --make-title-picture: the first frame looked at (rt_main.cpp) */
bool g_title_exact; /* ... and that frame is saved as it is (RENIGHT_TITLE_FRAME, for tests) */

uint32_t hw_frame_number(void) { return frame_no; }

struct Scripted { u32 from, len; std::string what; int x, y; };
static std::vector<Scripted> script;
static void script_load() {
    const char *s = getenv("RENIGHT_AUTOPLAY");
    if (!s) return;
    std::string all = s;
    size_t pos = 0;
    while (pos < all.size()) {
        size_t e = all.find(',', pos); if (e == std::string::npos) e = all.size();
        std::string item = all.substr(pos, e - pos); pos = e + 1;
        Scripted sc{0, 1, "", 0, 0};
        size_t colon = item.find(':'); if (colon == std::string::npos) continue;
        sscanf(item.c_str(), "%u+%u", &sc.from, &sc.len);
        sc.what = item.substr(colon + 1);
        if (sc.what.size() > 4 && sc.what.rfind("gun", 0) == 0 && sc.what[4] == '=') {   /* gun1= gun2= gun3= */
            sscanf(sc.what.c_str() + 5, "%d;%d", &sc.x, &sc.y); sc.what.resize(4);
        }
        script.push_back(sc);
    }
}

/* ---- the players' guns ---- */
enum { UP, DOWN, LEFT, RIGHT, B1, B2, B3, B4, START, COIN, NBTN };   /* fe_read_host's order; B1 trigger, B2 reload, B3 switch */
struct Aim {
    float x = 0.5f, y = 0.5f;          /* 0..1 across / down the picture; outside = off the screen */
    bool by_pad = false;               /* the direction controls / a stick moved it last */
    bool pointing = false;             /* a light gun points it */
    bool seen = false, trigger = false, sw = false, cross = false;
    bool used = false;                 /* this player has aimed at all (only then is a sight drawn) */
    float hold_keys = 0, hold_stick = 0;
};
static Aim aim[3];
static bool start_btn[3], coin_btn[3], service_btn, test_btn;
static u32 reload_at[3] = {~0u, ~0u, ~0u};
static bool reload_prev[3];

/* the direction controls and sticks move a sight (as ReBusters 2nd: small pushes fine, full tilt fast) */
static void step_aim(Aim &a, float kdx, float kdy, float sx, float sy, float stick_pct) {
    const float dt = 1.0f / (float)ARCADE_HZ, AIM_SPEED = 1.1f, STICK_SPEED = 1.25f, STICK_BOOST = 1.5f, STICK_RAMP = 0.5f;
    const float KEY_START = 0.6f, KEY_TOP = 1.25f, KEY_RAMP = 0.4f;
    if (kdx != 0 || kdy != 0) {
        float k = std::min(1.0f, a.hold_keys / KEY_RAMP);
        const float sp = AIM_SPEED * (KEY_START + (KEY_TOP - KEY_START) * k) * dt;
        a.x += kdx * sp; a.y += kdy * sp;
        a.hold_keys += dt;
    } else a.hold_keys = 0;
    const float m = sqrtf(sx * sx + sy * sy);
    if (m > 0) {
        if (m > 0.95f) a.hold_stick += dt; else a.hold_stick = 0;
        float k = std::min(1.0f, a.hold_stick / STICK_RAMP);
        const float sp = STICK_SPEED * stick_pct * m * m * (1.0f + (STICK_BOOST - 1.0f) * k) * dt;
        a.x += sx / m * sp; a.y += sy / m * sp;
    } else a.hold_stick = 0;
    a.x = std::clamp(a.x, 0.0f, 1.0f); a.y = std::clamp(a.y, 0.0f, 1.0f);
}

/* once a frame: read the front end's controls into aim[] and the buttons, start reloads */
static void input_frame(u32 f) {
    bool hp[3][NBTN] = {};
    bool service = false, test = false;
    fe_read_host(hp, &service, &test);
    FeGun g[3];
    fe_read_guns(g);
    float st[3][2] = {};
    fe_read_sticks(st);
    const float stick_pct = (float)fe_stick_speed() / 100.0f;
    bool reload_btn[3] = {};
    for (int k = 0; k < 3; k++) {
        Aim &a = aim[k];
        const bool *b = hp[k];
        const float kdx = (b[RIGHT] ? 1.0f : 0.0f) - (b[LEFT] ? 1.0f : 0.0f), kdy = (b[DOWN] ? 1.0f : 0.0f) - (b[UP] ? 1.0f : 0.0f);
        const bool pad_moves = kdx != 0 || kdy != 0 || st[k][0] != 0 || st[k][1] != 0;
        if (g[k].active && (g[k].has_pos || g[k].dx != 0 || g[k].dy != 0)) {
            if (a.by_pad) { a.x = std::clamp(a.x, 0.0f, 1.0f); a.y = std::clamp(a.y, 0.0f, 1.0f); }
            a.by_pad = false;
            a.pointing = g[k].pointing;
            if (g[k].has_pos) { a.x = g[k].x; a.y = g[k].y; }
            else { a.x = std::clamp(a.x + g[k].dx, 0.0f, 1.0f); a.y = std::clamp(a.y + g[k].dy, 0.0f, 1.0f); }
        }
        if (pad_moves) {
            if (!a.by_pad) { a.x = std::clamp(a.x, 0.02f, 0.98f); a.y = std::clamp(a.y, 0.02f, 0.98f); }
            a.by_pad = true; a.pointing = false;
            step_aim(a, kdx, kdy, st[k][0], st[k][1], stick_pct);
            a.x = std::clamp(a.x, 0.01f, 0.99f); a.y = std::clamp(a.y, 0.01f, 0.99f);   /* a sight never goes off the screen */
        }
        a.trigger = b[B1] || (g[k].active && g[k].btn[0]);
        reload_btn[k] = b[B2] || (g[k].active && g[k].btn[1]);
        a.sw = b[B3] || (g[k].active && g[k].btn[2]);
        start_btn[k] = b[START] || (g[k].active && g[k].start);
        coin_btn[k] = b[COIN] || (g[k].active && g[k].coin);
        /* off the screen: outside the picture, or within its outer 2 arcade pixels (PC light guns report
           off-screen shots at the edge; a mouse pushed against the side) */
        const float ex = 2.0f / ARCADE_W, ey = 2.0f / ARCADE_H;
        a.seen = a.x >= ex && a.x <= 1 - ex && a.y >= ey && a.y <= 1 - ey;
        a.used |= pad_moves || g[k].active;
        a.cross = !a.pointing;
    }
    service_btn = service; test_btn = test;
    for (auto &sc : script)
        if (sc.what.size() == 7 && sc.what.rfind("reload", 0) == 0 && sc.what[6] >= '1' && sc.what[6] <= '3' &&
            f >= sc.from && f < sc.from + sc.len) reload_btn[sc.what[6] - '1'] = true;
    for (int k = 0; k < 3; k++) {
        if (reload_btn[k] && !reload_prev[k]) reload_at[k] = f;
        reload_prev[k] = reload_btn[k];
        /* a reload is an off-screen shot: two frames pointing away with the trigger up, then four pulled */
        u32 t = f - reload_at[k];
        if (reload_at[k] != ~0u && t < 6) { aim[k].seen = false; aim[k].trigger = t >= 2; }
    }
}

/* for the light-gun outputs (frontend/fe_gun_outputs.cpp) */
uint8_t hw_ram_byte(uint32_t addr) { return guest_ok(addr, 1) ? ppc_mem[addr] : 0; }
static InputState last_in;   /* what the game was last given (input_get) */
bool hw_gun_trigger(int player) { return player >= 0 && player < 3 && last_in.gun[player].trigger; }

/* Controls > Your seat: the PC's first player (the mouse, the first gun or controller) takes that cabinet
   position, the PC's other players the remaining ones in order. The game's weapons go by seat. */
static int seat_of(int k) {
    const int s = std::clamp(netplay_active() ? netplay_my_seat() : fe_seat(), 0, 2);   /* (online: the seat the host gave) */
    if (k == 0) return s;
    int n = 0;
    for (int seat = 0; seat < 3; seat++) if (seat != s && ++n == k) return seat;
    return k;
}

/* The controls the game is given. Online, both players' for this frame (netplay.cpp); this PC's own are read by
   input_get_local at the frame boundary. */
InputState input_get_local();
InputState input_get() {
    if (!netplay_active()) return input_get_local();
    InputState in;
    netplay_inputs(in);
    last_in = in;
    return in;
}
InputState input_get_local() {
    HostAlloc host;
    InputState in;
    u32 f = frame_no;
    for (int k = 0; k < 3; k++) {
        GunState &g = in.gun[seat_of(k)];
        g.seen = aim[k].seen;
        g.x = std::clamp((int)(aim[k].x * 640.0f), 0, 639);   /* the gun board's units: X 0-639, Y 0-239 */
        g.y = std::clamp((int)(aim[k].y * 240.0f), 0, 239);
        g.trigger = aim[k].trigger;
        g.sw = aim[k].sw;
    }
    for (int k = 0; k < 3; k++) { in.start[seat_of(k)] = start_btn[k]; in.coin[seat_of(k)] = coin_btn[k]; }
    in.service = service_btn; in.test = test_btn;
    bool reloading[3];
    for (int k = 0; k < 3; k++) reloading[k] = reload_at[k] != ~0u && f - reload_at[k] < 6;
    for (auto &sc : script) {
        if (f < sc.from || f >= sc.from + sc.len) continue;
        if (sc.what == "coin1") in.coin[0] = true;
        else if (sc.what == "coin2") in.coin[1] = true;
        else if (sc.what == "coin3") in.coin[2] = true;
        else if (sc.what == "start1") in.start[0] = true;
        else if (sc.what == "start2") in.start[1] = true;
        else if (sc.what == "start3") in.start[2] = true;
        else if (sc.what == "test") in.test = true;
        else if (sc.what == "service") in.service = true;
        else {   /* trigN swN gunN (player N = 1-3) */
            const int k = sc.what.empty() ? -1 : sc.what.back() - '1';
            if (k < 0 || k > 2) continue;
            const std::string w = sc.what.substr(0, sc.what.size() - 1);
            if (w == "play") {
                const u32 p = f - sc.from + (u32)k * 17, cyc = p % 48;
                GunState &g = in.gun[k];
                g.seen = cyc >= 8;
                g.x = (int)(320 + 290 * sinf(p * 0.061f + k * 2.1f)); g.y = (int)(120 + 100 * sinf(p * 0.083f + k * 1.3f));
                g.trigger = g.seen ? p % 6 < 2 : (cyc >= 2 && cyc < 6);
                if (p % 600 < 5) in.start[k] = true;
            }
            else if (w == "trig" && !reloading[k]) in.gun[k].trigger = true;
            else if (w == "sw") in.gun[k].sw = true;
            else if (w == "gun" && !reloading[k]) { in.gun[k].seen = true; in.gun[k].x = sc.x * 2; in.gun[k].y = sc.y; }
        }
    }
    last_in = in;
    return in;
}

/* sights for every player not aiming with a light gun (the game draws none) */
static void draw_crosshairs(std::vector<u32> &px, int w, int h) {
    static const u32 col[3] = {0xE0303A, 0xECE3CC, 0x58C060};
    for (int k = 0; k < 3; k++) {
        if (!aim[k].cross || !aim[k].seen || !fe_show_crosshairs()) continue;
        if (!aim[k].used) continue;
        int cx = (int)(aim[k].x * w), cy = (int)(aim[k].y * h);
        auto put = [&](int x, int y, u32 c) { if (x >= 0 && y >= 0 && x < w && y < h) px[y * w + x] = c; };
        for (int d = 2; d <= 6; d++)
            for (int o = -1; o <= 1; o++) {
                u32 c = o ? 0 : col[seat_of(k)];   /* (the seat's colour) */
                put(cx + d, cy + o, c); put(cx - d, cy + o, c); put(cx + o, cy + d, c); put(cx + o, cy - d, c);
            }
    }
}

void display_init() {
    HostAlloc host;   /* (nothing in this file is in save states) */
    if (const char *d = getenv("RENIGHT_SHOTDIR")) { shot_dir = d; CreateDirectoryA(d, nullptr); }
    const char *s = getenv("RENIGHT_SHOTS");
    shot_every = s ? atoi(s) : 0;
    if (shot_every) CreateDirectoryA("work/shots", nullptr);
    if (s) if (const char *at = strchr(s, '@')) { shot_lo = (u32)atoi(at + 1); if (const char *d = strchr(at, '-')) shot_hi = (u32)atoi(d + 1); }
    script_load();
    headless = getenv("RENIGHT_NOWINDOW") != nullptr;
    static FeOptions o;
    o.headless = headless;
    o.throttle = false;                     /* the game keeps its own time (vblank waits) */
    o.test_run = !script.empty() || getenv("RENIGHT_TEST_MICE");
    o.test_keys = getenv("RENIGHT_TEST_KEYS");   /* (tests: "N:key,..." pressed at displayed frame N, e.g. esc opens the menu) */
    o.no_save = getenv("RENIGHT_NO_SAVE") != nullptr;
    extern bool g_making_art;   /* (menu_art.cpp: Setup runs it; no window on screen, and never paused for focus) */
    o.hidden = g_making_art || getenv("RENIGHT_HIDDEN");   /* (tests run with no window on the owner's screen) */
    o.test_run = o.test_run || g_making_art;
    /* tests: RENIGHT_WINSHOTS=n saves the window's picture every n frames (work/shots/shot_NNNNN.bmp);
       RENIGHT_MENU_TEST=page[:frame] opens the menu on that page, saves menu_test_<page>.bmp and quits */
    if (const char *w = getenv("RENIGHT_WINSHOTS")) { o.shot_every = (u32)atoi(w); o.shot_dir = shot_dir.c_str(); CreateDirectoryA(shot_dir.c_str(), nullptr);
        if (const char *at = strchr(w, '@')) { o.shot_from = (u32)atoi(at + 1); if (const char *d = strchr(at, '-')) o.shot_to = (u32)atoi(d + 1); } }
    static std::string mt;
    if (const char *m = getenv("RENIGHT_MENU_TEST")) {
        mt = m;
        /* ("page:frame", or "page:pad:frame" for the controller's hints: the frame is the last number) */
        size_t l = mt.rfind(':');
        if (l != std::string::npos && isdigit((unsigned char)mt[l + 1])) { o.menu_test_at = (u32)atoi(mt.c_str() + l + 1); mt.resize(l); }
        o.menu_test = mt.c_str();
    }
    fe_init(o);
    /* tests: RENIGHT_SET="key=value;key=value" changes settings for this run (not saved unless the menu saves) */
    if (const char *st = getenv("RENIGHT_SET")) {
        std::string all = st; size_t p = 0;
        while (p < all.size()) { size_t e = all.find(';', p); if (e == std::string::npos) e = all.size(); fe_override_setting(all.substr(p, e - p).c_str()); p = e + 1; }
    }
    if (!headless) { fe_window_open(); hd_te_install(); }
}

void display_frame(u32 buf, u32 width, u32 height, bool bpp32) {
    HostAlloc host;
    if (!guest_ok(buf, width * height * (bpp32 ? 4 : 2))) return;
    /* tests: RENIGHT_WATCH="addr:frame" makes that guest page read-only from that frame on; the first write
       to it crashes with the writer in the log */
    if (const char *wv = getenv("RENIGHT_WATCH")) {
        unsigned wa = 0, wf = 0;
        if (sscanf(wv, "%x:%u", &wa, &wf) == 2 && frame_no == wf) {
            extern u32 g_watch_lo, g_watch_hi;
            g_watch_lo = wa; g_watch_hi = wa + 128;   /* (an Item record) */
            DWORD old; VirtualProtect(ppc_mem + (wa & ~0xfffu), 4096, PAGE_READONLY, &old);
            rt_log("[watch: guest page %08x read-only from frame %u]\n", wa & ~0xfffu, wf);
        }
    }
    /* tests: RENIGHT_MEMDUMP="F1,F2,..." writes the game's memory (32 MB) to work/mem_F.bin at those frames (in RENIGHT_SHOTDIR if set) */
    if (const char *md = getenv("RENIGHT_MEMDUMP")) {
        for (const char *p = md; *p;) {
            if ((u32)atoi(p) == frame_no) {
                char path[300]; snprintf(path, sizeof path, "%s/mem_%u.bin", getenv("RENIGHT_SHOTDIR") ? shot_dir.c_str() : "work", frame_no);
                if (FILE *f = fopen(path, "wb")) { fwrite(ppc_mem, 1, 32u << 20, f); fclose(f); }
            }
            const char *c = strchr(p, ','); if (!c) break; p = c + 1;
        }
    }
    /* tests: RENIGHT_TRACE_AT="from-to" logs every OS call in those frames only (RENIGHT_TRACE=1: all of them) */
    if (static const char *ta = getenv("RENIGHT_TRACE_AT"); ta) {
        unsigned a = 0, b = 0;
        if (sscanf(ta, "%u-%u", &a, &b) == 2) { rt_trace = frame_no >= a && frame_no <= b; if (rt_trace) rt_log("======== frame %u shown (clock %.5f)\n", frame_no, rt_time()); }
    }
    /* tests: RENIGHT_HASH=N logs a checksum of the game's memory every N frames (two runs that should be the same
       game: the first frame where they differ); RENIGHT_QUIT_AT=F ends the run after frame F */
    {
        static const u32 hash_every = getenv("RENIGHT_HASH") ? (u32)atoi(getenv("RENIGHT_HASH")) : 0;
        if (hash_every && frame_no % hash_every == 0 && !netplay_replaying()) {
            u64 h = 1469598103934665603ull;
            const u64 *m = (const u64 *)ppc_mem;
            for (size_t k = 0; k < (32u << 20) / 8; k++) h = (h ^ m[k]) * 1099511628211ull;
            rt_log("[hash frame %u: %016llx clock %.6f]\n", frame_no, (unsigned long long)h, rt_time());
        }
        static const u32 quit_at = getenv("RENIGHT_QUIT_AT") ? (u32)atoi(getenv("RENIGHT_QUIT_AT")) : 0;
        if (quit_at && frame_no >= quit_at) { rt_log("[quit at frame %u]\n", frame_no); netplay_finish(); fflush(nullptr); ExitProcess(0); }
    }
    /* a frame that was only the guns' flash, with Picture > Gun flash leaving it out: the frame before is shown
       again rather than a black one (te.cpp) */
    bool te_take_flash_only_frame(bool hd, u32 buf);
    const bool hd_shows = !headless && te_hd_recording;
    static std::vector<u32> px, clean;
    const bool hold = te_take_flash_only_frame(hd_shows, buf) && clean.size() == (size_t)width * height;
    if (!hold) {
        clean.resize(width * height);
        for (u32 i = 0; i < width * height; i++) {
            if (bpp32) clean[i] = R32(buf + i * 4) & 0xffffff;
            else {
                u32 v = R16(buf + i * 2);
                u32 r = (v >> 10) & 31, g = (v >> 5) & 31, b = v & 31;
                r = (r << 3) | (r >> 2); g = (g << 3) | (g >> 2); b = (b << 3) | (b >> 2);
                clean[i] = (r << 16) | (g << 8) | b;
            }
        }
    }
    px = clean;
    frame_no++;
    {   /* the game's frame rate, in the log every 300 frames */
        static double t_last;
        if (frame_no % 300 == 0) { double t = rt_real_time(); if (t_last > 0) { extern u64 rt_preempts; static u64 p_last; extern volatile u32 det_starved; rt_log("[%.1f frames a second, %.0f loop slices a frame, sound ran dry %u times]\n", 300.0 / (t - t_last), (rt_preempts - p_last) / 300.0, det_starved); p_last = rt_preempts; } t_last = t; }
    }
    if (!netplay_replaying()) input_frame(frame_no);
    { void cheats_frame(void); cheats_frame(); }   /* (cheats.cpp: System > Cheat, off online) */
    netplay_frame(frame_no);   /* (online: this player's controls out, the other's in; may wait, or roll back) */
    if (netplay_replaying()) { te_hd_reset(); return; }   /* (online, playing frames again after a rollback: nothing shown) */
    draw_crosshairs(px, (int)width, (int)height);
    if (!headless) {   /* the graphics-card renderer: the buffer on screen, and the sights drawn over it */
        static std::vector<u32> over;
        over.assign((size_t)width * height, 0xFF000000u);
        draw_crosshairs(over, (int)width, (int)height);
        if (hold && hd_shows) te_hd_reset();   /* (the flash alone: the graphics card shows its last frame again) */
        else hd_te_frame(buf, width, height, over.data(), shot_every != 0, (u32)frame_no);
    }
    if (g_title_shot && frame_no >= g_title_shot) {   /* --make-title-picture (rt_main.cpp) */
        /* The title's frame depends on the arcade's saved state (a new machine plays the intro film first), so
           from g_title_shot on each frame is scored by the EVIL NIGHT logo's fire colours where the logo sits
           (the same test as tools/install/title_icon.py) and the best is kept; it is saved once the logo has
           gone again or held for two seconds, or at the last frame looked at. */
        static std::vector<u32> best; static int best_n = -1; static u32 best_f;
        int n = 0;
        if (width == 320 && height == 240)
            for (u32 y = 52; y < 162; y++)
                for (u32 x = 28; x < 292; x++) {
                    const u32 c = px[y * width + x], r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
                    n += r > 200 && g > 60 && g < 230 && b < 90;
                }
        if (g_title_exact || n > best_n) { best = px; best_n = n; best_f = (u32)frame_no; }
        const bool done = g_title_exact || (best_n >= 3000 && (n < best_n / 2 || frame_no >= best_f + 120)) || frame_no >= g_title_shot + 6000;
        if (done) {
            std::string fe_path(const char *name);
            const std::string p = fe_path("title_picture.png");
            const bool ok = png_write(p.c_str(), best.data(), (int)width, (int)height);
            rt_log("[title picture] %s %s (%ux%u, frame %u, %d logo-coloured pixels)\n", p.c_str(), ok ? "saved" : "NOT saved",
                   width, height, best_f, best_n);
            fflush(nullptr);
            ExitProcess(ok ? 0 : 1);
        }
    }
    if (shot_every && frame_no % shot_every == 0 && frame_no >= shot_lo && frame_no <= shot_hi) {
        char name[300];
        snprintf(name, sizeof name, "%s/frame_%05u.png", shot_dir.c_str(), (u32)frame_no);
        png_write(name, px.data(), (int)width, (int)height);
    }
    if (headless) return;
    /* the front end shows the frame and runs the pause menu; while it holds us (menu open, window dragged) the
       game's clock stands still */
    double t0 = rt_real_time();
    fe_present_frame(px.data(), (int)width, (int)height);
    double held = rt_real_time() - t0;
    if (held > 0.05) rt_time_skip(held);
}

/* ---- minimal PNG writer (stored deflate blocks) ---- */
static u32 crc_table[256];
static u32 crc32_of(const u8 *p, size_t n, u32 c = 0xffffffffu) {
    if (!crc_table[1]) for (u32 i = 0; i < 256; i++) { u32 x = i; for (int k = 0; k < 8; k++) x = (x & 1) ? 0xedb88320u ^ (x >> 1) : x >> 1; crc_table[i] = x; }
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 0xff] ^ (c >> 8);
    return c;
}
static bool png_write_ex(const char *path, const u32 *bgra, int w, int h, bool alpha) {
    HostAlloc host;
    std::vector<u8> raw;
    for (int y = 0; y < h; y++) {
        raw.push_back(0);
        for (int x = 0; x < w; x++) {
            u32 p = bgra[y * w + x];
            raw.push_back((p >> 16) & 0xff); raw.push_back((p >> 8) & 0xff); raw.push_back(p & 0xff);
            if (alpha) raw.push_back(p >> 24);
        }
    }
    std::vector<u8> z = {0x78, 0x01};
    u32 a = 1, b = 0;
    for (u8 v : raw) { a = (a + v) % 65521; b = (b + a) % 65521; }
    for (size_t pos = 0; pos < raw.size() || pos == 0;) {
        size_t n = std::min<size_t>(65535, raw.size() - pos);
        bool last = pos + n >= raw.size();
        z.push_back(last ? 1 : 0);
        z.push_back(n & 0xff); z.push_back(n >> 8); z.push_back(~n & 0xff); z.push_back((~n >> 8) & 0xff);
        z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + n);
        pos += n;
        if (last) break;
    }
    u32 ad = (b << 16) | a;
    for (int k = 3; k >= 0; k--) z.push_back((ad >> (k * 8)) & 0xff);
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    auto put32 = [&](u32 v) { u8 t[4] = {(u8)(v >> 24), (u8)(v >> 16), (u8)(v >> 8), (u8)v}; fwrite(t, 1, 4, f); };
    auto chunk = [&](const char *type, const std::vector<u8> &d) {
        put32((u32)d.size());
        std::vector<u8> td(type, type + 4); td.insert(td.end(), d.begin(), d.end());
        fwrite(td.data(), 1, td.size(), f);
        put32(crc32_of(td.data(), td.size()) ^ 0xffffffffu);
    };
    static const u8 sig[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    fwrite(sig, 1, 8, f);
    std::vector<u8> ihdr = {(u8)(w >> 24), (u8)(w >> 16), (u8)(w >> 8), (u8)w, (u8)(h >> 24), (u8)(h >> 16), (u8)(h >> 8), (u8)h, 8, (u8)(alpha ? 6 : 2), 0, 0, 0};
    chunk("IHDR", ihdr);
    chunk("IDAT", z);
    chunk("IEND", {});
    fclose(f);
    return true;
}
bool png_write(const char *path, const u32 *bgra, int w, int h) { return png_write_ex(path, bgra, w, h, false); }
/* with the see-through part: 0xAARRGGBB, not premultiplied */
bool png_write_alpha(const char *path, const u32 *argb, int w, int h) { return png_write_ex(path, argb, w, h, true); }
