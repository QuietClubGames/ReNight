// Mice as the cabinet's guns.
//
// "One player" (settings: mice = 0): the Windows pointer is player 1's gun, wherever it is over the picture;
// any mouse moves it. "One per player" (mice = 1): every mouse is read on its own through Raw Input, and the
// first click of each one makes it the next free player's gun (player 1, 2, 3 in order of first click).
// A mouse that reports movements (an ordinary mouse, a touchpad) moves its sight by its own counts, at
// settings.mouse_speed percent of one window pixel per count; one that reports positions (most PC light
// guns and pen tablets) points where it points. While players own mice the Windows pointer is kept inside the
// window so that clicks don't land on other programs.
//
// Buttons: as set in the menu (Controls > Show: Mouse buttons; settings mouse_fire ... mouse_start). By default
// left fire, right pump, middle bomb (left and right swapped with Windows' left-handed setting), the side
// buttons back = insert coin and forward = Start.
#include "fe_internal.h"
#include "frontend.h"
#include "settings.h"
#include "../hw.h"
#include <cstdio>
#include <cstring>

void ui_toast(const char* text);

namespace {

struct Dev {
    HANDLE h = nullptr;
    long dx = 0, dy = 0;           // relative counts since the last frame
    bool absolute = false, virt = false;
    long ax = 0, ay = 0;           // last absolute position (0..65535)
    bool have_abs = false, abs_new = false;
    uint8_t down = 0;              // buttons held: 1 left, 2 right, 4 middle, 8 back, 16 forward
    uint8_t pressed = 0;           // pressed since the last frame (a quick click still counts)
    int player = -1;
};
constexpr int MAX_DEV = 8;
Dev g_dev[MAX_DEV];
int g_ndev = 0;
bool g_registered = false;
bool g_clipped = false;
bool g_wait_release = false;   // after the menu: buttons still held from clicking in it don't count
float g_last_x = -9, g_last_y = -9;

Dev* dev_for(HANDLE h) {
    for (int i = 0; i < g_ndev; i++) if (g_dev[i].h == h) return &g_dev[i];
    if (g_ndev >= MAX_DEV) return nullptr;
    g_dev[g_ndev] = Dev{};
    g_dev[g_ndev].h = h;
    return &g_dev[g_ndev++];
}

void release_clip() {
    if (g_clipped) { ClipCursor(nullptr); g_clipped = false; }
}

int owner_count() {
    int n = 0;
    for (int i = 0; i < g_ndev; i++) if (g_dev[i].player >= 0) n++;
    return n;
}

uint8_t swap_lr(uint8_t b) {
    if (!GetSystemMetrics(SM_SWAPBUTTON)) return b;
    return (uint8_t)((b & ~3u) | ((b & 1) << 1) | ((b & 2) >> 1));
}

// The physical button a setting names (0 left ... 4 forward), as a bit of Dev::down; 0 for "none".
uint8_t btn_mask(int setting) { return setting >= 0 && setting < 5 ? (uint8_t)(1u << setting) : 0; }

void fill(FeGun& g, uint8_t b) {
    g.btn[0] = (b & btn_mask(g_settings.mouse_fire)) != 0;
    g.btn[1] = (b & btn_mask(g_settings.mouse_reload)) != 0;
    g.btn[2] = (b & btn_mask(g_settings.mouse_bomb)) != 0;
    g.coin = (b & btn_mask(g_settings.mouse_coin)) != 0;
    g.start = (b & btn_mask(g_settings.mouse_start)) != 0;
}

} // namespace

void mice_register(HWND wnd) {
    RAWINPUTDEVICE r = {};
    r.usUsagePage = 0x01;          // generic desktop
    r.usUsage = 0x02;              // mouse
    r.dwFlags = 0;                 // only while the window is in front
    r.hwndTarget = wnd;
    g_registered = RegisterRawInputDevices(&r, 1, sizeof r) != FALSE;
    if (!g_registered) fe_log("[input] Raw Input for mice not available: one mouse only");
}

void mice_wm_input(LPARAM l) {
    UINT size = 0;
    GetRawInputData((HRAWINPUT)l, RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER));
    alignas(8) BYTE buf[256];
    if (size == 0 || size > sizeof buf) return;
    if (GetRawInputData((HRAWINPUT)l, RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) != size) return;
    const RAWINPUT* ri = (const RAWINPUT*)buf;
    if (ri->header.dwType != RIM_TYPEMOUSE) return;   // (no device = made up by software, e.g. some light gun tools: one more device)
    Dev* d = dev_for(ri->header.hDevice);
    if (!d) return;
    const RAWMOUSE& m = ri->data.mouse;
    if (m.usFlags & MOUSE_MOVE_ABSOLUTE) {
        d->absolute = true;
        d->virt = (m.usFlags & MOUSE_VIRTUAL_DESKTOP) != 0;
        d->ax = m.lLastX; d->ay = m.lLastY;
        d->have_abs = d->abs_new = true;
    } else {
        d->dx += m.lLastX;
        d->dy += m.lLastY;
    }
    const USHORT f = m.usButtonFlags;
    static const USHORT dn[5] = {RI_MOUSE_BUTTON_1_DOWN, RI_MOUSE_BUTTON_2_DOWN, RI_MOUSE_BUTTON_3_DOWN, RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_5_DOWN};
    static const USHORT up[5] = {RI_MOUSE_BUTTON_1_UP, RI_MOUSE_BUTTON_2_UP, RI_MOUSE_BUTTON_3_UP, RI_MOUSE_BUTTON_4_UP, RI_MOUSE_BUTTON_5_UP};
    for (int i = 0; i < 5; i++) {
        if (f & dn[i]) { d->down |= (uint8_t)(1u << i); d->pressed |= (uint8_t)(1u << i); }
        if (f & up[i]) d->down &= (uint8_t)~(1u << i);
    }
}

// Window focus lost: nothing stays held.
void mice_focus_lost(void) {
    for (int i = 0; i < g_ndev; i++) { g_dev[i].down = g_dev[i].pressed = 0; g_dev[i].dx = g_dev[i].dy = 0; }
    release_clip();
}

void mice_reassign(void) {
    for (int i = 0; i < g_ndev; i++) g_dev[i].player = -1;
}

int mice_owned_by(int player) {
    for (int i = 0; i < g_ndev; i++) if (g_dev[i].player == player) return 1;
    return 0;
}

// Tests (window runs): RENIGHT_TEST_MICE="F:D:dx,dy,buttons;..." on displayed frame F, mouse D (0-7, made up)
// moves by dx,dy counts with those buttons held (bits as in Dev::down), as if Raw Input had reported it.
static void test_mice(void) {
    static const char* spec = getenv("RENIGHT_TEST_MICE");
    if (!spec) return;
    const unsigned frame = hw_frame_number();
    for (const char* p = spec; *p;) {
        unsigned f = 0, dv = 0;
        int dx = 0, dy = 0, b = 0;
        if (sscanf(p, "%u:%u:%d,%d,%d", &f, &dv, &dx, &dy, &b) == 5 && f == frame && dv < MAX_DEV) {
            Dev* d = dev_for((HANDLE)(uintptr_t)(0x7E570 + dv));
            if (d) {
                d->dx += dx; d->dy += dy;
                d->pressed |= (uint8_t)(b & ~d->down);
                d->down = (uint8_t)b;
            }
        }
        const char* c = strchr(p, ';');
        if (!c) break;
        p = c + 1;
    }
}

static void mice_read_guns(FeGun g[3]) {
    if (!fe_window_active()) return;
    test_mice();
    const bool blocked = menu_host_input_blocked() || !video_focused();
    if (menu_host_input_blocked()) g_wait_release = true;
    if (blocked) {
        for (int i = 0; i < g_ndev; i++) { g_dev[i].pressed = 0; g_dev[i].dx = g_dev[i].dy = 0; g_dev[i].abs_new = false; }
        release_clip();
        return;
    }

    if (g_settings.mice == 0 || !g_registered) {
        // One player: the Windows pointer.
        for (int i = 0; i < g_ndev; i++) { g_dev[i].pressed = 0; g_dev[i].dx = g_dev[i].dy = 0; }
        release_clip();
        float x, y;
        if (!video_cursor_on_picture(&x, &y)) return;
        uint8_t b = 0;
        if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) b |= 1;
        if (GetAsyncKeyState(VK_RBUTTON) & 0x8000) b |= 2;
        if (GetAsyncKeyState(VK_MBUTTON) & 0x8000) b |= 4;
        if (GetAsyncKeyState(VK_XBUTTON1) & 0x8000) b |= 8;
        if (GetAsyncKeyState(VK_XBUTTON2) & 0x8000) b |= 16;
        if (g_wait_release) { if (b) b = 0; else g_wait_release = false; }
        FeGun& G = g[0];
        G.active = true;
        G.has_pos = x != g_last_x || y != g_last_y || (b & 7);
        G.x = x; G.y = y;
        g_last_x = x; g_last_y = y;
        fill(G, swap_lr(b));      // GetAsyncKeyState reports physical buttons
        return;
    }

    // One per player.
    static const bool testing = getenv("RENIGHT_TEST_MICE") != nullptr;   // tests: leave the real pointer alone
    if (owner_count() > 0 && !testing) {
        RECT cr;
        if (video_client_screen_rect(&cr)) { ClipCursor(&cr); g_clipped = true; }
    } else {
        release_clip();
    }
    int pw = 0, ph = 0;
    video_picture_size(&pw, &ph);
    const float speed = (float)g_settings.mouse_speed / 100.0f;
    if (g_wait_release) {
        bool any = false;
        for (int i = 0; i < g_ndev; i++) { any |= g_dev[i].down != 0; g_dev[i].pressed = 0; }
        if (!any) g_wait_release = false;
    }
    for (int i = 0; i < g_ndev; i++) {
        Dev& d = g_dev[i];
        const uint8_t b = g_wait_release ? 0 : swap_lr((uint8_t)(d.down | d.pressed));
        d.pressed = 0;
        const long dx = d.dx, dy = d.dy;
        d.dx = d.dy = 0;
        if (d.player < 0) {
            if (b & (btn_mask(g_settings.mouse_fire) ? btn_mask(g_settings.mouse_fire) : 1)) {   // first fire click: the next free player
                for (int p = 0; p < 3; p++)
                    if (!mice_owned_by(p)) {
                        d.player = p;
                        char msg[64];
                        snprintf(msg, sizeof msg, "Mouse %d is player %d's gun", owner_count(), p + 1);
                        ui_toast(msg);
                        fe_log("[input] %s (%s)", msg, d.absolute ? "points" : "moves");
                        break;
                    }
            }
            continue;                                  // the joining click itself doesn't fire
        }
        FeGun& G = g[d.player];
        G.active = true;
        if (d.absolute && d.have_abs) {
            // 0..65535 over the main screen, or over the whole desktop when it spans several.
            int sx0 = 0, sy0 = 0, sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
            if (d.virt) {
                sx0 = GetSystemMetrics(SM_XVIRTUALSCREEN); sy0 = GetSystemMetrics(SM_YVIRTUALSCREEN);
                sw = GetSystemMetrics(SM_CXVIRTUALSCREEN); sh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
            }
            const int sx = sx0 + (int)((long long)d.ax * sw / 65536), sy = sy0 + (int)((long long)d.ay * sh / 65536);
            float x, y;
            G.pointing = true;
            if (video_screen_to_picture(sx, sy, &x, &y) && (d.abs_new || (b & 7))) {
                G.has_pos = true; G.x = x; G.y = y;
            }
            d.abs_new = false;
        } else if (pw > 0 && ph > 0) {
            G.dx = (float)dx * speed / (float)pw;
            G.dy = (float)dy * speed / (float)ph;
        }
        fill(G, b);
    }
}

void fe_read_guns(FeGun g[3]) {
    for (int i = 0; i < 3; i++) g[i] = FeGun{};
    mice_read_guns(g);
    // then the mounted guns (fe_mounted.cpp), whose position wins over a mouse's (also in test runs without a window;
    // tests with made-up guns, RENIGHT_TEST_JOY, run in a hidden window that never has the focus)
    static const bool testing = getenv("RENIGHT_TEST_JOY") != nullptr;
    const bool blocked = fe_window_active() && (menu_host_input_blocked() || (!video_focused() && !testing));
    mounted_read_guns(g, blocked);
}
