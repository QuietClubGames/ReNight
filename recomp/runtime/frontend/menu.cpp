// Pause menu, toasts and frame-rate counter (see ui.h).
//
// Adapted from ReLayer (port/ui/menu.c), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder). Changes for Buriki One: its own pages (region, key + pad
// remapping per player, frame pacing), no PS1 texture option, plain panel when there is no menu art.
#include "../product.h"
#include "ui.h"
#include "settings.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>

// ---------------------------------------------------------------- palette
#define COL_GOLD        MENU_ACCENT          // (product.h: each game's own colours)
#define ACC(alpha)      ((MENU_ACCENT & 0xFFFFFF00u) | (alpha))   // the accent, see-through
#define COL_TEXT        0xF2F3F7FFu
#define COL_TEXT_DIM    0x9AA0AEFFu
#define COL_TEXT_OFF    0x5C6170FFu
#define COL_PANEL_TOP   0x1B1D27F2u
#define COL_PANEL_BOT   0x0E0F15F4u
#define COL_LINE        0xFFFFFF16u
#define COL_RED         0xE5675FFFu

static uint32_t fade(uint32_t c, float a) {
    uint32_t al = (uint32_t)((float)(c & 0xFF) * (a < 0 ? 0 : a > 1 ? 1 : a) + 0.5f);
    return (c & 0xFFFFFF00u) | al;
}
static uint32_t mix(uint32_t a, uint32_t b, float t) {
    uint32_t r = 0;
    for (int s = 0; s < 32; s += 8) {
        float x = (float)((a >> s) & 0xFF), y = (float)((b >> s) & 0xFF);
        r |= (uint32_t)(x + (y - x) * t + 0.5f) << s;
    }
    return r;
}
static float ease_out(float t) { t = t < 0 ? 0 : t > 1 ? 1 : t; return 1 - (1 - t) * (1 - t) * (1 - t); }
static float approach(float cur, float target, float dt, float speed) {
    float k = 1 - expf(-speed * dt);
    return cur + (target - cur) * k;
}

// ---------------------------------------------------------------- menu model
enum { IT_CHOICE, IT_TOGGLE, IT_SLIDER, IT_ACTION, IT_INFO, IT_BINDING, IT_TEXT };

struct Item {
    int type;
    const char* label;
    const char* help;
    int (*get)(void);
    void (*set)(int);
    const char* const* choices;
    int nchoices;
    int lo, hi, step;            // slider
    void (*action)(void);
    int binding;                 // which control (FB_* of fe_internal.h: 0-3 stick, 4-7 buttons A B C D, 8 start, 9 coin)
    int (*enabled)(void);
    const char* (*info)(void);
    int (*dyn_count)(void);      // choices that depend on the PC (monitors, graphics cards)
    const char* (*dyn_name)(int);
    const char* (*text_get)(void);   // IT_TEXT: a line the player types
    void (*text_set)(const char*);
    int (*visible)(void);            // rows that are only there some of the time (the Controls page's three views)
    int preview;                     // 1: while this row is chosen, a card beside the panel shows the paused game
                                     // with the row's setting (Screen filter), captioned with its value
};

static const UiHost* H;

// settings accessors
#define ACCESS(name, field) \
    static int get_##name(void) { return g_settings.field; } \
    static void set_##name(int v) { g_settings.field = v; if (H) H->settings_changed(); }
ACCESS(show_crosshairs, show_crosshairs)
ACCESS(gun_flash, gun_flash)
static const char* const k_gun_flash[] = {"Off", "Original graphics only", "On"};
ACCESS(seat, seat)
static const char* const k_seat[] = {"Player 1  pistol", "Player 2  shotgun", "Player 3  pistol"};
ACCESS(gun_outputs, gun_outputs)
ACCESS(menu_game_buttons, menu_game_buttons)
ACCESS(cheat_lives, cheat_lives)
ACCESS(cheat_ammo, cheat_ammo)
ACCESS(cheat_credits, cheat_credits)
ACCESS(display_mode, display_mode)
ACCESS(window_size, window_size)
ACCESS(monitor, monitor)
ACCESS(aspect, aspect)
ACCESS(sides, sides)
static int sides_shown(void) { return g_settings.aspect != ASPECT_STRETCH; }   // (stretched, there are none)
ACCESS(hud_edges, hud_edges)
ACCESS(wide_2d, wide_2d)
static int widescreen_on(void) { return g_settings.aspect == ASPECT_WIDE; }
// Quality: the menu lists Low second (after Auto); settings.ini stores it as 6 (QUALITY_LOW), after Extreme.
static const int k_quality_order[] = {QUALITY_AUTO, QUALITY_LOW, QUALITY_PERFORMANCE, QUALITY_BALANCED, QUALITY_HIGH,
                                      QUALITY_ULTRA, QUALITY_EXTREME};
static int get_quality(void) {
    for (int i = 0; i < 7; i++) if (k_quality_order[i] == g_settings.quality) return i;
    return 0;
}
static void set_quality(int v) {
    g_settings.quality = v >= 0 && v < 7 ? k_quality_order[v] : QUALITY_AUTO;
    if (H) H->settings_changed();
}
ACCESS(filter, filter)
ACCESS(pacing, pacing)
ACCESS(gpu, gpu)
ACCESS(fps, show_fps)
ACCESS(gun_border, gun_border)
ACCESS(volume, volume)
ACCESS(music_volume, music_volume)
ACCESS(effects_volume, effects_volume)
ACCESS(mute, mute)
ACCESS(bg_sound, bg_sound)
ACCESS(bg_pause, bg_pause)
ACCESS(gun_speaker, gun_speaker)
static int get_graphics(void) { return g_settings.enhanced ? 0 : 1; }
static void set_graphics(int v) { g_settings.enhanced = v == 0; H->settings_changed(); }
static int enhanced_on(void) { return g_settings.enhanced; }
static int windowed(void) { return g_settings.display_mode == DISPLAY_WINDOW; }
static int get_deadzone(void) { return H->get_deadzone(); }
void mice_reassign(void);
int  mice_owned_by(int player);
static int get_mice(void) { return g_settings.mice; }
static void set_mice(int v) {
    g_settings.mice = v;
    if (H) H->settings_changed();
    if (v) { mice_reassign(); ui_toast("Click with each mouse to make it a gun: player 1, 2, 3 in order"); }
}
static int get_stick_speed(void) { return g_settings.stick_speed; }
static void set_stick_speed(int v) { g_settings.stick_speed = v; if (H) H->settings_changed(); }
static int get_mouse_speed(void) { return g_settings.mouse_speed; }
static void set_mouse_speed(int v) { g_settings.mouse_speed = v; if (H) H->settings_changed(); }
static int mice_each(void) { return g_settings.mice == 1; }
static void act_reassign_mice(void) { mice_reassign(); ui_toast("Click with each mouse to make it a gun: player 1, 2, 3 in order"); }
static const char* info_mice(void) {
    static char b[48];
    if (g_settings.mice == 0) return "Player 1: the pointer";
    snprintf(b, sizeof b, "P1 %s  P2 %s  P3 %s", mice_owned_by(0) ? "yes" : "-", mice_owned_by(1) ? "yes" : "-",
             mice_owned_by(2) ? "yes" : "-");
    return b;
}
static void set_deadzone(int v) { H->set_deadzone(v); }

static int g_ctl_player;        // Controls page: which player's buttons are shown
static int get_player(void) { return g_ctl_player; }
static void set_player(int v) { g_ctl_player = v; }
static int get_lstick(void) { return H->get_stick(g_ctl_player * 2); }
static void set_lstick(int v) { H->set_stick(g_ctl_player * 2, v); }
static int get_rstick(void) { return H->get_stick(g_ctl_player * 2 + 1); }
static void set_rstick(int v) { H->set_stick(g_ctl_player * 2 + 1, v); }
static int get_scheme(void) { return H->get_scheme(g_ctl_player); }
static void set_scheme(int v) { H->set_scheme(g_ctl_player, v); }
// The Controls page shows one group of controls at a time, so that it is never a long list.
// (Tests: RENIGHT_CTL_VIEW=N starts on group N, for menu pictures of the other groups; 4 mounted guns.)
static int g_ctl_view = getenv("RENIGHT_CTL_VIEW") ? atoi(getenv("RENIGHT_CTL_VIEW")) % 5 : 0;
static int get_view(void) { return g_ctl_view; }
static void set_view(int v) { g_ctl_view = v; }
static int view_play(void) { return g_ctl_view == 0; }
static int view_rest(void) { return g_ctl_view == 1; }
static int view_mouse(void) { return g_ctl_view == 2; }
static int view_ss(void) { return g_ctl_view == 3; }
static int view_player(void) { return g_ctl_view != 3 && g_ctl_view != 2; }
static int view_pad(void) { return g_ctl_view == 0 || g_ctl_view == 1; }
// Mounted guns (fe_mounted.cpp): per player, the one chosen in the Player row
static int view_mounted(void) { return g_ctl_view == 4; }
static int view_mounted_on(void) { return g_ctl_view == 4 && g_settings.gun_type[g_ctl_player] == 1; }
int joy_count(void);
const char* joy_name(int index);
bool mounted_reading(int p, int raw[2], uint32_t* buttons);
int mounted_is_calibrated(int p);
void mounted_calibrate(int p);
void mounted_clear_calibration(int p);
#define MOUNT_ACCESS(field) \
    static int get_##field(void) { return g_settings.field[g_ctl_player]; } \
    static void set_##field(int v) { g_settings.field[g_ctl_player] = v; H->settings_changed(); }
MOUNT_ACCESS(gun_type)
int mounted_index(int p);
void mounted_choose_device(int p, int index);
static int get_mount_dev(void) { const int i = mounted_index(g_ctl_player); return i >= 0 ? i : g_settings.mount_dev[g_ctl_player]; }
static void set_mount_dev(int v) { mounted_choose_device(g_ctl_player, v); H->settings_changed(); }
MOUNT_ACCESS(mount_recoil)
MOUNT_ACCESS(mount_ammo_display)
MOUNT_ACCESS(mount_steady)
static const char* const k_steady[] = {"Off", "Light", "Medium", "Strong"};
MOUNT_ACCESS(mount_axes)
MOUNT_ACCESS(mount_flip_x)
MOUNT_ACCESS(mount_flip_y)
MOUNT_ACCESS(mount_fire)
MOUNT_ACCESS(mount_reload)
MOUNT_ACCESS(mount_tilt)
MOUNT_ACCESS(mount_coin)
MOUNT_ACCESS(mount_start)
static const char* const k_gun_type[] = {"Mouse, light gun or controller", "Mounted gun"};
static const char* const k_mount_axes[] = {"1 and 2 (X and Y)", "3 and 4", "5 and 6", "7 and 8"};
static int count_mount_devs(void) { return 8; }
static const char* name_mount_dev(int i) {
    static char b[8][96];
    const char* n = joy_name(i);
    if (n) snprintf(b[i & 7], sizeof b[0], "Mounted gun %d: %s", i + 1, n);
    else snprintf(b[i & 7], sizeof b[0], "Mounted gun %d (not connected)", i + 1);
    return b[i & 7];
}
static int count_joy_btns(void) { return 33; }
static const char* name_joy_btn(int i) {
    static char b[33][12];
    if (i >= 32) return "None";
    snprintf(b[i], sizeof b[0], "Button %d", i + 1);
    return b[i];
}
static const char* info_mounted(void) {
    static char b[96];
    int raw[2];
    uint32_t btn = 0;
    if (!mounted_reading(g_ctl_player, raw, &btn)) return "Not connected";
    int n = snprintf(b, sizeof b, "X %d%%  Y %d%%  %s", raw[0] * 100 / 65535, raw[1] * 100 / 65535,
                     mounted_is_calibrated(g_ctl_player) ? "calibrated" : "not calibrated");
    for (int i = 0; i < 32 && n < (int)sizeof b - 8; i++)
        if (btn >> i & 1) n += snprintf(b + n, sizeof b - n, i == 0 || !(btn & ((1u << i) - 1)) ? "  button %d" : " %d", i + 1);
    return b;
}
static void act_calibrate(void) { mounted_calibrate(g_ctl_player); }
static void act_clear_calibration(void) { mounted_clear_calibration(g_ctl_player); ui_toast("Calibration cleared"); }
// the save state buttons' hold button (the controller's numbering, fe_internal.h SRC_*), named as on the pad in use
static const int k_hold_src[] = {6, 5, 7, 8};     // Back (View / Share / Select / -), Start (Menu / Options / +), LS, RS
static const char* const k_hold_xbox[] = {"VIEW", "MENU", "LS", "RS"};
static int count_hold(void) { return 4; }
static const char* name_hold(int i) { return H->pad_label ? H->pad_label(k_hold_xbox[i & 3]) : k_hold_xbox[i & 3]; }
static int get_ss_hold(void) { const int h = H->get_ss_hold(); for (int i = 0; i < 4; i++) if (k_hold_src[i] == h) return i; return 0; }
static void set_ss_hold(int v) { H->set_ss_hold(k_hold_src[v & 3]); }
// a binding row's action number: the players' controls are per player, the save state buttons (48 on) are shared
#define SS_FIRST 48
static int bind_action(const Item* it) { return it->binding >= SS_FIRST ? it->binding : g_ctl_player * 16 + it->binding; }
// what each mouse button does (every mouse; settings mouse_fire ... mouse_start, fe_mice.cpp)
ACCESS(mouse_fire, mouse_fire)
ACCESS(mouse_reload, mouse_reload)
ACCESS(mouse_bomb, mouse_bomb)
ACCESS(mouse_coin, mouse_coin)
ACCESS(mouse_start, mouse_start)
static const char* const k_mouse_btn[] = {"Left button", "Right button", "Middle button", "Back side button",
                                          "Forward side button", "None"};
static void act_mouse_defaults(void) {
    g_settings.mouse_fire = 0; g_settings.mouse_reload = 1; g_settings.mouse_bomb = 2;
    g_settings.mouse_coin = 3; g_settings.mouse_start = 4;
    H->settings_changed();
    ui_toast("Mouse buttons back to left fire, right reload, middle tilt / pump");
}


// Online play. While an online game runs, everything that changes how the game itself behaves is the host's
// and fixed for the session, so those rows are switched off.
ACCESS(online_delay, online_delay)
static int online(void) { return H->online_active(); }
static int offline(void) { return !H->online_active(); }
static int can_join(void) { return offline() && g_settings.online_address[0]; }
static const char* get_address(void) { return g_settings.online_address; }
static void set_address(const char* s) { settings_set_address(&g_settings, s); H->settings_changed(); }
static const char* info_online(void) { return H->online_status(); }
static const char* info_address(void) { return H->local_address(); }
static void act_host(void) { H->online_host(); }
static void act_join(void) { H->online_join(); }
static void act_leave(void) { H->online_leave(); }

// The arcade's own operator settings (hw.cpp: hw_game_option_*), shown as rows on the Game page.
// They live in the arcade's save memory, not settings.ini, so the Test menu and these rows always agree.
// (declared here as in ../hw.h, which this platform-independent file doesn't include)
enum { GOPT_FREE_PLAY, GOPT_DIFFICULTY, GOPT_COIN, GOPT_CONTINUE, GOPT_VIOLENCE, GOPT_DEMO_SOUND,
       GOPT_LANGUAGE, GOPT_CABINET_PLAYERS, GOPT_LIVES };   // (ReNight: free play, difficulty, lives, blood colour)
extern "C" {
bool hw_game_options_ready(void);
int  hw_game_option_get(int option);
void hw_game_option_set(int option, int value);
}
static int rules_ready(void) { return hw_game_options_ready() && offline(); }
// `first` = the game's number for the first choice (0 for off / on, 1 for easy / light / slow)
#define GAME_OPTION(name, id, first) \
    static int get_##name(void) { int v = hw_game_option_get(id); return v < first ? 0 : v - first; } \
    static void set_##name(int v) { hw_game_option_set(id, v + first); }
GAME_OPTION(free_play, GOPT_FREE_PLAY, 0)
GAME_OPTION(difficulty, GOPT_DIFFICULTY, 0)
GAME_OPTION(lives, GOPT_LIVES, 0)
GAME_OPTION(blood, GOPT_VIOLENCE, 0)
static int get_region(void) { return g_settings.region; }
static void set_region(int v) {
    g_settings.region = v;
    H->settings_changed();
    if (v != H->running_region()) ui_toast("The new region applies after a restart");
}
static int region_pending(void) { return g_settings.region != H->running_region() && offline(); }

static const char* const k_mode[] = {"Window", "Borderless full screen", "Exclusive full screen"};
// window sizes: the list is in fe_window.cpp (widescreen makes each one 16:9 at the same height)
void video_window_size(int index, int* w, int* h);
static int count_winsizes(void) { return 6; }
static const char* name_winsize(int i) {
    static char names[6][48];
    int w = 0, h = 0;
    if (i < 0 || i >= 6) return "?";
    video_window_size(i, &w, &h);
    snprintf(names[i], sizeof names[i], "%d\xC3\x97%d%s", w, h, "");
    if (h % ARCADE_H == 0)
        snprintf(names[i] + strlen(names[i]), sizeof names[i] - strlen(names[i]), "  (%d\xC3\x97 lines)", h / ARCADE_H);
    return names[i];
}
// (ReSho 64's "Widescreen" shape is left out: not yet made for this game's stages; NOTES.md)
static const char* const k_aspect[] = {"Arcade 4:3", "Stretch to fill", "4:3, whole-number scale"};
static const char* const k_sides[] = {"Black", "Blurred picture", "Bezel art"};
static const char* const k_hud[] = {"Arcade position", "Screen edges"};
static const char* const k_wide2d[] = {"Arcade 4:3", "Widened"};
static const char* const k_graphics[] = {"Enhanced", "Original arcade"};
static const char* const k_quality[] = {"Auto (keeps full speed)", "Low  1\xC3\x97, no smoothing", "Performance  2\xC3\x97", "Balanced  3\xC3\x97",
                                        "High  4\xC3\x97", "Ultra  6\xC3\x97", "Extreme  8\xC3\x97"};
static const char* const k_filter[] = {"Sharp", "Smooth", "Scanlines", "CRT", "CRT (curved)"};
static const char* const k_gun_border[] = {"Off", "Thin", "Medium", "Thick"};
static const char* const k_pacing[] = {"Arcade speed  59.94 Hz", "Display vsync"};
static const char* const k_player[] = {"Player 1", "Player 2", "Player 3"};
static const char* const k_mice[] = {"One player", "One per player"};
static const char* const k_role[] = {"The arcade stick", "Off"};
static const char* const k_scheme[] = {"Standard", "Face buttons", "Custom"};
static const char* const k_view[] = {"Stick and buttons", "Cabinet, sticks, starting over", "Mouse buttons", "Save states", "Mounted guns"};
static const char* const k_offon[] = {"Off", "On"};
// Evil Night's operator settings (Test menu > GAME OPTIONS), in the game's own order
static const char* const k_difficulty[] = {"1  Easiest", "2  Very easy", "3  Easy", "4  Medium", "5  Medium hard", "6  Hard", "7  Very hard", "8  Hardest"};
static const char* const k_lives[] = {"2", "3", "4", "5"};
static const char* const k_blood[] = {"Red", "Blue", "Lightning", "Dark blue"};
static const char* const k_region[] = {"Japan", "USA", "World", "Korea"};
static const char* const k_delay[] = {"None", "1 frame", "2 frames", "3 frames", "4 frames", "5 frames", "6 frames"};

static void act_operator(void) { H->operator_menu(); }
static void act_restart(void) { H->restart(); }
static const char* const k_menu_style[] = {"Two steps", "Quick", "Tabs"};
static int g_focus;             // two-step menu: 0 choosing a section on the left, 1 inside its page
static int get_menu_style(void) { return g_settings.menu_style; }
static void set_menu_style(int v) { g_settings.menu_style = v; g_focus = 1; H->settings_changed(); }
static int get_menu_mouse(void) { return g_settings.menu_mouse; }
static void set_menu_mouse(int v) { g_settings.menu_mouse = v; H->settings_changed(); }
static void act_reset_binds(void) { H->reset_bindings(); ui_toast("Keys and buttons restored to the defaults"); }
static const char* info_controllers(void) { return ""; }    // drawn as two status badges
static const char* info_save(void) { return H->save_memory_info(); }

// lists that depend on the PC (monitors, graphics cards, sound devices)
static int count_audio_devs(void) { return 1 + H->audio_device_count(); }
static const char* name_audio_dev(int i) { return i == 0 ? "Automatic" : H->audio_device_name(i - 1); }
static int get_audio_dev(void) {
    if (!g_settings.audio_device[0]) return 0;
    const int n = H->audio_device_count();
    for (int i = 0; i < n; i++)
        if (!strcmp(H->audio_device_name(i), g_settings.audio_device)) return i + 1;
    return 0;                                   // (not plugged in: the sound goes to the Windows default)
}
static void set_audio_dev(int v) {
    settings_set_audio_device(&g_settings, v == 0 ? "" : H->audio_device_name(v - 1));
    H->settings_changed();
}
static int count_monitors(void) { return 1 + H->monitor_count(); }
static const char* name_monitor(int i) { return i == 0 ? "Automatic" : H->monitor_name(i - 1); }
static int count_gpus(void) { return 1 + H->gpu_count(); }
static const char* name_gpu(int i) { return i == 0 ? "Automatic (fastest)" : H->gpu_name(i - 1); }

#define NCH(arr) (int)(sizeof arr / sizeof arr[0])
#define CHOICE(lbl, hlp, g, s, arr, en) {IT_CHOICE, lbl, hlp, g, s, arr, NCH(arr), 0, 0, 0, nullptr, 0, en, nullptr, nullptr, nullptr}
#define DCHOICE(lbl, hlp, g, s, cnt, nm, en) {IT_CHOICE, lbl, hlp, g, s, nullptr, 0, 0, 0, 0, nullptr, 0, en, nullptr, cnt, nm}
#define TOGGLE(lbl, hlp, g, s) {IT_TOGGLE, lbl, hlp, g, s, nullptr, 0, 0, 1, 1, nullptr, 0, nullptr, nullptr, nullptr, nullptr}
#define TOGGLE_EN(lbl, hlp, g, s, en) {IT_TOGGLE, lbl, hlp, g, s, nullptr, 0, 0, 1, 1, nullptr, 0, en, nullptr, nullptr, nullptr}
#define TEXT(lbl, hlp, g, s, en) {IT_TEXT, lbl, hlp, nullptr, nullptr, nullptr, 0, 0, 0, 0, nullptr, 0, en, nullptr, nullptr, nullptr, g, s}
#define SLIDER(lbl, hlp, g, s, lo, hi, st) {IT_SLIDER, lbl, hlp, g, s, nullptr, 0, lo, hi, st, nullptr, 0, nullptr, nullptr, nullptr, nullptr}
#define SLIDER_EN(lbl, hlp, g, s, lo, hi, st, en) {IT_SLIDER, lbl, hlp, g, s, nullptr, 0, lo, hi, st, nullptr, 0, en, nullptr, nullptr, nullptr}
#define ACTION(lbl, hlp, fn, en) {IT_ACTION, lbl, hlp, nullptr, nullptr, nullptr, 0, 0, 0, 0, fn, 0, en, nullptr, nullptr, nullptr}
#define BIND(lbl, hlp, n) {IT_BINDING, lbl, hlp, nullptr, nullptr, nullptr, 0, 0, 0, 0, nullptr, n, nullptr, nullptr, nullptr, nullptr}
#define INFO(lbl, hlp, fn) {IT_INFO, lbl, hlp, nullptr, nullptr, nullptr, 0, 0, 0, 0, nullptr, 0, nullptr, fn, nullptr, nullptr}

#define BINDV(lbl, hlp, n, vis) {IT_BINDING, lbl, hlp, nullptr, nullptr, nullptr, 0, 0, 0, 0, nullptr, n, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, vis}
#define CHOICEV(lbl, hlp, g, s, arr, vis) {IT_CHOICE, lbl, hlp, g, s, arr, NCH(arr), 0, 0, 0, nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, vis}
#define SLIDERV(lbl, hlp, g, s, lo, hi, st, vis) {IT_SLIDER, lbl, hlp, g, s, nullptr, 0, lo, hi, st, nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, vis}
#define DCHOICEV(lbl, hlp, g, s, cnt, nm, vis) {IT_CHOICE, lbl, hlp, g, s, nullptr, 0, 0, 0, 0, nullptr, 0, nullptr, nullptr, cnt, nm, nullptr, nullptr, vis}
#define ACTIONV(lbl, hlp, fn, vis) {IT_ACTION, lbl, hlp, nullptr, nullptr, nullptr, 0, 0, 0, 0, fn, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, vis}

static const Item k_picture[] = {
    CHOICE("Display mode", "Borderless keeps alt-tab instant. Exclusive takes over the monitor. Alt+Enter / F11 also switch.", get_display_mode, set_display_mode, k_mode, nullptr),
    DCHOICE("Window size", "Size of the window when not in full screen.", get_window_size, set_window_size, count_winsizes, name_winsize, windowed),
    DCHOICE("Monitor", "Which display to use for full screen (and to place the window on).", get_monitor, set_monitor, count_monitors, name_monitor, nullptr),
    CHOICE("Picture shape", "The arcade monitor was 4:3: keep that shape, stretch it to fill the screen, or keep it at a whole-number scale.", get_aspect, set_aspect, k_aspect, nullptr),
    CHOICEV("Sides", "What fills the screen beside the 4:3 picture. Black; Blurred picture: a dark, blurred copy of the game; Bezel art: your own picture, saved as bezel.png next to renight.exe (black if there is none).", get_sides, set_sides, k_sides, sides_shown),
    CHOICE("Graphics", "Enhanced draws the game on your graphics card at your screen's resolution, with smooth edges. Original is the arcade board's own 320\xC3\x97" "240 picture. F9 switches while playing.", get_graphics, set_graphics, k_graphics, nullptr),
    CHOICE("Quality", "Auto starts sharp and steps down by itself if your graphics card can't keep full speed. Low is the arcade's own resolution with no edge smoothing, for handhelds such as the Steam Deck.", get_quality, set_quality, k_quality, enhanced_on),
    {IT_CHOICE, "Screen filter", "Sharp, smooth, simple scanlines, or the look of an arcade monitor: CRT (flat) or CRT (curved, like the tube's glass). The card on the left shows it on the paused game.",
     get_filter, set_filter, k_filter, NCH(k_filter), 0, 0, 0, nullptr, 0, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, 1},
    CHOICE("Frame pacing", "Arcade speed is the board's own rate. Vsync is smoother on 60 Hz screens but 0.1% fast.", get_pacing, set_pacing, k_pacing, nullptr),
    DCHOICE("Graphics card", "For PCs with more than one. Changes straight away.", get_gpu, set_gpu, count_gpus, name_gpu, nullptr),
    CHOICE("Light-gun border", "A white frame round the picture, which PC light guns such as Sinden need to find the screen.", get_gun_border, set_gun_border, k_gun_border, nullptr),
    CHOICE("Gun flash", "With every shot the arcade lights up the black background for one frame, so its light guns can sense dark parts of the screen. Mice, controllers and PC light guns don't need it.", get_gun_flash, set_gun_flash, k_gun_flash, nullptr),
    TOGGLE("Frame rate counter", "Shows frames per second in the corner of the screen.", get_fps, set_fps),
};
static const Item k_audio[] = {
    SLIDER("Volume", "Everything: music, voices and effects.", get_volume, set_volume, 0, 100, 5),
    SLIDER("Music", "The music, against the effects. The music is the CD audio on the arcade's disc.", get_music_volume, set_music_volume, 0, 100, 5),
    SLIDER("Effects", "Gunfire, hits, monsters and voices, against the music (the gun speakers have their own slider).", get_effects_volume, set_effects_volume, 0, 100, 5),
    SLIDER("Gun speaker", "Sounds the cabinet played from a small speaker inside each gun: gunshots and reload sounds. 50% is the usual level; 100% is four times louder.", get_gun_speaker, set_gun_speaker, 0, 100, 5),
    TOGGLE("Mute", "Silence all sound.", get_mute, set_mute),
    TOGGLE("Sound in the background", "Off: the game goes quiet while another window is in front, and the sound comes back when you return.", get_bg_sound, set_bg_sound),
    DCHOICE("Sound output", "Where the sound plays: speakers, headphones, a TV. Automatic follows the Windows default. Changes straight away.", get_audio_dev, set_audio_dev, count_audio_devs, name_audio_dev, nullptr),
};
static const Item k_controls[] = {
    CHOICE("Mice", "One player: the pointer is player 1's gun. One per player: each mouse's first click takes the next gun.", get_mice, set_mice, k_mice, nullptr),
    INFO("Guns with a mouse", "By default left fires, right reloads, middle is tilt / pump (players 1 and 3: hold to charge a power shot; player 2: pumps the shotgun); side buttons coin and Start. Change them: Show, Mouse buttons.", info_mice),
    SLIDER_EN("Mouse speed", "How far the sight moves per mouse movement. Light guns and tablets point directly.", get_mouse_speed, set_mouse_speed, 25, 400, 25, mice_each),
    CHOICE("Your seat", "Which cabinet position you play: players 1 and 3 have pistols (tilt charges a power shot), player 2 the shotgun (pump reloads). Anyone else playing on this PC takes the other seats in order.", get_seat, set_seat, k_seat, nullptr),
    TOGGLE("Show crosshairs", "The aiming sights ReNight draws (the arcade game has none: its guns pointed at the screen). A light gun never gets one; turn this off to hide them for mice and controllers too.", get_show_crosshairs, set_show_crosshairs),
    TOGGLE("Light-gun outputs", "For light guns with recoil, through Hook of the Reaper: tells it when each player fires, is hurt, and their ammo and life (MAME network outputs, this PC only, port 8000). Off unless you use it.", get_gun_outputs, set_gun_outputs),
    ACTION("Choose mice again", "Forget which mouse is whose; each one's next click takes the next free gun again.", act_reassign_mice, mice_each),
    INFO("Controllers", "Most controllers work: Xbox, PlayStation, Switch, 8BitDo, arcade sticks, USB pads. The first one connected is player 1, the second player 2, the third player 3.", info_controllers),
    CHOICEV("Player", "Whose keys and buttons to change. Each row shows the keyboard key, then the controller buttons.", get_player, set_player, k_player, view_player),
    CHOICEV("Control scheme", "Ready-made controller layouts. Change any control and this becomes Custom, which is kept for you.", get_scheme, set_scheme, k_scheme, view_pad),
    CHOICE("Show", "Five groups: the gun, the cabinet and sticks, the mouse buttons, the save state buttons, and mounted guns (arcade guns on a cabinet).", get_view, set_view, k_view, nullptr),
    // aiming and the gun's three controls (Evil Night: players 1 and 3 have pistols with a tilt switch, player 2 a
    // pump-action shotgun; the third control is the tilt switch or the pump, by seat)
    BINDV("Aim up", "Moves the gun sight up (keys, d-pad or stick). The mouse aims player 1 directly.", 0, view_play),
    BINDV("Aim down", "Moves the gun sight down.", 1, view_play),
    BINDV("Aim left", "Moves the gun sight left.", 2, view_play),
    BINDV("Aim right", "Moves the gun sight right.", 3, view_play),
    BINDV("Trigger", "Fires. (The mouse's buttons are set in Show: Mouse buttons.)", 4, view_play),
    BINDV("Reload", "Reloads the whole clip, as shooting off the screen does.", 5, view_play),
    BINDV("Tilt / pump", "Players 1 and 3 have pistols: hold this (on the cabinet, point the gun up) to charge a penetrating shot. Player 2 has the shotgun: this pumps it, reloading.", 6, view_play),
    // the cabinet's buttons, the sticks
    BINDV("Start", "The cabinet's Start button.", 8, view_rest),
    BINDV("Insert coin", "Puts a coin in.", 9, view_rest),
    CHOICEV("Left stick", "Whether the controller's left stick moves the gun sight.", get_lstick, set_lstick, k_role, view_rest),
    CHOICEV("Right stick", "Whether the controller's right stick moves the gun sight.", get_rstick, set_rstick, k_role, view_rest),
    SLIDERV("Stick speed", "How fast a stick moves the sight. The further you push, the faster it goes; held right over, it speeds up more.", get_stick_speed, set_stick_speed, 25, 300, 25, view_rest),
    SLIDERV("Stick dead zone", "How far a stick must move before it counts.", get_deadzone, set_deadzone, 10, 90, 5, view_rest),
    ACTIONV("Restore defaults", "All three players back to the Standard scheme and the original keys: arrows, Z X C, 1 5 (player 2: R F D G, A S Q, 2 6; player 3: I K J L, U O P, 3 7).", act_reset_binds, view_rest),
    // what each mouse button does (every mouse, every player)
    CHOICEV("Mouse: fire", "The mouse button that fires, on every mouse (and the one whose first click claims a gun).", get_mouse_fire, set_mouse_fire, k_mouse_btn, view_mouse),
    CHOICEV("Mouse: reload", "The mouse button that reloads.", get_mouse_reload, set_mouse_reload, k_mouse_btn, view_mouse),
    CHOICEV("Mouse: tilt / pump", "The mouse button for tilt (players 1 and 3: hold to charge a penetrating shot) or pump (player 2: reloads the shotgun).", get_mouse_bomb, set_mouse_bomb, k_mouse_btn, view_mouse),
    CHOICEV("Mouse: insert coin", "The mouse button that puts a coin in.", get_mouse_coin, set_mouse_coin, k_mouse_btn, view_mouse),
    CHOICEV("Mouse: Start", "The mouse button that presses Start.", get_mouse_start, set_mouse_start, k_mouse_btn, view_mouse),
    ACTIONV("Mouse defaults", "Left fires, right reloads, middle is tilt / pump, back side button coin, forward side button Start.", act_mouse_defaults, view_mouse),
    // the save state buttons (every player and the keyboard share them)
    DCHOICEV("Hold button", "The button you hold with the ones below. Start suits pads without View / Share. Pressed on its own it still does its usual job (a coin) when you let go.", get_ss_hold, set_ss_hold, count_hold, name_hold, view_ss),
    BINDV("Quick save", "Saves into the selected slot. To change it press a key, a button, or hold one button and press another.", SS_FIRST + 0, view_ss),
    BINDV("Quick load", "Loads the selected slot.", SS_FIRST + 1, view_ss),
    BINDV("Previous slot", "Selects the slot before.", SS_FIRST + 2, view_ss),
    BINDV("Next slot", "Selects the slot after.", SS_FIRST + 3, view_ss),
    BINDV("Undo load", "Goes back to just before the last load. Press again to redo it.", SS_FIRST + 4, view_ss),
    BINDV("Saves page", "Opens the page with all 8 slots.", SS_FIRST + 5, view_ss),
    // mounted guns (the player chosen above)
    CHOICEV("Gun type", "Mounted gun: an arcade gun fixed to a cabinet, through a board Windows sees as a game controller. The sight goes exactly where it points.", get_gun_type, set_gun_type, k_gun_type, view_mounted),
    DCHOICEV("Mounted device", "Which game controller is this player's gun. The gun itself is remembered, so it stays this player's when other devices come and go. Players can share a board that carries two or three guns.", get_mount_dev, set_mount_dev, count_mount_devs, name_mount_dev, view_mounted_on),
    DCHOICEV("Axes", "The two axes the gun uses. Most boards put the first gun on 1 and 2 (X and Y), a second gun on 3 and 4.", get_mount_axes, set_mount_axes, []() { return 4; }, [](int i) { return k_mount_axes[i & 3]; }, view_mounted_on),
    CHOICEV("Reverse X", "For guns wired the other way round: the sight moves left when the gun turns right.", get_mount_flip_x, set_mount_flip_x, k_offon, view_mounted_on),
    CHOICEV("Reverse Y", "For guns wired the other way round: the sight moves up when the gun tips down.", get_mount_flip_y, set_mount_flip_y, k_offon, view_mounted_on),
    CHOICEV("Steady aim", "Ignores the smallest movements of the gun, so the sight doesn't shake. Stronger steadies more but fine aiming moves in bigger steps.", get_mount_steady, set_mount_steady, k_steady, view_mounted_on),
    CHOICEV("Gun's own recoil", "Global VR Analog Guns: the gun kicks on every shot by itself, no other program needed. Turn off if Hook of the Reaper or another program drives its recoil.", get_mount_recoil, set_mount_recoil, k_offon, view_mounted_on),
    CHOICEV("Gun's ammo display", "Global VR Analog Guns: the two-digit display on the gun shows the bullets left (6 in a full pistol, 4 in the shotgun; 00 when not playing).", get_mount_ammo_display, set_mount_ammo_display, k_offon, view_mounted_on),
    {IT_INFO, "Reading", "What the gun reports now, and the buttons held. Move the gun and press its buttons to see which is which.", nullptr, nullptr, nullptr, 0, 0, 0, 0, nullptr, 0, nullptr, info_mounted, nullptr, nullptr, nullptr, nullptr, view_mounted_on},
    ACTIONV("Calibrate", "The menu closes: aim at the top-left corner and pull the trigger, then the bottom-right. Not needed if Windows' calibration already fits.", act_calibrate, view_mounted_on),
    ACTIONV("Clear calibration", "Forget the calibration: the whole of each axis is the whole picture again.", act_clear_calibration, view_mounted_on),
    DCHOICEV("Mounted: trigger", "The device's button that fires (and that answers the calibration). Shooting off the screen reloads, as on the cabinet.", get_mount_fire, set_mount_fire, count_joy_btns, name_joy_btn, view_mounted_on),
    DCHOICEV("Mounted: reload", "The device's button that reloads the whole clip, as shooting off the screen does.", get_mount_reload, set_mount_reload, count_joy_btns, name_joy_btn, view_mounted_on),
    DCHOICEV("Mounted: tilt / pump", "The device's button for tilt (players 1 and 3: hold to charge a penetrating shot) or pump (player 2: reloads the shotgun).", get_mount_tilt, set_mount_tilt, count_joy_btns, name_joy_btn, view_mounted_on),
    DCHOICEV("Mounted: insert coin", "The device's button that puts a coin in, if it has one.", get_mount_coin, set_mount_coin, count_joy_btns, name_joy_btn, view_mounted_on),
    DCHOICEV("Mounted: Start", "The device's button that presses Start, if it has one.", get_mount_start, set_mount_start, count_joy_btns, name_joy_btn, view_mounted_on),
    ACTIONV("Restore defaults", "All keys and buttons back to the defaults, the save state buttons too (View + RB save, View + LB load, View + left / right the slot, View + LT undo, View + Y the page; F5 F8 F6 F7 F4 F1).", act_reset_binds, view_ss),
};
// The System page (the old Game page): the arcade operator's settings (Test menu > GAME OPTIONS and SYSTEM
// OPTIONS > COIN/CREDIT SETTING), kept in the arcade's save memory, the board's region, the operator menu, and how
// this menu works.
#define RULES_WHEN " Applies from the next game."
static const Item k_system[] = {
    CHOICE("Free play", "On: Start alone begins a game, no coin needed. Off: insert a coin first, as in the arcade.", get_free_play, set_free_play, k_offon, rules_ready),
    CHOICE("Difficulty", "How tough the monsters are (the arcade's DIFFICULTY LEVEL)." RULES_WHEN, get_difficulty, set_difficulty, k_difficulty, rules_ready),
    CHOICE("Lives", "Lives each player starts with (PLAYER'S LIFE)." RULES_WHEN, get_lives, set_lives, k_lives, rules_ready),
    CHOICE("Blood colour", "The colour of the monsters' blood (BLOOD COLOR), as the arcade's operator menu names them.", get_blood, set_blood, k_blood, rules_ready),
    INFO("Arcade save memory", "Operator settings and high scores are kept between runs, in the game's own files (not touched during online play as the one joining).", info_save),
    ACTION("Arcade operator menu", "The cabinet's own test menu (the Test button, F2): settings, input and sound tests.", act_operator, offline),
    TOGGLE_EN("Pause in the background", "The game stands still while another window is in front, and carries on when you come back. Not during online play.", get_bg_pause, set_bg_pause, offline),
    // this menu
    CHOICE("Menu style", "Two steps: choose a section on the left, A to go in, B to come back. Quick: LB / RB change the section and the settings are chosen straight away. Tabs: as Quick, with the sections as tabs across the top, the preview bigger and the logo behind the settings.", get_menu_style, set_menu_style, k_menu_style, nullptr),
    TOGGLE("Menu mouse", "Shows the mouse pointer while this menu is open: point and click to choose, right click goes back, the wheel scrolls.", get_menu_mouse, set_menu_mouse),
    TOGGLE("Game buttons in the menu", "For arcade cabinets: the keys and buttons you set for playing also work this menu. Aim moves, the trigger chooses, reload goes back, tilt / pump changes section. The usual menu keys and buttons still work.", get_menu_game_buttons, set_menu_game_buttons),
    // cheats (cheats.cpp, as ReBusters 2nd's)
    TOGGLE_EN("Cheat: infinite lives", "No player ever loses a life. Not in online play.", get_cheat_lives, set_cheat_lives, offline),
    TOGGLE_EN("Cheat: infinite ammo", "The pistols and the shotgun never need reloading. Not in online play.", get_cheat_ammo, set_cheat_ammo, offline),
    TOGGLE_EN("Cheat: infinite credits", "With free play off, the credits never run out. Not in online play.", get_cheat_credits, set_cheat_credits, offline),
};
// Online play (netplay.cpp). Hosting and joining restart the game: both players' machines start from power on
// with the host's settings, which is what keeps them identical.
static const Item k_online[] = {
    INFO("Status", "Experimental. Two players over the internet or a home network, each on their own PC with their own mouse, controller or keys.", info_online),
    ACTION("Host a game", "You play from your seat (Controls > Your seat). The game restarts and waits; the other player joins with your address.", act_host, offline),
    TEXT("Address to join", "The host's address, such as 192.168.1.20. Enter to type it, Ctrl+V to paste.", get_address, set_address, offline),
    ACTION("Join a game", "You play from your seat (Controls > Your seat), or the next one along if the host has it, with the host's game settings and saved scores. The game restarts and connects to that address.", act_join, can_join),
    CHOICE("Input delay", "Frames before the game sees a button press, for both players (the host's choice; the game runs 30 frames a second). 2 suits a home network or a nearby player; raise it if the picture often jumps.", get_online_delay, set_online_delay, k_delay, offline),
    INFO("This PC's address", "For a player on your network. Over the internet they need your public address, and your router must forward this port.", info_address),
    ACTION("Leave the online game", "Ends the online game for both players and restarts for ordinary play.", act_leave, online),
};

// The sections, listed down the left (in the order of ui.h's UI_PAGE_*), each with a symbol and a line under its title.
struct Section { const char* name; const Item* items; int n; const char* icon; const char* blurb; };
static const Section k_sections[] = {
    {"RESUME", nullptr, 0, "\xE2\x96\xB6", "Back to the game."},
    {"SAVE STATES", nullptr, 0, "\xE2\x97\xA7", "Eight slots, each with a picture of its moment."},   // a grid (draw_saves, saves_key)
    {"PICTURE", k_picture, NCH(k_picture), "\xE2\x96\xA3", "Display, graphics and the light-gun border."},
    {"SOUND", k_audio, NCH(k_audio), "\xE2\x99\xAA", "Music, effects and the guns' own speakers."},
    {"CONTROLS", k_controls, NCH(k_controls), "\xE2\x9C\x9A", "Mice, keys and controller buttons, for each player and for save states."},
    {"SYSTEM", k_system, NCH(k_system), "\xE2\x98\x85", "The arcade's settings, its operator menu, and how this menu works."},
    {"ONLINE", k_online, NCH(k_online), "\xE2\x87\x84", "Two players, each on their own PC."},
    {"QUIT", nullptr, 0, "\xE2\x8F\xBB", "Back to the game, restart, or quit."},
};
#define NSECT 8
#define SECT_RESUME 0               // (= UI_PAGE_RESUME)
#define SECT_SAVES 1                // (= UI_PAGE_SAVES)
#define SECT_QUIT 7                 // (= UI_PAGE_QUIT)
static int has_page(int sect) { return sect != SECT_RESUME && sect != SECT_QUIT; }

// The Quit box (QUIT, A): three choices, the first chosen when it opens so a stray press changes nothing.
static int g_quitbox, g_quit_cur;
static const char* const k_quit_choice[] = {"Back to the game", "Restart game", "Quit to desktop"};
#define NSLOTS 8
#define MAXROWS 32

static int choice_count(const Item* it) { return it->dyn_count ? it->dyn_count() : it->nchoices; }
static const char* choice_name(const Item* it, int v) {
    int n = choice_count(it);
    if (v < 0 || v >= n) v = 0;
    return it->dyn_name ? it->dyn_name(v) : it->choices[v];
}

// ---------------------------------------------------------------- state
static int g_open;              // target state
static float g_t;               // 0 closed .. 1 open (animated)
static int g_sect = UI_PAGE_PICTURE, g_row[NSECT], g_top[NSECT];
static float g_sel_y;                     // animated: the chosen row's highlight
static float g_knob[NSECT][MAXROWS];      // toggle knob / slider animation
static int g_device = UI_DEV_KEYBOARD;
static float g_flash;                     // value-change pulse
static float g_time;                      // seconds, for gentle pulsing
static float g_cat_y;                     // animated: the chosen section's bar on the left
static float g_fx;                        // animated g_focus: 0 the list is lit, 1 the page is lit (two-step menu)
static float g_pvis = 1;                  // animated: 1 the page panel is on show, 0 slid away (RESUME, QUIT)
static float g_enter_flash;               // the chosen section's bar flashes as A goes into it
static float g_qbox_t;                    // the Quit box appearing
static int g_inside_next;                 // ui_menu_set_page: open straight inside that page

// two-step menu (Menu style: Two steps): is the page being worked (1), or the list on the left (0)?
static int two_step(void) { return g_settings.menu_style == 0; }
static int inside(void) { return !two_step() || g_focus; }
// Tabs (Menu style: Tabs): works as Quick, drawn with the sections in a band across the top
static int tabs_style(void) { return g_settings.menu_style == 2; }
#define TAB_BAND 190.0f                   // the band's height
static float g_tab_x, g_tab_w;            // animated: the chosen tab's bar

struct Toast { char text[96]; float age, life; };

// ---- the mouse (Menu mouse, ui_mouse): where the menu drew its clickable parts on the last frame
// HIT_TAB: a section in the list on the left; HIT_TAB_STEP: Q / E in the bar along the bottom; HIT_HINT: another
// hint in that bar (index: the menu key it stands for); HIT_SLOT: a card on the SAVE STATES page; HIT_QUIT: a
// choice in the Quit box; HIT_ROW / LEFT / RIGHT / SLIDER: a row on a page, its arrows, its slider.
enum { HIT_TAB = 1, HIT_TAB_STEP, HIT_SLOT, HIT_HINT, HIT_QUIT, HIT_ROW, HIT_LEFT, HIT_RIGHT, HIT_SLIDER };
struct Hit { float x, y, w, h; int kind, index; };
static Hit g_hits[96];
static int g_nhits;
static float g_mx = -1, g_my = -1;        // the pointer over the menu (-1: not in use, or the controller took over)
static void add_hit(float x, float y, float w, float h, int kind, int index) {
    if (g_settings.menu_mouse && g_nhits < (int)(sizeof g_hits / sizeof g_hits[0])) g_hits[g_nhits++] = {x, y, w, h, kind, index};
}
static const Hit* hit_at(float x, float y) {
    for (int i = g_nhits - 1; i >= 0; i--) {       // the last drawn wins (an arrow over its row, the Quit box over all)
        const Hit& h = g_hits[i];
        if (x >= h.x && x < h.x + h.w && y >= h.y && y < h.y + h.h) return &h;
    }
    return nullptr;
}
static int hovered(int kind, int index) {
    if (g_mx < 0 || !g_settings.menu_mouse) return 0;
    const Hit* h = hit_at(g_mx, g_my);
    return h && h->kind == kind && h->index == index;
}
// a soft glow behind what the pointer is on, so it is clear what a click will do
static void hover_glow(float x, float y, float w, float h, float r, float a) {
    uip_rect(x, y, w, h, r, fade(0xFFFFFF16u, a), fade(0xFFFFFF0Cu, a), 1, fade(0xFFFFFF22u, a), 0);
}
static Toast g_toasts[4];

// save states: the chosen card on the SAVES page, a press waiting for its second press (Y deletes;
// X replaces a filled slot at once), and the notice with a slot's picture (ui_slot_popup)
static int g_slot_cur, g_slot_armed;
static float g_slot_sel_x, g_slot_sel_y;
struct SlotPopup { int cell; char title[32], line[64]; float age = 99; };
static SlotPopup g_popup;

static const Item* g_cap_item;            // the control whose key and buttons are being changed (the editing box)
// a line being typed (IT_TEXT)
static const Item* g_edit;
static char g_edit_buf[64];
// message box and notice (ui_dialog, ui_notice)
static int g_dlg;
static char g_dlg_title[64], g_dlg_body[640], g_dlg_key[16], g_dlg_label[64], g_notice[96];

void ui_init(const UiHost* host) { H = host; }

static int item_visible(const Item* it) { return !it->visible || it->visible(); }
static int item_enabled(const Item* it) {
    return item_visible(it) && it->type != IT_INFO && (!it->enabled || it->enabled());
}

static void select_valid(int dir) {
    const Section* s = &k_sections[g_sect];
    if (s->n == 0) { g_row[g_sect] = 0; return; }     // (the SAVES page has cards, not rows; RESUME and QUIT none)
    int r = g_row[g_sect];
    for (int k = 0; k < s->n; k++) {
        if (r < 0) r = s->n - 1;
        if (r >= s->n) r = 0;
        if (item_enabled(&s->items[r])) break;
        r += dir ? dir : 1;
    }
    g_row[g_sect] = r < 0 ? 0 : r >= s->n ? s->n - 1 : r;
}

int ui_text_editing(void) { return g_open && g_edit != nullptr; }
void ui_text_input(int ch) {
    if (!g_edit) return;
    size_t n = strlen(g_edit_buf);
    if (ch == 8) { if (n) g_edit_buf[n - 1] = 0; }
    else if (ch == 13) { g_edit->text_set(g_edit_buf); g_edit = nullptr; g_flash = 1; }
    else if (ch == 27) g_edit = nullptr;
    else if (ch > 32 && ch < 127 && n + 2 < sizeof g_edit_buf) { g_edit_buf[n] = (char)ch; g_edit_buf[n + 1] = 0; }
}

void ui_dialog(const char* title, const char* body, const char* key, const char* label) {
    g_dlg = title != nullptr;
    if (!title) return;
    snprintf(g_dlg_title, sizeof g_dlg_title, "%s", title);
    snprintf(g_dlg_body, sizeof g_dlg_body, "%s", body ? body : "");
    snprintf(g_dlg_key, sizeof g_dlg_key, "%s", key ? key : "");
    snprintf(g_dlg_label, sizeof g_dlg_label, "%s", label ? label : "");
}
void ui_notice(const char* text) { snprintf(g_notice, sizeof g_notice, "%s", text ? text : ""); }

void ui_menu_toggle(int device) {
    g_device = device;
    g_open = !g_open;
    g_quitbox = 0;
    g_edit = nullptr;
    g_mx = g_my = -1;
    if (g_open) {
        // the two-step menu opens on the list (the last section used), unless a page was asked for (the saves
        // button opens SAVE STATES ready to use)
        g_focus = g_inside_next && has_page(g_sect);
        g_fx = (float)g_focus;
        g_pvis = has_page(g_sect) ? 1.0f : 0.0f;
        select_valid(1);
        uip_art_next();
    }
    g_inside_next = 0;
}
void ui_menu_set_page(int page) {
    if (page >= 0 && page < NSECT) { g_sect = page; select_valid(1); g_inside_next = 1; }
    if (page == SECT_SAVES && H) g_slot_cur = H->slot_selected() - 1;
}
void ui_menu_set_focus(int in) { g_focus = in && has_page(g_sect); g_fx = (float)g_focus; }
void ui_menu_test_row(const char* label) {
    const Section* s = &k_sections[g_sect];
    for (int r = 0; r < s->n; r++)
        if (!strcmp(s->items[r].label, label)) g_row[g_sect] = r;
}
// Peek: while Y (P on the keyboard, the middle mouse button with Menu mouse) is held, the menu fades away and the
// paused game shows full size with the settings as they are now; letting go brings the menu back as it was.
// Not on SAVE STATES (Y deletes there), nor while the Quit box, a text box, a message or a new button is waited on.
static int g_peek_hold, g_peek_forced;
static float g_peek_t, g_peek_age;          // fade (0 menu, 1 peeking), seconds held
static bool peek_allowed(void) {
    return g_open && g_t > 0.5f && g_sect != SECT_SAVES && !g_quitbox && !g_edit && !g_dlg && !(H && H->capturing() >= 0);
}
void ui_menu_peek(int held) { g_peek_hold = (held || g_peek_forced) && peek_allowed(); }
void ui_menu_test_peek(void) { g_peek_forced = 1; }
int ui_menu_mouse_on(void) { return g_open && g_settings.menu_mouse; }
int ui_menu_pointer_shown(void) { return ui_menu_mouse_on() && g_mx >= 0; }

// a different section (the list's up / down, LB / RB from anywhere): a section without a page can't be inside
static void go_section(int sect) {
    g_sect = (sect + NSECT) % NSECT;
    g_slot_armed = 0;
    if (!has_page(g_sect)) g_focus = 0;
    select_valid(1);
}
// A on a section: RESUME goes back to the game, QUIT opens its box, the others are gone into
static void enter_section(void) {
    if (g_sect == SECT_RESUME) { g_open = 0; return; }
    if (g_sect == SECT_QUIT) { g_quitbox = 1; g_quit_cur = 0; g_qbox_t = 0; return; }
    g_focus = 1;
    g_enter_flash = 1;
    select_valid(1);
}
static int quit_choice_ok(int i) { return i != 1 || offline(); }    // (no restarting in an online game)
static void quitbox_key(int key) {
    switch (key) {
    case UI_UP: do g_quit_cur = (g_quit_cur + 2) % 3; while (!quit_choice_ok(g_quit_cur)); break;
    case UI_DOWN: do g_quit_cur = (g_quit_cur + 1) % 3; while (!quit_choice_ok(g_quit_cur)); break;
    case UI_OK:
        g_quitbox = 0;
        if (g_quit_cur == 0) g_open = 0;
        else if (g_quit_cur == 1) { g_open = 0; H->restart(); }
        else H->quit();
        break;
    case UI_BACK: g_quitbox = 0; break;
    case UI_CLOSE: g_quitbox = 0; g_open = 0; break;
    }
}
int ui_menu_visible(void) { return g_open || g_t > 0.001f; }
int ui_menu_wants_pause(void) { return g_open || g_t > 0.001f; }
float ui_backdrop(void) { return ease_out(g_t) * (1 - g_peek_t); }

void ui_toast_for(const char* msg, float seconds) {
    for (int i = 3; i > 0; i--) g_toasts[i] = g_toasts[i - 1];
    snprintf(g_toasts[0].text, sizeof g_toasts[0].text, "%s", msg);
    g_toasts[0].age = 0;
    g_toasts[0].life = seconds;
}
void ui_toast(const char* msg) { ui_toast_for(msg, 3.0f); }
void ui_toast_clear(void) { for (auto& t : g_toasts) t.life = 0; }

void ui_slot_popup(int cell, const char* title, const char* line) {
    g_popup.cell = cell;
    snprintf(g_popup.title, sizeof g_popup.title, "%s", title ? title : "");
    snprintf(g_popup.line, sizeof g_popup.line, "%s", line ? line : "");
    g_popup.age = 0;
}

// The SAVES page: A / Enter loads the chosen slot and goes back to the game, X / F5 saves the moment the menu was
// opened into it (a filled slot is replaced at once), Y / Delete deletes (after a second press). The slot
// used last here becomes the quick slot.
static void saves_key(int key) {
    const int n = g_slot_cur + 1, armed = g_slot_armed;
    const int st = H->slot_state(n), allowed = H->slots_allowed();
    if (key != UI_X && key != UI_Y) g_slot_armed = 0;
    switch (key) {
    case UI_LEFT: g_slot_cur = (g_slot_cur / 4) * 4 + (g_slot_cur % 4 + 3) % 4; break;
    case UI_RIGHT: g_slot_cur = (g_slot_cur / 4) * 4 + (g_slot_cur % 4 + 1) % 4; break;
    case UI_UP: case UI_DOWN: g_slot_cur = (g_slot_cur + 4) % NSLOTS; break;
    case UI_PREV_TAB: go_section(g_sect - 1); break;
    case UI_NEXT_TAB: go_section(g_sect + 1); break;
    case UI_OK:
        if (!allowed) break;
        H->slot_select(n);
        H->slot_load(n);               // (says why when the slot can't be loaded)
        if (st == 1) g_open = 0;
        break;
    case UI_X:
        if (!allowed) break;
        g_slot_armed = 0;              // saves (or replaces) at once: the owner chose "never ask" (2026-12-04)
        H->slot_select(n);
        H->slot_save(n);
        g_flash = 1;
        break;
    case UI_Y:
        if (st == 0) break;
        if (armed != 'Y') { g_slot_armed = 'Y'; break; }
        g_slot_armed = 0;
        H->slot_delete(n);
        break;
    case UI_BACK: if (two_step()) g_focus = 0; else g_open = 0; break;
    case UI_CLOSE: g_open = 0; break;
    }
}

static void change(const Item* it, int dir) {
    if (!it->get || !it->set) return;
    int v = it->get();
    if (it->type == IT_CHOICE) { int n = choice_count(it); v = (v + dir + n) % n; }
    else if (it->type == IT_TOGGLE) v = !v;
    else if (it->type == IT_SLIDER) {
        v += dir * it->step;
        if (v < it->lo) v = it->lo;
        if (v > it->hi) v = it->hi;
        if (v == it->get()) return;
    }
    it->set(v);
    g_flash = 1;
}

void ui_key(int key, int device) {
    g_device = device;
    if (device == UI_DEV_PAD) g_mx = g_my = -1;     // the controller took over: the pointer hides until it moves
    if (!g_open) return;
    if (H->capturing() >= 0) return;               // waiting for a key or button press to remap
    if (g_edit) return;                            // typing: the platform sends characters to ui_text_input
    if (g_quitbox) { quitbox_key(key); return; }
    if (!inside()) {
        // two-step menu, choosing a section: up / down (or LB / RB) move, A or right goes in, B goes back to the game
        switch (key) {
        case UI_UP: case UI_PREV_TAB: go_section(g_sect - 1); break;
        case UI_DOWN: case UI_NEXT_TAB: go_section(g_sect + 1); break;
        case UI_OK: case UI_RIGHT: enter_section(); break;
        case UI_BACK: case UI_CLOSE: g_open = 0; break;
        }
        return;
    }
    if (g_sect == SECT_SAVES) { saves_key(key); return; }
    if (!has_page(g_sect)) {
        // the quick menu on RESUME or QUIT: A does it, LB / RB move on
        switch (key) {
        case UI_OK: enter_section(); break;
        case UI_PREV_TAB: go_section(g_sect - 1); break;
        case UI_NEXT_TAB: go_section(g_sect + 1); break;
        case UI_BACK: case UI_CLOSE: g_open = 0; break;
        }
        return;
    }
    const Section* s = &k_sections[g_sect];
    const Item* it = &s->items[g_row[g_sect]];
    switch (key) {
    case UI_UP: g_row[g_sect]--; select_valid(-1); break;
    case UI_DOWN: g_row[g_sect]++; select_valid(1); break;
    case UI_LEFT: if (it->type == IT_CHOICE || it->type == IT_SLIDER) change(it, -1); break;
    case UI_RIGHT: if (it->type != IT_ACTION && it->type != IT_BINDING) change(it, 1); break;
    case UI_PREV_TAB: go_section(g_sect - 1); break;
    case UI_NEXT_TAB: go_section(g_sect + 1); break;
    case UI_OK:
        if (it->type == IT_ACTION) it->action();
        else if (it->type == IT_BINDING) { g_cap_item = it; H->start_capture(bind_action(it)); }
        else if (it->type == IT_TEXT) { g_edit = it; snprintf(g_edit_buf, sizeof g_edit_buf, "%s", it->text_get()); }
        else if (it->type == IT_TOGGLE || it->type == IT_CHOICE) change(it, 1);
        break;
    case UI_BACK: if (two_step()) g_focus = 0; else g_open = 0; break;
    case UI_CLOSE: g_open = 0; break;
    }
    // an action may have disabled the row it was on (e.g. "Restart now to apply")
    if (g_open && has_page(g_sect) && k_sections[g_sect].n && !item_enabled(&k_sections[g_sect].items[g_row[g_sect]])) select_valid(1);
}

// The mouse (Menu mouse on): pointing at a row on the page being worked chooses it; a click on a section goes into
// it (RESUME and QUIT act), on a row goes into its page and chooses it (a second click does it), on arrows,
// sliders, cards and hints does what they show. Right click goes back, the wheel moves up and down.
void ui_mouse(int event, float x, float y) {
    if (!g_open || !g_settings.menu_mouse || g_dlg || g_t < 0.5f) return;
    if (H->capturing() >= 0) return;               // the box for changing a control listens to keys and buttons
    if (g_edit) {                                  // typing an address: right click cancels, the rest waits
        if (event == UI_MOUSE_RIGHT) g_edit = nullptr;
        return;
    }
    g_device = UI_DEV_KEYBOARD;                    // the hints show keys, not controller buttons
    g_mx = x; g_my = y;
    switch (event) {
    case UI_MOUSE_RIGHT: ui_key(UI_BACK, UI_DEV_KEYBOARD); return;
    case UI_MOUSE_WHEEL_UP: ui_key(UI_UP, UI_DEV_KEYBOARD); return;
    case UI_MOUSE_WHEEL_DOWN: ui_key(UI_DOWN, UI_DEV_KEYBOARD); return;
    }
    const Hit* h = hit_at(x, y);
    if (!h) return;
    if (g_quitbox) {
        if (h->kind != HIT_QUIT || !quit_choice_ok(h->index)) return;
        g_quit_cur = h->index;
        if (event == UI_MOUSE_LEFT) quitbox_key(UI_OK);
        return;
    }
    const Section* s = &k_sections[g_sect];
    const bool row_hit = h->kind >= HIT_ROW && has_page(g_sect) && h->index >= 0 && h->index < s->n;
    // pointing at a row (or its arrows or slider) on the page being worked chooses it, as the arrow keys would
    if (row_hit && inside() && item_enabled(&s->items[h->index])) g_row[g_sect] = h->index;
    if (event != UI_MOUSE_LEFT) return;
    if (row_hit && !inside()) {                     // a click on the dimmed page goes into it
        if (item_enabled(&s->items[h->index])) g_row[g_sect] = h->index;
        enter_section();
        return;
    }
    switch (h->kind) {
    case HIT_TAB:                                   // a section: go into it (RESUME and QUIT do what they say)
        if (g_sect != h->index) go_section(h->index);
        if (two_step() || !has_page(g_sect)) enter_section();
        break;
    case HIT_TAB_STEP: ui_key(h->index < 0 ? UI_PREV_TAB : UI_NEXT_TAB, UI_DEV_KEYBOARD); break;
    case HIT_SLOT:
        if (!inside()) { enter_section(); g_slot_cur = h->index; break; }
        if (g_slot_cur != h->index) { g_slot_cur = h->index; g_slot_armed = 0; }
        else ui_key(UI_OK, UI_DEV_KEYBOARD);       // a second click on the chosen card loads it
        break;
    case HIT_HINT: ui_key(h->index, UI_DEV_KEYBOARD); break;
    case HIT_ROW: if (item_enabled(&s->items[h->index])) ui_key(UI_OK, UI_DEV_KEYBOARD); break;
    case HIT_LEFT: ui_key(UI_LEFT, UI_DEV_KEYBOARD); break;
    case HIT_RIGHT: ui_key(UI_RIGHT, UI_DEV_KEYBOARD); break;
    case HIT_SLIDER: {                              // the value where the slider was clicked
        const Item* it = &s->items[h->index];
        float k = (x - (h->x + 12)) / (h->w - 24);
        k = k < 0 ? 0 : k > 1 ? 1 : k;
        int v = it->lo + (int)lroundf(k * (float)(it->hi - it->lo) / (float)it->step) * it->step;
        if (v > it->hi) v = it->hi;
        if (v != it->get()) { it->set(v); g_flash = 1; }
        break;
    }
    }
}

void ui_update(float dt) {
    if (dt > 0.1f) dt = 0.1f;
    g_t += (g_open ? 1 : -1) * dt / (g_open ? 0.22f : 0.16f);
    if (g_t < 0) g_t = 0;
    if (g_t > 1) g_t = 1;
    g_flash = approach(g_flash, 0, dt, 6);
    g_enter_flash = approach(g_enter_flash, 0, dt, 5);
    g_fx = approach(g_fx, inside() && two_step() ? 1.0f : two_step() ? 0.0f : 1.0f, dt, 14);   // about 0.2 s
    g_pvis = approach(g_pvis, has_page(g_sect) ? 1.0f : 0.0f, dt, 12);
    g_qbox_t = g_quitbox ? approach(g_qbox_t, 1, dt, 12) : 0;
    if (!peek_allowed()) g_peek_hold = 0;
    g_peek_t = approach(g_peek_t, g_peek_hold ? 1.0f : 0.0f, dt, 16);
    g_peek_age = g_peek_hold ? g_peek_age + dt : 0;
    g_time += dt;
    if (!g_open) g_edit = nullptr;
    for (auto& t : g_toasts) t.age += dt;
    g_popup.age += dt;
    for (int s = 0; s < NSECT; s++)
        for (int r = 0; r < k_sections[s].n; r++) {
            const Item* it = &k_sections[s].items[r];
            float target = 0;
            if (it->type == IT_TOGGLE) target = (float)it->get();
            else if (it->type == IT_SLIDER) target = (float)(it->get() - it->lo) / (float)(it->hi - it->lo);
            g_knob[s][r] = approach(g_knob[s][r], target, dt, 18);
        }
}

// ---------------------------------------------------------------- drawing helpers
static void text_c(float cx, float y, int font, uint32_t col, const char* s) { uip_text(cx - uip_text_w(font, s) / 2, y, font, col, s); }
static void text_r(float rx, float y, int font, uint32_t col, const char* s) { uip_text(rx - uip_text_w(font, s), y, font, col, s); }
static float vcenter(float y, float h, int font) { return y + (h - uip_line_h(font)) / 2; }

// a controller button drawn like the real thing: coloured face buttons (Xbox letters; PlayStation's symbols in
// their colours on a dark button; a Switch pad's plain dark letters), dark shoulder buttons
static float button_glyph(float x, float cy, const char* name, float a, int right_align) {
    uint32_t face = 0, sym = 0;
    const bool plain = H->pad_plain_letters && H->pad_plain_letters();
    if (!strcmp(name, PAD_LABEL_CROSS)) sym = 0x8FB4F0FFu;
    else if (!strcmp(name, PAD_LABEL_CIRCLE)) sym = 0xF0767AFFu;
    else if (!strcmp(name, PAD_LABEL_SQUARE)) sym = 0xE59AD2FFu;
    else if (!strcmp(name, PAD_LABEL_TRIANGLE)) sym = 0x4FD1B0FFu;
    else if (!strcmp(name, "A")) face = plain ? 1 : 0x5DBB63FFu;
    else if (!strcmp(name, "B")) face = plain ? 1 : 0xE05C5CFFu;
    else if (!strcmp(name, "X")) face = plain ? 1 : 0x4A90E2FFu;
    else if (!strcmp(name, "Y")) face = plain ? 1 : 0xE8C447FFu;
    float h = 32, w;
    if (sym || face == 1) {          // a round dark button with a coloured symbol (or a white letter)
        w = h;
        if (right_align) x -= w;
        uip_rect(x, cy - h / 2, w, h, h / 2, fade(0x2A2D38FFu, a), fade(0x1C1E26FFu, a), 1, fade(0xFFFFFF2Eu, a), 0);
        const int font = sym ? UI_FONT_BODY : UI_FONT_SMALL;
        text_c(x + w / 2, vcenter(cy - h / 2, h, font), font, fade(sym ? sym : COL_TEXT, a), name);
    } else if (face) {
        w = h;
        if (right_align) x -= w;
        uip_rect(x, cy - h / 2, w, h, h / 2, fade(face, a), fade(mix(face, 0x000000FFu, 0.25f), a), 0, 0, 0);
        text_c(x + w / 2, vcenter(cy - h / 2, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(0x101114FFu, a), name);
    } else {
        w = uip_text_w(UI_FONT_SMALL, name) + 22;
        if (right_align) x -= w;
        uip_rect(x, cy - h / 2, w, h, 8, fade(0x3A3E4CFFu, a), fade(0x2A2D38FFu, a), 1, fade(0xFFFFFF22u, a), 0);
        text_c(x + w / 2, vcenter(cy - h / 2, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT, a), name);
    }
    return w;
}

static float key_glyph_w(const char* name) {
    float h = 30, w = uip_text_w(UI_FONT_SMALL, name) + 20;
    return w < h ? h : w;
}
static float key_glyph(float x, float cy, const char* name, float a) {
    float h = 30, w = key_glyph_w(name);
    uip_rect(x, cy - h / 2, w, h, 6, fade(0xE9EAEEFFu, a), fade(0xC9CBD3FFu, a), 0, 0, 0);
    text_c(x + w / 2, vcenter(cy - h / 2, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(0x15161BFFu, a), name);
    return w;
}

// an Xbox button name as printed on the controller in use (Cross, L1...)
static const char* pad_label(const char* xbox_name) { return H->pad_label ? H->pad_label(xbox_name) : xbox_name; }

static float hint(float x, float cy, const char* glyph_pad, const char* glyph_key, const char* label, float a, int uikey = -1) {
    if (uikey >= 0 && g_device != UI_DEV_PAD) {    // a button for the mouse: does what its key does
        const float tw = key_glyph_w(glyph_key) + 10 + uip_text_w(UI_FONT_SMALL, label);
        add_hit(x - 10, cy - 24, tw + 20, 48, HIT_HINT, uikey);
        if (hovered(HIT_HINT, uikey)) hover_glow(x - 10, cy - 24, tw + 20, 48, 12, a);
    }
    float w = g_device == UI_DEV_PAD ? button_glyph(x, cy, pad_label(glyph_pad), a, 0) : key_glyph(x, cy, glyph_key, a);
    uip_text(x + w + 10, vcenter(cy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, a), label);
    return w + 10 + uip_text_w(UI_FONT_SMALL, label) + 34;
}

// ---------------------------------------------------------------- save states
// A slot's picture inside a box, keeping its shape (black bars where it doesn't fill it).
static void slot_picture(int cell, float x, float y, float w, float h, float radius, float a) {
    uip_rect(x, y, w, h, radius, fade(0x000000FFu, a), fade(0x000000FFu, a), 0, 0, 0);
    const int asp = uip_thumb_aspect_x1000(cell);
    if (!asp) return;
    float pw = w, ph = w * 1000.0f / (float)asp;
    if (ph > h) { ph = h; pw = h * (float)asp / 1000.0f; }
    uip_thumb(cell, x + (w - pw) / 2, y + (h - ph) / 2, pw, ph, pw >= w - 0.5f && ph >= h - 0.5f ? radius : 2, a);
}

// The help line at the bottom of the panel: broken at spaces into as many lines as it needs (up to three).
static void help_line(float px, float fy, float W, const char* help, float a) {
    const float maxw = W - 140;
    std::string rest = help, lines[3];
    int n = 0;
    while (!rest.empty() && n < 3) {
        if (n == 2 || uip_text_w(UI_FONT_SMALL, rest.c_str()) <= maxw) { lines[n++] = rest; break; }
        std::string first;
        for (size_t sp = rest.find(' '); sp != std::string::npos; sp = rest.find(' ', sp + 1)) {
            if (uip_text_w(UI_FONT_SMALL, rest.substr(0, sp).c_str()) > maxw) break;
            first = rest.substr(0, sp);
        }
        if (first.empty()) first = rest;
        lines[n++] = first;
        rest = rest.size() > first.size() ? rest.substr(first.size() + 1) : std::string();
    }
    const float lh = uip_line_h(UI_FONT_SMALL);
    float y = fy + (n <= 1 ? 24 : n == 2 ? 10 : 2);
    for (int i = 0; i < n; i++, y += lh) uip_text(px + 62, y, UI_FONT_SMALL, fade(COL_TEXT_DIM, a), lines[i].c_str());
}

// The SAVES page: 8 cards in two rows of four, each with the slot's picture, its number and when it was saved.
static void draw_saves(float px, float py, float W, float Hh, float a) {
    const int allowed = H->slots_allowed(), quick = H->slot_selected();
    const float gx = 20, gy = 24, x0 = px + 58, y0 = py + (tabs_style() ? 96 : 150);
    const float cw = (W - 116 - 3 * gx) / 4, pic_h = cw * 0.66f + 20, ch = pic_h + 76;
    const float a_off = allowed ? a : a * 0.45f;
    for (int i = 0; i < NSLOTS; i++) {
        const int n = i + 1, st = H->slot_state(n), sel = i == g_slot_cur;
        const float x = x0 + (float)(i % 4) * (cw + gx), y = y0 + (float)(i / 4) * (ch + gy);
        add_hit(x, y, cw, ch, HIT_SLOT, i);
        uip_rect(x, y, cw, ch, 14, fade(0xFFFFFF10u, a_off), fade(0xFFFFFF06u, a_off), 1, fade(0xFFFFFF1Cu, a_off), 0);
        if (!sel && hovered(HIT_SLOT, i)) hover_glow(x, y, cw, ch, 14, a);
        if (st == 0) {
            uip_rect(x + 10, y + 10, cw - 20, pic_h - 20, 9, fade(0x0B0C10FFu, a_off), fade(0x0B0C10FFu, a_off), 1.5f, fade(0xFFFFFF22u, a_off), 0);
            text_c(x + cw / 2, vcenter(y + 10, pic_h - 20, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT_OFF, a_off), "Empty");
        } else {
            slot_picture(i, x + 10, y + 10, cw - 20, pic_h - 20, 9, st == 1 ? a_off : a_off * 0.5f);
        }
        char t[24];
        snprintf(t, sizeof t, "Slot %d", n);
        uip_text(x + 16, y + pic_h - 2, UI_FONT_BODY, fade(sel ? COL_TEXT : 0xC9CDD6FFu, a_off), t);
        if (n == quick) {                // the quick slot: a small tag beside its name (on its picture when narrow)
            const char* q = "QUICK";
            const float qw = uip_text_w(UI_FONT_SMALL, q) + 18;
            const float qy = x + 16 + uip_text_w(UI_FONT_BODY, t) + 10 > x + cw - 14 - qw ? y + 16 : y + pic_h + 2;
            const bool on_pic = qy < y + pic_h;     // (dark behind it there, so it reads over the picture)
            uip_rect(x + cw - 14 - qw, qy, qw, 28, 14, fade(on_pic ? 0x0D0E14E8u : ACC(0x30u), a_off), fade(on_pic ? 0x0D0E14E8u : ACC(0x20u), a_off),
                     1, fade(ACC(0x60u), a_off), 0);
            text_c(x + cw - 14 - qw / 2, vcenter(qy, 28, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_GOLD, a_off), q);
        }
        // the date and time it was saved (just the date when the card is too narrow), or why it can't be loaded
        std::string sub = st == 0 ? "" : st == 1 ? H->slot_when(n) : st == 2 ? "Older version: can't load" : "Damaged";
        if (st == 1 && uip_text_w(UI_FONT_SMALL, sub.c_str()) > cw - 28 && sub.find(' ') != std::string::npos)
            sub = sub.substr(0, sub.find(' '));
        else if (st == 2 && uip_text_w(UI_FONT_SMALL, sub.c_str()) > cw - 28) sub = "Older version";
        uip_text(x + 16, y + pic_h + 36, UI_FONT_SMALL, fade(st >= 2 ? COL_RED : COL_TEXT_DIM, a_off), sub.c_str());
        if (sel && g_slot_sel_x == 0) { g_slot_sel_x = x; g_slot_sel_y = y; }
    }
    {   // the chosen card: a gold frame that glides from card to card
        const float tx = x0 + (float)(g_slot_cur % 4) * (cw + gx), ty = y0 + (float)(g_slot_cur / 4) * (ch + gy);
        g_slot_sel_x = approach(g_slot_sel_x, tx, 1.0f / 60, 22);
        g_slot_sel_y = approach(g_slot_sel_y, ty, 1.0f / 60, 22);
        const float la = a * (two_step() ? g_fx : 1.0f);     // (not while the page is only a preview)
        uip_rect(g_slot_sel_x - 3, g_slot_sel_y - 3, cw + 6, ch + 6, 16, fade(ACC(0x18u), la), fade(ACC(0x0Cu), la), 2.5f,
                 fade(mix(COL_GOLD, 0xFFFFFFFFu, g_flash * 0.6f), la), 0);
    }
    if (!allowed) {
        const char* m = "Not available while playing online";
        const float mw = uip_text_w(UI_FONT_VALUE, m) + 60;
        uip_rect(px + (W - mw) / 2, y0 + ch - 6, mw, 56, 28, fade(0x12131AF0u, a), fade(0x12131AF0u, a), 1, fade(0xFFFFFF22u, a), 0);
        text_c(px + W / 2, vcenter(y0 + ch - 6, 56, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT, a), m);
    }

    // help line (the button hints are in the bar along the bottom, draw_hints)
    const float fy = py + Hh - 112;
    uip_rect(px + 40, fy, W - 80, 1, 0, fade(COL_LINE, a), fade(COL_LINE, a), 0, 0, 0);
    char help[320];
    const int n = g_slot_cur + 1;
    if (g_slot_armed == 'Y') snprintf(help, sizeof help, "Press %s again to delete the save in slot %d.", g_device == UI_DEV_PAD ? pad_label("Y") : "Delete", n);
    else if (!allowed) snprintf(help, sizeof help, "Save states would make the two players' games different, so they are off in online play.");
    else {
        const int pad = g_device == UI_DEV_PAD;
        auto k = [pad](int ss) { const char* t = H->save_key_text(ss, pad); return *t ? t : "(none)"; };
        char slot[96];
        const char *pv = k(2), *nx = k(3), *pp = strstr(pv, " + "), *np = strstr(nx, " + ");
        if (pp && np && pp - pv == np - nx && !strncmp(pv, nx, (size_t)(pp - pv)))   // "VIEW + D-LEFT / D-RIGHT"
            snprintf(slot, sizeof slot, "%s / %s", pv, np + 3);
        else snprintf(slot, sizeof slot, "%s / %s", pv, nx);
        snprintf(help, sizeof help, "Save the moment you paused, or go back to one. While playing: %s quick save, %s quick load, %s choose the slot, %s undo a load (Controls > Show: Save states to change them).",
                 k(0), k(1), slot, k(4));
    }
    help_line(px, fy, W, help, a * (two_step() ? g_fx : 1.0f));
}

// A slot's notice (quick save, quick load, choosing the slot): its picture and two lines, top left.
static void draw_slot_popup(void) {
    const float t = g_popup.age;
    if (t > 2.6f) return;
    const float in = ease_out(t / 0.2f), out = t > 2.2f ? 1 - (t - 2.2f) / 0.4f : 1, a = in * out;
    const float x = 40 - (1 - in) * 30, y = 40, ph = 108, pw = 144;
    const float tw = std::max(uip_text_w(UI_FONT_VALUE, g_popup.title), uip_text_w(UI_FONT_SMALL, g_popup.line));
    const float w = 16 + pw + 20 + tw + 28, h = ph + 32;
    uip_rect(x, y, w, h, 18, fade(0x1B1D27EEu, a), fade(0x12131AEEu, a), 1, fade(0xFFFFFF1Cu, a), 0);
    if (uip_thumb_aspect_x1000(g_popup.cell)) slot_picture(g_popup.cell, x + 16, y + 16, pw, ph, 8, a);
    else {
        uip_rect(x + 16, y + 16, pw, ph, 8, fade(0x00000060u, a), fade(0x00000060u, a), 1.5f, fade(0xFFFFFF22u, a), 0);
        text_c(x + 16 + pw / 2, vcenter(y + 16, ph, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_OFF, a), "Empty");
    }
    uip_rect(x + 16 + pw + 20, y + 26, 34, 3, 1.5f, fade(COL_GOLD, a), fade(COL_GOLD, a), 0, 0, 0);
    uip_text(x + 16 + pw + 20, y + 38, UI_FONT_VALUE, fade(COL_TEXT, a), g_popup.title);
    uip_text(x + 16 + pw + 20, y + 38 + uip_line_h(UI_FONT_VALUE) + 4, UI_FONT_SMALL, fade(COL_TEXT_DIM, a), g_popup.line);
}

// ---------------------------------------------------------------- the menu
// Text with extra room between the letters (the line under PAUSE).
static void text_spaced(float x, float y, int font, uint32_t col, const char* s, float space) {
    char ch[5] = {0};
    for (const char* p = s; *p;) {
        int n = (*p & 0x80) ? ((*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : 4) : 1;
        memcpy(ch, p, n); ch[n] = 0;
        uip_text(x, y, font, col, ch);
        x += uip_text_w(font, ch) + space;
        p += n;
    }
}

// The bar along the bottom: what the buttons do here. With the keyboard and mouse (Menu mouse), each hint is also
// a button (HIT_HINT: it does what its key does; Q and E: HIT_TAB_STEP), so the menu works with the mouse alone.
static void draw_hints(float vw, float vh, float a) {
    uip_rect(0, vh - 86, vw, 86, 0, fade(0x000000B8u, a), fade(0x000000D8u, a), 0, 0, 0);
    const bool pad = g_device == UI_DEV_PAD;
    float hx = 70;
    const float hy = vh - 43;
    auto updown = [&](const char* label) {          // up / down: arrow keys or the D-pad, drawn the same
        const float w = key_glyph(hx, hy, "\xE2\x86\x91\xE2\x86\x93", a);
        uip_text(hx + w + 10, vcenter(hy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, a), label);
        hx += w + 10 + uip_text_w(UI_FONT_SMALL, label) + 34;
    };
    auto mouse_line = [&](const char* m) {          // how the mouse works, if there is room
        if (!pad && g_settings.menu_mouse && hx + uip_text_w(UI_FONT_SMALL, m) < vw - 50)
            uip_text(hx, vcenter(hy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_OFF, a), m);
    };
    if (!inside()) {                                // two-step menu, choosing a section
        hx += hint(hx, hy, "A", "Enter", g_sect == SECT_RESUME ? "Resume game" : "Open", a, UI_OK);
        if (g_sect != SECT_RESUME) hx += hint(hx, hy, "B", "Esc", "Resume game", a, UI_BACK);
        updown("Section");
        if (peek_allowed()) hx += hint(hx, hy, "Y", "P", "Peek", a);
        mouse_line("Mouse: click a section to open it");
        return;
    }
    const char* back = two_step() ? "Back" : "Resume game";
    if (g_sect == SECT_SAVES) {
        hx += hint(hx, hy, "A", "Enter", "Load", a, UI_OK);
        hx += hint(hx, hy, "X", "F5", "Save here", a, UI_X);
        hx += hint(hx, hy, "Y", "Del", "Delete", a, UI_Y);
        hx += hint(hx, hy, "B", "Esc", back, a, UI_BACK);
    } else if (!has_page(g_sect)) {                 // the quick menu on RESUME or QUIT
        hx += hint(hx, hy, "A", "Enter", g_sect == SECT_RESUME ? "Resume" : "Open", a, UI_OK);
        hx += hint(hx, hy, "B", "Esc", back, a, UI_BACK);
    } else {
        hx += hint(hx, hy, "A", "Enter", "Select", a, UI_OK);
        hx += hint(hx, hy, "B", "Esc", back, a, UI_BACK);
        if (!pad) hx += hint(hx, hy, "", "\xE2\x86\x90\xE2\x86\x92", "Change", a);
    }
    // the sections: LB / RB (Q / E on the keyboard; each a button for the mouse); in the two-step menu a shortcut
    for (int d = -1; d <= 1; d += 2) {
        const float w = pad ? button_glyph(hx, hy, pad_label(d < 0 ? "LB" : "RB"), a, 0) : key_glyph(hx, hy, d < 0 ? "Q" : "E", a);
        if (!pad) {
            add_hit(hx - 6, hy - 21, w + 12, 42, HIT_TAB_STEP, d);
            if (hovered(HIT_TAB_STEP, d)) hover_glow(hx - 6, hy - 21, w + 12, 42, 9, a);
        }
        hx += w + 8;
    }
    uip_text(hx + 2, vcenter(hy - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, a), "Section");
    hx += 2 + uip_text_w(UI_FONT_SMALL, "Section") + 34;
    hx += hint(hx, hy, "MENU", "Tab", "Resume", a, UI_CLOSE);
    if (peek_allowed()) hx += hint(hx, hy, "Y", "P", "Peek", a);
    mouse_line(g_sect == SECT_SAVES ? "Mouse: click a slot, then a button" : "Mouse: click to choose, right click to go back");
}

// Peek's tag, top middle: PEEK, the setting being looked at, how to get back. It goes after 1.5 s, so nothing of
// the game stays covered (the score and lives are up there).
static void draw_peek_tag(float vw) {
    const float a = g_peek_t * std::max(0.0f, std::min(1.0f, 1 - (g_peek_age - 1.5f) / 0.4f));
    if (a <= 0.01f) return;
    char what[160] = "";
    const Section* s = &k_sections[g_sect];
    if (has_page(g_sect) && inside()) {
        const Item* it = &s->items[g_row[g_sect]];
        if (it->type == IT_CHOICE || it->type == IT_TOGGLE) snprintf(what, sizeof what, "%s: ", it->label);
    }
    const char* val = "";
    if (what[0]) {
        const Item* it = &s->items[g_row[g_sect]];
        val = it->type == IT_CHOICE ? choice_name(it, it->get()) : it->get() ? "On" : "Off";
    }
    const bool pad = g_device == UI_DEV_PAD;
    const char* key = pad ? pad_label("Y") : "P";
    const float h = 58, sk = 10, y = 34;
    const float tagw = uip_text_w(UI_FONT_HEAD, "PEEK") + 46;
    const float gw = pad ? 32 : key_glyph_w(key);
    float w = tagw + 30 + uip_text_w(UI_FONT_VALUE, what) + uip_text_w(UI_FONT_VALUE, val) + (what[0] ? 44 : 0) +
              uip_text_w(UI_FONT_VALUE, "Let go of") + 12 + gw + 12 + uip_text_w(UI_FONT_VALUE, "to go back to the menu") + 34;
    const float x = (vw - w) / 2;
    uip_skew(x, y, w, h, sk * 2, fade(0x0B0C11E6u, a), fade(0x0B0C11E6u, a), 0, 0, 0);
    uip_skew(x, y, tagw, h, sk * 2, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
    text_c(x + tagw / 2, vcenter(y, h, UI_FONT_HEAD), UI_FONT_HEAD, fade(MENU_INK, a), "PEEK");
    float tx = x + tagw + 30;
    const float ty = vcenter(y, h, UI_FONT_VALUE);
    if (what[0]) {
        uip_text(tx, ty, UI_FONT_VALUE, fade(COL_TEXT_DIM, a), what); tx += uip_text_w(UI_FONT_VALUE, what);
        uip_text(tx, ty, UI_FONT_VALUE, fade(COL_GOLD, a), val); tx += uip_text_w(UI_FONT_VALUE, val) + 44;
    }
    uip_text(tx, ty, UI_FONT_VALUE, fade(COL_TEXT_DIM, a), "Let go of"); tx += uip_text_w(UI_FONT_VALUE, "Let go of") + 12;
    tx += (pad ? button_glyph(tx, y + h / 2, key, a, 0) : key_glyph(tx, y + h / 2, key, a)) + 12;
    uip_text(tx, ty, UI_FONT_VALUE, fade(COL_TEXT_DIM, a), "to go back to the menu");
}

// Tabs (Menu style: Tabs, as ReFury's): a band in the game's colours across the top with PAUSE, the game's name and
// the sections as tabs (the chosen one on a bright slanted bar that glides between them, LB / RB at the ends), and
// the left side of the screen, under the band, a little darkened (the bigger preview card sits there). The logo is
// drawn faint inside the settings panel (draw_menu).
static void draw_tab_band(float vw, float vh, float a, float slide, float left_w) {
    const float band = TAB_BAND, by = -slide;
    uip_rect_hgrad(0, band, left_w + 160, vh - 86 - band, 0, fade(0x00000080u, a), fade(0x00000000u, a));
    uip_rect(0, by, vw, band, 0, fade(MENU_STRIP, a * 0.96f), fade(mix(MENU_STRIP, 0x000000FFu, 0.22f), a * 0.96f), 0, 0, 0);
    uip_rect(0, by + band, vw, 6, 0, fade(MENU_ACCENT, a), fade(MENU_ACCENT, a), 0, 0, 0);

    // PAUSE, and the game's name (or that both players are paused) beside it
    uip_text(70 + 5, by + 2 + 5, UI_FONT_HUGE, fade(0x00000070u, a), "PAUSE");
    uip_text(70, by + 2, UI_FONT_HUGE, fade(COL_TEXT, a), "PAUSE");
    text_spaced(70 + uip_text_w(UI_FONT_HUGE, "PAUSE") + 34, by + 66, UI_FONT_SMALL, fade(MENU_SUBTITLE, a),
                online() ? "PAUSED FOR BOTH PLAYERS" : GAME_NAME_CAPS, 4);

    // the tabs, spread across the band between LB and RB (Q and E); a narrower font if the big one doesn't fit
    const bool pad = g_device == UI_DEV_PAD;
    const float ty = by + 122, th = 54, cy = ty + th / 2;
    const float x_l = 70, x_r = vw - 70;
    const float gl = pad ? uip_text_w(UI_FONT_SMALL, "LB") + 22 : key_glyph_w("Q"), gr = pad ? uip_text_w(UI_FONT_SMALL, "RB") + 22 : key_glyph_w("E");
    int font = UI_FONT_CAT;
    float sum = 0;
    for (int i = 0; i < NSECT; i++) sum += uip_text_w(font, k_sections[i].name);
    const float room = (x_r - gr - 40) - (x_l + gl + 40);
    if (room - sum < 30.0f * (NSECT - 1)) {
        font = UI_FONT_HEAD; sum = 0;
        for (int i = 0; i < NSECT; i++) sum += uip_text_w(font, k_sections[i].name);
    }
    const float gap = std::min(90.0f, (room - sum) / (NSECT - 1));
    float x = x_l + gl + 40 + (room - sum - gap * (NSECT - 1)) / 2;
    {   // LB / RB, clickable like the hints along the bottom
        const float w = pad ? button_glyph(x_l, cy, "LB", a, 0) : key_glyph(x_l, cy, "Q", a);
        add_hit(x_l - 6, cy - 24, w + 12, 48, HIT_HINT, UI_PREV_TAB);
        if (hovered(HIT_HINT, UI_PREV_TAB)) hover_glow(x_l - 6, cy - 24, w + 12, 48, 9, a);
        if (pad) button_glyph(x_r - gr, cy, "RB", a, 0); else key_glyph(x_r - gr, cy, "E", a);
        add_hit(x_r - gr - 6, cy - 24, gr + 12, 48, HIT_HINT, UI_NEXT_TAB);
        if (hovered(HIT_HINT, UI_NEXT_TAB)) hover_glow(x_r - gr - 6, cy - 24, gr + 12, 48, 9, a);
    }
    const float bk = th * 0.21f, padx = 24;
    float xs[NSECT], ws[NSECT];
    for (int i = 0; i < NSECT; i++) { ws[i] = uip_text_w(font, k_sections[i].name); xs[i] = x; x += ws[i] + gap; }
    const float tx_t = xs[g_sect] - padx, tw_t = ws[g_sect] + padx * 2;
    if (g_tab_w == 0) { g_tab_x = tx_t; g_tab_w = tw_t; }
    g_tab_x = approach(g_tab_x, tx_t, 1.0f / 60, 22);
    g_tab_w = approach(g_tab_w, tw_t, 1.0f / 60, 22);
    uip_skew(g_tab_x + 6, ty + 6, g_tab_w, th, bk, fade(0x00000070u, a), fade(0x00000070u, a), 0, 0, 0);
    uip_skew(g_tab_x, ty, g_tab_w, th, bk, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
    for (int i = 0; i < NSECT; i++) {
        const bool on = i == g_sect;
        add_hit(xs[i] - padx, ty, ws[i] + padx * 2, th, HIT_TAB, i);
        const bool hov = !on && hovered(HIT_TAB, i);
        if (hov) uip_skew(xs[i] - padx, ty, ws[i] + padx * 2, th, bk, fade(0xFFFFFF1Cu, a), fade(0xFFFFFF0Cu, a), 0, 0, 0);
        uip_text(xs[i], vcenter(ty, th, font), font, fade(on ? MENU_INK : hov ? 0xFFFFFFFFu : 0xFFFFFFD0u, a), k_sections[i].name);
    }
}

// The pause menu (design A, as ReFury's): a slanted strip in the game's colours down the left with the big PAUSE
// and the sections, the game's logo faint inside the strip, and the chosen section's settings in a slanted panel.
static void draw_menu(float vw, float vh) {
    const float e = ease_out(g_t) * (1 - g_peek_t);
    g_nhits = 0;
    if (e <= 0.002f) return;                        // (peeking: nothing on show to click)
    float a = e;
    const Section* s = &k_sections[g_sect];
    const float slide = (1 - e) * 140;                  // the strip comes in from the left, the panel from the right

    const bool tabs = tabs_style();
    const float W = std::max(600.0f, vw - 70 - std::max(640.0f, vw * 0.455f));   // the panel's width
    const float sk = vh / 6;                            // the slant over the screen's height
    if (tabs) draw_tab_band(vw, vh, a, slide, vw - 70 - W);
    else {
        // the strip, the art inside it, and its bright edge (drawn after the art, over it)
        const float sx = -400 - slide * 3, sw = 870;
        uip_skew(sx, 0, sw, vh, sk, fade(MENU_STRIP, a * 0.94f), fade(mix(MENU_STRIP, 0x000000FFu, 0.25f), a * 0.94f), 0, 0, 0);
        if (const int art = uip_art_available()) {
            // in the strip's own colours (its dark parts darker, its light parts lighter), faint, cut off along the
            // strip's slanted edge
            const uint32_t dark = mix(MENU_STRIP, 0x000000FFu, 0.62f), light = mix(MENU_STRIP, 0xFFE6D2FFu, 0.58f);
            if (art == 2) {         // the logo, low down behind the lower sections
                const float lw = 430, lh = lw / uip_art_aspect();
                uip_art_toned(10 - slide * 3, 560, lh, a * 0.50f, dark, light, sx, 0, sw, vh, sk);
            } else {                // a picture of the player's own, tall
                const float ah = vh * 0.86f, ax = 470 - slide * 3 - ah * 0.62f;
                uip_art_toned(ax, vh - ah, ah, a * 0.50f, dark, light, sx, 0, sw, vh, sk);
            }
        }
        uip_skew(500 - slide * 3, 0, 9, vh, sk, fade(MENU_ACCENT, a), fade(MENU_ACCENT, a), 0, 0, 0);

        // PAUSE, and the game's name (or that both players are paused)
        uip_text(76 - slide, 46 + 6, UI_FONT_HUGE, fade(0x00000070u, a), "PAUSE");
        uip_text(70 - slide, 46, UI_FONT_HUGE, fade(COL_TEXT, a), "PAUSE");
        text_spaced(74 - slide, 172, UI_FONT_SMALL, fade(MENU_SUBTITLE, a), online() ? "PAUSED FOR BOTH PLAYERS" : GAME_NAME_CAPS, 4);

        // the sections; the chosen one on a bright slanted bar that glides between them. In the two-step menu, once A
        // has gone into a section, the bar turns dark with an accent edge and accent letters, and the other sections
        // fade: the lit part of the screen is where the buttons work. Each is a button for the mouse.
        const float dim_list = two_step() ? g_fx : 0.0f;   // 1: the page is being worked, the list steps back
        const float gold = 1 - dim_list;
        const float cy0 = 256, cstep = std::min(84.0f, (vh - 86 - 20 - cy0) / NSECT), ch = cstep - 14;
        const float target = cy0 + (float)g_sect * cstep;
        if (g_cat_y == 0) g_cat_y = target;
        g_cat_y = approach(g_cat_y, target, 1.0f / 60, 22);
        const float bk = ch * 0.21f;                        // (12 degrees)
        const float fl = g_enter_flash * 0.55f;             // the bar flashes as A goes in
        if (gold > 0.01f) {
            uip_skew(64 + 8 - slide, g_cat_y + 8, 560, ch, bk, fade(0x00000070u, a * gold), fade(0x00000070u, a * gold), 0, 0, 0);
            uip_skew(64 - slide, g_cat_y, 560, ch, bk, fade(mix(MENU_ACCENT, 0xFFFFFFFFu, fl), a * gold), fade(mix(MENU_ACCENT2, 0xFFFFFFFFu, fl), a * gold), 0, 0, 0);
        }
        if (dim_list > 0.01f) {
            uip_skew(64 - slide, g_cat_y, 560, ch, bk, fade(0x000000B0u, a * dim_list), fade(0x00000080u, a * dim_list), 0, 0, 0);
            uip_skew(64 - slide, g_cat_y, 9, ch, bk, fade(mix(MENU_ACCENT, 0xFFFFFFFFu, fl), a * dim_list), fade(mix(MENU_ACCENT, 0xFFFFFFFFu, fl), a * dim_list), 0, 0, 0);
        }
        for (int i = 0; i < NSECT; i++) {
            const float y = cy0 + (float)i * cstep;
            const bool on = i == g_sect;
            add_hit(64 - slide, y - 7, 560, cstep, HIT_TAB, i);
            const bool hov = !on && hovered(HIT_TAB, i);
            if (hov) uip_skew(64 - slide, y, 560, ch, bk, fade(0xFFFFFF1Cu, a), fade(0xFFFFFF0Cu, a), 0, 0, 0);
            const uint32_t c = on ? mix(MENU_INK, MENU_ACCENT, dim_list) : hov ? 0xFFFFFFFFu : 0xFFFFFFB8u;
            const float ca = on || hov ? a : a * (1 - 0.66f * dim_list);
            uip_text(100 - slide, vcenter(y, ch, UI_FONT_ICON), UI_FONT_ICON, fade(c, ca), k_sections[i].icon);
            uip_text(152 - slide, vcenter(y, ch, UI_FONT_CAT), UI_FONT_CAT, fade(c, ca), k_sections[i].name);
            if (on && two_step() && has_page(i))            // "A goes in here"
                text_r(64 - slide + 536, vcenter(y, ch, UI_FONT_CAT), UI_FONT_CAT, fade(MENU_INK, a * gold), "\xE2\x80\xBA");
        }
    }

    // "PAUSED" on a small slanted tag, top right
    {
        const char* p = online() ? "ONLINE" : "PAUSED";
        const float tw = uip_text_w(UI_FONT_HEAD, p) + 44;
        const float ty = tabs ? 30 - slide : 52;
        uip_skew(vw - 60 - tw + slide, ty, tw, 46, 10, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
        text_c(vw - 60 - tw / 2 + slide, vcenter(ty, 46, UI_FONT_HEAD), UI_FONT_HEAD, fade(MENU_INK, a), p);
    }

    // the panel (a shadow in the strip's colour, then the dark panel with the accent round it): lit while its page
    // is worked; a dimmed, greyed preview while a section is being chosen; slid away for RESUME and QUIT (the paused
    // game shows instead)
    const float lit = two_step() ? g_fx : 1.0f;
    const float pv = ease_out(g_pvis);
    const float px = vw - 70 - W + slide * 2 + (1 - pv) * 300;
    const float py = tabs ? TAB_BAND + 32 : 130, Hh = vh - 86 - (tabs ? 40 : 50) - py, pk = Hh * 0.07f;
    const float pa = a * pv * (0.40f + 0.60f * lit);
    if (pv > 0.01f) {
        if (two_step() && lit > 0.01f)                  // a soft glow around it once it is lit
            uip_skew(px - 6, py - 6, W + 12, Hh + 12, pk, fade(ACC(0x48u), a * pv * lit), fade(ACC(0x48u), a * pv * lit), 0, 0, 34);
        uip_skew(px + 14, py + 14, W, Hh, pk, fade(MENU_STRIP, pa), fade(MENU_STRIP, pa), 0, 0, 0);
        uip_skew(px, py, W, Hh, pk, fade(0x0D0E14ECu, a * pv), fade(0x0B0C11F2u, a * pv), 3, fade(mix(0xFFFFFF38u, MENU_ACCENT, lit), a * pv), 0);
        if (tabs) {
            // Tabs: the art faint in the panel's background, behind the settings, kept to the panel's shape
            const int art = uip_art_available();
            const uint32_t dark = mix(0x0D0E14FFu, MENU_STRIP, 0.25f), light = mix(MENU_STRIP, 0xFFE6D2FFu, 0.35f);
            if (art == 2) {     // the logo, low down on the right
                const float lw = std::min(W * 0.62f, 620.0f), lh = lw / uip_art_aspect();
                uip_art_toned(px + W - lw - 40, py + Hh - lh - 30, lh, a * pv * 0.30f, dark, light, px + 3, py + 3, W - 6, Hh - 6, pk);
            } else if (art) {   // a picture of the player's own, tall, on the right
                const float ah = Hh * 1.02f, ax = px + W - ah * 0.70f;
                uip_art_toned(ax, py + Hh - ah, ah, a * pv * 0.30f, dark, light, px + 3, py + 3, W - 6, Hh - 6, pk);
            }
        }
        if (!tabs) uip_text(px + 58, py + 36, UI_FONT_CAT, fade(mix(0xB8BCC6FFu, MENU_ACCENT, lit), pa), s->name);
        uip_text(px + 60, tabs ? py + 32 : py + 90, UI_FONT_SMALL, fade(COL_TEXT_DIM, pa), s->blurb);   // (Tabs: the tab names it)
    }

    draw_hints(vw, vh, a);
    if (pv <= 0.01f || !has_page(g_sect)) return;
    a = pa;
    if (g_sect == SECT_SAVES) { draw_saves(px, py, W, Hh, a); return; }

    // rows
    const float row_h = 54, gap = 6, y0 = py + (tabs ? 84 : 140), rows_bottom = py + Hh - 116;
    const int vis = std::max(3, (int)((rows_bottom - y0) / (row_h + gap)));   // rows that fit; a longer page scrolls
    int nvis = 0, sel_vis = 0;      // rows on show, and the chosen row's place among them
    for (int r = 0; r < s->n; r++) {
        if (!item_visible(&s->items[r])) continue;
        if (r == g_row[g_sect]) sel_vis = nvis;
        nvis++;
    }
    int top = g_top[g_sect];
    if (sel_vis < top) top = sel_vis;
    if (sel_vis >= top + vis) top = sel_vis - vis + 1;
    if (top > nvis - vis) top = nvis > vis ? nvis - vis : 0;
    g_top[g_sect] = top;
    const float target_y = y0 + (float)(sel_vis - top) * (row_h + gap);
    if (nvis > vis) {               // a slim bar on the right: where this view is in the list
        const float th = (float)vis * (row_h + gap) - gap, bh = th * (float)vis / (float)nvis;
        const float by = y0 + (th - bh) * (float)top / (float)(nvis - vis);
        uip_rect(px + W - 26, y0, 4, th, 2, fade(0xFFFFFF10u, a), fade(0xFFFFFF10u, a), 0, 0, 0);
        uip_rect(px + W - 26, by, 4, bh, 2, fade(COL_GOLD, a * 0.8f), fade(COL_GOLD, a * 0.8f), 0, 0, 0);
    }
    if (g_sel_y == 0) g_sel_y = target_y;
    for (int vi = 0; vi < std::min(nvis - top, vis); vi++)        // a faint line under each row
        uip_rect(px + 40, y0 + (float)vi * (row_h + gap) + row_h + gap / 2, W - 80, 1, 0, fade(0xFFFFFF12u, a), fade(0xFFFFFF12u, a), 0, 0, 0);
    {   // the chosen row: the accent fading out to the right, and a bar on its left
        const float hy = g_sel_y;
        uip_rect_hgrad(px + 40, hy, W - 80, row_h, 0, fade(ACC(0x50u), a * lit), fade(ACC(0x00u), a * lit));
        uip_rect(px + 40, hy, 6, row_h, 0, fade(COL_GOLD, a * lit), fade(COL_GOLD, a * lit), 0, 0, 0);
    }
    for (int r = 0, vi = -1; r < s->n; r++) {
        const Item* it = &s->items[r];
        if (!item_visible(it)) continue;
        vi++;
        if (vi < top || vi >= top + vis) continue;
        float y = y0 + (float)(vi - top) * (row_h + gap);
        float ra = (rows_bottom - y) / row_h;
        if (ra <= 0) continue;
        add_hit(px + 40, y, W - 80, row_h + gap, HIT_ROW, r);
        // the pointer on a row that isn't the chosen one (or can't be chosen): a faint glow all the same
        if ((r != g_row[g_sect] || lit < 0.5f) && hovered(HIT_ROW, r)) hover_glow(px + 40, y, W - 80, row_h, 6, a * 0.6f);
        float a_save = a;
        a = a_save * (ra > 1 ? 1 : ra);
        int sel = r == g_row[g_sect] && lit > 0.5f, en = it->type == IT_INFO || !it->enabled || it->enabled();
        uint32_t lc = !en ? COL_TEXT_OFF : sel ? COL_TEXT : 0xC9CDD6FFu;
        const char* label = it->label;
        uip_text(px + 62, vcenter(y, row_h, UI_FONT_BODY), UI_FONT_BODY, fade(lc, a), label);
        float rx = px + W - 66, cy = y + row_h / 2;
        switch (it->type) {
        case IT_CHOICE: {
            // values in the accent: bright on the chosen row, softer on the others
            const char* v = choice_name(it, it->get());
            uint32_t vc = !en ? COL_TEXT_OFF : sel ? mix(COL_GOLD, 0xFFFFFFFFu, g_flash * 0.6f) : mix(COL_TEXT_DIM, COL_GOLD, 0.45f);
            uint32_t ac = !en ? COL_TEXT_OFF : sel ? COL_GOLD : 0x6A7080FFu;
            float vw2 = uip_text_w(UI_FONT_VALUE, v);
            if (sel && en) {           // arrows only on the chosen row (each a button for the mouse)
                add_hit(rx - 30, y, 46, row_h, HIT_RIGHT, r);
                add_hit(rx - 48 - vw2 - 30, y, 46, row_h, HIT_LEFT, r);
                if (hovered(HIT_RIGHT, r)) hover_glow(rx - 28, cy - 18, 40, 36, 9, a);
                if (hovered(HIT_LEFT, r)) hover_glow(rx - 48 - vw2 - 28, cy - 18, 40, 36, 9, a);
                text_r(rx, vcenter(y, row_h, UI_FONT_HEAD) - 2, UI_FONT_HEAD, fade(ac, a), "\xE2\x80\xBA");
                uip_text(rx - 30 - vw2, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(vc, a), v);
                text_r(rx - 48 - vw2, vcenter(y, row_h, UI_FONT_HEAD) - 2, UI_FONT_HEAD, fade(ac, a), "\xE2\x80\xB9");
            } else {
                text_r(rx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(vc, a), v);
            }
            break;
        }
        case IT_TOGGLE: {
            float k = g_knob[g_sect][r], tw = 60, th = 32;
            uint32_t on = COL_GOLD, off = 0x3B3F4DFFu;
            uip_rect(rx - tw, cy - th / 2, tw, th, th / 2, fade(mix(off, on, k), a), fade(mix(off, mix(on, 0x000000FFu, 0.15f), k), a), 0, 0, 0);
            float kx = rx - tw + 4 + k * (tw - th);
            uip_rect(kx, cy - th / 2 + 4, th - 8, th - 8, (th - 8) / 2, fade(0xFFFFFFFFu, a), fade(0xE4E5EAFFu, a), 0, 0, 0);
            break;
        }
        case IT_SLIDER: {
            float k = g_knob[g_sect][r], tw = 250;
            char buf[16];
            snprintf(buf, sizeof buf, "%d%%", it->get());
            text_r(rx - tw - 22, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(!en ? COL_TEXT_OFF : sel ? COL_TEXT : COL_TEXT_DIM, a), buf);
            if (en) add_hit(rx - tw - 12, y, tw + 24, row_h, HIT_SLIDER, r);
            if (hovered(HIT_SLIDER, r)) hover_glow(rx - tw - 14, cy - 18, tw + 28, 36, 18, a);
            uip_rect(rx - tw, cy - 3, tw, 6, 3, fade(0xFFFFFF1Eu, a), fade(0xFFFFFF1Eu, a), 0, 0, 0);
            uip_rect(rx - tw, cy - 3, tw * k, 6, 3, fade(en ? COL_GOLD : COL_TEXT_OFF, a), fade(en ? COL_GOLD : COL_TEXT_OFF, a), 0, 0, 0);
            float kx = rx - tw + tw * k;
            uip_rect(kx - 11, cy - 11, 22, 22, 11, fade(0xFFFFFFFFu, a), fade(0xE4E5EAFFu, a), 0, 0, 0);
            break;
        }
        case IT_BINDING: {
            // controller buttons on the right (all that are on it), keyboard key to their left
            const int action = bind_action(it);
            float bx = rx;
            int nb = H->pad_binding_count(action);
            for (int i = (nb ? nb : 1) - 1; i >= 0; i--) bx -= button_glyph(bx, cy, H->pad_binding_at(action, i), a, 1) + 8;
            const char* kn = H->key_binding_name(action);
            float kw = key_glyph_w(kn);
            key_glyph(bx - 10 - kw, cy, kn, a);
            break;
        }
        case IT_TEXT: {
            // a box holding the text; in the accent with a blinking caret while it is being typed
            const bool editing = g_edit == it;
            const char* v = editing ? g_edit_buf : it->text_get();
            const char* shown = *v ? v : editing ? "" : "Not set";
            float tw = uip_text_w(UI_FONT_VALUE, shown), bw = tw + 40 < 300 ? 300 : tw + 40, bh = 36;
            uip_rect(rx - bw, cy - bh / 2, bw, bh, 9, fade(editing ? ACC(0x2Au) : 0xFFFFFF10u, a), fade(editing ? ACC(0x1Au) : 0xFFFFFF0Au, a),
                     1, fade(editing ? COL_GOLD : 0xFFFFFF22u, a), 0);
            uint32_t tc = !en ? COL_TEXT_OFF : !*v ? COL_TEXT_OFF : sel ? mix(COL_TEXT, COL_GOLD, g_flash * 0.8f) : COL_TEXT_DIM;
            uip_text(rx - bw + 18, vcenter(cy - bh / 2, bh, UI_FONT_VALUE), UI_FONT_VALUE, fade(tc, a), shown);
            if (editing && fmodf(g_time, 1.0f) < 0.55f)
                uip_rect(rx - bw + 20 + tw, cy - 11, 2, 22, 1, fade(COL_GOLD, a), fade(COL_GOLD, a), 0, 0, 0);
            break;
        }
        case IT_ACTION:
            text_r(rx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(sel ? COL_GOLD : en ? 0x6A7080FFu : COL_TEXT_OFF, a), "\xE2\x80\xBA");
            break;
        case IT_INFO:
            if (it->info == info_controllers) {      // a badge per player with a status light
                // (just "P1 P2 P3" and the lights when the panel is too narrow for the words)
                const float room = rx - (px + 62 + uip_text_w(UI_FONT_BODY, label) + 30);
                float need = 0;
                for (int p = 0; p < 3; p++)
                    need += uip_text_w(UI_FONT_SMALL, H->controller_name(p) ? "P1  Connected" : "P1  Not connected") + 56;
                const bool words = need <= room;
                float bx = rx;
                for (int p = 2; p >= 0; p--) {
                    int on = H->controller_name(p) != nullptr;
                    char lbl[32];
                    if (words) snprintf(lbl, sizeof lbl, "P%d  %s", p + 1, on ? "Connected" : "Not connected");
                    else snprintf(lbl, sizeof lbl, "P%d", p + 1);
                    float bw = uip_text_w(UI_FONT_SMALL, lbl) + 46, bh = 32;
                    bx -= bw;
                    uip_rect(bx, cy - bh / 2, bw, bh, bh / 2, fade(on ? 0x5DBB6324u : 0xFFFFFF0Cu, a),
                             fade(on ? 0x5DBB6318u : 0xFFFFFF08u, a), 1, fade(on ? 0x5DBB6366u : 0xFFFFFF18u, a), 0);
                    uint32_t dot = on ? 0x6FD675FFu : 0x6A7080FFu;
                    uip_rect(bx + 16, cy - 4, 8, 8, 4, fade(dot, a), fade(dot, a), 0, 0, 0);
                    uip_text(bx + 32, vcenter(cy - bh / 2, bh, UI_FONT_SMALL), UI_FONT_SMALL, fade(on ? COL_TEXT : COL_TEXT_DIM, a), lbl);
                    bx -= 10;
                }
            } else {
                text_r(rx, vcenter(y, row_h, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT_DIM, a), it->info());
            }
            break;
        }
        a = a_save;
    }

    // The preview card (a row with .preview, i.e. Screen filter, chosen): the paused game close up through the
    // setting, on a slanted card in the gap between the strip and the panel, parallel to the strip, captioned
    // with the row's value. A narrow (4:3) screen has no gap to speak of: there the card sits over the strip's
    // edge, just clear of the panel (over the dimmed sections, which are not being worked meanwhile).
    {
        const Item* ci = &s->items[g_row[g_sect]];
        const bool want = ci->preview && lit > 0.5f && !g_edit && item_visible(ci);
        static float card_t;
        card_t = approach(card_t, want ? 1.0f : 0.0f, 1.0f / 60, 14);
        const float ca = e * pv * ease_out(card_t);
        const float ccy = py + Hh * (tabs ? 0.42f : 0.68f);                   // the card's middle, up and down
        const float strip_r = tabs ? 20 - slide * 3 : 509 - slide * 3 + (sk / vh) * (vh / 2 - ccy);   // the strip's edge at that height (Tabs: the screen's)
        const float panel_l = px + (pk / Hh) * (py + Hh / 2 - ccy);           // the panel's
        const float avail = panel_l - strip_r - 80;
        if (ca > 0.01f) {
            const bool fits = avail >= 230;
            const float cw = fits ? std::min(tabs ? 700.0f : 330.0f, avail) : 300.0f, chh = cw * 0.625f, ck = chh / (tabs ? 12 : 6);
            const float cx = (fits ? strip_r + 40 + (avail - cw) / 2 : panel_l - 40 - cw - ck / 2) - (1 - ease_out(card_t)) * 30;
            const float cyt = ccy - chh / 2;
            uip_skew(cx + 12, cyt + 12, cw, chh, ck, fade(0x00000096u, ca), fade(0x00000096u, ca), 0, 0, 6);
            uip_preview(cx, cyt, cw, chh, ck, ca);
            uip_skew(cx, cyt, cw, chh, ck, 0, 0, 3, fade(MENU_ACCENT, ca), 0);
            text_spaced(cx + ck / 2 + 6, cyt - 34, UI_FONT_SMALL, fade(MENU_ACCENT, ca), "PREVIEW", 3);
            const char* v = ci->type == IT_CHOICE ? choice_name(ci, ci->get()) : "";
            // (on a dark slanted tag, so it reads over the strip too)
            const float tw = uip_text_w(UI_FONT_VALUE, v), tx = cx - ck / 2 - 6, ty = cyt + chh + 10, th = 40;
            uip_skew(tx, ty, tw + 32, th, th / 6, fade(0x0B0C11E6u, ca), fade(0x0B0C11E6u, ca), 0, 0, 0);
            uip_text(tx + 16, vcenter(ty, th, UI_FONT_VALUE), UI_FONT_VALUE, fade(COL_TEXT, ca), v);
            {   // how to see it full size: Peek
                const bool pad = g_device == UI_DEV_PAD;
                const float hy2 = ty + th + 30;
                float hx2 = tx + 6;
                uip_text(hx2, vcenter(hy2 - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, ca), "Hold");
                hx2 += uip_text_w(UI_FONT_SMALL, "Hold") + 10;
                hx2 += (pad ? button_glyph(hx2, hy2, pad_label("Y"), ca, 0) : key_glyph(hx2, hy2, "P", ca)) + 10;
                uip_text(hx2, vcenter(hy2 - 16, 32, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT_DIM, ca), "for full screen");
            }
        }
    }

    // help line for the chosen row
    const float fy = py + Hh - 112;
    uip_rect(px + 40, fy, W - 80, 1, 0, fade(COL_LINE, a), fade(COL_LINE, a), 0, 0, 0);
    help_line(px, fy, W, g_edit ? "Type the address, then press Enter. Ctrl+V pastes. Esc cancels." : s->items[g_row[g_sect]].help, a * lit);

    g_sel_y = approach(g_sel_y, target_y, 1.0f / 60, 22);
}

// A message box in the middle of the screen, over everything.
// The Quit box (QUIT, A): a small slanted panel in the menu's colours over the dimmed menu, with three choices.
static void draw_quitbox(float vw, float vh) {
    const float e = ease_out(g_qbox_t), a = e;
    const float W = 760, Hh = 430, px = (vw - W) / 2, py = (vh - Hh) / 2 + (1 - e) * 30, pk = Hh * 0.07f;
    uip_rect(0, 0, vw, vh, 0, fade(0x00000088u, a), fade(0x00000088u, a), 0, 0, 0);
    uip_skew(px + 14, py + 14, W, Hh, pk, fade(MENU_STRIP, a), fade(MENU_STRIP, a), 0, 0, 0);
    uip_skew(px, py, W, Hh, pk, fade(0x0D0E14F4u, a), fade(0x0B0C11F8u, a), 3, fade(MENU_ACCENT, a), 0);
    uip_text(px + 58, py + 34, UI_FONT_CAT, fade(MENU_ACCENT, a), "QUIT");
    const float rh = 62, ry0 = py + 120;
    for (int i = 0; i < 3; i++) {
        const float y = ry0 + (float)i * (rh + 10), x = px + 50, w = W - 100;
        const bool ok = quit_choice_ok(i), on = i == g_quit_cur;
        add_hit(x, y, w, rh, HIT_QUIT, i);
        if (on) {
            uip_skew(x + 6, y + 6, w, rh, rh * 0.21f, fade(0x00000070u, a), fade(0x00000070u, a), 0, 0, 0);
            uip_skew(x, y, w, rh, rh * 0.21f, fade(MENU_ACCENT, a), fade(MENU_ACCENT2, a), 0, 0, 0);
        } else if (ok && hovered(HIT_QUIT, i)) {
            uip_skew(x, y, w, rh, rh * 0.21f, fade(0xFFFFFF18u, a), fade(0xFFFFFF0Cu, a), 0, 0, 0);
        }
        const uint32_t c = on ? MENU_INK : ok ? COL_TEXT : COL_TEXT_OFF;
        uip_text(x + 36, vcenter(y, rh, UI_FONT_HEAD), UI_FONT_HEAD, fade(c, a), k_quit_choice[i]);
    }
    const float hy = py + Hh - 46;
    float hx = px + 58;
    hx += hint(hx, hy, "A", "Enter", "Select", a, UI_OK);
    hint(hx, hy, "B", "Esc", "Back", a, UI_BACK);
}

static void draw_dialog(float vw, float vh) {
    const float W = 980, line_h = 40;
    int lines = 1;
    for (const char* c = g_dlg_body; *c; c++) lines += *c == '\n';
    const float Hh = 150 + (float)lines * line_h + 96;
    const float px = (vw - W) / 2, py = (vh - Hh) / 2;
    uip_rect(0, 0, vw, vh, 0, 0x00000070u, 0x00000070u, 0, 0, 0);
    uip_rect(px - 10, py + 6, W + 20, Hh + 20, 30, 0x00000090u, 0x00000090u, 0, 0, 34);
    uip_rect(px, py, W, Hh, 20, COL_PANEL_TOP, COL_PANEL_BOT, 1.5f, 0xFFFFFF1Cu, 0);
    uip_rect(px + 40, py, W - 80, 2, 1, ACC(0x70u), ACC(0x70u), 0, 0, 0);
    uip_text(px + 58, py + 44, UI_FONT_HEAD, COL_TEXT, g_dlg_title);
    // three dots that pulse in turn while something is going on (a wait the player can cancel)
    for (int i = 0; i < 3 && !strcmp(g_dlg_key, "Esc"); i++) {
        float k = 0.5f + 0.5f * sinf(g_time * 4.0f - (float)i * 0.9f);
        uip_rect(px + W - 110 + (float)i * 20, py + 58, 10, 10, 5, fade(COL_GOLD, 0.25f + 0.75f * k), fade(COL_GOLD, 0.25f + 0.75f * k), 0, 0, 0);
    }
    uip_rect(px + 60, py + 96, 70, 4, 2, COL_GOLD, COL_GOLD, 0, 0, 0);
    float y = py + 132;
    char line[200];
    for (const char* c = g_dlg_body; ; ) {
        const char* e = strchr(c, '\n');
        size_t n = e ? (size_t)(e - c) : strlen(c);
        if (n >= sizeof line) n = sizeof line - 1;
        memcpy(line, c, n);
        line[n] = 0;
        uip_text(px + 60, y, UI_FONT_BODY, 0xC9CDD6FFu, line);
        y += line_h;
        if (!e) break;
        c = e + 1;
    }
    if (g_dlg_key[0]) {
        float fy = py + Hh - 84;
        uip_rect(px + 40, fy, W - 80, 1, 0, COL_LINE, COL_LINE, 0, 0, 0);
        float kw = key_glyph(px + 62, fy + 44, g_dlg_key, 1);
        uip_text(px + 62 + kw + 12, vcenter(fy + 28, 32, UI_FONT_SMALL), UI_FONT_SMALL, COL_TEXT_DIM, g_dlg_label);
    }
}

// The box for changing one control: it stays open while keys and buttons are pressed, and shows what the
// control has as it changes.
static void draw_capture(float vw, float vh, int action) {
    const float W = 860, Hh = 420, px = (vw - W) / 2, py = (vh - Hh) / 2;
    uip_rect(0, 0, vw, vh, 0, 0x00000060u, 0x00000060u, 0, 0, 0);
    uip_rect(px - 10, py + 6, W + 20, Hh + 20, 30, 0x00000090u, 0x00000090u, 0, 0, 34);
    uip_rect(px, py, W, Hh, 20, 0x1B1D27FAu, 0x0E0F15FCu, 1.5f, ACC(0x60u), 0);
    char title[96];
    const bool ss = action >= SS_FIRST;
    if (ss) snprintf(title, sizeof title, "%s", g_cap_item ? g_cap_item->label : "");
    else snprintf(title, sizeof title, "%s    Player %d", g_cap_item ? g_cap_item->label : "", action / 16 + 1);
    uip_text(px + 52, py + 40, UI_FONT_HEAD, COL_TEXT, title);
    uip_rect(px + 54, py + 90, 70, 4, 2, COL_GOLD, COL_GOLD, 0, 0, 0);
    // what it has now
    float y = py + 128;
    uip_text(px + 54, vcenter(y, 44, UI_FONT_BODY), UI_FONT_BODY, COL_TEXT_DIM, "Keyboard");
    key_glyph(px + 250, y + 22, H->key_binding_name(action), 1);
    y += 58;
    uip_text(px + 54, vcenter(y, 44, UI_FONT_BODY), UI_FONT_BODY, COL_TEXT_DIM, "Controller");
    float bx = px + 250;
    const int nb = H->pad_binding_count(action);
    for (int i = 0; i < nb; i++) bx += button_glyph(bx, y + 22, H->pad_binding_at(action, i), 1, 0) + 10;
    if (!nb) uip_text(bx, vcenter(y, 44, UI_FONT_BODY), UI_FONT_BODY, COL_TEXT_OFF, "nothing");
    // how
    y += 70;
    float pulse = 0.5f + 0.5f * sinf(g_time * 5.0f);
    uip_rect(px + 54, y + 10, 10, 10, 5, fade(COL_GOLD, 0.3f + 0.7f * pulse), fade(COL_GOLD, 0.3f + 0.7f * pulse), 0, 0, 0);
    if (ss) {
        uip_text(px + 78, y, UI_FONT_SMALL, COL_TEXT, "Press a controller button, or hold one and press another.");
        uip_text(px + 78, y + 34, UI_FONT_SMALL, COL_TEXT, "Press a key to make it the keyboard key.");
    } else {
        uip_text(px + 78, y, UI_FONT_SMALL, COL_TEXT, "Press a controller button to add it. Press it again to take it off.");
        uip_text(px + 78, y + 34, UI_FONT_SMALL, COL_TEXT, "Press a key to make it the keyboard key.");
    }
    float fy = py + Hh - 76;
    uip_rect(px + 40, fy, W - 80, 1, 0, COL_LINE, COL_LINE, 0, 0, 0);
    float kw = key_glyph(px + 54, fy + 40, "Esc", 1);
    uip_text(px + 54 + kw + 12, vcenter(fy + 24, 32, UI_FONT_SMALL), UI_FONT_SMALL, COL_TEXT_DIM,
             "Done      (or just wait: it closes by itself)");
}

static void draw_notice(float vw) {
    float w = uip_text_w(UI_FONT_SMALL, g_notice) + 78, h = 46, x = (vw - w) / 2, y = 34;
    float k = 0.5f + 0.5f * sinf(g_time * 4.0f);
    uip_rect(x, y, w, h, 23, 0x1B1D27EEu, 0x12131AEEu, 1, 0xFFFFFF1Cu, 0);
    uip_rect(x + 22, y + h / 2 - 5, 10, 10, 5, fade(COL_GOLD, 0.3f + 0.7f * k), fade(COL_GOLD, 0.3f + 0.7f * k), 0, 0, 0);
    uip_text(x + 46, vcenter(y, h, UI_FONT_SMALL), UI_FONT_SMALL, COL_TEXT, g_notice);
}

static void draw_toasts(float vw, float vh) {
    (void)vw;
    float y = vh - 92;
    for (auto& t : g_toasts) {
        if (!t.text[0] || t.age > t.life) continue;
        float in = ease_out(t.age / 0.25f), out = t.age > t.life - 0.5f ? 1 - (t.age - (t.life - 0.5f)) / 0.5f : 1;
        float a = in * out;
        float w = uip_text_w(UI_FONT_SMALL, t.text) + 64, h = 46, x = 40 - (1 - in) * 30;
        uip_rect(x, y, w, h, 23, fade(0x1B1D27EEu, a), fade(0x12131AEEu, a), 1, fade(0xFFFFFF1Cu, a), 0);
        uip_rect(x + 20, y + h / 2 - 5, 10, 10, 5, fade(COL_GOLD, a), fade(COL_GOLD, a), 0, 0, 0);
        uip_text(x + 42, vcenter(y, h, UI_FONT_SMALL), UI_FONT_SMALL, fade(COL_TEXT, a), t.text);
        y -= h + 10;
    }
}

void ui_draw(float vw, float vh, float fps) {
    if (g_settings.show_fps) {
        char b[48];
        const int ping = H && H->online_active() ? H->online_ping() : -1;
        if (ping >= 0) snprintf(b, sizeof b, "%.0f FPS   %d ms", fps, ping);
        else snprintf(b, sizeof b, "%.0f FPS", fps);
        float w = uip_text_w(UI_FONT_SMALL, b) + 28;
        uip_rect(vw - 30 - w, 26, w, 36, 18, 0x101118B0u, 0x101118B0u, 1, 0xFFFFFF18u, 0);
        text_c(vw - 30 - w / 2, vcenter(26, 36, UI_FONT_SMALL), UI_FONT_SMALL, fps >= 58.5f ? 0x9BE39FFFu : 0xE8B64CFFu, b);
    }
    if (g_notice[0] && !g_dlg) draw_notice(vw);
    if (!ui_menu_visible()) draw_slot_popup();
    if (ui_menu_visible()) draw_menu(vw, vh);
    if (ui_menu_visible() && g_peek_t > 0.01f) draw_peek_tag(vw);
    if (ui_menu_visible() && g_quitbox) draw_quitbox(vw, vh);
    if (ui_menu_visible() && H && H->capturing() >= 0) draw_capture(vw, vh, H->capturing());
    if (g_dlg) draw_dialog(vw, vh);
    draw_toasts(vw, vh);
}
