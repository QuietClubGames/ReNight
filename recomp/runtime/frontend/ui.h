// Overlay UI: the pause menu, toast notifications and the frame-rate counter.
// Platform independent: it lays everything out in a virtual space 1080 units tall (width follows the window)
// and draws through the small uip_* interface, implemented per platform (fe_ui_d3d11.cpp).
// Colours are 0xRRGGBBAA.
//
// Adapted from ReLayer (port/ui/ui.h), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder).
#pragma once
#include <stdint.h>

// CAT: the section list (italic), HUGE: the big PAUSE (italic), ICON: the sections' symbols
enum { UI_FONT_BODY, UI_FONT_VALUE, UI_FONT_SMALL, UI_FONT_HEAD, UI_FONT_TITLE, UI_FONT_CAT, UI_FONT_HUGE, UI_FONT_ICON,
       UI_FONT_COUNT };

// PlayStation face buttons, as the menu shows them (the font atlas has these symbols; menu.cpp colours them)
#define PAD_LABEL_CROSS    "\xE2\x9C\x95"     // U+2715
#define PAD_LABEL_CIRCLE   "\xE2\x97\x8B"     // U+25CB
#define PAD_LABEL_SQUARE   "\xE2\x96\xA1"     // U+25A1
#define PAD_LABEL_TRIANGLE "\xE2\x96\xB3"     // U+25B3

// ---- drawing, provided by the platform ----
// rounded rectangle with a vertical gradient, optional border; feather > 0 makes a soft shadow
void  uip_rect(float x, float y, float w, float h, float radius, uint32_t top, uint32_t bottom,
               float border, uint32_t border_col, float feather);
void  uip_text(float x, float y, int font, uint32_t col, const char* utf8);   // y = top of the line
float uip_text_w(int font, const char* utf8);
float uip_line_h(int font);
// a slanted rectangle (a parallelogram): its top edge is `skew` units to the right of its bottom edge; x, w are
// at its vertical middle. Same fill, border and soft edge as uip_rect (no rounded corners).
void  uip_skew(float x, float y, float w, float h, float skew, uint32_t top, uint32_t bottom, float border,
               uint32_t border_col, float feather);
// horizontal gradient rectangle (left -> right)
void  uip_rect_hgrad(float x, float y, float w, float h, float radius, uint32_t left, uint32_t right);
// menu art, drawn in the menu's strip: the game's logo (menu_logo.bmp, which Setup takes from the player's ROMs;
// or cut from the title picture menu_art.bmp), or a picture of the player's own (menu_art.png / .jpg)
int   uip_art_available(void);  // 0 none, 1 the player's own picture, 2 the logo
void  uip_art_next(void);     // show the next portrait (shuffled; called each time the menu opens)
void  uip_art(float x, float y, float w, float h, float radius, float alpha);
// the art's width / height
float uip_art_aspect(void);
// the art at height h from x, in two colours (its dark parts `dark`, its light parts `light`), fading out at its
// left end and its bottom, and cut off outside a slanted rectangle (as uip_skew: cx, cw at its vertical middle)
void  uip_art_toned(float x, float y, float h, float alpha, uint32_t dark, uint32_t light,
                    float cx, float cy, float cw, float ch, float cskew);
// The paused game, close up, through the screen filter as it is set: a slanted card (as uip_skew). The picture
// is made for the card's size, so it is ready from the frame after the card is first drawn.
void  uip_preview(float x, float y, float w, float h, float skew, float alpha);
// save state pictures: cell n holds slot n + 1's (BGR, at most THUMB_W x THUMB_H; NULL empties it), drawn into a
// rectangle as they are (the caller keeps the shape: uip_thumb_aspect_x1000 is width / height x 1000, 0 = none)
enum { THUMB_W = 256, THUMB_H = 144, THUMB_CELLS = 9, THUMB_ATLAS_W = THUMB_W * 3, THUMB_ATLAS_H = THUMB_H * 3 };
void  uip_thumb_set(int cell, const uint8_t* bgr, int w, int h);
int   uip_thumb_aspect_x1000(int cell);
void  uip_thumb(int cell, float x, float y, float w, float h, float radius, float alpha);

// ---- input ----
// UI_X / UI_Y: the controller's X and Y (on the SAVES page: save here, delete; keyboard F5 / S and Delete)
enum { UI_UP, UI_DOWN, UI_LEFT, UI_RIGHT, UI_OK, UI_BACK, UI_PREV_TAB, UI_NEXT_TAB, UI_CLOSE, UI_X, UI_Y };
enum { UI_DEV_KEYBOARD, UI_DEV_PAD };
// the menu's sections, in the order they are listed down the left
// (SYSTEM is the arcade's settings, the old GAME page; QUIT opens the box: back to the game, restart, quit)
enum { UI_PAGE_RESUME, UI_PAGE_SAVES, UI_PAGE_PICTURE, UI_PAGE_AUDIO, UI_PAGE_CONTROLS, UI_PAGE_SYSTEM, UI_PAGE_ONLINE,
       UI_PAGE_QUIT, UI_PAGE_COUNT };

// ---- services the menu needs from the platform ----
// Remappable actions: player * 10 + {0-3 stick up down left right, 4 5 the L and R buttons, 6 7 buttons 3 and 4,
// 8 start, 9 coin}.
struct UiHost {
    void        (*settings_changed)(void);          // apply g_settings and save them
    const char* (*controller_name)(int index);      // NULL when not connected
    const char* (*pad_binding_name)(int action);    // "X", "RB", "VIEW"...
    const char* (*key_binding_name)(int action);    // "Z", "Enter"...
    void        (*start_capture)(int action);       // remap: wait for the next key or button press
    int         (*capturing)(void);                 // action being captured, or -1
    void        (*reset_bindings)(void);
    int         (*get_deadzone)(void);              // percent
    void        (*set_deadzone)(int percent);
    void        (*operator_menu)(void);
    void        (*restart)(void);
    void        (*quit)(void);
    int         (*monitor_count)(void);
    const char* (*monitor_name)(int index);
    int         (*gpu_count)(void);
    const char* (*gpu_name)(int index);
    int         (*running_region)(void);            // the region the board booted with
    const char* (*save_memory_info)(void);          // where the arcade's save memory goes
    // online play (the Online page)
    int         (*online_active)(void);             // an online game is running
    const char* (*online_status)(void);             // "Not connected", or who you are, the ping, the rollbacks
    const char* (*local_address)(void);             // this PC's address on its network, and the port
    void        (*online_host)(void);               // restart as the host of an online game
    void        (*online_join)(void);               // restart and join the game at g_settings.online_address
    void        (*online_leave)(void);              // restart for ordinary play
    int         (*online_ping)(void);               // ms, or -1
    // controls: every controller button on an action; what a stick does in a fight (index = player * 2 +
    // 0 left / 1 right; 0 the arcade stick, 1 off); the controller scheme (0 Standard, 1 Neo Geo pad, 2 Custom)
    int         (*pad_binding_count)(int action);
    const char* (*pad_binding_at)(int action, int index);
    int         (*get_stick)(int index);
    void        (*set_stick)(int index, int v);
    int         (*get_scheme)(int player);
    void        (*set_scheme)(int player, int v);
    // controller buttons as printed on the pad in use: an Xbox name ("A", "LB", "MENU") -> "A" / PAD_LABEL_CROSS /
    // "B" (a Switch pad's bottom button)...; and 1 when that pad's lettered buttons have no colours (Switch)
    const char* (*pad_label)(const char* xbox_name);
    int         (*pad_plain_letters)(void);
    // save states (the SAVES page): slots 1-8
    int         (*slots_allowed)(void);             // 0 during online play
    int         (*slot_state)(int n);               // 0 empty, 1 can be loaded, 2 from another version, 3 damaged
    const char* (*slot_when)(int n);                // the date and time it was saved
    int         (*slot_selected)(void);             // the quick slot (F5 / F8, Back + RB / LB)
    void        (*slot_select)(int n);
    void        (*slot_save)(int n);
    void        (*slot_load)(int n);
    void        (*slot_delete)(int n);
    // the save state buttons (remappable actions 48-53: quick save, quick load, slot back, slot on, undo, SAVES page)
    const char* (*save_key_text)(int ss, int pad);  // "VIEW + RB" or "F5", "" if none
    int         (*get_ss_hold)(void);               // the hold button: a controller button number (6 Back, 5 Start, 7 LS, 8 RS)
    void        (*set_ss_hold)(int src);
    // Sound output: the PC's playback devices (g_settings.audio_device holds the chosen one's name)
    int         (*audio_device_count)(void);
    const char* (*audio_device_name)(int index);
};

void ui_init(const UiHost* host);
void ui_menu_toggle(int device);
void ui_menu_set_page(int page);
int  ui_menu_visible(void);      // drawn (including the closing animation)
int  ui_menu_wants_pause(void);  // the game should stay paused
void ui_key(int key, int device);
// The two-step menu (Menu style): 1 = working the page, 0 = choosing a section (ui_menu_set_page opens inside).
void ui_menu_set_focus(int inside);
void ui_menu_peek(int held);    // every frame: is the Peek button (Y, P, the middle mouse button) held?
void ui_menu_test_peek(void);   // (tests) hold Peek
void ui_menu_test_row(const char* label);   // (tests) choose the row with this label on the open page
// The mouse over the menu (Menu mouse), in the menu's own coordinates (1080 units tall, as ui_draw): pointing at a
// row chooses it; a click goes into a section, changes a value or does an action; right click goes back; the wheel
// moves up and down.
enum { UI_MOUSE_MOVE, UI_MOUSE_LEFT, UI_MOUSE_RIGHT, UI_MOUSE_WHEEL_UP, UI_MOUSE_WHEEL_DOWN };
void ui_mouse(int event, float x, float y);
int  ui_menu_mouse_on(void);      // the menu is open and Menu mouse is on: mouse events are wanted
int  ui_menu_pointer_shown(void); // ... and the pointer should be on show (it hides when the controller is used)
void ui_toast(const char* msg);
void ui_toast_for(const char* msg, float seconds);   // a notice that stays longer (the start-up hint)
// A save state notice: the slot's picture (cell, see uip_thumb_set; -1 none) with two lines beside it.
void ui_slot_popup(int cell, const char* title, const char* line);
// A line of text being typed in the menu (the address on the Online page). While ui_text_editing(), the
// platform sends characters here instead of menu keys: printable ASCII, 8 = backspace, 13 = accept, 27 = cancel.
int  ui_text_editing(void);
void ui_text_input(int ch);
// A message box over everything (online play: waiting for the other player, the game has ended...). The body
// may have several lines. key / label: the hint at the bottom ("Esc", "Cancel"). title = NULL takes it away.
void ui_dialog(const char* title, const char* body, const char* key, const char* label);
// A small notice at the top of the picture until it is set to NULL ("Waiting for the other player").
void ui_notice(const char* text);
void ui_update(float dt);
void ui_draw(float vw, float vh, float fps);
float ui_backdrop(void);         // 0..1: how much to darken and blur the game behind the menu
