/* ReNight's answers to what the shared front end (frontend/) asks of the rest of the program. (The menu's art
 * is menu_art.cpp.) */
#include "rt.h"
#include "hw.h"
#include "netplay.h"
#include "menu_art.h"
#include "frontend/frontend.h"
#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

/* ---- the "hardware" ---- */
void hw_report(void) {}
/* The arcade's operator settings (Test menu > GAME OPTIONS and COIN OPTIONS), for the menu's System page. The
   game keeps them in a 112-byte block at 0xB2D3A8, written to knvram at offset 0: +0 checksum, +2 0xFFFF minus it,
   +4 difficulty (0-7: 1/EASIEST ... 8/HARDEST), +6 lives (0-3: 2-5), +8 blood colour (0 red, 1 blue,
   2 lightning, 3 dark blue), +0x10 free play (0/1). The checksum (f_001448E8) is the byte sum of 112 bytes from
   the block with +0 = 0 and +2 = 0xFFFF; +0x38 on holds three more numbers (0.75, 0.75, 1.0 as floats). (Found 2026-12-04 by
   changing each in the operator menu and comparing knvram.bin.) */
static const u32 OPTS = 0xB2D3A8;
static u32 opts_sum(void) {
    u32 sum = 0xff + 0xff;
    for (u32 k = 4; k < 112; k++) sum += R8(OPTS + k);
    return sum & 0xffff;
}
static int opt_offset(int option) {
    switch (option) {
    case 0: return 0x10;   /* GOPT_FREE_PLAY */
    case 1: return 4;      /* GOPT_DIFFICULTY */
    case 4: return 8;      /* GOPT_VIOLENCE: the blood colour */
    case 8: return 6;      /* GOPT_LIVES */
    }
    return -1;
}
/* ready once the game has read its settings (the block's checksum agrees), and not online (the host's are used) */
extern "C" bool hw_game_options_ready(void) {
    const u32 sum = opts_sum();
    return !netplay_active() && R16(OPTS) == sum && R16(OPTS + 2) == (0xffff - sum);
}
extern "C" int hw_game_option_get(int option) {
    const int off = opt_offset(option);
    return off < 0 || !hw_game_options_ready() ? -1 : (int)R16(OPTS + off);
}
void knvram_store(u32 off, const u8 *p, u32 len);   /* hle_kernel.cpp */
extern "C" void hw_game_option_set(int option, int value) {
    const int off = opt_offset(option);
    if (off < 0 || !hw_game_options_ready()) return;
    W16(OPTS + off, (u32)value);
    const u32 sum = opts_sum();
    W16(OPTS, sum); W16(OPTS + 2, 0xffff - sum);
    knvram_store(0, ppc_mem + OPTS, 112);   /* (as the operator menu's SAVE AND EXIT) */
    rt_log("[operator setting %d = %d]\n", option, value);
}
extern bool g_making_art;   /* menu_art.cpp */
/* (ReBusters: false when its Enhanced mode drew the 3D.) False makes the front end use the graphics-card renderer
   whatever Picture > Graphics says: so while making the menu's art, which needs it. */
bool video_picture_has_3d(void) { return !g_making_art; }
void (*g_fatal_hook)(const char *message);
void (*g_reset_hook)(void);
static volatile LONG fatal_claimed;
bool hw_fatal_claim(void) { return InterlockedExchange(&fatal_claimed, 1) == 0; }
bool hw_fatal_busy(void) { return fatal_claimed != 0; }
[[noreturn]] void hw_fatal(const char *fmt, ...) {
    char msg[1024];
    va_list ap; va_start(ap, fmt); vsnprintf(msg, sizeof msg, fmt, ap); va_end(ap);
    rt_log("[fatal] %s\n", msg);
    if (g_fatal_hook) g_fatal_hook(msg);
    ExitProcess(1);
}
[[noreturn]] void hw_power_on_reset(const char *why) {
    rt_log("[reset] %s\n", why);
    if (g_reset_hook) g_reset_hook();
    ExitProcess(0);
}

/* ---- the arcade's save memory: ReNight keeps the game's own NVRAM and EEPROM files (work/nvram, written as
   the game writes them), so there is nothing extra to save here ---- */
void fe_nvram_init(const char *) {}
void fe_nvram_tick(void) {}
void fe_nvram_save(void) {}
const char *fe_nvram_path(void) { return "nvram"; }
const char *fe_default_nvram_path(void) { return "nvram"; }

