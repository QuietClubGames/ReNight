// Shared between the front-end files (window, Direct3D 11 presenter, overlay renderer, menu host, input).
//
// Parts adapted from ReLayer (port/pc/d3d11_internal.h, d3d11_present.h, video.h, menu_host.h),
// Copyright (c) 2026 The ReLayer project, MIT License (see LICENSE-ReLayer.txt in this folder).
#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <stdint.h>
#include <string>
#include "../product.h"

typedef HRESULT(WINAPI* D3DCompileFn)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT,
                                      ID3DBlob**, ID3DBlob**);

void fe_log(const char* fmt, ...);
std::string fe_path(const char* name);          // a file next to the exe

// ---- Direct3D 11 presenter (fe_d3d11.cpp) ----
int  d3d_init(HWND hwnd, int refresh_hz, int gpu);   // gpu: 0 automatic, else 1-based adapter. 0 = failed (use GDI)
void d3d_shutdown(void);
int  d3d_set_exclusive(int on, HMONITOR monitor);    // exclusive full screen on that monitor; 0 if refused
int  d3d_gpu_count(void);
const char* d3d_gpu_name(int index);
int  d3d_present(const uint32_t* rgb, int w, int h); // 0 on failure (caller restarts Direct3D or falls back to GDI)
void d3d_set_sync(int interval);                     // 0 = don't wait for the display, k = every k-th refresh
int  d3d_vsync(void);                                // 1 if d3d_present() waits for the display
void d3d_request_backbuffer_save(const char* path);
ID3D11Device*        d3d_dev(void);
ID3D11DeviceContext* d3d_ctx(void);
D3DCompileFn         d3d_compiler(void);

extern float g_blit_dim, g_blit_blur, g_blit_scan;   // backdrop behind the menu, scanline strength
extern int g_blit_smooth;                            // bilinear instead of sharp pixels
extern int g_blit_crt;                               // CRT filter: 0 off, 1 flat, 2 curved (fe_d3d11.cpp's shader)

// The curved CRT filter bends the picture like a tube's glass: a point u (0..1 across and down the screen's
// picture area) shows the picture at crt_warp(u). The shader and the mouse / light-gun position use this same
// formula, so a gun still hits what it points at.
static inline void crt_warp(float* x, float* y) {
    float dx = *x * 2 - 1, dy = *y * 2 - 1;
    const float ex = dx * (1 + dy * dy * 0.031f), ey = dy * (1 + dx * dx * 0.041f);
    *x = ex * 0.5f + 0.5f;
    *y = ey * 0.5f + 0.5f;
}
extern int g_aspect_mode;                            // ASPECT_*
extern int g_gun_border;                             // settings.gun_border
extern int g_music_gain, g_effects_gain;            // l7a1045.cpp: the music's and the effects' share, of 256 (Sound page)
extern int g_gun_speaker_gain;                       // l7a1045.cpp: the gun speakers in the PC mix, of 256 (settings.gun_speaker, 0-100)

// The light-gun border's width in a ch-tall client area (0 when off). Sinden's software looks for a white frame
// round the picture to work out where the screen is; its makers suggest a few percent of the screen's height.
static inline int gun_border_px(int ch) {
    static const int permille[4] = {0, 20, 35, 50};
    return g_gun_border > 0 && g_gun_border < 4 ? (ch * permille[g_gun_border] + 500) / 1000 : 0;
}

// Where the picture goes inside a cw x ch client area: the arcade monitor is 4:3, so keep that shape and
// leave black bars on the sides (or top/bottom) instead of stretching.
// With the light-gun border on, the picture is fitted inside the border instead, so nothing is hidden.
static inline void picture_rect(int cw, int ch, int* x, int* y, int* w, int* h) {
    int b = gun_border_px(ch);
    if (cw - 2 * b < 16 || ch - 2 * b < 16) b = 0;
    cw -= 2 * b; ch -= 2 * b;
    if (g_aspect_mode == 1) { *x = 0; *y = 0; *w = cw; *h = ch; }      // stretch to fill
    else {
    if (cw * 3 >= ch * 4) { *h = ch; *w = ch * 4 / 3; }
    else { *w = cw; *h = cw * 3 / 4; }
    if (g_aspect_mode == 2 && *h >= ARCADE_H) {      // 4:3 at a whole-number multiple of the arcade's lines
        *h = (*h / ARCADE_H) * ARCADE_H;
        *w = *h * 4 / 3;
    }
    *x = (cw - *w) / 2;
    *y = (ch - *h) / 2;
    }
    *x += b; *y += b;
}

// Widescreen (ASPECT_WIDE): the area handed to the high-resolution renderer. As tall as the 4:3 picture and
// as wide as the window allows, up to 21:9. (picture_rect() still gives the 4:3 area for everything else.)
static inline void picture_rect_wide(int cw, int ch, int* x, int* y, int* w, int* h) {
    picture_rect(cw, ch, x, y, w, h);
    int ww = *h * 64 / 27;                           // 21:9
    const int b = gun_border_px(ch);
    if (ww > cw - 2 * b) ww = cw - 2 * b;
    if (ww > *w) { *w = ww; *x = (cw - ww) / 2; }
}

// ---- overlay renderer (fe_ui_d3d11.cpp) ----
void ui_d3d_render(int w, int h);
// The filter preview card (uip_preview): the size in pixels the menu drew it at last frame (0 x 0 when it
// didn't), and the picture made for it (fe_d3d11.cpp, before the overlay is drawn).
void ui_d3d_preview_size(int* w, int* h);
ID3D11ShaderResourceView* ui_d3d_load_bezel(void);  // Sides: Bezel art (bezel.png next to the game), or nullptr
ID3D11ShaderResourceView* d3d_preview_srv(void);
void ui_d3d_release(void);
int  ui_d3d_failed(void);
extern float g_ui_fps;

// ---- window (fe_window.cpp) ----
void video_apply_display(int mode, int window_size, int monitor);   // DISPLAY_*
void video_window_size(int index, int* w, int* h);                 // client size of a window-size choice, for the picture shape in use
int  video_monitor_count(void);
const char* video_monitor_name(int index);
bool video_pop_mouse(int* ev, float* x, float* y);   // next mouse event over the open menu (ui.h UI_MOUSE_*)
int  video_pop_key(void);              // next queued key press: VK code, | KEY_REPEAT for auto-repeat; 0 if none
int  video_menu_drawable(void);        // 0: no Direct3D, the menu can't be shown
void video_set_pacing(int pacing);     // PACING_*
bool video_focused(void);
void video_pointer_refresh(void);   // show or hide the pointer when the menu's need for it changes
bool video_cursor_on_picture(float* x, float* y);   // mouse on the 4:3 picture, 0..1
bool video_screen_to_picture(int sx, int sy, float* x, float* y);   // a screen point on the 4:3 picture, 0..1
bool video_picture_size(int* w, int* h);              // the 4:3 picture's size in window pixels
bool video_client_screen_rect(RECT* r);               // the window's inside, in screen coordinates
// ---- mice (fe_mice.cpp)
void mice_register(HWND wnd);
void mice_wm_input(LPARAM l);
void mice_focus_lost(void);
void mice_reassign(void);
int  mice_owned_by(int player);
// ---- mounted guns (fe_mounted.cpp; the joysticks themselves are read in fe_input.cpp)
int  joy_count(void);                       // joysticks SDL lists now (at most 8)
const char* joy_name(int index);            // nullptr: none at that place
bool joy_read(int index, int pair, int raw[2], uint32_t* buttons);   // two axes 0-65535, buttons 1-32 as bits
const char* joy_path(int index);            // the device's Windows path (\\?\HID#...), nullptr if unknown
void joy_ids(int index, uint16_t* vid, uint16_t* pid);   // USB vendor / product numbers, 0 if unknown
bool mounted_uses_joystick(int index);      // a player's mounted gun (so not a controller)
struct FeGun;
void mounted_read_guns(FeGun g[3], bool blocked);
#define KEY_REPEAT 0x10000

// ---- controls (fe_input.cpp) ----
// A player's controls, as on the cabinet: the stick's four directions, the buttons A B C D, Start, coin.
enum { FE_PLAYERS = 3 };   // the cabinet has three guns
bool bind_take_menu_chord(void);   // Coin + Start was pressed on the keyboard: open the menu
enum { FB_UP, FB_DOWN, FB_LEFT, FB_RIGHT, FB_B1, FB_B2, FB_B3, FB_B4, FB_START, FB_COIN, FB_COUNT };
enum { SRC_NONE = 0, SRC_DUP, SRC_DDOWN, SRC_DLEFT, SRC_DRIGHT, SRC_START, SRC_BACK, SRC_LS, SRC_RS,
       SRC_LB, SRC_RB, SRC_A, SRC_B, SRC_X, SRC_Y, SRC_LT, SRC_RT, SRC_COUNT };
void pad_init(void);
void pad_poll(void);                       // once per displayed frame
int  pad_player_connected(int player);
const char* pad_player_name(int player);   // its name (SDL), "Xbox controller" (XInput), or NULL
// How a pad's buttons are labelled (SDL tells the pad's kind; XInput pads are Xbox pads).
enum { PAD_STYLE_XBOX, PAD_STYLE_PS3, PAD_STYLE_PS4, PAD_STYLE_PS5, PAD_STYLE_NINTENDO };
int  pad_player_style(int player);         // that player's pad, else as pad_menu_style()
int  pad_menu_style(void);                 // the pad used last, else player 1's, else Xbox
const char* pad_src_label(int src, int style);   // "A", "LB"; "L1", PAD_LABEL_CROSS; "ZL"...
const char* pad_label_for(const char* xbox_name);  // "A" -> as printed on the pad used last
int  pad_menu_ok_src(void);                // SRC_A, or SRC_B on a Switch pad (its A is on the right)
int  pad_menu_back_src(void);              // SRC_B, or SRC_A on a Switch pad
uint32_t pad_held_all(void);              // SRC_* bits held on any connected pad
int  pad_stick_dir(void);                  // left stick on any pad: bit0 up, 1 down, 2 left, 3 right
// remappable actions: player * 16 + FB_*
const char* bind_pad_name(int action);     // the first controller button on it
int  bind_pad_count(int action);           // how many controller buttons it has
const char* bind_pad_at(int action, int i);
const char* bind_key_name(int action);
int  bind_toggle_pad(int action, int src); // 1 added, 0 taken off, -1 no room for another
void bind_clear_pad(int action);
int  bind_set_key(int action, int vk);     // 0 if that key can't be used
int  bind_stick(int index);                // index = player * 2 + (0 left, 1 right): 0 the arcade stick, 1 off
void bind_set_stick(int index, int v);
int  bind_scheme(int player);              // 0 Standard, 1 Neo Geo pad, 2 Custom
void bind_set_scheme(int player, int v);
void bind_defaults(void);
int  bind_deadzone_percent(void);
void bind_set_deadzone_percent(int p);
void bind_save(void);
const char* pad_src_name(int src);         // as printed on the pad used last
bool keys_bound_held(void);                // any key a player uses is held (for the after-menu block)
// The save state buttons, remappable too (Controls > Show: Save states). Action numbers SS_ACTION + SS_*; each has
// one key and, on the controller, a button on its own or held button + button (hold = SRC_NONE: on its own).
enum { SS_SAVE, SS_LOAD, SS_PREV, SS_NEXT, SS_UNDO, SS_PAGE, SS_COUNT };
enum { SS_ACTION = 48 };                   // (after the three players' 0-47)
int  bind_ss_key(int ss);                  // VK code, 0 none
void bind_ss_pad(int ss, int* hold, int* btn);
const char* bind_ss_text(int ss, int pad); // "VIEW + RB" / "F5" (for hints), "" if nothing
int  bind_set_ss_pad(int ss, int hold, int btn);   // returns a warning bit set: 1 the game also uses btn, 2 the game uses hold
int  bind_ss_hold(void);                   // the hold button most save state buttons use: SRC_*
void bind_set_ss_hold(int src);            // every save state button that has a hold button gets this one

// ---- menu host (fe_menu_host.cpp) ----
void menu_host_init(void);
void menu_host_frame(float dt);            // once per displayed frame (also while paused)
int  menu_host_input_blocked(void);        // 1 while the game must not see controller input
void menu_host_apply(void);
int  menu_host_capturing(void);
void menu_host_cancel_capture(void);
extern int g_test_pulse;                   // frames left of a simulated operator Test-button press
extern bool g_no_save;                     // tests: don't write settings.ini / controls.ini

// ---- save states for the player (fe_slots.cpp) ----
enum { NUM_SLOTS = 8 };
void slots_init(void);
void slots_frame(void);                     // once per displayed frame: what the last save or load did
bool slots_picture_wanted(void);            // the presenter hands the next frame drawn to slots_take_picture
void slots_take_picture(const uint8_t* bgra, int pitch, int w, int h, float aspect);
int  slots_allowed(void);                   // not during online play
int  slots_selected(void);                  // the quick slot, 1-8
void slots_step(int dir);                   // the next or previous slot becomes the quick slot
void slots_quick_save(void);
void slots_quick_load(void);
void slots_undo(void);
int  slot_state(int n);                     // SAVEFILE_* (savefile.h)
const char* slot_when(int n);
int  slot_has_picture(int n);
void slot_save(int n);
void slot_load(int n);
void slot_delete(int n);
void fe_settings_changed(void);             // apply g_settings and save them (fe_menu_host.cpp)
void fe_hold_paused(void);                  // the menu's pause loop, until it closes or asks for a save or load
int  bind_game_control_of_key(int vk);     // the game control (FB_*) a key is on, for any player; -1 none
uint32_t pad_game_controls_held(uint32_t ignore);   // FB_* bits held on the players' pads, not counting `ignore` (SRC_* bits)
void gun_outputs_frame(bool paused);       // once per displayed frame: light-gun outputs (fe_gun_outputs.cpp)
