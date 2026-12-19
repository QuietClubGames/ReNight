// Windows side of the overlay menu: turns keyboard and controller input into menu actions, implements the
// services the menu needs (settings, remapping, restart...), and applies settings to the presenter and audio.
//
// Adapted from ReLayer (port/pc/menu_host.c), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder). Changes for Buriki One: keyboard remapping, region / restart,
// Back + Start opens the menu, restart relaunches the process.
#include "fe_internal.h"
#include "frontend.h"
#include "settings.h"
#include "ui.h"
#include "../hw.h"
#include "../netplay.h"
#include "../audio_out.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <shellapi.h>

int g_test_pulse;
int fe_running_region(void);
[[noreturn]] void fe_quit(void);

static int g_capture = -1;
static float g_capture_t;

// ---------------------------------------------------------------- settings
static int g_applied_display = -1, g_applied_size = -1, g_applied_monitor = -1, g_applied_pacing = -1, g_applied_wide = -1;

static void apply(int save) {
    if (g_settings.display_mode != g_applied_display || g_settings.window_size != g_applied_size ||
        g_settings.monitor != g_applied_monitor || (g_settings.aspect == ASPECT_WIDE) != g_applied_wide) {   // widescreen: a 16:9 window
        video_apply_display(g_settings.display_mode, g_settings.window_size, g_settings.monitor);
        g_applied_display = g_settings.display_mode;
        g_applied_size = g_settings.window_size;
        g_applied_monitor = g_settings.monitor;
        g_applied_wide = g_settings.aspect == ASPECT_WIDE;
    }
    if (g_settings.pacing != g_applied_pacing) { video_set_pacing(g_settings.pacing); g_applied_pacing = g_settings.pacing; }
    g_aspect_mode = g_settings.aspect;
    g_gun_border = g_settings.gun_border;
    audio_out_set_device(g_settings.audio_device);     // (does nothing unless it changed)
    {   // Music and Effects (Sound page): the same curve as Volume, out of 256
        const int m = g_settings.music_volume, e = g_settings.effects_volume;
        g_music_gain = m * m * 256 / 10000; g_effects_gain = e * e * 256 / 10000;
    }
    if (!getenv("RENIGHT_GUNSPK")) { const int g = g_settings.gun_speaker; g_gun_speaker_gain = g * g * 256 / 10000; }   // (50: 64, 100: 256)
    g_blit_smooth = g_settings.filter == FILTER_SMOOTH;
    g_blit_scan = g_settings.filter == FILTER_SCANLINES ? 1.0f : 0.0f;
    g_blit_crt = g_settings.filter == FILTER_CRT ? 1 : g_settings.filter == FILTER_CRT_CURVED ? 2 : 0;
    if (save && !g_no_save) settings_save(&g_settings, fe_path("settings.ini").c_str());
    // the log notes every change of the picture settings, so a report of a display problem shows what was set
    static int logged[6] = {-1, -1, -1, -1, -1, -1};
    int now[6] = {g_settings.display_mode, g_settings.enhanced, g_settings.quality, g_settings.filter,
                  g_settings.aspect, g_settings.pacing};
    if (memcmp(now, logged, sizeof now)) {
        fe_log("settings: display %d, enhanced %d, quality %d, filter %d, shape %d, pacing %d",
               now[0], now[1], now[2], now[3], now[4], now[5]);
        memcpy(logged, now, sizeof now);
    }
}

static void host_settings_changed(void) { apply(1); }
void fe_settings_changed(void) { apply(1); }
static const char* host_controller_name(int i) { return pad_player_name(i); }
static int host_pad_plain_letters(void) { return pad_menu_style() == PAD_STYLE_NINTENDO; }
static void host_start_capture(int action) { g_capture = action; g_capture_t = 0; }
static int host_capturing(void) { return g_capture; }
static void host_reset_bindings(void) { bind_defaults(); }
static void host_operator_menu(void) { ui_key(UI_CLOSE, UI_DEV_KEYBOARD); g_test_pulse = 8; }

// Restart: start a new copy of the program with the same command line, then quit. (The recompiled game runs
// on this thread's stack from its entry point, so a fresh process is the clean way to power-cycle the board.)
static bool g_log_file;
void fe_note_log_file(bool on) { g_log_file = on; }

[[noreturn]] static void relaunch(wchar_t* cmd) {
    if (!g_no_save) settings_save(&g_settings, fe_path("settings.ini").c_str());
    fe_nvram_save();
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    fe_log("restarting");
    fflush(stderr);
    d3d_shutdown();                  // give up exclusive full screen before the new copy wants it
    // Let go of the log file first: the new copy keeps this session's log as renight.old.log and starts its own,
    // which it can't do while this copy still has the file open.
    if (g_log_file) freopen("NUL", "w", stderr);
    if (CreateProcessW(exe, cmd, nullptr, nullptr, g_log_file ? FALSE : TRUE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
        exit(0);
    }
    fe_log("restart failed (%lu)", GetLastError());
    exit(1);
}
static void host_restart(void) { relaunch(_wcsdup(GetCommandLineW())); }

// One command-line argument, quoted the way Windows programs read it back.
static void append_arg(std::wstring& cmd, const wchar_t* a) {
    if (!cmd.empty()) cmd += L' ';
    if (*a && !wcspbrk(a, L" \t\"")) { cmd += a; return; }
    cmd += L'"';
    for (const wchar_t* p = a;; p++) {
        size_t slashes = 0;
        while (*p == L'\\') { p++; slashes++; }
        if (!*p) { cmd.append(slashes * 2, L'\\'); break; }
        if (*p == L'"') cmd.append(slashes * 2 + 1, L'\\');
        else cmd.append(slashes, L'\\');
        cmd += *p;
    }
    cmd += L'"';
}

// The same command line with the online-play options taken out and `netplay_args` (plain ASCII) put in.
[[noreturn]] void fe_relaunch(const char* netplay_args) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring cmd;
    for (int i = 0; argv && i < argc; i++) {
        if (i > 0 && (!wcscmp(argv[i], L"--netplay-host") || !wcscmp(argv[i], L"--netplay-join") || !wcscmp(argv[i], L"--netplay-delay"))) { i++; continue; }
        append_arg(cmd, argv[i]);
    }
    if (netplay_args && *netplay_args) {
        cmd += L' ';
        for (const char* c = netplay_args; *c; c++) cmd += (wchar_t)(unsigned char)*c;
    }
    relaunch(_wcsdup(cmd.c_str()));
}

// ---------------------------------------------------------------- online play
static int host_online_active(void) { return netplay_active(); }
static const char* host_online_status(void) { return netplay_active() ? netplay_status() : "Not connected"; }
static int host_online_ping(void) { return netplay_ping(); }
static const char* host_local_address(void) {
    static char s[96];
    snprintf(s, sizeof s, "%s    port %d", netplay_local_address(), g_settings.online_port);
    return s;
}
static void host_online_host(void) {
    char a[96];
    snprintf(a, sizeof a, "--netplay-host %d --netplay-delay %d", g_settings.online_port, g_settings.online_delay);
    fe_relaunch(a);
}
static void host_online_join(void) {
    char a[160];
    if (strchr(g_settings.online_address, ':')) snprintf(a, sizeof a, "--netplay-join %s", g_settings.online_address);
    else snprintf(a, sizeof a, "--netplay-join %s:%d", g_settings.online_address, g_settings.online_port);
    fe_relaunch(a);
}
static void host_online_leave(void) { fe_relaunch(""); }

// Ctrl+V while typing an address
static void paste_text(void) {
    if (!OpenClipboard(nullptr)) return;
    if (HANDLE h = GetClipboardData(CF_TEXT)) {
        if (const char* t = (const char*)GlobalLock(h)) {
            for (int n = 0; *t && n < 80; t++, n++) {
                const char c = *t;
                if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == ':' || c == '-') ui_text_input(c);
                else if (c >= 'A' && c <= 'Z') ui_text_input(c + 32);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}
static void host_quit(void) { fe_quit(); }
static int host_monitor_count(void) { return video_monitor_count(); }
static const char* host_monitor_name(int i) { return video_monitor_name(i); }
static int host_gpu_count(void) { return d3d_gpu_count(); }
static const char* host_gpu_name(int i) { return d3d_gpu_name(i); }
extern bool rt_installed;   // rt_main.cpp
static const char* host_save_info(void) { return fe_nvram_path() ? (rt_installed ? "nvram folder" : "work/nvram folder") : "Not kept this run"; }   // (ReNight: the game's own knvram / rtc / eeprom files)

static const char* host_ss_text(int ss, int pad) { return bind_ss_text(ss, pad); }
static int host_ss_hold(void) { return bind_ss_hold(); }
static void host_set_ss_hold(int src) { bind_set_ss_hold(src); }
static void host_slot_select(int n) { if (n >= 1 && n <= NUM_SLOTS && n != g_settings.save_slot) { g_settings.save_slot = n; apply(1); } }

static const UiHost k_host = {
    host_settings_changed, host_controller_name, bind_pad_name, bind_key_name, host_start_capture, host_capturing,
    host_reset_bindings, bind_deadzone_percent, bind_set_deadzone_percent, host_operator_menu, host_restart, host_quit,
    host_monitor_count, host_monitor_name, host_gpu_count, host_gpu_name, fe_running_region, host_save_info,
    host_online_active, host_online_status, host_local_address, host_online_host, host_online_join, host_online_leave,
    host_online_ping,
    bind_pad_count, bind_pad_at, bind_stick, bind_set_stick, bind_scheme, bind_set_scheme,
    pad_label_for, host_pad_plain_letters,
    slots_allowed, slot_state, slot_when, slots_selected, host_slot_select, slot_save, slot_load, slot_delete,
    host_ss_text, host_ss_hold, host_set_ss_hold,
    audio_out_device_count, audio_out_device_name,
};

void menu_host_init(void) {
    g_reset_hook = host_restart;      // leaving the operator menu powers the board on again (hw_power_on_reset)
    ui_init(&k_host);
    apply(0);
}

// ---------------------------------------------------------------- input
static uint32_t g_prev_held;
static uint32_t g_prev_game = ~0u;   // game controls held on pads last frame (System > Game buttons in the menu)
static int g_prev_dir;
static float g_dir_timer;
static bool g_combo_latched;
static int g_prev_connected[FE_PLAYERS];

// Open or close the menu. Without Direct3D it can't be drawn, and an invisible menu would pause the game
// for no visible reason (it looks like a freeze), so then it doesn't open.
static void menu_toggle(int dev) {
    if (!ui_menu_visible() && !video_menu_drawable()) {
        static bool told;
        if (!told) { told = true; fe_log("menu: can't be shown without Direct3D, not opened"); }
        return;
    }
    ui_menu_toggle(dev);
}

// A save state button (SS_*), from the keyboard or a controller.
static void ss_do(int ss, int dev) {
    switch (ss) {
    case SS_SAVE: slots_quick_save(); break;
    case SS_LOAD: slots_quick_load(); break;
    case SS_PREV: slots_step(-1); break;
    case SS_NEXT: slots_step(1); break;
    case SS_UNDO: slots_undo(); break;
    case SS_PAGE:
        if (!ui_menu_visible() || !ui_menu_wants_pause()) { ui_menu_set_page(UI_PAGE_SAVES); menu_toggle(dev); }
        else ui_key(UI_CLOSE, dev);
        break;
    }
}

// Alt+Enter / F11: window <-> the full-screen mode last used (borderless unless exclusive was chosen)
static int g_last_full = DISPLAY_BORDERLESS;
static void toggle_fullscreen(void) {
    if (g_settings.display_mode == DISPLAY_WINDOW) g_settings.display_mode = g_last_full;
    else { g_last_full = g_settings.display_mode; g_settings.display_mode = DISPLAY_WINDOW; }
    apply(1);
    ui_toast(g_settings.display_mode == DISPLAY_WINDOW ? "Window" :
             g_settings.display_mode == DISPLAY_EXCLUSIVE ? "Exclusive full screen" : "Borderless full screen");
}

static void keyboard(void) {
    int k;
    while ((k = video_pop_key()) != 0) {
        int vk = k & 0xFFFF;
        bool repeat = (k & KEY_REPEAT) != 0;
        if (vk == VK_F11) { if (!repeat) toggle_fullscreen(); continue; }
        if (vk == VK_F9 && !repeat) {
            g_settings.enhanced = !g_settings.enhanced;
            apply(1);
            ui_toast(g_settings.enhanced ? "Enhanced graphics" : "Original arcade graphics");
            continue;
        }
        // the save state keys (Controls > Save states; F5 quick save, F8 load, F6 / F7 the slot, F4 undo, F1 the
        // SAVES page by default). In the menu only the SAVES page key works (it closes the menu again).
        if (g_capture < 0 && !ui_text_editing()) {
            int ss = -1;
            for (int i = 0; i < SS_COUNT; i++) if (bind_ss_key(i) == vk) ss = i;
            if (ss == SS_PAGE || (ss >= 0 && !ui_menu_visible())) {
                if (!repeat) ss_do(ss, UI_DEV_KEYBOARD);
                continue;
            }
        }
        if (g_capture >= 0) {                         // the editing box: Esc or Enter closes it, another key becomes the key
            if (repeat) continue;
            if (vk == VK_ESCAPE || vk == VK_RETURN) { g_capture = -1; continue; }
            g_capture_t = 0;
            if (!bind_set_key(g_capture, vk)) ui_toast("That key is kept for the menu and hotkeys");
            continue;
        }
        if (!ui_menu_visible() || !ui_menu_wants_pause()) {
            if ((vk == VK_ESCAPE || vk == VK_TAB) && !repeat) menu_toggle(UI_DEV_KEYBOARD);
            continue;
        }
        if (ui_text_editing()) {                      // typing an address (Online page)
            const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
            if (vk == VK_RETURN) { if (!repeat) ui_text_input(13); }
            else if (vk == VK_ESCAPE) { if (!repeat) ui_text_input(27); }
            else if (vk == VK_BACK) ui_text_input(8);
            else if (ctrl && vk == 'V') { if (!repeat) paste_text(); }
            else if (ctrl) {}
            else if (vk >= '0' && vk <= '9' && !shift) ui_text_input(vk);
            else if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) ui_text_input('0' + (vk - VK_NUMPAD0));
            else if (vk >= 'A' && vk <= 'Z') ui_text_input(vk + 32);
            else if (vk == VK_OEM_PERIOD || vk == VK_DECIMAL) ui_text_input('.');
            else if (vk == VK_OEM_MINUS || vk == VK_SUBTRACT) ui_text_input('-');
            else if (vk == VK_OEM_1 && shift) ui_text_input(':');
            continue;
        }
        switch (vk) {
        case VK_UP: ui_key(UI_UP, UI_DEV_KEYBOARD); break;
        case VK_DOWN: ui_key(UI_DOWN, UI_DEV_KEYBOARD); break;
        case VK_LEFT: ui_key(UI_LEFT, UI_DEV_KEYBOARD); break;
        case VK_RIGHT: ui_key(UI_RIGHT, UI_DEV_KEYBOARD); break;
        case VK_RETURN: case VK_SPACE: if (!repeat) ui_key(UI_OK, UI_DEV_KEYBOARD); break;
        case VK_ESCAPE: case VK_BACK: if (!repeat) ui_key(UI_BACK, UI_DEV_KEYBOARD); break;
        case VK_TAB: if (!repeat) ui_key(UI_CLOSE, UI_DEV_KEYBOARD); break;
        case VK_F5: case 'S': if (!repeat) ui_key(UI_X, UI_DEV_KEYBOARD); break;     // (the SAVES page: save here)
        case VK_DELETE: if (!repeat) ui_key(UI_Y, UI_DEV_KEYBOARD); break;           // (the SAVES page: delete)
        case 'Q': case VK_PRIOR: ui_key(UI_PREV_TAB, UI_DEV_KEYBOARD); break;
        case 'E': case VK_NEXT: ui_key(UI_NEXT_TAB, UI_DEV_KEYBOARD); break;
        default:
            // System > Game buttons in the menu: a player's own game keys work too (a key the menu already uses,
            // above, keeps only its menu meaning): directions move, trigger chooses, reload goes back, tilt / pump
            // changes tab. Start and coin do nothing here (Start would also join a player once the game resumed).
            if (g_settings.menu_game_buttons) {
                switch (bind_game_control_of_key(vk)) {
                case FB_UP: ui_key(UI_UP, UI_DEV_KEYBOARD); break;
                case FB_DOWN: ui_key(UI_DOWN, UI_DEV_KEYBOARD); break;
                case FB_LEFT: ui_key(UI_LEFT, UI_DEV_KEYBOARD); break;
                case FB_RIGHT: ui_key(UI_RIGHT, UI_DEV_KEYBOARD); break;
                case FB_B1: if (!repeat) ui_key(UI_OK, UI_DEV_KEYBOARD); break;
                case FB_B2: if (!repeat) ui_key(UI_BACK, UI_DEV_KEYBOARD); break;
                case FB_B3: if (!repeat) ui_key(UI_NEXT_TAB, UI_DEV_KEYBOARD); break;
                }
            }
            break;
        }
    }
}

static void controller(float dt) {
    uint32_t held = pad_held_all();
    uint32_t pressed = held & ~g_prev_held;
    const uint32_t back_bit = 1u << SRC_BACK, start_bit = 1u << SRC_START;

    // hot-plug notices
    for (int i = 0; i < FE_PLAYERS; i++) {
        int c = pad_player_connected(i);
        if (c != g_prev_connected[i]) {
            char b[128];
            const char* name = c ? pad_player_name(i) : nullptr;
            if (name && *name) snprintf(b, sizeof b, "Controller %d connected: %s", i + 1, name);
            else snprintf(b, sizeof b, "Controller %d %s", i + 1, c ? "connected" : "disconnected");
            ui_toast(b);
            g_prev_connected[i] = c;
        }
    }

    // remapping a save state button: a button on its own (pressed and let go), or held while another is pressed
    if (g_capture >= SS_ACTION) {
        static int first = -1;
        g_capture_t += dt;
        int hold = -1, btn = -1;
        if (first < 0) {
            if (pressed) { first = 0; while (!(pressed & (1u << first))) first++; g_capture_t = 0; }
            else if (g_capture_t > 8.0f) g_capture = -1;
        } else if (pressed & ~(1u << first)) {
            const uint32_t p = pressed & ~(1u << first);
            int s = 0;
            while (!(p & (1u << s))) s++;
            hold = first; btn = s;
        } else if (!(held & (1u << first))) {
            hold = SRC_NONE; btn = first;
        }
        if (btn > 0) {
            const int warn = bind_set_ss_pad(g_capture - SS_ACTION, hold, btn);
            char b[128];
            if (warn & 1) { snprintf(b, sizeof b, "%s is also a game button: the game won't see it now", pad_src_name(btn)); ui_toast(b); }
            if (warn & 2) { snprintf(b, sizeof b, "The game gets %s only when it's let go now", pad_src_name(hold)); ui_toast(b); }
            g_capture = -1;
            g_combo_latched = true;
        }
        if (g_capture < 0) first = -1;
        g_prev_held = held;
        return;
    }

    // remapping: the next newly pressed button (not the one that started it)
    if (g_capture >= 0) {
        g_capture_t += dt;
        uint32_t p = pressed;
        if (p) {
            int src = 0;
            while (!(p & (1u << src))) src++;
            const int r = bind_toggle_pad(g_capture, src);
            char b[96];
            const char* name = pad_src_label(src, pad_player_style(g_capture / 16));
            if (r > 0) snprintf(b, sizeof b, "%s added", name);
            else if (r == 0) snprintf(b, sizeof b, "%s taken off", name);
            else snprintf(b, sizeof b, "Three buttons at most: press one of them to take it off");
            if (r < 0) ui_toast(b);
            g_capture_t = 0;                      // the box stays open for more
            g_combo_latched = true;               // don't treat this press as anything else
        } else if (g_capture_t > 8.0f) {
            g_capture = -1;                       // nothing pressed for a while: done
        }
        g_prev_held = held;
        return;
    }

    // The save state buttons (Controls > Save states; Back + RB quick save, LB load, D-pad left / right the slot, LT
    // undo, Y the SAVES page by default). The game doesn't see them (fe_input.cpp back_chords). A held-button pair
    // comes first: a button on its own doesn't also fire when it's pressed as the second of a pair.
    if (!ui_menu_visible() && !g_combo_latched) {
        bool page = false;
        uint32_t paired = 0;
        for (int i = 0; i < SS_COUNT; i++) {
            int h, b;
            bind_ss_pad(i, &h, &b);
            if (b && h && (held & (1u << h)) && (pressed & (1u << b))) {
                paired |= 1u << b;
                if (i == SS_PAGE) page = true; else ss_do(i, UI_DEV_PAD);
            }
        }
        for (int i = 0; i < SS_COUNT; i++) {
            int h, b;
            bind_ss_pad(i, &h, &b);
            if (b && !h && (pressed & (1u << b)) && !(paired & (1u << b))) {
                if (i == SS_PAGE) page = true; else ss_do(i, UI_DEV_PAD);
            }
        }
        if (page) {
            ss_do(SS_PAGE, UI_DEV_PAD);
            g_combo_latched = true;
            g_prev_held = held;             // (the press that opened it isn't also a press in the menu)
            return;
        }
    }

    // Back + Start together opens or closes the menu
    if ((held & back_bit) && (held & start_bit) && (pressed & (back_bit | start_bit)) && !g_combo_latched) {
        menu_toggle(UI_DEV_PAD);
        g_combo_latched = true;
    }
    if (!(held & (back_bit | start_bit))) g_combo_latched = false;

    if (ui_menu_visible() && ui_menu_wants_pause() && !g_combo_latched) {
        if (pressed & (1u << pad_menu_ok_src())) ui_key(UI_OK, UI_DEV_PAD);
        if (pressed & (1u << pad_menu_back_src())) ui_key(UI_BACK, UI_DEV_PAD);
        if (pressed & (1u << SRC_LB)) ui_key(UI_PREV_TAB, UI_DEV_PAD);
        if (pressed & (1u << SRC_RB)) ui_key(UI_NEXT_TAB, UI_DEV_PAD);
        if (pressed & (1u << SRC_X)) ui_key(UI_X, UI_DEV_PAD);
        if (pressed & (1u << SRC_Y)) ui_key(UI_Y, UI_DEV_PAD);
        if ((pressed & start_bit) && !(held & back_bit)) ui_key(UI_CLOSE, UI_DEV_PAD);
        // System > Game buttons in the menu (as in the other recomps: ReFury game_pad_in_menu): the buttons a player
        // set for their game controls, where the menu doesn't already use that button (an arcade stick's buttons,
        // a trigger on RT): directions move, trigger chooses, reload goes back, tilt / pump changes section
        uint32_t game = 0;
        if (g_settings.menu_game_buttons) {
            const uint32_t menu_srcs = (1u << pad_menu_ok_src()) | (1u << pad_menu_back_src()) | (1u << SRC_LB) |
                (1u << SRC_RB) | (1u << SRC_X) | (1u << SRC_Y) | start_bit | back_bit | (1u << SRC_DUP) |
                (1u << SRC_DDOWN) | (1u << SRC_DLEFT) | (1u << SRC_DRIGHT);
            game = pad_game_controls_held(menu_srcs);
            const uint32_t game_pressed = game & ~g_prev_game;
            if (game_pressed & (1u << FB_B1)) ui_key(UI_OK, UI_DEV_PAD);
            if (game_pressed & (1u << FB_B2)) ui_key(UI_BACK, UI_DEV_PAD);
            if (game_pressed & (1u << FB_B3)) ui_key(UI_NEXT_TAB, UI_DEV_PAD);
            g_prev_game = game;
        }
        // directions from the D-pad or the stick, with key repeat
        int dir = pad_stick_dir();
        if (game & (1u << FB_UP)) dir |= 1;
        if (game & (1u << FB_DOWN)) dir |= 2;
        if (game & (1u << FB_LEFT)) dir |= 4;
        if (game & (1u << FB_RIGHT)) dir |= 8;
        if (held & (1u << SRC_DUP)) dir |= 1;
        if (held & (1u << SRC_DDOWN)) dir |= 2;
        if (held & (1u << SRC_DLEFT)) dir |= 4;
        if (held & (1u << SRC_DRIGHT)) dir |= 8;
        int fire = 0;
        if (dir != g_prev_dir) { fire = dir != 0; g_dir_timer = 0.38f; }
        else if (dir) { g_dir_timer -= dt; if (g_dir_timer <= 0) { fire = 1; g_dir_timer = 0.085f; } }
        if (fire) {
            if (dir & 1) ui_key(UI_UP, UI_DEV_PAD);
            else if (dir & 2) ui_key(UI_DOWN, UI_DEV_PAD);
            else if (dir & 4) ui_key(UI_LEFT, UI_DEV_PAD);
            else if (dir & 8) ui_key(UI_RIGHT, UI_DEV_PAD);
        }
        g_prev_dir = dir;
    } else {
        g_prev_dir = 0;
        g_prev_game = ~0u;          // (a button already held when the menu opens isn't a press in it)
    }
    g_prev_held = held;
}

void menu_host_frame(float dt) {
    keyboard();
    if (bind_take_menu_chord() && !(ui_menu_visible() && ui_menu_wants_pause())) { fe_log("menu: Coin + Start"); menu_toggle(UI_DEV_KEYBOARD); }   // Coin + Start (fe_input.cpp)
    {   // the mouse over the open menu (Menu mouse; fe_window.cpp queues it with the keys)
        int ev;
        float x, y;
        while (video_pop_mouse(&ev, &x, &y)) ui_mouse(ev, x, y);
    }
    controller(dt);
    {   // Peek: held, not pressed (Y on any controller, P, or the middle mouse button with Menu mouse on)
        const bool focused = video_focused();
        const bool held = (pad_held_all() & (1u << SRC_Y)) ||
                          (focused && (GetAsyncKeyState('P') & 0x8000)) ||
                          (focused && ui_menu_mouse_on() && (GetAsyncKeyState(VK_MBUTTON) & 0x8000));
        ui_menu_peek(held ? 1 : 0);
    }
    ui_update(dt);
    video_pointer_refresh();
    float b = ui_backdrop();
    g_blit_dim = b;
    g_blit_blur = b;
}

// While the menu is open, and just after it closes (until the button or key that closed it is let go),
// keep controls away from the game.
int menu_host_input_blocked(void) {
    // Only briefly: a controller that always reports something held (a resting trigger, a fight stick's
    // switch, a second device) would otherwise leave the game ignoring every control after the menu.
    static bool blocked;
    static int frames;
    if (ui_menu_wants_pause()) { blocked = true; frames = 0; return 1; }
    if (!blocked) return 0;
    uint32_t held = pad_held_all();
    if (!held && !keys_bound_held()) blocked = false;
    else if (++frames > 30) {
        fe_log("menu: controls still held %08X after closing the menu; controls back anyway", (unsigned)held);
        blocked = false;
    }
    return blocked;
}

void menu_host_cancel_capture(void) { g_capture = -1; }
int menu_host_capturing(void) { return g_capture >= 0; }
void menu_host_apply(void) { apply(1); }
