// Win32 window: shows the arcade picture through Direct3D 11 (fe_d3d11.cpp), or GDI as a fallback; window /
// borderless / exclusive full screen; frame pacing (the arcade's 59.94 Hz, or vsync); the pause loop that
// keeps the menu running while emulated time stands still; the --menu-test screenshot option.
//
// Adapted from ReLayer (port/pc/video_win32.c and parts of main.c), Copyright (c) 2026 The ReLayer project,
// MIT License (see LICENSE-ReLayer.txt in this folder).
#include "../product.h"
#include "fe_internal.h"
#include "frontend.h"
#include "settings.h"
#include "ui.h"
#include "../hw.h"
#include "../netplay.h"
#include "../audio_out.h"
#include "../savefile.h"
#include <mmsystem.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static HWND g_wnd;
static bool g_closing;
static bool g_bg_paused;     // Pause in the background: holding the game while another window is in front
static int g_hz, g_use_d3d;
static uint32_t g_shown;            // frames shown (the menu keeps showing frames while the game is paused)
static int g_gpu_in_use;           // the Graphics card setting Direct3D was started with
static FeOptions g_opt;
static LARGE_INTEGER g_freq;
static std::atomic<uint64_t> g_activity;
static std::atomic<bool> g_in_sizemove;
int g_aspect_mode;
int g_gun_border;
float g_ui_fps = (float)ARCADE_HZ;
bool g_no_save;

// ---------------------------------------------------------------- small helpers
void rt_log(const char* fmt, ...);   // ReNight's log (renight.log)
void fe_log(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    rt_log("%s%s\n", buf[0] == '[' ? "" : "[frontend] ", buf);
}

std::string fe_path(const char* name) {
    static std::string dir;
    if (dir.empty()) {
        char exe[MAX_PATH];
        DWORD n = GetModuleFileNameA(nullptr, exe, sizeof exe);
        while (n > 0 && exe[n - 1] != '\\' && exe[n - 1] != '/') n--;
        dir.assign(exe, n);
    }
    return dir + name;
}

uint64_t fe_activity(void) {
    // while the menu is open or the window is being moved, the game is meant to stand still
    if (g_in_sizemove || ui_menu_wants_pause() || g_bg_paused) return GetTickCount64();
    return g_activity;
}

bool fe_window_active(void) { return g_wnd != nullptr; }
bool video_focused(void) { return g_wnd && GetForegroundWindow() == g_wnd; }

static int display_hz() {
    DEVMODEA dm = {};
    dm.dmSize = sizeof dm;
    return EnumDisplaySettingsA(nullptr, ENUM_CURRENT_SETTINGS, &dm) ? (int)dm.dmDisplayFrequency : 0;
}

// ---------------------------------------------------------------- performance lines in the log
// (From ReFury, 2026-12-03, after a Steam Deck report of a slow Enhanced mode: NOTES.md, "Slow Enhanced mode".)
// Once at start, what the game runs on; then every 10 seconds of play one line: the speed, frames that came
// late, and where each frame's time went (the game itself on the processor; drawing, including Present; the
// graphics card's own time in Enhanced mode) with the picture settings in use. So a player's log tells whether
// a slow PC is short of processor or of graphics card. (The pause menu stops the count.)
static struct {
    int frames, late;
    double game, game_max, draw, draw_max, gpu, gpu_max;
    int gpu_n, hd_w, hd_h, hd_samples, hd_frames;
    LARGE_INTEGER start, last_in, last_out;
} g_perf;

void fe_perf_note_hd(int w, int h, int samples, float gpu_ms) {
    g_perf.hd_w = w; g_perf.hd_h = h; g_perf.hd_samples = samples; g_perf.hd_frames++;
    if (gpu_ms >= 0) { g_perf.gpu += gpu_ms; g_perf.gpu_max = std::max(g_perf.gpu_max, (double)gpu_ms); g_perf.gpu_n++; }
}

static double perf_ms(const LARGE_INTEGER& a, const LARGE_INTEGER& b) {
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
}

// Windows, or Proton / Wine (as on the Steam Deck), and the processor.
static void perf_log_system() {
    typedef const char* (*WineVer)(void);
    const HMODULE nt = GetModuleHandleA("ntdll.dll");
    const WineVer wine = nt ? (WineVer)(void*)GetProcAddress(nt, "wine_get_version") : nullptr;
    char cpu[128] = "unknown";
    DWORD size = sizeof cpu;
    const LONG err = RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                                  "ProcessorNameString", RRF_RT_REG_SZ, nullptr, cpu, &size);
    if (err != ERROR_SUCCESS) snprintf(cpu, sizeof cpu, "unknown (%ld)", (long)err);
    const char* c = cpu;
    while (*c == ' ') c++;
    fe_log("system: %s, processor %s (%lu threads)", wine ? "Proton / Wine" : "Windows", c,
           (unsigned long)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS));
    if (wine) fe_log("system: Wine %s", wine());
}

static void perf_frame(const LARGE_INTEGER& in, const LARGE_INTEGER& before_draw, const LARGE_INTEGER& after_draw) {
    LARGE_INTEGER out;
    QueryPerformanceCounter(&out);
    if (ui_menu_wants_pause() || g_bg_paused || !g_opt.throttle) { memset(&g_perf, 0, sizeof g_perf); return; }
    if (!g_perf.start.QuadPart) {
        memset(&g_perf, 0, sizeof g_perf);
        g_perf.start = g_perf.last_in = in;
        g_perf.last_out = out;
        return;
    }
    g_perf.frames++;
    if (perf_ms(g_perf.last_in, in) > 25.0) g_perf.late++;   // shown for two refreshes or more
    const double game = perf_ms(g_perf.last_out, in), draw = perf_ms(before_draw, after_draw);
    g_perf.game += game; g_perf.game_max = std::max(g_perf.game_max, game);
    g_perf.draw += draw; g_perf.draw_max = std::max(g_perf.draw_max, draw);
    g_perf.last_in = in;
    g_perf.last_out = out;                    // the game's own time for the next frame starts here
    const double span = perf_ms(g_perf.start, in);
    if (span < 10000.0) return;
    char hd[220] = "Original graphics";
    if (g_perf.hd_frames * 2 > g_perf.frames) {
        static const char* const quality[] = {"Auto", "Performance", "Balanced", "High", "Ultra", "Extreme", "Low"};
        static const char* const filter[] = {"Sharp", "Smooth", "Scanlines", "CRT", "CRT (curved)"};
        static const char* const shape[] = {"4:3", "stretched", "whole-number 4:3", "widescreen"};
        const int q = g_settings.quality, f = g_settings.filter, a = g_settings.aspect;
        char gpu[80] = "graphics card time not known";
        if (g_perf.gpu_n) snprintf(gpu, sizeof gpu, "graphics card %.1f ms (max %.1f)", g_perf.gpu / g_perf.gpu_n, g_perf.gpu_max);
        snprintf(hd, sizeof hd, "%s; Enhanced %dx%d, %dx anti-aliasing, quality %s, filter %s, %s", gpu, g_perf.hd_w,
                 g_perf.hd_h, g_perf.hd_samples, q >= 0 && q < 7 ? quality[q] : "?", f >= 0 && f < 5 ? filter[f] : "?",
                 a >= 0 && a < 4 ? shape[a] : "?");
    }
    fe_log("[perf] %.1f fps, %d late; game %.1f ms (max %.1f), drawing %.1f ms (max %.1f); %s",
           g_perf.frames * 1000.0 / span, g_perf.late, g_perf.game / g_perf.frames, g_perf.game_max,
           g_perf.draw / g_perf.frames, g_perf.draw_max, hd);
    memset(&g_perf, 0, sizeof g_perf);
    g_perf.start = g_perf.last_in = in;
    g_perf.last_out = out;
}

// ---------------------------------------------------------------- settings / start-up
static std::string g_running_bios = "brom1.bin";

void fe_init(const FeOptions& opt) {
    g_opt = opt;
    // (RENIGHT_TEST_SAVE=1: a test run with simulated key presses that should write its settings files)
    g_no_save = (opt.no_save || opt.menu_test) && !getenv("RENIGHT_TEST_SAVE");
    settings_defaults(&g_settings);
    settings_load(&g_settings, fe_path("settings.ini").c_str());
    fe_controls_load();
}

int fe_override_setting(const char* kv) { return settings_set(&g_settings, kv); }

const char* fe_bios_file(void) { return settings_region_bios(g_settings.region); }
void fe_note_running_bios(const char* file) { g_running_bios = file ? file : "brom1.bin"; }
int fe_running_region(void) {
    for (int r = 0; r < REGION_COUNT; r++) if (g_running_bios == settings_region_bios(r)) return r;
    return -1;
}

int fe_gun_flash(void) { return g_settings.gun_flash; }
int fe_show_crosshairs(void) { return g_settings.show_crosshairs; }
int fe_cheats(void) { return (g_settings.cheat_lives ? 1 : 0) | (g_settings.cheat_ammo ? 2 : 0) | (g_settings.cheat_credits ? 4 : 0); }
int fe_seat(void) { return g_settings.seat; }

// (Sound in the background: Off makes it quiet while another window is in front)
int fe_volume(void) {
    if (g_settings.mute || (!g_settings.bg_sound && g_wnd && !video_focused())) return 0;
    return g_settings.volume;
}

// ---------------------------------------------------------------- monitors
#define MAX_MONS 8
static HMONITOR g_mons[MAX_MONS];
static char g_mon_names[MAX_MONS][64];
static int g_nmons;

static BOOL CALLBACK mon_cb(HMONITOR m, HDC, LPRECT r, LPARAM) {
    if (g_nmons < MAX_MONS) {
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoA(m, &mi);
        snprintf(g_mon_names[g_nmons], sizeof g_mon_names[0], "Display %d  %ld\xC3\x97%ld%s", g_nmons + 1,
                 r->right - r->left, r->bottom - r->top, (mi.dwFlags & MONITORINFOF_PRIMARY) ? "  (main)" : "");
        g_mons[g_nmons++] = m;
    }
    return TRUE;
}
static void list_monitors() { g_nmons = 0; EnumDisplayMonitors(nullptr, nullptr, mon_cb, 0); }
int video_monitor_count(void) { if (!g_nmons) list_monitors(); return g_nmons; }
const char* video_monitor_name(int i) { if (!g_nmons) list_monitors(); return i >= 0 && i < g_nmons ? g_mon_names[i] : "?"; }

// ---------------------------------------------------------------- display mode
static const int k_sizes[][2] = {{640, 480}, {960, 720}, {1280, 960}, {1440, 1080}, {1600, 1200}, {1920, 1440}};
static const int k_nsizes = (int)(sizeof k_sizes / sizeof k_sizes[0]);
// With the widescreen picture shape the window is 16:9 at the same height.
void video_window_size(int index, int* w, int* h) {
    if (index < 0 || index >= k_nsizes) index = 2;
    *w = k_sizes[index][0]; *h = k_sizes[index][1];
    if (g_settings.aspect == ASPECT_WIDE) *w = (*h * 16 / 9 + 1) & ~1;
}
static bool g_reclaim_exclusive;
static int g_mode = -1;              // DISPLAY_*
static bool g_fullscreen;
static RECT g_window_rect;
static bool g_have_window_rect;
static int g_pacing = PACING_ARCADE;

static void place_window(int w, int h, HMONITOR mon, bool keep_pos) {
    MONITORINFO mi = {sizeof mi};
    GetMonitorInfoA(mon, &mi);
    int aw = mi.rcWork.right - mi.rcWork.left, ah = mi.rcWork.bottom - mi.rcWork.top;
    RECT r = {0, 0, w, h};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    const int hw = ww, hh = wh;
    if (ww > aw || wh > ah) {               // too big for this monitor: shrink, keeping the shape
        float k = fminf((float)aw / (float)ww, (float)ah / (float)wh);
        ww = (int)((float)ww * k); wh = (int)((float)wh * k);
    }
    int x = mi.rcWork.left + (aw - ww) / 2, y = mi.rcWork.top + (ah - wh) / 2;
    if (keep_pos) { x = g_window_rect.left; y = g_window_rect.top; }
    if (g_opt.hidden) { SetWindowPos(g_wnd, HWND_NOTOPMOST, 0, 0, hw, hh, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER); return; }   // sized, never shown (tests)
    SetWindowLongA(g_wnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | WS_VISIBLE);
    SetWindowPos(g_wnd, HWND_NOTOPMOST, x, y, ww, wh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

void video_apply_display(int mode, int window_size, int monitor) {
    if (!g_wnd || g_opt.hidden) return;
    if (window_size < 0 || window_size >= k_nsizes) window_size = 2;
    if (!g_nmons) list_monitors();
    HMONITOR mon = (monitor >= 1 && monitor <= g_nmons) ? g_mons[monitor - 1] : MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST);
    if (g_mode == DISPLAY_EXCLUSIVE && mode != DISPLAY_EXCLUSIVE && g_use_d3d) d3d_set_exclusive(0, nullptr);
    if (mode == DISPLAY_WINDOW) {
        if (g_mode == DISPLAY_WINDOW) { GetWindowRect(g_wnd, &g_window_rect); g_have_window_rect = true; }
        int w, h;
        video_window_size(window_size, &w, &h);
        place_window(w, h, mon, g_mode == DISPLAY_WINDOW && g_have_window_rect && monitor == 0);
        g_fullscreen = false;
        fe_log("video: window %dx%d", w, h);
    } else {
        if (g_mode == DISPLAY_WINDOW) { GetWindowRect(g_wnd, &g_window_rect); g_have_window_rect = true; }
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoA(mon, &mi);
        SetWindowLongA(g_wnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(g_wnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        g_fullscreen = true;
        if (mode == DISPLAY_EXCLUSIVE) SetForegroundWindow(g_wnd);   // DXGI only grants exclusive mode to the focused window
        if (mode == DISPLAY_EXCLUSIVE && !(g_use_d3d && d3d_set_exclusive(1, mon))) {
            fe_log("video: exclusive full screen unavailable, using borderless");
            mode = DISPLAY_BORDERLESS;
        }
        fe_log("video: %s full screen %ldx%ld", mode == DISPLAY_EXCLUSIVE ? "exclusive" : "borderless",
               mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top);
    }
    g_mode = mode;
}

// Vsync only makes sense when the display runs at (a multiple of) ~60 Hz; otherwise the timer sets the pace.
void video_set_pacing(int pacing) {
    g_pacing = pacing;
    int interval = 0;
    if (pacing == PACING_VSYNC && g_opt.throttle)
        for (int k = 1; k <= 4; k++)
            if (g_hz >= 59 * k && g_hz <= 61 * k) interval = k;
    if (g_use_d3d) d3d_set_sync(interval);
    static int logged = -1;
    if (logged != interval) {
        fe_log("video: pacing %s", interval ? "by the display's vsync" : g_opt.throttle ? "to the arcade's 59.94 Hz" : "off (as fast as possible)");
        logged = interval;
    }
}

// ---------------------------------------------------------------- key queue (menu / hotkeys)
static int g_keyq[32];
static int g_keyq_n;
static void push_key(int vk) { if (g_keyq_n < 32) g_keyq[g_keyq_n++] = vk; }

// The mouse over the pause menu (Menu mouse): events in the menu's coordinates (ui.h), handed over with the keys.
struct MouseEv { int ev; float x, y; };
static MouseEv g_mouseq[32];
static int g_mouseq_n;
static void push_mouse(int ev, LPARAM l) {
    if (!ui_menu_mouse_on() || g_mouseq_n >= 32) return;       // only while the menu is open and Menu mouse is on
    RECT cr;
    GetClientRect(g_wnd, &cr);
    if (cr.bottom <= 0) return;
    const float k = 1080.0f / (float)cr.bottom;     // the menu is laid out 1080 units tall (ui_d3d_render)
    POINT pt = {(short)LOWORD(l), (short)HIWORD(l)};
    g_mouseq[g_mouseq_n++] = {ev, (float)pt.x * k, (float)pt.y * k};
}
bool video_pop_mouse(int* ev, float* x, float* y) {
    if (!g_mouseq_n) return false;
    *ev = g_mouseq[0].ev; *x = g_mouseq[0].x; *y = g_mouseq[0].y;
    memmove(g_mouseq, g_mouseq + 1, sizeof(MouseEv) * (size_t)(--g_mouseq_n));
    return true;
}
int video_pop_key(void) {
    if (!g_keyq_n) return 0;
    int vk = g_keyq[0];
    memmove(g_keyq, g_keyq + 1, sizeof(int) * (size_t)(--g_keyq_n));
    return vk;
}

// The pointer: shown over the open menu when Menu mouse is on (until the controller is used), hidden over the
// game (it draws its own gun sights). Asked again when that changes, so it doesn't wait for the mouse to move.
static bool pointer_wanted(void) { return ui_menu_pointer_shown() != 0; }
void video_pointer_refresh(void) {
    static int last = -1;
    const int want = pointer_wanted() ? 1 : 0;
    if (want == last || !g_wnd) return;
    last = want;
    POINT pt;
    RECT cr;
    if (GetCursorPos(&pt) && ScreenToClient(g_wnd, &pt) && GetClientRect(g_wnd, &cr) && PtInRect(&cr, pt))
        SendMessageA(g_wnd, WM_SETCURSOR, (WPARAM)g_wnd, MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
}

// A point on the screen as a position on the arcade's 4:3 picture: 0..1 across and down (outside that range
// over the black bars or the widescreen sides).
bool video_screen_to_picture(int sx, int sy, float* x, float* y) {
    if (!g_wnd) return false;
    POINT pt = {sx, sy};
    if (!ScreenToClient(g_wnd, &pt)) return false;
    RECT cr;
    GetClientRect(g_wnd, &cr);
    int px, py, pw, ph;
    picture_rect(cr.right, cr.bottom, &px, &py, &pw, &ph);
    if (pw <= 0 || ph <= 0) return false;
    *x = ((float)(pt.x - px) + 0.5f) / (float)pw;
    *y = ((float)(pt.y - py) + 0.5f) / (float)ph;
    if (g_blit_crt == 2) crt_warp(x, y);         // the curved CRT filter: where that point's picture comes from
    return true;
}

bool video_picture_size(int* w, int* h) {
    if (!g_wnd) return false;
    RECT cr;
    GetClientRect(g_wnd, &cr);
    int px, py;
    picture_rect(cr.right, cr.bottom, &px, &py, w, h);
    return *w > 0 && *h > 0;
}

bool video_client_screen_rect(RECT* r) {
    if (!g_wnd || !GetClientRect(g_wnd, r)) return false;
    POINT a = {r->left, r->top}, b = {r->right, r->bottom};
    ClientToScreen(g_wnd, &a);
    ClientToScreen(g_wnd, &b);
    *r = {a.x, a.y, b.x, b.y};
    return r->right > r->left && r->bottom > r->top;
}

// Where the mouse pointer is on the arcade's 4:3 picture: 0..1 across and down (outside that range over the
// black bars or the widescreen sides). False if it isn't over the window's client area.
bool video_cursor_on_picture(float* x, float* y) {
    if (!g_wnd) return false;
    POINT pt;
    if (!GetCursorPos(&pt) || !ScreenToClient(g_wnd, &pt)) return false;
    RECT cr;
    GetClientRect(g_wnd, &cr);
    if (pt.x < 0 || pt.y < 0 || pt.x >= cr.right || pt.y >= cr.bottom) return false;
    int px, py, pw, ph;
    picture_rect(cr.right, cr.bottom, &px, &py, &pw, &ph);
    if (pw <= 0 || ph <= 0) return false;
    *x = ((float)(pt.x - px) + 0.5f) / (float)pw;
    *y = ((float)(pt.y - py) + 0.5f) / (float)ph;
    if (g_blit_crt == 2) crt_warp(x, y);
    return true;
}

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    g_activity++;
    switch (m) {
    case WM_CLOSE: g_closing = true; return 0;
    case WM_INPUT: mice_wm_input(l); break;       // each mouse on its own (fe_mice.cpp); Windows still cleans up
    case WM_ACTIVATEAPP:
        if (!w) mice_focus_lost();
        // DXGI leaves exclusive full screen when another program takes focus; take the monitor back on return
        if (w && g_mode == DISPLAY_EXCLUSIVE) g_reclaim_exclusive = true;
        break;
    case WM_ENTERSIZEMOVE: g_in_sizemove = true; break;
    case WM_EXITSIZEMOVE: g_in_sizemove = false; break;
    case WM_KEYDOWN: push_key((int)w | ((l & (1 << 30)) ? KEY_REPEAT : 0)); return 0;
    case WM_MOUSEMOVE: push_mouse(UI_MOUSE_MOVE, l); break;
    case WM_LBUTTONDOWN: push_mouse(UI_MOUSE_LEFT, l); break;
    case WM_RBUTTONDOWN: push_mouse(UI_MOUSE_RIGHT, l); break;
    case WM_MOUSEWHEEL: {
        // (the wheel reports a screen position; one notch = 120)
        POINT pt = {(short)LOWORD(l), (short)HIWORD(l)};
        ScreenToClient(h, &pt);
        static int acc;
        acc += GET_WHEEL_DELTA_WPARAM(w);
        for (; acc >= 120; acc -= 120) push_mouse(UI_MOUSE_WHEEL_UP, MAKELPARAM(pt.x, pt.y));
        for (; acc <= -120; acc += 120) push_mouse(UI_MOUSE_WHEEL_DOWN, MAKELPARAM(pt.x, pt.y));
        return 0;
    }
    case WM_SYSKEYDOWN:
        if (w == VK_RETURN && (l & (1 << 29))) {            // Alt+Enter
            if (!(l & (1 << 30))) push_key(VK_F11);         // ignore key repeat
            return 0;
        }
        if (w == VK_F10 || w == VK_MENU) { push_key((int)w | ((l & (1 << 30)) ? KEY_REPEAT : 0)); return 0; }
        break;
    case WM_SYSCHAR:
        if (w == VK_RETURN) return 0;                        // no "ding" for Alt+Enter
        break;
    case WM_SYSCOMMAND:
        // Alt or Alt+Space would open the window's menu and stop the game reading keys: arcade cabinets' keyboard
        // encoders often send Alt as a game key (from ReLayer)
        if ((w & 0xFFF0) == SC_KEYMENU) return 0;
        break;
    case WM_SETCURSOR:
        // Hide the pointer over the game (the game draws its own gun sight), unless the menu is open with Menu
        // mouse on: then the mouse works the menu, in a window or full screen (until a controller is used).
        if (LOWORD(l) == HTCLIENT) {
            if (pointer_wanted()) { SetCursor(LoadCursor(nullptr, IDC_ARROW)); return TRUE; }
            SetCursor(nullptr);
            return TRUE;
        }
        break;
    }
    return DefWindowProcA(h, m, w, l);
}

void fe_window_open(void) {
    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleA(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "Bbust2Recomp";
    // The window's icon (title bar, taskbar, Alt+Tab): the exe's own icon, resource 1, which the installer makes
    // from the player's title screen (tools/install/build_from_rom.py, rom_art.py). Without it (a development
    // build has no resources) Windows shows its default.
    wc.hIcon = (HICON)LoadImageA(wc.hInstance, MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                 GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageA(wc.hInstance, MAKEINTRESOURCEA(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                   GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    RegisterClassExA(&wc);
    int ws = g_settings.window_size >= 0 && g_settings.window_size < k_nsizes ? g_settings.window_size : 2;
    int ww0, wh0;
    video_window_size(ws, &ww0, &wh0);
    RECT r = {0, 0, ww0, wh0};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_wnd = CreateWindowA("Bbust2Recomp", GAME_NAME, WS_OVERLAPPEDWINDOW | (g_opt.hidden ? 0 : WS_VISIBLE), CW_USEDEFAULT, CW_USEDEFAULT,
                          r.right - r.left, r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    QueryPerformanceFrequency(&g_freq);
    timeBeginPeriod(1);              // 1 ms Sleep granularity (default is ~15.6 ms)
    // A timer message four times a second. While Windows runs one of its own loops on this thread (the
    // window's system menu, a caption button held down), the game stands still but these still arrive, and
    // every message counts as activity (wndproc), so the "stuck" watchdog in main.cpp isn't fooled into
    // stopping the game. A game that really hangs never gets back to its message loop, so they stop too.
    if (g_wnd) SetTimer(g_wnd, 1, 250, nullptr);
    if (!g_wnd) { fe_log("video: couldn't create the window"); exit(1); }
    mice_register(g_wnd);
    g_hz = getenv("RENIGHT_FORCE_HZ") ? atoi(getenv("RENIGHT_FORCE_HZ")) : display_hz();
    g_use_d3d = getenv("RENIGHT_FORCE_GDI") ? 0 : d3d_init(g_wnd, g_hz, g_settings.gpu);
    g_gpu_in_use = g_settings.gpu;
    fe_log("video: display %d Hz, drawing with %s", g_hz, g_use_d3d ? "Direct3D 11" : "GDI");
    perf_log_system();
    pad_init();
    menu_host_init();                // applies the settings (full screen, filter, pacing...)
    slots_init();
    if (g_opt.scale > 0 && g_settings.display_mode == DISPLAY_WINDOW)      // --scale N for this run
        place_window(ARCADE_H * g_opt.scale * (g_settings.aspect == ASPECT_WIDE ? 16 : 12) / 9, ARCADE_H * g_opt.scale, MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), false);
    if (const char* e = getenv("RENIGHT_WINDOW")) {      // tests: RENIGHT_WINDOW=WxH, any window shape
        int w = 0, h = 0;
        if (sscanf(e, "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240 && g_settings.display_mode == DISPLAY_WINDOW)
            place_window(w, h, MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), false);
    }
    if (!g_use_d3d) fe_log("video: the menu needs Direct3D 11; without it Esc does nothing and closing the window quits");
}

int video_menu_drawable(void) { return g_use_d3d && !ui_d3d_failed(); }

// ---------------------------------------------------------------- drawing
static void present_gdi(const uint32_t* rgb, int w, int h) {
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    RECT cr;
    GetClientRect(g_wnd, &cr);
    int px, py, pw, ph;
    picture_rect(cr.right, cr.bottom, &px, &py, &pw, &ph);
    HDC dc = GetDC(g_wnd);
    if (px > 0) { PatBlt(dc, 0, 0, px, cr.bottom, BLACKNESS); PatBlt(dc, px + pw, 0, cr.right - px - pw, cr.bottom, BLACKNESS); }
    if (py > 0) { PatBlt(dc, 0, 0, cr.right, py, BLACKNESS); PatBlt(dc, 0, py + ph, cr.right, cr.bottom - py - ph, BLACKNESS); }
    SetStretchBltMode(dc, g_settings.filter == FILTER_SMOOTH ? HALFTONE : COLORONCOLOR);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    StretchDIBits(dc, px, py, pw, ph, 0, 0, w, h, rgb, &bmi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(g_wnd, dc);
}

// The Graphics card setting (menu, Display page) takes effect at once: Direct3D is shut down and started again on
// the chosen card, the same way as after a lost device (the renderers rebuild on the new device by themselves).
// If that card can't be used, the one before is started again and the setting goes back to it.
// (From ReFury, 2026-12-03.)
static void switch_gpu() {
    const int from = g_gpu_in_use, to = g_settings.gpu;
    g_gpu_in_use = to;
    d3d_shutdown();
    if (d3d_init(g_wnd, g_hz, to)) {
        fe_log("video: graphics card changed (%s)", to == 0 ? "automatic" : d3d_gpu_name(to - 1));
    } else if (d3d_init(g_wnd, g_hz, from)) {
        fe_log("video: couldn't start the chosen graphics card; back on the one before");
        g_settings.gpu = g_gpu_in_use = from;
        fe_toast("That graphics card couldn't be used: kept the one before");
    } else {
        fe_log("video: Direct3D failed for good, drawing with GDI (no menu)");
        g_use_d3d = 0;
        return;
    }
    video_set_pacing(g_pacing);
    if (g_mode == DISPLAY_EXCLUSIVE) g_reclaim_exclusive = true;
}

static void present(const uint32_t* rgb, int w, int h) {
    // Tests: RENIGHT_GPU_AT="frame:card,..." sets the Graphics card setting at those displayed frames, as the
    // menu does (0 = automatic, 1.. = the menu's list).
    if (const char* at = getenv("RENIGHT_GPU_AT")) {
        for (const char* p = at; *p;) {
            unsigned f = 0; int card = 0, n = 0;
            if (sscanf(p, "%u:%d%n", &f, &card, &n) != 2) break;
            if (f == g_shown) { g_settings.gpu = card; fe_log("test: graphics card setting %d at displayed frame %u", card, f); }
            p += n;
            if (*p == ',') p++;
        }
    }
    if (g_use_d3d && g_settings.gpu != g_gpu_in_use) switch_gpu();
    if (g_reclaim_exclusive) {
        g_reclaim_exclusive = false;
        if (g_mode == DISPLAY_EXCLUSIVE && g_use_d3d) d3d_set_exclusive(1, MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST));
    }
    if (g_use_d3d) {
        if (d3d_present(rgb, w, h)) return;
        // device lost (driver update or crash, graphics card switched...): start Direct3D again. GDI is the last
        // resort: it can't draw the menu.
        static int restarts;
        d3d_shutdown();
        if (restarts < 5 && d3d_init(g_wnd, g_hz, g_settings.gpu)) {
            restarts++;
            fe_log("video: Direct3D failed; started it again");
            video_set_pacing(g_pacing);
            if (g_mode == DISPLAY_EXCLUSIVE) g_reclaim_exclusive = true;
            return;
        }
        fe_log("video: Direct3D failed for good, drawing with GDI (no menu)");
        g_use_d3d = 0;
    }
    if (slots_picture_wanted()) slots_take_picture((const uint8_t*)rgb, w * 4, w, h, 4.0f / 3.0f);
    present_gdi(rgb, w, h);
}

// Wait for the next tick of a fixed schedule (no drift). Needs timeBeginPeriod(1) for Sleep(1) to be ~1 ms.
static void timer_pace() {
    const double frame = (double)g_freq.QuadPart / ARCADE_HZ;
    static double next;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (next == 0 || (double)now.QuadPart - next > 4 * frame) next = (double)now.QuadPart;   // fell far behind: resync
    next += frame;
    for (;;) {
        QueryPerformanceCounter(&now);
        double left = next - (double)now.QuadPart;
        if (left <= 0) break;
        if (left > (double)g_freq.QuadPart / 500.0) Sleep(1);   // > 2 ms to go
    }
}

// Demos: run as fast as possible, silent, then at the normal speed with sound (to show a late part of the game
// with an input script). env RENIGHT_FASTFORWARD_TO=frame: up to that frame; RENIGHT_FF_CLEARS=n: until the game
// has played its stage-clear tune n times (sound.cpp counts them), e.g. 4 = the end of Stage 4.
extern "C" unsigned g_ff_clears_seen;
unsigned g_ff_clears_seen;
extern "C" unsigned fe_fastforward_to(void) {
    static const unsigned ff = getenv("RENIGHT_FASTFORWARD_TO") ? (unsigned)atoi(getenv("RENIGHT_FASTFORWARD_TO")) : 0;
    static const unsigned clears = getenv("RENIGHT_FF_CLEARS") ? (unsigned)atoi(getenv("RENIGHT_FF_CLEARS")) : 0;
    if (clears && g_ff_clears_seen < clears) return 0xFFFFFFFFu;
    return ff;
}

static void wait_frame() {
    if (!g_opt.throttle) return;
    {
        static int state;                         // 0 not started, 1 fast-forwarding, 2 done
        const bool ff = hw_frame_number() < fe_fastforward_to();
        if (ff && state == 0) { state = 1; if (g_use_d3d) d3d_set_sync(0); }
        if (ff) return;
        if (state == 1) { state = 2; video_set_pacing(g_pacing); fe_log("demo: reached frame %u, normal speed", hw_frame_number()); }
    }
    static LARGE_INTEGER last;
    LARGE_INTEGER now;
    if (g_use_d3d && d3d_vsync()) {
        // Present() already waited for the display. Safety net: if it returned early (window minimised or
        // covered, so nothing is shown), use the timer so the game doesn't run fast.
        QueryPerformanceCounter(&now);
        double ms = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) * 1000.0 / (double)g_freq.QuadPart : 16.7;
        if (ms < 12.0) timer_pace();
    } else {
        timer_pace();
    }
    QueryPerformanceCounter(&last);
}

[[noreturn]] void fe_quit(void);
void fe_wait_pump(void) {
    g_activity++;
    if (!g_wnd) return;
    MSG msg;
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    if (g_closing) fe_quit();
}

[[noreturn]] void fe_quit(void) {
    fprintf(stderr, "[video] window closed\n");
    hw_report();
    fflush(stderr);
    if (g_use_d3d) d3d_shutdown();       // leave exclusive full screen cleanly
    exit(0);                             // atexit: the save memory is written
}

// ---------------------------------------------------------------- --menu-test
static int g_test_state;
static int g_test_n;
static void menu_test_tick() {
    if (!g_opt.menu_test || g_test_state == 2) return;
    static char shot[MAX_PATH];
    if (g_test_state == 0) {
        if (hw_frame_number() < g_opt.menu_test_at) return;
        char page[80] = {0};
        char row[64] = {0};                             // "PAGE@Row label": that row chosen
        snprintf(page, sizeof page, "%s", g_opt.menu_test);
        int dev = UI_DEV_KEYBOARD;
        // (":pad" at the end, else anything after the first ':' that is not part of a row's label)
        if (char* c = strstr(page, ":pad"); c && !c[4]) { *c = 0; dev = UI_DEV_PAD; }
        else if (char* c = strchr(page, ':'); c && !(strchr(page, '@') && strchr(page, '@') < c)) *c = 0;
        // (in the order of ui.h's UI_PAGE_*; "picture" is the display page)
        if (char* at = strchr(page, '@')) { snprintf(row, sizeof row, "%s", at + 1); *at = 0; }
        static const char* names[] = {"resume", "saves", "display", "audio", "controls", "system", "online", "quit"};
        // "PAGE-list": the two-step menu choosing a section (the page dimmed); "quitbox": QUIT's box open
        bool list = false, quitbox = !strcmp(page, "quitbox");
        if (char* d = strstr(page, "-list")) { *d = 0; list = true; }
        if (quitbox) snprintf(page, sizeof page, "quit");
        bool peek = false;                                // "PAGE-peek": Peek held (the menu faded away)
        if (char* d = strstr(page, "-peek")) { *d = 0; peek = true; }
        int idx = -1;
        for (int i = 0; i < UI_PAGE_COUNT; i++) if (!strcmp(page, names[i])) idx = i;
        if (!strcmp(page, "picture")) idx = UI_PAGE_PICTURE;
        if (!strcmp(page, "game")) idx = UI_PAGE_SYSTEM;
        const bool filter = !strcmp(page, "filter");     // Picture > Screen filter chosen: the preview card
        if (filter) idx = UI_PAGE_PICTURE;
        bool capture = !strcmp(page, "capture");
        if (capture) idx = UI_PAGE_CONTROLS;
        if (!strcmp(page, "pause")) idx = UI_PAGE_SYSTEM;
        if (idx >= 0) {
            ui_menu_set_page(idx);
            ui_menu_toggle(dev);
            if (list) ui_menu_set_focus(0);
            if (quitbox) ui_key(UI_OK, dev);
            if (filter) ui_menu_test_row("Screen filter");
            if (row[0]) ui_menu_test_row(row);
            if (peek) ui_menu_test_peek();
            if (capture) { ui_key(UI_DOWN, dev); ui_key(UI_DOWN, dev); ui_key(UI_OK, dev); }   // "Player" -> "Show" -> "Move left": its editing box
        } else if (!strcmp(page, "toast")) {
            ui_toast("Controller 1 connected");
        }
        if (g_opt.menu_shot) snprintf(shot, sizeof shot, "%s", g_opt.menu_shot);
        else snprintf(shot, sizeof shot, "%s", fe_path((std::string("menu_test_") + page + ".bmp").c_str()).c_str());
        fe_log("menu test: %s at frame %u", g_opt.menu_test, hw_frame_number());
        g_test_state = 1;
        g_test_n = 0;
        return;
    }
    ++g_test_n;
    if (!strcmp(g_opt.menu_test, "pause")) {
        // pause test: keep the menu open for 4 s of real time (longer than the watchdog's 3 s), save a picture,
        // close it and let the run carry on (its RAM fingerprint must match a run without the pause)
        static ULONGLONG t0;
        if (g_test_n == 1) t0 = GetTickCount64();
        if (g_test_n == 45) d3d_request_backbuffer_save(shot);
        if (g_test_n > 45 && GetTickCount64() - t0 >= 4000) {
            fe_log("menu test: closing the menu at frame %u after %llu ms", hw_frame_number(), GetTickCount64() - t0);
            ui_key(UI_CLOSE, UI_DEV_KEYBOARD);
            g_test_state = 2;
        }
        return;
    }
    // the picture waits for 45 frames and 0.8 s of real time: the menu's fade-in runs on real time, and with
    // pacing off 45 frames can pass before it has finished
    static ULONGLONG t_open; static int shot_n;
    if (g_test_n == 1) { t_open = GetTickCount64(); shot_n = 0; }
    if (!shot_n && g_test_n >= 45 && GetTickCount64() - t_open >= 800) { d3d_request_backbuffer_save(shot); shot_n = g_test_n; }
    if (shot_n && g_test_n == shot_n + 1) {
        if (!g_use_d3d) fe_log("menu test: no Direct3D, nothing saved");
        fe_log("menu test done");
        fflush(stderr);
        if (g_use_d3d) d3d_shutdown();
        exit(0);
    }
}

// ---------------------------------------------------------------- --test-keys
// "N:key,N:key,...": press keys (esc tab enter up down left right q e f9 f11, or a hex VK code) at displayed
// frame N, through the same queue the window's key presses go to. Displayed frames keep counting while the
// menu has the game paused. "N:click@x@y" (or move, rclick, wheelup, wheeldown) is the mouse over the menu at
// x, y in the menu's own units (1080 tall), for testing the menu with the mouse.
static void test_keys_tick() {
    if (!g_opt.test_keys) return;
    static const struct { const char* n; int vk; } names[] = {
        {"esc", VK_ESCAPE}, {"tab", VK_TAB}, {"enter", VK_RETURN}, {"up", VK_UP}, {"down", VK_DOWN},
        {"left", VK_LEFT}, {"right", VK_RIGHT}, {"q", 'Q'}, {"e", 'E'}, {"f9", VK_F9}, {"f11", VK_F11}};
    const char* p = g_opt.test_keys;
    while (*p) {
        unsigned n = 0;
        char key[16] = {0};
        const char* at = p + strcspn(p, ",@");      // "@x@y" after the name: the mouse
        if (*at == '@' && sscanf(p, "%u:%15[^,@]", &n, key) == 2 && n == g_shown) {
            // the mouse over the menu: "N:click@x@y" (also move, rclick, wheelup, wheeldown), in the menu's units
            static const struct { const char* n; int ev; } mice[] = {{"move", UI_MOUSE_MOVE}, {"click", UI_MOUSE_LEFT},
                {"rclick", UI_MOUSE_RIGHT}, {"wheelup", UI_MOUSE_WHEEL_UP}, {"wheeldown", UI_MOUSE_WHEEL_DOWN}};
            float mx = 0, my = 0;
            if (sscanf(at, "@%f@%f", &mx, &my) == 2)
                for (auto& m : mice)
                    if (!strcmp(key, m.n)) { ui_mouse(m.ev, mx, my); fe_log("test mouse %s %.0f,%.0f at displayed frame %u", key, mx, my, n); }
        } else if (sscanf(p, "%u:%15[^,]", &n, key) == 2 && n == g_shown) {
            int vk = (int)strtol(key, nullptr, 16);
            for (auto& k : names) if (!strcmp(key, k.n)) vk = k.vk;
            if (vk > 0) { push_key(vk); fe_log("test key %s at displayed frame %u", key, n); }
        }
        const char* c = strchr(p, ',');
        if (!c) break;
        p = c + 1;
    }
}

// ---------------------------------------------------------------- one displayed frame
static void one_frame(const uint32_t* rgb, int w, int h) {
    LARGE_INTEGER t_in;
    QueryPerformanceCounter(&t_in);
    g_activity++;
    g_shown++;
    test_keys_tick();
    MSG msg;
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    if (g_closing) fe_quit();
    // real time since the last frame, for the menu's animations
    static LARGE_INTEGER prev;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float dt = prev.QuadPart ? (float)((double)(now.QuadPart - prev.QuadPart) / (double)g_freq.QuadPart) : 1.0f / 60;
    if (dt > 0.1f) dt = 0.1f;
    prev = now;
    pad_poll();
    menu_host_frame(dt);
    slots_frame();
    gun_outputs_frame(ui_menu_wants_pause() || g_bg_paused || g_in_sizemove);
    LARGE_INTEGER t_draw, t_drawn;
    QueryPerformanceCounter(&t_draw);
    present(rgb, w, h);
    QueryPerformanceCounter(&t_drawn);
    wait_frame();
    perf_frame(t_in, t_draw, t_drawn);
    // frame rate shown by the overlay counter (smoothed)
    static LARGE_INTEGER last_fps;
    QueryPerformanceCounter(&now);
    if (last_fps.QuadPart) {
        double ms = (double)(now.QuadPart - last_fps.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
        if (ms > 0) g_ui_fps = g_ui_fps * 0.95f + (float)(1000.0 / ms) * 0.05f;
    }
    last_fps = now;
    menu_test_tick();
    if (g_opt.shot_every && g_use_d3d && !ui_menu_wants_pause() && hw_frame_number() % g_opt.shot_every == 0 &&
        hw_frame_number() >= g_opt.shot_from && hw_frame_number() <= g_opt.shot_to) {   // --shot-every (tests)
        static char shot[MAX_PATH];
        snprintf(shot, sizeof shot, "%s/shot_%05u.bmp", g_opt.shot_dir ? g_opt.shot_dir : ".", hw_frame_number());
        d3d_request_backbuffer_save(shot);
    } else if (g_opt.shot_every && g_use_d3d && ui_menu_wants_pause() && g_shown % g_opt.shot_every == 0) {
        static char shot[MAX_PATH];       // the menu holds the game on one frame: number these by displayed frame
        snprintf(shot, sizeof shot, "%s/menu_%05u.bmp", g_opt.shot_dir ? g_opt.shot_dir : ".", g_shown);
        d3d_request_backbuffer_save(shot);
    }
}

// ---------------------------------------------------------------- online play's screens
static const uint32_t* g_last_rgb;      // the picture most recently shown (video.cpp's buffer, which stays put)
static int g_last_w, g_last_h;
static bool g_stalled;

int fe_dialog_frame(const char* title, const char* body, const char* key, const char* label) {
    g_activity++;
    if (!g_wnd) { Sleep(2); return 0; }
    static uint32_t black[ARCADE_W * ARCADE_H];
    const uint32_t* rgb = g_last_rgb ? g_last_rgb : black;
    const int w = g_last_rgb ? g_last_w : ARCADE_W, h = g_last_rgb ? g_last_h : ARCADE_H;
    g_shown++;
    test_keys_tick();
    MSG msg;
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
    if (g_closing) fe_quit();
    static LARGE_INTEGER prev;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float dt = prev.QuadPart ? (float)((double)(now.QuadPart - prev.QuadPart) / (double)g_freq.QuadPart) : 1.0f / 60;
    if (dt > 0.1f) dt = 0.1f;
    prev = now;
    int result = 0;
    for (int k; (k = video_pop_key()) != 0;) {
        if (k & KEY_REPEAT) continue;
        const int vk = k & 0xFFFF;
        if (vk == VK_RETURN || vk == VK_SPACE) result = 1;
        else if (vk == VK_ESCAPE) result = 2;
    }
    pad_poll();
    static uint32_t prev_held = ~0u;
    const uint32_t held = pad_held_all(), pressed = held & ~prev_held;
    prev_held = held;
    if (pressed & (1u << pad_menu_ok_src())) result = 1;
    if (pressed & (1u << pad_menu_back_src())) result = 2;
    ui_dialog(title, body, key, label);
    ui_update(dt);
    g_blit_dim = g_blit_blur = 0.75f;
    present(rgb, w, h);
    wait_frame();
    if (g_opt.shot_every && g_use_d3d && g_shown % g_opt.shot_every == 0) {     // --shot-every (tests)
        static char shot[MAX_PATH];
        snprintf(shot, sizeof shot, "%s/dialog_%05u.bmp", g_opt.shot_dir ? g_opt.shot_dir : ".", g_shown);
        d3d_request_backbuffer_save(shot);
    }
    if (result) { ui_dialog(nullptr, nullptr, nullptr, nullptr); g_blit_dim = g_blit_blur = 0; }
    return result;
}

void fe_dialog_off(void) { ui_dialog(nullptr, nullptr, nullptr, nullptr); g_blit_dim = g_blit_blur = 0; }

void fe_stall_frame(const char* notice) {
    if (!g_wnd || !g_last_rgb) { fe_wait_pump(); Sleep(1); return; }
    if (!g_stalled) { g_stalled = true; audio_out_pause(true); }
    ui_notice(notice);
    one_frame(g_last_rgb, g_last_w, g_last_h);
    if (g_opt.shot_every && g_use_d3d && g_shown % g_opt.shot_every == 0) {     // --shot-every (tests)
        static char shot[MAX_PATH];
        snprintf(shot, sizeof shot, "%s/stall_%05u.bmp", g_opt.shot_dir ? g_opt.shot_dir : ".", g_shown);
        d3d_request_backbuffer_save(shot);
    }
}

void fe_stall_end(void) {
    if (!g_stalled) return;
    g_stalled = false;
    ui_notice(nullptr);
    if (!ui_menu_wants_pause()) audio_out_pause(false);
}

void fe_toast(const char* text) { ui_toast(text); }

// Pause in the background (System page): while another window is in front the game stands still, the sound
// card paused, until the player comes back. Never online (the other player would be left waiting), and never in
// test runs (they run unattended, often without the focus).
static bool bg_pause_wanted(void) {
    return g_settings.bg_pause && g_wnd && !video_focused() && !netplay_active() && !g_closing &&
           !g_opt.test_run && !g_opt.test_keys && !g_opt.menu_test && !g_opt.shot_every && !g_opt.no_save;
}

static void bg_pause(const uint32_t* rgb, int w, int h) {
    if (!bg_pause_wanted()) return;
    g_bg_paused = true;
    audio_out_pause(true);
    fe_log("paused: the window is in the background");
    fflush(stderr);
    ui_notice("Paused while another window is in front");
    while (bg_pause_wanted() && !ui_menu_wants_pause()) one_frame(rgb, w, h);
    ui_notice(nullptr);
    if (!ui_menu_wants_pause()) audio_out_pause(false);
    g_bg_paused = false;
}

void fe_present_frame(const uint32_t* rgb, int w, int h) {
    g_last_rgb = rgb; g_last_w = w; g_last_h = h;
    one_frame(rgb, w, h);
    fe_nvram_tick();
    bg_pause(rgb, w, h);
    if (ui_menu_wants_pause()) {
        // The pause: the game stays inside this vblank, so no emulated time passes. The frozen frame keeps
        // being shown under the menu, and the sound card is paused rather than left to run dry.
        // A save or load asked for in the menu needs the end of the frame: the loop lets go, and the menu carries
        // on from there (fe_hold_paused, called by savefile.cpp).
        audio_out_pause(true);
        while (ui_menu_wants_pause() && !savefile_busy()) { one_frame(rgb, w, h); netplay_idle(); }   // (online: the other player waits)
        audio_out_pause(false);
    }
}

void fe_hold_paused(void) {
    if (!g_last_rgb) return;
    audio_out_pause(true);
    while (ui_menu_wants_pause() && !savefile_busy()) { one_frame(g_last_rgb, g_last_w, g_last_h); netplay_idle(); }
    audio_out_pause(false);
}
