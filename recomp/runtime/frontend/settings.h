// Player settings, saved to settings.ini next to the exe. Platform independent.
//
// Adapted from ReLayer (port/ui/settings.h), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder).
#pragma once

enum { DISPLAY_WINDOW, DISPLAY_BORDERLESS, DISPLAY_EXCLUSIVE };
enum { ASPECT_ARCADE, ASPECT_STRETCH, ASPECT_INTEGER, ASPECT_WIDE };
enum { QUALITY_AUTO, QUALITY_PERFORMANCE, QUALITY_BALANCED, QUALITY_HIGH, QUALITY_ULTRA, QUALITY_EXTREME,
       QUALITY_LOW };   // (Low came later: stored as 6 so older settings.ini files keep their choice; the menu lists it second)
enum { FILTER_SHARP, FILTER_SMOOTH, FILTER_SCANLINES, FILTER_CRT, FILTER_CRT_CURVED };
enum { PACING_ARCADE, PACING_VSYNC };
enum { REGION_JAPAN, REGION_USA, REGION_WORLD, REGION_KOREA, REGION_COUNT };

struct Settings {
    int display_mode;     // DISPLAY_*
    int window_size;      // index into the window sizes (fe_window.cpp)
    int monitor;          // 0 = the monitor the window is on / primary, else 1-based display number
    int aspect;           // ASPECT_*
    int sides;            // what fills the screen beside a 4:3 picture: 0 black, 1 the picture blurred, 2 bezel art (bezel.png)
    int hud_edges;        // widescreen: 1 = the fight display (health bars, boxes) sits at the screen edges, 0 = arcade position
    int wide_2d;          // widescreen: 1 = full-screen 2D pictures (flashes, flames, portraits) widened, 0 = 4:3 as the arcade
    int enhanced;         // 1 = high-resolution renderer (when one is plugged in, see hd_hook.h), 0 = original picture
    int quality;          // QUALITY_* (render scale for the high-resolution renderer; Auto adapts)
    int filter;           // FILTER_*
    int pacing;           // PACING_*: the arcade's 59.94 Hz, or the display's vsync when it runs at ~60 Hz
    int gpu;              // 0 = automatic (most video memory), else 1-based adapter number; applies after restart
    int show_fps;
    int volume;           // 0-100
    int music_volume;     // 0-100: the music's share (l7a1045.cpp sorts each voice by the sample it plays)
    int effects_volume;   // 0-100: everything else (effects, voices, the gun speakers)
    int mute;
    int gun_speaker;      // 0-100: the speakers inside the guns, in the PC mix (default 50, the old "Quiet"; 100 the old "Full")
    int bg_sound;         // 1 = the sound carries on while another window is in front, 0 = quiet then
    int bg_pause;         // 1 = the game stops while another window is in front (not online, not in test runs)
    int menu_style;       // the pause menu: 0 two steps (choose a section, A to go in, B back), 1 quick (LB / RB sections, rows at once),
                          // 2 tabs (as quick, with the sections as tabs across the top)
    int menu_mouse;       // 1 = the pointer shows over the open pause menu and works it
    int region;           // REGION_*: which BIOS the board boots with (the game's language); applies after restart
    int online_delay;     // online play: frames between pressing a button and the game seeing it (the host's is used)
    int online_port;      // online play: the UDP port a hosted game listens on
    int save_slot;        // save states: the slot the quick save and quick load use (1-8)
    int mice;             // 0 = one player (the Windows pointer is player 1's gun), 1 = one mouse per player
    int seat;             // the cabinet position the PC's first player takes: 0-2 (player 2 has the shotgun)
    int gun_flash;        // the arcade's flash of the dark background with every shot: 0 never, 1 in Original graphics, 2 always
    int show_crosshairs;  // 1 = ReNight draws aiming sights for players without a light gun (0: none at all)
    int menu_game_buttons; // 1 = Game buttons in the menu: the menu also answers to the players' own game keys and buttons (fe_menu_host.cpp)
    int cheat_lives, cheat_ammo, cheat_credits;   // System > Cheat: ... (cheats.cpp), off by default
    int gun_outputs;      // 1 = light-gun outputs (recoil etc.) on 127.0.0.1:8000 for Hook of the Reaper (fe_gun_outputs.cpp)
    int mouse_speed;      // one-per-player mice: percent of a window pixel per mouse count (25-400)
    int stick_speed;      // controller sticks: percent of the normal aiming speed (25-300)
    // What each mouse button does, for every mouse: 0 left, 1 right, 2 middle, 3 back (side), 4 forward (side),
    // 5 none. (Left and right as Windows reports them, so its left-handed setting still swaps them.)
    int mouse_fire, mouse_reload, mouse_bomb, mouse_coin, mouse_start;
    int gun_border;       // white frame round the picture for PC light guns (Sinden): 0 off, 1 thin, 2 medium, 3 thick
    // Mounted guns (fe_mounted.cpp; Controls > Show: Mounted guns; from ReBusters 2nd 0.1.12 / 0.1.13), for each
    // player: a gun on a cabinet whose position comes from two axes of a joystick Windows sees (an encoder board...).
    int gun_type[3];      // 0 mouse, light gun or controller (as before); 1 mounted gun
    int mount_dev[3];     // which joystick: 0 = the first one SDL lists ("Mounted gun 1"), up to 7
    int mount_axes[3];    // which two of its axes: 0 = 1 and 2 (X, Y), 1 = 3 and 4, 2 = 5 and 6, 3 = 7 and 8
    int mount_flip_x[3], mount_flip_y[3];   // 1 = that axis is wired the other way round
    int mount_cal[3][4];  // the gun's own reading at the picture's top-left corner (x, y) and bottom-right (x, y),
                          // 0-65535 after the flips; all four 0 = not calibrated (the whole axis is the picture)
    // the device's buttons for the trigger, reload, tilt / pump, coin and Start: 0-31 = button 1-32, 32 = none
    int mount_fire[3], mount_reload[3], mount_tilt[3], mount_coin[3], mount_start[3];
    // Global VR Analog Guns (VID 04B4 / PID 6870): the gun's own recoil and two-digit ammo display, driven directly
    int mount_recoil[3], mount_ammo_display[3];   // 1 = on (the default)
    int mount_steady[3];  // Steady aim: 0 off, 1 light, 2 medium, 3 strong (small movements of the gun ignored)
    char mount_path[3][260];   // the chosen device's Windows path (\\?\HID#...): the gun stays this player's when
                               // devices are added or the PC lists them in another order; "" = by its place
    char online_address[64];   // online play: the address last typed for Join (letters, digits, . : -)
    char audio_device[160];     // Sound output: the device's name as Windows gives it, "" = Automatic (Windows' default)
};

extern Settings g_settings;

void settings_defaults(Settings* s);
int  settings_load(Settings* s, const char* path);     // 0 if the file doesn't exist
int  settings_save(const Settings* s, const char* path);
int  settings_set(Settings* s, const char* key_eq_value);   // "key=value" (command line --set); 0 if unknown
int  settings_quality_scale(int quality);              // render scale for a preset, 0 = auto
const char* settings_region_bios(int region);          // BIOS file name in hng64/
void settings_set_address(Settings* s, const char* text);   // online_address, keeping only what an address can hold
void settings_set_audio_device(Settings* s, const char* name);   // audio_device ("" = Automatic)
void settings_set_mount_path(Settings* s, int player, const char* path);   // mount_path[player]
