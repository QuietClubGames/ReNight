// Mounted guns (Controls > Show: Mounted guns; settings gun_type, mount_* for each player).
//
// From ReBusters 2nd (0.1.12 and 0.1.13, its GitHub issue 7); ReNight's own: the buttons are Evil Night's trigger,
// reload and tilt / pump, and the shots and ammo for a Global VR gun come from ReNight's fe_gun_outputs.cpp.
//
// The arcade cabinet's guns are mounted on it and report where they point through two potentiometers, one for
// left / right and one for up / down: the game reads the two positions directly. On a PC such a gun is wired to
// an encoder board (Ultimarc, an Arduino Pro Micro, a modified "zero delay" pad board...) that Windows sees as a
// joystick, the gun's two potentiometers as two of its axes. With Gun type "Mounted gun" a player's sight sits
// where those two axes say, every frame, like the cabinet; that player's mouse, keys and sticks still work but
// the gun's position wins.
//
// - Mounted device: which joystick (SDL's order, "Mounted gun 1" the first). Several players can use one device
//   when an encoder carries two or three guns (Axes: 1 and 2, 3 and 4...), each with its own buttons.
// - Reverse X / Reverse Y: for guns wired the other way round.
// - Calibrate: aim at the picture's top-left corner and pull the trigger, then at the bottom-right corner. Without
//   it the whole of each axis is the whole picture, which suits guns already calibrated in Windows' own game
//   controller settings (joy.cpl) when SDL reads the device through DirectInput.
// - Buttons: trigger, reload, tilt / pump (players 1 and 3's pistol tilt, player 2's shotgun pump), coin and Start,
//   each one of the device's buttons 1-32 or none. Shooting off the screen reloads too, as on the cabinet: a gun
//   aimed past the picture's edge (or past a calibrated corner) sits on the edge, which the game counts as off it.
// A device made a mounted gun is not also one of the players' controllers (fe_input.cpp).
//
// Tests: RENIGHT_TEST_JOY (fe_input.cpp) makes up joystick readings.
#include "fe_internal.h"
#include "frontend.h"
#include "settings.h"
#include "ui.h"
#include "../hw.h"
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

void ui_toast_for(const char* msg, float seconds);
void ui_toast_clear(void);

namespace {

// calibration, one player at a time: 1 waiting for the top-left corner, 2 for the bottom-right
struct Cal { int step = 0; bool started = false, wait_release = true; int x0 = 0, y0 = 0; };
Cal g_cal[3];

bool held(uint32_t b, int button) { return button >= 0 && button < 32 && ((b >> button) & 1); }

bool calibrated(int p) {
    const int* c = g_settings.mount_cal[p];
    return c[2] - c[0] > 1000 || c[0] - c[2] > 1000 ? (c[3] - c[1] > 1000 || c[1] - c[3] > 1000) : false;
}

bool is_global_vr(int index) {
    uint16_t v = 0, d = 0;
    joy_ids(index, &v, &d);
    return v == 0x04B4 && d == 0x6870;
}

// (Global VR Analog Guns: trigger button 1, reload 2, tilt / pump 3, which are the defaults anyway; ReBusters 2nd
// sets them when the gun is chosen because its own defaults differ.)

// Steady aim: a move smaller than this (of the whole picture) is ignored; the edges are always reached
const float k_steady[4] = {0.0f, 0.004f, 0.010f, 0.020f};
float g_held[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
float steady(int p, int axis, float v) {
    float& h = g_held[p][axis];
    const int s = g_settings.mount_steady[p];
    const float t = k_steady[s >= 0 && s < 4 ? s : 0];
    if (h < 0 || v <= 0.0f || v >= 1.0f || v - h > t || h - v > t) h = v;
    return h;
}

void prompt(int p, const char* where) {
    char m[96];
    snprintf(m, sizeof m, "Player %d mounted gun: aim at the %s corner and pull the trigger", p + 1, where);
    ui_toast_clear();
    ui_toast_for(m, 60.0f);
}

}   // namespace

// Which joystick place is player p's mounted gun now: found by the device's Windows path when one is
// remembered, so the gun stays theirs when other devices come and go. -1: that gun is not plugged in (another
// device is never used in its place).
int mounted_index(int p) {
    if (p < 0 || p > 2) return -1;
    const char* want = g_settings.mount_path[p];
    if (!want[0]) return g_settings.mount_dev[p];
    for (int i = 0, n = joy_count(); i < n; i++) {
        const char* q = joy_path(i);
        if (q && !_stricmp(q, want)) return i;
    }
    return -1;
}

// Menu: Mounted device. Remembers the device itself.
void mounted_choose_device(int p, int index) {
    if (p < 0 || p > 2 || index < 0 || index > 7) return;
    g_settings.mount_dev[p] = index;
    settings_set_mount_path(&g_settings, p, joy_path(index) ? joy_path(index) : "");
}
int mounted_is_global_vr(int p) { const int i = mounted_index(p); return i >= 0 && is_global_vr(i); }

// The gun's reading after Reverse X / Y, 0-65535; false: the device or its axes are not there.
bool mounted_reading(int p, int raw[2], uint32_t* buttons) {
    if (p < 0 || p > 2) return false;
    const int index = mounted_index(p);
    if (index < 0 || !joy_read(index, g_settings.mount_axes[p], raw, buttons)) return false;
    // a player set up before devices were remembered: from now on this device is theirs (saved with the settings)
    if (!g_settings.mount_path[p][0] && g_settings.gun_type[p] == 1 && joy_path(index)) {
        settings_set_mount_path(&g_settings, p, joy_path(index));
        fe_log("[input] player %d's mounted gun is %s", p + 1, g_settings.mount_path[p]);
    }
    if (g_settings.mount_flip_x[p]) raw[0] = 65535 - raw[0];
    if (g_settings.mount_flip_y[p]) raw[1] = 65535 - raw[1];
    return true;
}

// Where on the picture (0..1) a reading points.
static void to_picture(int p, const int raw[2], float* x, float* y) {
    const int* c = g_settings.mount_cal[p];
    if (calibrated(p)) {
        *x = (float)(raw[0] - c[0]) / (float)(c[2] - c[0]);
        *y = (float)(raw[1] - c[1]) / (float)(c[3] - c[1]);
    } else {
        *x = (float)raw[0] / 65535.0f;
        *y = (float)raw[1] / 65535.0f;
    }
    *x = *x < 0 ? 0 : *x > 1 ? 1 : *x;
    *y = *y < 0 ? 0 : *y > 1 ? 1 : *y;
}

bool mounted_uses_joystick(int index) {
    for (int p = 0; p < 3; p++)
        if (g_settings.gun_type[p] == 1 && mounted_index(p) == index) return true;
    return false;
}

int mounted_is_calibrated(int p) { return p >= 0 && p < 3 && calibrated(p); }
int mounted_calibrating(int p) { return p >= 0 && p < 3 && g_cal[p].step != 0; }

// Menu: Calibrate. The menu closes and the corners are asked for over the game.
void mounted_calibrate(int p) {
    if (p < 0 || p > 2) return;
    for (auto& c : g_cal) c = Cal{};
    g_cal[p].step = 1;
    ui_key(UI_CLOSE, UI_DEV_KEYBOARD);
}

void mounted_clear_calibration(int p) {
    if (p < 0 || p > 2) return;
    memset(g_settings.mount_cal[p], 0, sizeof g_settings.mount_cal[p]);
    fe_settings_changed();
}

void mounted_read_guns(FeGun g[3], bool blocked) {
    // Tests: RENIGHT_TEST_CALIBRATE=N starts calibrating player N's mounted gun (as the menu's Calibrate does)
    static bool test_cal = false;
    if (!test_cal) {
        test_cal = true;
        if (const char* e = getenv("RENIGHT_TEST_CALIBRATE")) { for (auto& c : g_cal) c = Cal{}; g_cal[(atoi(e) + 2) % 3].step = 1; }
    }
    for (int p = 0; p < 3; p++) {
        Cal& c = g_cal[p];
        if (g_settings.gun_type[p] != 1) { c = Cal{}; continue; }
        int raw[2];
        uint32_t b = 0;
        const bool ok = mounted_reading(p, raw, &b);
        if (c.step) {
            if (blocked) {
                if (c.started) { c = Cal{}; ui_toast_clear(); ui_toast_for("Calibration stopped", 3.0f); }
                continue;                              // (until the menu has closed)
            }
            if (!ok) { c = Cal{}; ui_toast_clear(); ui_toast_for("Calibration stopped: the mounted gun is not connected", 4.0f); continue; }
            if (!c.started) { c.started = true; prompt(p, "top-left"); }
            // the trigger, or any button when no trigger is set
            const bool down = g_settings.mount_fire[p] < 32 ? held(b, g_settings.mount_fire[p]) : b != 0;
            if (c.wait_release) { if (!down) c.wait_release = false; continue; }
            if (!down) continue;
            c.wait_release = true;
            if (c.step == 1) {
                c.x0 = raw[0]; c.y0 = raw[1]; c.step = 2;
                prompt(p, "bottom-right");
                continue;
            }
            const int dx = raw[0] - c.x0, dy = raw[1] - c.y0;
            char m[96];
            ui_toast_clear();
            if ((dx > -1000 && dx < 1000) || (dy > -1000 && dy < 1000)) {
                ui_toast_for("The two corners were too close together: calibrate again", 5.0f);
            } else {
                int* cal = g_settings.mount_cal[p];
                cal[0] = c.x0; cal[1] = c.y0; cal[2] = raw[0]; cal[3] = raw[1];
                fe_settings_changed();
                snprintf(m, sizeof m, "Player %d mounted gun calibrated", p + 1);
                ui_toast_for(m, 3.0f);
                fe_log("[input] player %d mounted gun calibrated: %d,%d to %d,%d", p + 1, cal[0], cal[1], cal[2], cal[3]);
            }
            c = Cal{};
            continue;                                   // (the closing pull doesn't fire)
        }
        if (blocked || !ok) continue;
        FeGun& G = g[p];
        G.active = true;
        G.has_pos = true;
        to_picture(p, raw, &G.x, &G.y);
        G.x = steady(p, 0, G.x);
        G.y = steady(p, 1, G.y);
        G.dx = G.dy = 0;
        G.btn[0] |= held(b, g_settings.mount_fire[p]);
        G.btn[1] |= held(b, g_settings.mount_reload[p]);
        G.btn[2] |= held(b, g_settings.mount_tilt[p]);
        G.coin |= held(b, g_settings.mount_coin[p]);
        G.start |= held(b, g_settings.mount_start[p]);
        // tests (RENIGHT_TEST_JOY): each change of a player's sight or buttons goes to the log
        static const bool log_test = getenv("RENIGHT_TEST_JOY") != nullptr;
        static int last[3][3] = {{-1, -1, -1}, {-1, -1, -1}, {-1, -1, -1}};
        const int now[3] = {(int)(G.x * 640.0f), (int)(G.y * 240.0f), G.btn[0] | G.btn[1] << 1 | G.btn[2] << 2 | G.coin << 3 | G.start << 4};
        if (log_test && memcmp(now, last[p], sizeof now)) {
            fe_log("[mounted] frame %u player %d: sight %d,%d of 640x240, trigger %d reload %d tilt/pump %d coin %d start %d",
                   hw_frame_number(), p + 1, now[0], now[1], now[2] & 1, now[2] >> 1 & 1, now[2] >> 2 & 1, now[2] >> 3 & 1, now[2] >> 4 & 1);
            memcpy(last[p], now, sizeof now);
        }
    }
}

// ---------------------------------------------------------------- Global VR gun feedback
// The Global VR Analog Gun has its own recoil and a two-digit ammo display, set by HID output reports of 9 bytes
// (report id first), as ReBusters 2nd found them in Brad-D's mounted-gun build (the YouTube short its GitHub issue 7
// points to; see ReBusters 2nd's NOTES.md):
//   recoil:  02 01 01 00 00 00 00 00 00   one per shot
//   ammo:    03 TT OO 00 00 00 00 00 00   tens and ones of the player's bullets or shells (pistols 6, the shotgun 4;
//                                         00 when not playing)
// Sent from a thread of its own, so a slow USB write never holds up a frame. Tests: with RENIGHT_TEST_GLOBALVR the
// reports are written to the log instead.
namespace {

typedef BOOLEAN(__stdcall* SetOutputReportFn)(HANDLE, PVOID, ULONG);
SetOutputReportFn g_set_report;

struct Job { std::string path; int kicks = 0; int ammo = -1; };
struct Gun { std::string path; HANDLE h = INVALID_HANDLE_VALUE; int sent_ammo = -1; ULONGLONG retry = 0; bool failed_logged = false; };
std::mutex g_mx;
std::condition_variable g_cv;
Job g_job[3];
bool g_work = false, g_started = false;
Gun g_gun[3];
int g_want_ammo[3] = {-1, -1, -1};      // (frame side: last ammo handed to the thread)
std::string g_want_path[3];

bool write_report(int p, Gun& g, const uint8_t r[9]) {
    if (g.path.rfind("test:", 0) == 0) {
        fe_log("[mounted] player %d gun %s: %02X %02X %02X %02X %02X %02X %02X %02X %02X", p + 1, g.path.c_str(),
               r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8]);
        return true;
    }
    if (g.h == INVALID_HANDLE_VALUE) {
        if (GetTickCount64() < g.retry || !g_set_report) return false;
        const int n = MultiByteToWideChar(CP_UTF8, 0, g.path.c_str(), -1, nullptr, 0);
        std::wstring w(n > 0 ? n : 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, g.path.c_str(), -1, &w[0], n);
        g.h = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (g.h == INVALID_HANDLE_VALUE) {
            if (!g.failed_logged) fe_log("[mounted] player %d's Global VR gun could not be opened for recoil and ammo (error %lu)", p + 1, GetLastError());
            g.failed_logged = true;
            g.retry = GetTickCount64() + 3000;
            return false;
        }
        fe_log("[mounted] player %d's Global VR gun: recoil and ammo display on", p + 1);
        g.failed_logged = false;
        g.sent_ammo = -1;
    }
    uint8_t buf[9];
    memcpy(buf, r, 9);
    if (g_set_report(g.h, buf, 9)) return true;
    if (!g.failed_logged) fe_log("[mounted] player %d's Global VR gun did not take a report (error %lu); trying again", p + 1, GetLastError());
    g.failed_logged = true;
    CloseHandle(g.h);
    g.h = INVALID_HANDLE_VALUE;
    g.retry = GetTickCount64() + 3000;
    return false;
}

void feedback_thread() {
    for (;;) {
        Job job[3];
        {
            std::unique_lock<std::mutex> lk(g_mx);
            g_cv.wait(lk, [] { return g_work; });
            g_work = false;
            for (int p = 0; p < 3; p++) { job[p] = g_job[p]; g_job[p].kicks = 0; }
        }
        for (int p = 0; p < 3; p++) {
            Gun& g = g_gun[p];
            if (job[p].path != g.path) {
                if (g.h != INVALID_HANDLE_VALUE) CloseHandle(g.h);
                g = Gun{};
                g.path = job[p].path;
            }
            if (g.path.empty()) continue;
            static const uint8_t kick[9] = {0x02, 0x01, 0x01, 0, 0, 0, 0, 0, 0};
            for (int k = 0; k < job[p].kicks && k < 4; k++) write_report(p, g, kick);
            const int a = job[p].ammo;
            if (a >= 0 && a != g.sent_ammo) {
                const uint8_t r[9] = {0x03, (uint8_t)(a / 10), (uint8_t)(a % 10), 0, 0, 0, 0, 0, 0};
                if (write_report(p, g, r)) g.sent_ammo = a;
            }
        }
    }
}

}   // namespace

// Every frame from the light-gun outputs (fe_gun_outputs.cpp): which players fired a shot this frame, and each
// player's ammo for the display (0-99; 0 when not playing). `allowed`: not online.
void mounted_feedback_frame(const bool shot[3], const int ammo[3], bool allowed) {
    bool any = false;
    for (int p = 0; p < 3; p++) {
        const int index = g_settings.gun_type[p] == 1 ? mounted_index(p) : -1;
        const char* path = index >= 0 && is_global_vr(index) ? joy_path(index) : nullptr;
        if (!path || !allowed) { if (!g_want_path[p].empty()) { g_want_path[p].clear(); any = true; } continue; }
        if (g_want_path[p] != path) { g_want_path[p] = path; g_want_ammo[p] = -1; any = true; }
        const bool kick = shot[p] && g_settings.mount_recoil[p];
        const int a = g_settings.mount_ammo_display[p] ? ammo[p] : 0;
        if (kick || a != g_want_ammo[p]) any = true;
        g_want_ammo[p] = a;
        if (kick) { std::lock_guard<std::mutex> lk(g_mx); g_job[p].kicks++; }
    }
    if (!any) return;
    if (!g_started) {
        g_started = true;
        if (HMODULE h = LoadLibraryA("hid.dll"))
            g_set_report = reinterpret_cast<SetOutputReportFn>(reinterpret_cast<void*>(GetProcAddress(h, "HidD_SetOutputReport")));
        std::thread(feedback_thread).detach();
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        for (int p = 0; p < 3; p++) { g_job[p].path = g_want_path[p]; g_job[p].ammo = g_want_ammo[p]; }
        g_work = true;
    }
    g_cv.notify_one();
}
