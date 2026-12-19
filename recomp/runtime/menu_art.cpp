/* ReNight's menu art, made from the player's own game (NOTES.md, "Menu art").
 *
 * The game's own pictures (title, the heroes' introduction cards) are drawn at the arcade's 320x240 and would be
 * soft at menu size; its 3D figures are not. `renight.exe --make-menu-art` plays the attract from a new machine
 * in repeatable mode (so the same frames always show the same thing), and at a few frames of the heroes' run
 * toward the camera the graphics-card renderer draws the picture again at 8 times the arcade's size and cuts
 * the figures out by depth (hd_te_capture). Each is saved next to the game as game_art_N.png (see-through
 * PNG); the menu loads them (fe_ui_d3d11.cpp) and shows a different one each time it opens. The player's saved
 * memory is neither read nor written (g_nv_scratch). Setup runs this once; nothing made from the game is in the
 * download. */
#include "rt.h"
#include "te.h"
#include "te_hd.h"
#include "menu_art.h"
#include "frontend/frontend.h"
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

extern bool g_nv_scratch;   /* hle_kernel.cpp */
std::string fe_path(const char *name);   /* frontend/fe_window.cpp: a file next to the exe */

namespace {
std::vector<MenuArt> g_art;
std::vector<u32> g_frames;  /* still to capture */
int g_made, g_number;

void next(void);
void done(const u32 *argb, int w, int h) {
    g_number++;
    if (argb) {
        char name[32];
        snprintf(name, sizeof name, "game_art_%d.png", g_number);
        const std::string p = fe_path(name);
        if (png_write_alpha(p.c_str(), argb, w, h)) { g_made++; rt_log("[menu art] %s (%dx%d)\n", p.c_str(), w, h); }
    }
    next();
}
void next(void) {
    if (g_frames.empty()) {
        rt_log("[menu art] %d made\n", g_made);
        fflush(nullptr);
        ExitProcess(g_made ? 0 : 1);
    }
    const u32 f = g_frames.front();
    g_frames.erase(g_frames.begin());
    hd_te_capture(f, done);
}
}  // namespace

bool g_making_art;   /* (renight_fe.cpp: the graphics-card renderer whatever the Graphics setting) */
void menu_art_make(void) {
    g_nv_scratch = true;
    g_making_art = true;
    /* frames of the heroes' run (from a new machine, repeatable mode); RENIGHT_ART_FRAMES="a,b,..." to try others */
    const char *e = getenv("RENIGHT_ART_FRAMES");
    std::string list = e ? e : "1770,2210,2256";   /* Liv; the three heroes, two ways */
    for (const char *p = list.c_str(); *p;) {
        g_frames.push_back((u32)atoi(p));
        const char *c = strchr(p, ','); if (!c) break; p = c + 1;
    }
    char quit[48];
    snprintf(quit, sizeof quit, "RENIGHT_QUIT_AT=%u", g_frames.back() + 600);   /* (if the graphics card never draws) */
    _putenv(quit);
    _putenv("RENIGHT_NOSOUND=1");
    _putenv("RENIGHT_NO_SAVE=1");
    rt_log("[menu art] making the menu's art from the game\n");
    next();
}

void menu_art_build(void) { g_art.clear(); }
const std::vector<MenuArt> &menu_art_all(void) { return g_art; }
