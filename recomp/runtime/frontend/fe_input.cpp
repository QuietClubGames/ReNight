// Host controls: keyboard keys and controllers (SDL, or XInput without it) -> the arcade's per-player controls, with
// remappable bindings saved to controls.ini next to the exe.
//
// Controller handling adapted from ReLayer (port/pc/pad_map.c, pad_xinput.c), Copyright (c) 2026 The ReLayer
// project, MIT License (see LICENSE-ReLayer.txt in this folder). Changes (from ReBuriki, then for Samurai
// Shodown 64): four buttons, a keyboard binding next to each controller binding, one mapping per player,
// several controller buttons per control, a switch for each stick, and ready-made controller schemes.
#include "fe_internal.h"
#include "frontend.h"
#include "../hw.h"
#include "../product.h"
#include "settings.h"
#include "ui.h"
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <string>
#include <type_traits>

// ---------------------------------------------------------------- XInput
struct XPad { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; };
struct XState { DWORD dwPacketNumber; XPad Gamepad; };
typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, XState*);

struct PadRaw { int connected; uint16_t buttons; uint8_t lt, rt; int16_t lx, ly, rx, ry; };

static XInputGetStateFn g_get;
static PadRaw g_slot[4];
static int g_retry[4];          // frames until we look at an empty slot again (polling those is slow)
static bool g_pad_tried;

static const uint16_t k_xbits[SRC_COUNT] = {
    0, 0x0001, 0x0002, 0x0004, 0x0008,    // none, d-pad up down left right
    0x0010, 0x0020, 0x0040, 0x0080,       // start, back, ls, rs
    0x0100, 0x0200, 0x1000, 0x2000, 0x4000, 0x8000,   // lb rb a b x y
    0, 0,                                 // lt rt (analogue)
};

static const struct { const char* name; int src; } k_pad_names[] = {
    {"none", SRC_NONE}, {"dup", SRC_DUP}, {"ddown", SRC_DDOWN}, {"dleft", SRC_DLEFT}, {"dright", SRC_DRIGHT},
    {"start", SRC_START}, {"back", SRC_BACK}, {"view", SRC_BACK}, {"menu", SRC_START},
    {"ls", SRC_LS}, {"rs", SRC_RS}, {"lb", SRC_LB}, {"rb", SRC_RB},
    {"a", SRC_A}, {"b", SRC_B}, {"x", SRC_X}, {"y", SRC_Y}, {"lt", SRC_LT}, {"rt", SRC_RT},
};

// ---------------------------------------------------------------- SDL (most controllers)
// Controllers are read through SDL2 (SDL2.dll next to the exe, which Setup installs), whose game-controller layer
// knows thousands of pads and adapters and where their buttons are (its built-in list, plus gamecontrollerdb.txt
// next to the exe: the community SDL_GameControllerDB): Xbox, PlayStation, Switch, 8BitDo, arcade sticks, generic
// USB pads... Each is presented in the Xbox layout by position (A the bottom face button, B the right one, X the
// left one, Y the top one; bumpers, triggers, D-pad, sticks), so the bindings and the menu work as before; the
// menu then names the buttons as printed on that pad (Cross, Circle...; on a Switch pad B, A, Y, X). A pad SDL has
// no entry for is given a plain layout (buttons 1-10 as A B X Y LB RB Back Start LS RS, the hat as the D-pad, the
// first two axes as the stick), which the player can then rebind. SDL is loaded at run time: without SDL2.dll the
// game uses XInput (Xbox controllers only) as before. Only the few SDL2 functions needed are declared here (its
// stable C ABI).
// Adapted from ReFury (fe_input.cpp, 0.1.4), the same author's port of another Hyper Neo Geo 64 game.
namespace sdl {
struct GUID { uint8_t data[16]; };
typedef void Controller;
typedef void RWops;
typedef void Joystick;
enum { INIT_GAMECONTROLLER = 0x2000, IGNORE_EVENTS = 0 };
enum { B_A, B_B, B_X, B_Y, B_BACK, B_GUIDE, B_START, B_LS, B_RS, B_LB, B_RB, B_UP, B_DOWN, B_LEFT, B_RIGHT };
enum { AX_LX, AX_LY, AX_RX, AX_RY, AX_LT, AX_RT };
// SDL_GameControllerType
enum { T_UNKNOWN, T_XBOX360, T_XBOXONE, T_PS3, T_PS4, T_SWITCH_PRO, T_VIRTUAL, T_PS5, T_LUNA, T_STADIA, T_SHIELD,
       T_JOYCON_LEFT, T_JOYCON_RIGHT, T_JOYCON_PAIR };
static int (*Init)(uint32_t);
static int (*SetHint)(const char*, const char*);
static RWops* (*RWFromFile)(const char*, const char*);
static int (*AddMappingsFromRW)(RWops*, int);
static int (*AddMapping)(const char*);
static int (*NumJoysticks)(void);
static int (*IsGameController)(int);
static GUID (*JoystickGetDeviceGUID)(int);
static void (*JoystickGetGUIDString)(GUID, char*, int);
static int32_t (*JoystickGetDeviceInstanceID)(int);
static const char* (*JoystickNameForIndex)(int);
static Controller* (*ControllerOpen)(int);
static void (*ControllerClose)(Controller*);
static int (*ControllerGetAttached)(Controller*);
static const char* (*ControllerName)(Controller*);
static int (*ControllerGetType)(Controller*);
static uint8_t (*ControllerGetButton)(Controller*, int);
static int16_t (*ControllerGetAxis)(Controller*, int);
static void (*ControllerUpdate)(void);
static int (*ControllerEventState)(int);
static int (*JoystickEventState)(int);
static const char* (*GetError)(void);
static Joystick* (*JoystickOpen)(int);
static void (*JoystickClose)(Joystick*);
static int (*JoystickNumButtons)(Joystick*);
static uint8_t (*JoystickGetButton)(Joystick*, int);
static int (*JoystickNumHats)(Joystick*);
static uint8_t (*JoystickGetHat)(Joystick*, int);
static int32_t (*JoystickInstanceID)(Joystick*);
static int (*JoystickGetAttached)(Joystick*);
static int (*JoystickNumAxes)(Joystick*);
static int16_t (*JoystickGetAxis)(Joystick*, int);
// (optional: newer SDL2 only; mounted guns then work without them)
static uint16_t (*JoystickGetDeviceVendor)(int);
static uint16_t (*JoystickGetDeviceProduct)(int);
static const char* (*JoystickPathForIndex)(int);
}
// Devices SDL has no entry for wait here until one of their buttons is pressed, and only then become a player's
// controller: some keyboards (Keychron's, for one) also present a gamepad with 16 buttons and 6 axes, which
// otherwise took players 1 and 2 ahead of a real pad.
static sdl::Joystick* g_sdl_waiting[8];
static bool g_sdl = false;
static sdl::Controller* g_sdl_pad[4];
static int32_t g_sdl_id[4] = {-1, -1, -1, -1};
static char g_pad_name[4][64];
static int g_pad_style[4];        // PAD_STYLE_*: how the pad's buttons are labelled
static int g_last_pad = -1;       // the slot whose button was pressed last (the menu names buttons as on it)

static std::string exe_folder() {
    char p[MAX_PATH];
    const DWORD n = GetModuleFileNameA(nullptr, p, MAX_PATH);
    std::string s(p, n);
    const size_t c = s.find_last_of("\\/");
    return c == std::string::npos ? std::string() : s.substr(0, c + 1);
}

static bool sdl_load() {
    const std::string dir = exe_folder();
    HMODULE h = LoadLibraryA((dir + "SDL2.dll").c_str());
    if (!h) { fe_log("[input] no SDL2.dll next to the game; Xbox controllers only"); return false; }
    bool ok = true;
    auto get = [&](auto& fn, const char* name) {
        fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(h, name)));
        if (!fn) ok = false;
    };
    get(sdl::Init, "SDL_Init");
    get(sdl::SetHint, "SDL_SetHint");
    get(sdl::RWFromFile, "SDL_RWFromFile");
    get(sdl::AddMappingsFromRW, "SDL_GameControllerAddMappingsFromRW");
    get(sdl::AddMapping, "SDL_GameControllerAddMapping");
    get(sdl::NumJoysticks, "SDL_NumJoysticks");
    get(sdl::IsGameController, "SDL_IsGameController");
    get(sdl::JoystickGetDeviceGUID, "SDL_JoystickGetDeviceGUID");
    get(sdl::JoystickGetGUIDString, "SDL_JoystickGetGUIDString");
    get(sdl::JoystickGetDeviceInstanceID, "SDL_JoystickGetDeviceInstanceID");
    get(sdl::JoystickNameForIndex, "SDL_JoystickNameForIndex");
    get(sdl::ControllerOpen, "SDL_GameControllerOpen");
    get(sdl::ControllerClose, "SDL_GameControllerClose");
    get(sdl::ControllerGetAttached, "SDL_GameControllerGetAttached");
    get(sdl::ControllerName, "SDL_GameControllerName");
    get(sdl::ControllerGetType, "SDL_GameControllerGetType");
    get(sdl::ControllerGetButton, "SDL_GameControllerGetButton");
    get(sdl::ControllerGetAxis, "SDL_GameControllerGetAxis");
    get(sdl::ControllerUpdate, "SDL_GameControllerUpdate");
    get(sdl::ControllerEventState, "SDL_GameControllerEventState");
    get(sdl::JoystickEventState, "SDL_JoystickEventState");
    get(sdl::GetError, "SDL_GetError");
    get(sdl::JoystickOpen, "SDL_JoystickOpen");
    get(sdl::JoystickClose, "SDL_JoystickClose");
    get(sdl::JoystickNumButtons, "SDL_JoystickNumButtons");
    get(sdl::JoystickGetButton, "SDL_JoystickGetButton");
    get(sdl::JoystickNumHats, "SDL_JoystickNumHats");
    get(sdl::JoystickGetHat, "SDL_JoystickGetHat");
    get(sdl::JoystickInstanceID, "SDL_JoystickInstanceID");
    get(sdl::JoystickGetAttached, "SDL_JoystickGetAttached");
    get(sdl::JoystickNumAxes, "SDL_JoystickNumAxes");
    get(sdl::JoystickGetAxis, "SDL_JoystickGetAxis");
    if (!ok) { fe_log("[input] SDL2.dll is missing functions; Xbox controllers only"); return false; }
    get(sdl::JoystickGetDeviceVendor, "SDL_JoystickGetDeviceVendor");    // (optional ones, after the check)
    get(sdl::JoystickGetDeviceProduct, "SDL_JoystickGetDeviceProduct");
    get(sdl::JoystickPathForIndex, "SDL_JoystickPathForIndex");
    // read the controllers whether or not the game window has focus (the game decides that itself), and not
    // through SDL's own event queue (nothing here empties it): the state is read each frame instead
    sdl::SetHint("SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS", "1");
    // Nintendo pads by position like every other pad (SDL's A = the bottom button, which a Switch pad labels B),
    // so the ready-made layouts put fire etc. in the same place on every pad; the menu shows the printed letters.
    sdl::SetHint("SDL_GAMECONTROLLER_USE_BUTTON_LABELS", "0");
    if (sdl::Init(sdl::INIT_GAMECONTROLLER) != 0) {
        fe_log("[input] SDL could not start its controller support (%s); Xbox controllers only", sdl::GetError());
        return false;
    }
    sdl::ControllerEventState(sdl::IGNORE_EVENTS);
    sdl::JoystickEventState(sdl::IGNORE_EVENTS);
    if (sdl::RWops* rw = sdl::RWFromFile((dir + "gamecontrollerdb.txt").c_str(), "rb")) {
        const int n = sdl::AddMappingsFromRW(rw, 1);
        fe_log("[input] controller list: %d entries from gamecontrollerdb.txt", n);
    }
    return true;
}

static int style_of(int sdl_type) {
    switch (sdl_type) {
    case sdl::T_PS3: return PAD_STYLE_PS3;
    case sdl::T_PS4: return PAD_STYLE_PS4;
    case sdl::T_PS5: return PAD_STYLE_PS5;
    case sdl::T_SWITCH_PRO: case sdl::T_JOYCON_LEFT: case sdl::T_JOYCON_RIGHT: case sdl::T_JOYCON_PAIR:
        return PAD_STYLE_NINTENDO;
    default: return PAD_STYLE_XBOX;
    }
}

// A newly found controller: opened as a game controller (with the plain layout if SDL has no entry for it).
static void sdl_open(int index) {
    int slot = -1;
    for (int i = 0; i < 4; i++) if (!g_sdl_pad[i]) { slot = i; break; }
    if (slot < 0) return;
    if (!sdl::IsGameController(index)) {     // (claimed by a button press: see sdl_poll)
        char guid[40] = {0}, map[400];
        sdl::JoystickGetGUIDString(sdl::JoystickGetDeviceGUID(index), guid, sizeof guid);
        const char* name = sdl::JoystickNameForIndex(index);
        snprintf(map, sizeof map, "%s,%s,a:b0,b:b1,x:b2,y:b3,leftshoulder:b4,rightshoulder:b5,back:b6,start:b7,"
                 "leftstick:b8,rightstick:b9,dpup:h0.1,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,leftx:a0,lefty:a1,",
                 guid, name && *name ? name : "Controller");
        sdl::AddMapping(map);
        fe_log("[input] %s: not in the controller list; a button was pressed on it, so it is a controller now, "
               "with the plain layout (rebind it on the Controls page)", name ? name : "a device");
    }
    sdl::Controller* c = sdl::ControllerOpen(index);
    if (!c) return;
    g_sdl_pad[slot] = c;
    g_sdl_id[slot] = sdl::JoystickGetDeviceInstanceID(index);
    const int type = sdl::ControllerGetType(c);
    g_pad_style[slot] = style_of(type);
    const char* name = sdl::ControllerName(c);
    snprintf(g_pad_name[slot], sizeof g_pad_name[slot], "%s", name && *name ? name : "Controller");
    fe_log("[input] controller %d connected: %s (type %d)", slot + 1, g_pad_name[slot], type);
}

static void sdl_poll() {
    sdl::ControllerUpdate();                      // also finds controllers plugged in or taken out
    for (int i = 0; i < 4; i++)
        if (g_sdl_pad[i] && !sdl::ControllerGetAttached(g_sdl_pad[i])) {
            fe_log("[input] controller %d disconnected: %s", i + 1, g_pad_name[i]);
            sdl::ControllerClose(g_sdl_pad[i]);
            g_sdl_pad[i] = nullptr; g_sdl_id[i] = -1; g_pad_name[i][0] = 0; g_pad_style[i] = PAD_STYLE_XBOX;
            if (g_last_pad == i) g_last_pad = -1;
        }
    static int look = 0;
    if (look-- <= 0) {                            // new ones: about twice a second
        look = 30;
        const int n = sdl::NumJoysticks();
        // a controller or waiting device just made a player's mounted gun stops being a controller
        for (int j = 0; j < n; j++) {
            if (!mounted_uses_joystick(j)) continue;
            const int32_t id = sdl::JoystickGetDeviceInstanceID(j);
            for (int i = 0; i < 4; i++)
                if (g_sdl_pad[i] && g_sdl_id[i] == id) {
                    fe_log("[input] controller %d (%s) is now a mounted gun", i + 1, g_pad_name[i]);
                    sdl::ControllerClose(g_sdl_pad[i]);
                    g_sdl_pad[i] = nullptr; g_sdl_id[i] = -1; g_pad_name[i][0] = 0; g_pad_style[i] = PAD_STYLE_XBOX;
                    if (g_last_pad == i) g_last_pad = -1;
                }
            for (sdl::Joystick*& w : g_sdl_waiting)
                if (w && sdl::JoystickInstanceID(w) == id) { sdl::JoystickClose(w); w = nullptr; }
        }
        for (int j = 0; j < n; j++) {
            const int32_t id = sdl::JoystickGetDeviceInstanceID(j);
            bool known = false;
            for (int i = 0; i < 4; i++) known |= g_sdl_id[i] == id;
            for (sdl::Joystick* w : g_sdl_waiting) known |= w && sdl::JoystickInstanceID(w) == id;
            if (known || mounted_uses_joystick(j)) continue;     // (a mounted gun is not a controller: fe_mounted.cpp)
            if (sdl::IsGameController(j)) { sdl_open(j); continue; }
            for (sdl::Joystick*& w : g_sdl_waiting)
                if (!w) {
                    w = sdl::JoystickOpen(j);
                    const char* name = sdl::JoystickNameForIndex(j);
                    fe_log("[input] %s: not in the controller list; it becomes a controller when one of its buttons "
                           "is pressed", name ? name : "a device");
                    break;
                }
        }
    }
    // a waiting device whose button is pressed: now a controller (with the plain layout)
    for (sdl::Joystick*& w : g_sdl_waiting) {
        if (!w) continue;
        if (!sdl::JoystickGetAttached(w)) { sdl::JoystickClose(w); w = nullptr; continue; }
        bool pressed = false;
        for (int b = 0, nb = sdl::JoystickNumButtons(w); b < nb && !pressed; b++) pressed = sdl::JoystickGetButton(w, b) != 0;
        for (int h = 0, nh = sdl::JoystickNumHats(w); h < nh && !pressed; h++) pressed = sdl::JoystickGetHat(w, h) != 0;
        if (!pressed) continue;
        const int32_t id = sdl::JoystickInstanceID(w);
        sdl::JoystickClose(w); w = nullptr;
        for (int j = 0, n = sdl::NumJoysticks(); j < n; j++)
            if (sdl::JoystickGetDeviceInstanceID(j) == id) { sdl_open(j); break; }
    }
    static const struct { int b; uint16_t bit; } k_map[] = {
        {sdl::B_A, 0x1000}, {sdl::B_B, 0x2000}, {sdl::B_X, 0x4000}, {sdl::B_Y, 0x8000}, {sdl::B_BACK, 0x0020},
        {sdl::B_START, 0x0010}, {sdl::B_LS, 0x0040}, {sdl::B_RS, 0x0080}, {sdl::B_LB, 0x0100}, {sdl::B_RB, 0x0200},
        {sdl::B_UP, 0x0001}, {sdl::B_DOWN, 0x0002}, {sdl::B_LEFT, 0x0004}, {sdl::B_RIGHT, 0x0008},
    };
    auto neg = [](int16_t v) { return (int16_t)(v == -32768 ? 32767 : -v); };   // SDL: down is +; XInput: up is +
    for (int i = 0; i < 4; i++) {
        PadRaw& p = g_slot[i];
        sdl::Controller* c = g_sdl_pad[i];
        if (!c) { memset(&p, 0, sizeof p); continue; }
        p.connected = 1;
        p.buttons = 0;
        for (auto& m : k_map) if (sdl::ControllerGetButton(c, m.b)) p.buttons |= m.bit;
        p.lx = sdl::ControllerGetAxis(c, sdl::AX_LX);
        p.ly = neg(sdl::ControllerGetAxis(c, sdl::AX_LY));
        p.rx = sdl::ControllerGetAxis(c, sdl::AX_RX);
        p.ry = neg(sdl::ControllerGetAxis(c, sdl::AX_RY));
        p.lt = (uint8_t)(std::max<int>(0, sdl::ControllerGetAxis(c, sdl::AX_LT)) >> 7);
        p.rt = (uint8_t)(std::max<int>(0, sdl::ControllerGetAxis(c, sdl::AX_RT)) >> 7);
    }
}

// ---------------------------------------------------------------- mounted guns (fe_mounted.cpp)
// Any joystick SDL lists, in its order (index 0 is "Mounted gun 1"), read as plain axes and buttons: no
// controller layout, no dead zone. Opened here the first time it is read; SDL counts the opens, so the same
// device can also be open as a controller. (SDL_GameControllerUpdate, in sdl_poll, updates every joystick.)
static sdl::Joystick* g_joy[8];
static int32_t g_joy_id[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
// Tests: RENIGHT_TEST_JOY="F:I:x,y,buttons;..." from displayed frame F on, joystick I (0-7) reads as if its first
// two axes were at x, y (0-65535) and its buttons held (bit 0 = button 1), whether or not it exists.
static bool test_joy(int index, int pair, int raw[2], uint32_t* buttons) {
    static const char* spec = getenv("RENIGHT_TEST_JOY");
    if (!spec) return false;
    const unsigned frame = hw_frame_number();
    bool found = false;
    for (const char* p = spec; *p;) {
        unsigned f = 0, i = 0, b = 0;
        int x = 0, y = 0;
        if (sscanf(p, "%u:%u:%d,%d,%u", &f, &i, &x, &y, &b) == 5 && f <= frame && (int)i == index && pair == 0) {
            raw[0] = x; raw[1] = y; *buttons = b; found = true;     // (the last entry already reached wins)
        }
        const char* c = strchr(p, ';');
        if (!c) break;
        p = c + 1;
    }
    return found;
}
int joy_count(void) {
    if (getenv("RENIGHT_TEST_JOY")) return 2;
    return g_sdl ? std::min(sdl::NumJoysticks(), 8) : 0;
}
const char* joy_name(int index) {
    if (getenv("RENIGHT_TEST_JOY")) return index < 2 ? "Test gun" : nullptr;
    if (!g_sdl || index < 0 || index >= joy_count()) return nullptr;
    const char* n = sdl::JoystickNameForIndex(index);
    return n && *n ? n : "Joystick";
}
// Where Windows has the device (\\?\HID#VID_...), which stays the same while it stays in the same USB port: a
// mounted gun is remembered by it. nullptr: not known. (Tests: "test:N".)
const char* joy_path(int index) {
    if (getenv("RENIGHT_TEST_JOY")) {
        static char t[2][8] = {"test:0", "test:1"};
        return index >= 0 && index < 2 ? t[index] : nullptr;
    }
    if (!g_sdl || !sdl::JoystickPathForIndex || index < 0 || index >= joy_count()) return nullptr;
    const char* p = sdl::JoystickPathForIndex(index);
    return p && *p ? p : nullptr;
}
// The device's USB vendor and product numbers (0 when not known). Tests: RENIGHT_TEST_GLOBALVR makes the test guns
// Global VR Analog Guns.
void joy_ids(int index, uint16_t* vid, uint16_t* pid) {
    *vid = *pid = 0;
    if (getenv("RENIGHT_TEST_JOY")) {
        if (getenv("RENIGHT_TEST_GLOBALVR") && index >= 0 && index < 2) { *vid = 0x04B4; *pid = 0x6870; }
        return;
    }
    if (!g_sdl || index < 0 || index >= joy_count()) return;
    if (sdl::JoystickGetDeviceVendor) *vid = sdl::JoystickGetDeviceVendor(index);
    if (sdl::JoystickGetDeviceProduct) *pid = sdl::JoystickGetDeviceProduct(index);
}
bool di_read_xy(int slot, const char* path, int raw[2]);   // fe_dinput.cpp

// Axes 2*pair and 2*pair+1 as 0-65535 (left / top = 0 as the device reports them) and buttons 1-32 as bits.
// The first two axes come through DirectInput when it knows the device, with Windows' calibration applied.
// false: no such device, or it has fewer axes.
bool joy_read(int index, int pair, int raw[2], uint32_t* buttons) {
    if (getenv("RENIGHT_TEST_JOY")) return test_joy(index, pair, raw, buttons);   // (never the PC's own devices)
    if (!g_sdl || index < 0 || index >= joy_count()) return false;
    const int32_t id = sdl::JoystickGetDeviceInstanceID(index);
    if (g_joy_id[index] != id || !g_joy[index]) {
        if (g_joy[index]) sdl::JoystickClose(g_joy[index]);
        g_joy[index] = sdl::JoystickOpen(index);
        g_joy_id[index] = g_joy[index] ? id : -1;
        if (!g_joy[index]) return false;
        fe_log("[input] mounted gun %d: %s, %d axes, %d buttons", index + 1, joy_name(index),
               sdl::JoystickNumAxes(g_joy[index]), sdl::JoystickNumButtons(g_joy[index]));
    }
    sdl::Joystick* j = g_joy[index];
    if (!sdl::JoystickGetAttached(j) || sdl::JoystickNumAxes(j) < pair * 2 + 2) return false;
    raw[0] = sdl::JoystickGetAxis(j, pair * 2) + 32768;
    raw[1] = sdl::JoystickGetAxis(j, pair * 2 + 1) + 32768;
    if (pair == 0) di_read_xy(index, joy_path(index), raw);     // (keeps SDL's values when it can't)
    uint32_t b = 0;
    for (int i = 0, n = std::min(sdl::JoystickNumButtons(j), 32); i < n; i++)
        if (sdl::JoystickGetButton(j, i)) b |= 1u << i;
    *buttons = b;
    return true;
}

// The slot (0-3) of a player's controller, or -1: the first connected controller is player 1, the second
// player 2, the third player 3, whatever slots they are in.
static int player_slot(int player) {
    int n = 0;
    for (int i = 0; i < 4; i++) if (g_slot[i].connected) { if (n == player) return i; n++; }
    return -1;
}

const char* pad_player_name(int player) {
    const int s = player_slot(player);
    return s < 0 ? nullptr : g_sdl ? g_pad_name[s] : "Xbox controller";
}
// Tests: RENIGHT_PAD_STYLE=ps3 / ps4 / ps5 / switch / xbox names every pad's buttons that way (menu screenshots).
static int forced_style() {
    static const char* e = getenv("RENIGHT_PAD_STYLE");
    if (!e) return -1;
    static const char* const names[] = {"xbox", "ps3", "ps4", "ps5", "switch"};
    for (int i = 0; i < 5; i++) if (!_stricmp(e, names[i])) return i;
    return -1;
}
int pad_player_style(int player) {
    if (forced_style() >= 0) return forced_style();
    const int s = player_slot(player);
    return s >= 0 && g_sdl ? g_pad_style[s] : pad_menu_style();
}
// The menu names buttons as on the controller used last (else the first one connected).
int pad_menu_style(void) {
    if (forced_style() >= 0) return forced_style();
    if (!g_sdl) return PAD_STYLE_XBOX;
    if (g_last_pad >= 0 && g_slot[g_last_pad].connected) return g_pad_style[g_last_pad];
    const int s = player_slot(0);
    return s >= 0 ? g_pad_style[s] : PAD_STYLE_XBOX;
}

void pad_init(void) {
    if (g_pad_tried) return;
    g_pad_tried = true;
    // tests: a scripted run (RENIGHT_AUTOPLAY) must not be steered by a controller that happens to be switched on
    if (getenv("RENIGHT_AUTOPLAY") && !getenv("RENIGHT_REAL_PADS")) { fe_log("[input] scripted test run: controllers ignored"); return; }
    if (!getenv("RENIGHT_NO_SDL") && sdl_load()) { g_sdl = true; fe_log("[input] controllers via SDL"); return; }
    for (const char* dll : {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"}) {
        if (HMODULE h = LoadLibraryA(dll)) {
            g_get = (XInputGetStateFn)(void*)GetProcAddress(h, "XInputGetState");
            if (g_get) { fe_log("[input] gamepad support via %s", dll); return; }
        }
    }
    fe_log("[input] no XInput found; keyboard only");
}

void pad_poll(void) {
    pad_init();
    if (g_sdl) {
        uint16_t before[4];
        for (int i = 0; i < 4; i++) before[i] = g_slot[i].connected ? g_slot[i].buttons : 0xFFFF;
        sdl_poll();
        for (int i = 0; i < 4; i++)
            if (g_slot[i].connected && (g_slot[i].buttons & ~before[i])) g_last_pad = i;
        return;
    }
    if (!g_get) return;
    for (int i = 0; i < 4; i++) {
        if (!g_slot[i].connected && g_retry[i] > 0) { g_retry[i]--; continue; }
        XState st = {};
        int was = g_slot[i].connected;
        if (g_get((DWORD)i, &st) == ERROR_SUCCESS) {
            g_slot[i].connected = 1;
            g_slot[i].buttons = st.Gamepad.wButtons;
            g_slot[i].lt = st.Gamepad.bLeftTrigger;
            g_slot[i].rt = st.Gamepad.bRightTrigger;
            g_slot[i].lx = st.Gamepad.sThumbLX;
            g_slot[i].ly = st.Gamepad.sThumbLY;
            g_slot[i].rx = st.Gamepad.sThumbRX;
            g_slot[i].ry = st.Gamepad.sThumbRY;
        } else {
            memset(&g_slot[i], 0, sizeof g_slot[i]);
            g_retry[i] = 120;     // look again in about two seconds
        }
        if (was != g_slot[i].connected)
            fe_log("[input] XInput slot %d %s", i, g_slot[i].connected ? "connected" : "disconnected");
    }
}

static int src_held(int src, const PadRaw* p) {
    if (src <= SRC_NONE || src >= SRC_COUNT) return 0;
    if (src == SRC_LT) return p->lt > 30;
    if (src == SRC_RT) return p->rt > 30;
    return (p->buttons & k_xbits[src]) != 0;
}

static uint32_t held_sources(const PadRaw* p) {
    uint32_t m = 0;
    if (!p->connected) return 0;
    for (int s = 1; s < SRC_COUNT; s++) if (src_held(s, p)) m |= 1u << s;
    return m;
}

static const PadRaw* player_pad(int player) {
    const int s = player_slot(player);
    return s < 0 ? nullptr : &g_slot[s];
}
int pad_player_connected(int player) { return player_pad(player) != nullptr; }
uint32_t pad_held_all(void) { uint32_t m = 0; for (auto& s : g_slot) m |= held_sources(&s); return m; }
int pad_stick_dir(void) {
    int d = 0;
    for (auto& s : g_slot) {
        if (!s.connected) continue;
        if (s.ly > 20000) d |= 1;
        if (s.ly < -20000) d |= 2;
        if (s.lx < -20000) d |= 4;
        if (s.lx > 20000) d |= 8;
    }
    return d;
}

// A button's name as printed on that kind of pad. The SRC_* are positions (A the bottom face button), so on a
// Switch pad SRC_A is its B; on a PlayStation pad the symbols (the menu draws them in their colours).
const char* pad_src_label(int src, int style) {
    static const char* const xbox[SRC_COUNT] = {
        "\xE2\x80\x94", "D-UP", "D-DOWN", "D-LEFT", "D-RIGHT", "MENU", "VIEW", "LS", "RS",
        "LB", "RB", "A", "B", "X", "Y", "LT", "RT",
    };
    static const char* const ps[SRC_COUNT] = {
        "\xE2\x80\x94", "D-UP", "D-DOWN", "D-LEFT", "D-RIGHT", "OPTIONS", "SHARE", "L3", "R3",
        "L1", "R1", PAD_LABEL_CROSS, PAD_LABEL_CIRCLE, PAD_LABEL_SQUARE, PAD_LABEL_TRIANGLE, "L2", "R2",
    };
    static const char* const nin[SRC_COUNT] = {
        "\xE2\x80\x94", "D-UP", "D-DOWN", "D-LEFT", "D-RIGHT", "+", "\xE2\x88\x92", "LS", "RS",
        "L", "R", "B", "A", "Y", "X", "ZL", "ZR",
    };
    if (src < 0 || src >= SRC_COUNT) return "?";
    switch (style) {
    case PAD_STYLE_PS3: return src == SRC_START ? "START" : src == SRC_BACK ? "SELECT" : ps[src];
    case PAD_STYLE_PS4: return ps[src];
    case PAD_STYLE_PS5: return src == SRC_BACK ? "CREATE" : ps[src];
    case PAD_STYLE_NINTENDO: return nin[src];
    default: return xbox[src];
    }
}
const char* pad_src_name(int src) { return pad_src_label(src, pad_menu_style()); }
// The menu's confirm and back buttons follow the pad's own custom: the bottom face button confirms and the right
// one goes back, except on a Switch pad, where A (the right button) confirms and B (the bottom one) goes back.
int pad_menu_ok_src(void) { return pad_menu_style() == PAD_STYLE_NINTENDO ? SRC_B : SRC_A; }
int pad_menu_back_src(void) { return pad_menu_style() == PAD_STYLE_NINTENDO ? SRC_A : SRC_B; }
// An Xbox button name ("A", "LB", "MENU"...) as printed on the controller used last. The menu's hints say "A" for
// confirm and "B" for back: those become that pad's confirm and back buttons.
const char* pad_label_for(const char* xbox_name) {
    static const char* const xbox[SRC_COUNT] = {
        "", "D-UP", "D-DOWN", "D-LEFT", "D-RIGHT", "MENU", "VIEW", "LS", "RS", "LB", "RB", "A", "B", "X", "Y", "LT", "RT",
    };
    if (!strcmp(xbox_name, "A")) return pad_src_name(pad_menu_ok_src());
    if (!strcmp(xbox_name, "B")) return pad_src_name(pad_menu_back_src());
    for (int s = 1; s < SRC_COUNT; s++) if (!strcmp(xbox_name, xbox[s])) return pad_src_name(s);
    return xbox_name;
}

// ---------------------------------------------------------------- keyboard key names
static const struct { int vk; const char* name; const char* shown; } k_keys[] = {
    {VK_UP, "up", "\xE2\x86\x91"}, {VK_DOWN, "down", "\xE2\x86\x93"}, {VK_LEFT, "left", "\xE2\x86\x90"},
    {VK_RIGHT, "right", "\xE2\x86\x92"}, {VK_SPACE, "space", "Space"}, {VK_RETURN, "enter", "Enter"},
    {VK_SHIFT, "shift", "Shift"}, {VK_CONTROL, "ctrl", "Ctrl"}, {VK_MENU, "alt", "Alt"},
    {VK_LSHIFT, "lshift", "L Shift"}, {VK_RSHIFT, "rshift", "R Shift"}, {VK_LCONTROL, "lctrl", "L Ctrl"},
    {VK_RCONTROL, "rctrl", "R Ctrl"}, {VK_BACK, "backspace", "Backspace"}, {VK_INSERT, "insert", "Ins"},
    {VK_DELETE, "delete", "Del"}, {VK_HOME, "home", "Home"}, {VK_END, "end", "End"}, {VK_PRIOR, "pageup", "PgUp"},
    {VK_NEXT, "pagedown", "PgDn"}, {VK_OEM_1, "semicolon", ";"}, {VK_OEM_2, "slash", "/"}, {VK_OEM_3, "backquote", "`"},
    {VK_OEM_4, "lbracket", "["}, {VK_OEM_5, "backslash", "\\"}, {VK_OEM_6, "rbracket", "]"}, {VK_OEM_7, "quote", "'"},
    {VK_OEM_COMMA, "comma", ","}, {VK_OEM_PERIOD, "period", "."}, {VK_OEM_MINUS, "minus", "-"}, {VK_OEM_PLUS, "equals", "="},
    {VK_NUMPAD0, "num0", "Num 0"}, {VK_NUMPAD1, "num1", "Num 1"}, {VK_NUMPAD2, "num2", "Num 2"}, {VK_NUMPAD3, "num3", "Num 3"},
    {VK_NUMPAD4, "num4", "Num 4"}, {VK_NUMPAD5, "num5", "Num 5"}, {VK_NUMPAD6, "num6", "Num 6"}, {VK_NUMPAD7, "num7", "Num 7"},
    {VK_NUMPAD8, "num8", "Num 8"}, {VK_NUMPAD9, "num9", "Num 9"}, {VK_ADD, "numplus", "Num +"}, {VK_SUBTRACT, "numminus", "Num -"},
    {VK_MULTIPLY, "numstar", "Num *"}, {VK_DIVIDE, "numslash", "Num /"}, {VK_DECIMAL, "numdot", "Num ."},
    {VK_F1, "f1", "F1"}, {VK_F3, "f3", "F3"}, {VK_F4, "f4", "F4"}, {VK_F5, "f5", "F5"}, {VK_F6, "f6", "F6"},
    {VK_F7, "f7", "F7"}, {VK_F8, "f8", "F8"}, {VK_F10, "f10", "F10"}, {VK_F12, "f12", "F12"},
};

static const char* key_name(int vk, bool shown) {
    static char buf[8][16];
    static int n;
    if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) {
        char* b = buf[n++ & 7];
        b[0] = (char)vk; b[1] = 0;
        return b;
    }
    if (shown && vk >= VK_OEM_1 && vk <= VK_OEM_102) {                // the character on this keyboard's key
        const UINT c = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_CHAR) & 0xFFFF;
        if (c > ' ' && c != 0x7F) {
            char* b = buf[n++ & 7];
            WideCharToMultiByte(CP_UTF8, 0, (const wchar_t*)&c, 1, b, 15, nullptr, nullptr);
            b[strlen(b) < 15 ? strlen(b) : 15] = 0;
            return b;
        }
    }
    for (auto& k : k_keys) if (k.vk == vk) return shown ? k.shown : k.name;
    if (vk == 0) return shown ? "\xE2\x80\x94" : "none";
    char* b = buf[n++ & 7];
    snprintf(b, 16, "vk%02X", vk);
    return b;
}

static int key_from_name(const char* s) {
    char low[32];
    size_t i = 0;
    for (; s[i] && i < sizeof low - 1; i++) low[i] = (char)tolower((unsigned char)s[i]);
    low[i] = 0;
    if (i == 1 && (isalpha((unsigned char)low[0]) || isdigit((unsigned char)low[0]))) return toupper((unsigned char)low[0]);
    if (!strcmp(low, "none")) return 0;
    for (auto& k : k_keys) if (!strcmp(low, k.name)) return k.vk;
    unsigned v;
    if (sscanf(low, "vk%x", &v) == 1 && v > 0 && v < 256) return (int)v;
    return -1;
}

// Keys the front end keeps for itself: the menu, full screen, the Test / Service buttons.
static bool key_reserved(int vk) {
    return vk == VK_ESCAPE || vk == VK_TAB || vk == VK_F11 || vk == VK_F9 || vk == VK_F2 || vk == '9' ||
           vk == VK_LWIN || vk == VK_RWIN;
}

// ---------------------------------------------------------------- bindings
// Each of a player's controls (FB_*: the stick's four directions, the buttons A B C D, Start, coin) has one
// keyboard key and any number of controller buttons (a set of SRC_* bits; the menu allows up to
// MAX_PAD_PER). The same key or button may be on several controls. Each analogue stick is either the
// arcade stick or switched off.
//
// The controller side comes as a scheme: one of the ready-made layouts, or Custom, the player's own.
// Changing anything while on a ready-made scheme copies it to Custom and switches to that. Custom is kept
// when another scheme is chosen, so the player can go back to it. The keyboard is the same in every scheme.
enum { ROLE_STICK, ROLE_OFF, ROLE_COUNT };
enum { SCHEME_STANDARD, SCHEME_NEOGEO, SCHEME_CUSTOM, SCHEME_COUNT };
enum { MAX_PAD_PER = 3 };
struct PadLayout {
    uint32_t pad[FB_COUNT];
    int stick[2];              // left, right: ROLE_*
};
struct Bindings {
    int key[FE_PLAYERS][FB_COUNT];
    int scheme[FE_PLAYERS];    // SCHEME_*
    PadLayout custom[FE_PLAYERS];
    float deadzone;            // sticks, 0..1 of full deflection
    // the save state buttons (SS_*): a key, and a controller button with or without a held button
    int ss_key[SS_COUNT];
    int ss_hold[SS_COUNT], ss_btn[SS_COUNT];   // SRC_*; hold SRC_NONE = the button on its own
};
static Bindings g_b;
static const char* const k_ss_names[SS_COUNT] = {"quick_save", "quick_load", "slot_prev", "slot_next", "undo_load",
                                                 "saves_page"};
static const char* k_fb_names[FB_COUNT] = {"up", "down", "left", "right", "trigger", "reload", "tilt", "unused", "start", "coin"};
static const char* const k_scheme_names[SCHEME_COUNT] = {"standard", "face", "custom"};
static const char* const k_role_names[ROLE_COUNT] = {"stick", "off"};

// Beast Busters 2: each player has a gun (aimed with the directions here, or a mouse) with a trigger, a pump
// that reloads and a bomb button; the fourth button slot is not used.
#define S(x) (1u << (x))
#define DPAD S(SRC_DUP), S(SRC_DDOWN), S(SRC_DLEFT), S(SRC_DRIGHT)
static const PadLayout k_presets[SCHEME_CUSTOM] = {
    // Standard (shooter style): fire on the right trigger, reload on the right bumper, bomb on the left bumper;
    // the face buttons too (A fire, X reload, B bomb). Both sticks and the d-pad aim.
    {{DPAD, S(SRC_RT) | S(SRC_A), S(SRC_RB) | S(SRC_X), S(SRC_LB) | S(SRC_B), 0, S(SRC_START), S(SRC_BACK)}, {ROLE_STICK, ROLE_STICK}},
    // Face buttons: A fire, B reload, X bomb; the left stick and the d-pad aim.
    {{DPAD, S(SRC_A), S(SRC_B), S(SRC_X), 0, S(SRC_START), S(SRC_BACK)}, {ROLE_STICK, ROLE_OFF}},
};
#undef DPAD
#undef S

static const PadLayout& layout(int pl) {
    return g_b.scheme[pl] == SCHEME_CUSTOM ? g_b.custom[pl] : k_presets[g_b.scheme[pl]];
}
// The layout to change: the player's own, starting from the scheme they were on.
static PadLayout& editable(int pl) {
    if (g_b.scheme[pl] != SCHEME_CUSTOM) {
        g_b.custom[pl] = k_presets[g_b.scheme[pl]];
        g_b.scheme[pl] = SCHEME_CUSTOM;
    }
    return g_b.custom[pl];
}

static void defaults(Bindings* b) {
    static const int p1[FB_COUNT] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, 'Z', 'X', 'C', 0, '1', '5'};
    static const int p2[FB_COUNT] = {'R', 'F', 'D', 'G', 'A', 'S', 'Q', 0, '2', '6'};
    static const int p3[FB_COUNT] = {'I', 'K', 'J', 'L', 'U', 'O', 'P', 0, '3', '7'};
    memcpy(b->key[0], p1, sizeof p1);
    memcpy(b->key[1], p2, sizeof p2);
    memcpy(b->key[2], p3, sizeof p3);
    // Start and coin go by the key's place on the top row (GitHub issue 6): on some keyboard layouts the keys
    // there aren't Windows' "1" to "9", so the key in the "1" place is asked for by its scan code.
    for (int pl = 0; pl < FE_PLAYERS; pl++)
        for (int f : {FB_COUNT - 2, FB_COUNT - 1}) {
            const int digit = b->key[pl][f] - '0';                      // (1-3 Start, 5-7 coin)
            const UINT vk = MapVirtualKeyW((UINT)(0x01 + digit), MAPVK_VSC_TO_VK);   // scan codes 02-0A: 1-9
            if (vk && !key_reserved((int)vk)) b->key[pl][f] = (int)vk;
        }
    for (int pl = 0; pl < FE_PLAYERS; pl++) { b->scheme[pl] = SCHEME_STANDARD; b->custom[pl] = k_presets[SCHEME_STANDARD]; }
    b->deadzone = 0.35f;
    // save states: the same keys and buttons as in the other recomps (D:\Recomp Shared\TRACKER.md). The Standard
    // scheme leaves LT and Y free; RB, LB and the D-pad are the game's, but not while Back is held.
    static const int ssk[SS_COUNT] = {VK_F5, VK_F8, VK_F6, VK_F7, VK_F4, VK_F1};
    static const int ssb[SS_COUNT] = {SRC_RB, SRC_LB, SRC_DLEFT, SRC_DRIGHT, SRC_LT, SRC_Y};
    for (int i = 0; i < SS_COUNT; i++) { b->ss_key[i] = ssk[i]; b->ss_hold[i] = SRC_BACK; b->ss_btn[i] = ssb[i]; }
}

static int pad_from_name(const char* tok) {
    for (auto& n : k_pad_names) if (!_stricmp(tok, n.name)) return n.src;
    return -1;
}

static char* trim(char* s) {
    while (isspace((unsigned char)*s)) s++;
    char* e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static int name_index(const char* v, const char* const* names, int n) {
    for (int i = 0; i < n; i++) if (!_stricmp(v, names[i])) return i;
    return -1;
}

// controls.ini:  p1_scheme = standard   p1_a_key = Z   p1_a_pad = X   p1_left_stick = stick   ...
// The _pad and _stick lines are the player's Custom layout, whichever scheme is chosen.
static void load(Bindings* b, const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char* h = strchr(line, '#');
        if (h) *h = 0;
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(line), *val = trim(eq + 1);
        if (!strcmp(key, "stick_deadzone")) {
            float dz = 0;
            if (sscanf(val, "%f", &dz) == 1 && dz > 0.05f && dz < 0.95f) b->deadzone = dz;
            continue;
        }
        // save state buttons: quick_save_key = F5   quick_save_pad = BACK RB  (or one button, or none)
        bool ss_line = false;
        for (int i = 0; i < SS_COUNT && !ss_line; i++) {
            const size_t n = strlen(k_ss_names[i]);
            if (strncmp(key, k_ss_names[i], n) || key[n] != '_') continue;
            ss_line = true;
            if (!strcmp(key + n + 1, "key")) {
                const int vk = key_from_name(val);
                if (vk >= 0 && !key_reserved(vk)) b->ss_key[i] = vk;
            } else if (!strcmp(key + n + 1, "pad")) {
                int t[2] = {0, 0}, nt = 0;
                bool ok = true;
                for (char* tok = strtok(val, " ,+\t"); tok; tok = strtok(nullptr, " ,+\t")) {
                    const int src = pad_from_name(tok);
                    if (src < 0 || nt == 2) ok = false;
                    else if (src != SRC_NONE) t[nt++] = src;
                }
                if (ok && nt == 0) b->ss_hold[i] = b->ss_btn[i] = SRC_NONE;
                if (ok && nt == 1) { b->ss_hold[i] = SRC_NONE; b->ss_btn[i] = t[0]; }
                if (ok && nt == 2 && t[0] != t[1]) { b->ss_hold[i] = t[0]; b->ss_btn[i] = t[1]; }
            }
        }
        if (ss_line) continue;
        int pl = 0;
        char rest[32];
        if (sscanf(key, "p%d_%31s", &pl, rest) != 2 || pl < 1 || pl > FE_PLAYERS) continue;
        pl--;
        if (!strcmp(rest, "scheme")) {
            const int s = name_index(val, k_scheme_names, SCHEME_COUNT);
            if (s >= 0) b->scheme[pl] = s;
            continue;
        }
        if (!strcmp(rest, "left_stick") || !strcmp(rest, "right_stick")) {
            const int r = name_index(val, k_role_names, ROLE_COUNT);
            if (r >= 0) b->custom[pl].stick[rest[0] == 'r'] = r;
            continue;
        }
        char* us = strrchr(rest, '_');
        if (!us) continue;
        *us = 0;
        const char *what = rest, *dev = us + 1;
        const int t = name_index(what, k_fb_names, FB_COUNT);
        if (t < 0) continue;
        if (!strcmp(dev, "key")) {
            int vk = key_from_name(val);
            if (vk >= 0 && !key_reserved(vk)) b->key[pl][t] = vk;
            else fe_log("[input] %s: unknown key '%s'", path, val);
        } else if (!strcmp(dev, "pad")) {
            // a list of controller buttons: "B RB" (or "none")
            uint32_t mask = 0;
            bool ok = true;
            for (char* tok = strtok(val, " ,\t"); tok; tok = strtok(nullptr, " ,\t")) {
                int s = -1;
                for (auto& n : k_pad_names) if (!_stricmp(tok, n.name)) s = n.src;
                if (s < 0) { ok = false; fe_log("[input] %s: unknown controller button '%s'", path, tok); }
                else if (s != SRC_NONE) mask |= 1u << s;
            }
            if (ok) b->custom[pl].pad[t] = mask;
        }
    }
    fclose(f);
}

// The names of the controller buttons in a set, in a fixed order (the order the menu shows them in).
static int pad_list(uint32_t mask, int* out) {
    static const int order[] = {SRC_LT, SRC_LB, SRC_RT, SRC_RB, SRC_A, SRC_B, SRC_X, SRC_Y, SRC_DUP, SRC_DDOWN,
                                SRC_DLEFT, SRC_DRIGHT, SRC_START, SRC_BACK, SRC_LS, SRC_RS};
    int n = 0;
    for (int s : order) if (mask & (1u << s)) out[n++] = s;
    return n;
}

static void save(const Bindings* b, const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "# " GAME_NAME " controls (also editable in the in-game menu: Controls).\n"
               "# Keys: A-Z 0-9 up down left right space enter shift ctrl alt num0-num9 f1 ... or vkXX (hex), or none\n"
               "# Controller buttons: A B X Y LB RB LT RT START BACK LS RS DUP DDOWN DLEFT DRIGHT NONE;\n"
               "#   by position, as on an Xbox pad: A is the bottom face button (Cross on PlayStation, B on Switch),\n"
               "#   B the right one, X the left one, Y the top one; LB RB LT RT are L1 R1 L2 R2 (Switch: L R ZL ZR).\n"
               "#   several can share one control: p1_trigger_pad = RT A. A key or button can be on several controls.\n"
               "# up down left right move the gun sight; trigger fires, reload reloads, tilt is the pistols' tilt switch\n"
               "# (held: charges a penetrating shot) and player 2's shotgun pump.\n"
               "# Mice are set in the menu (Controls > Mice), not here.\n"
               "# scheme: standard, face or custom. The _pad and _stick lines are the custom layout.\n"
               "# left_stick / right_stick: stick (it aims) or off.\n"
               "# Fixed: Esc / Tab menu, F2 Test, 9 Service, F9 graphics, F11 or Alt+Enter full screen.\n"
               "# Save states: <action>_key, and <action>_pad = a button, or a held button and a button (BACK RB),\n"
               "#   or none. Actions: quick_save quick_load slot_prev slot_next undo_load saves_page.\n\n");
    for (int pl = 0; pl < FE_PLAYERS; pl++) {
        fprintf(f, "p%d_scheme = %s\n", pl + 1, k_scheme_names[b->scheme[pl] % SCHEME_COUNT]);
        for (int t = 0; t < FB_COUNT; t++) {
            fprintf(f, "p%d_%s_key = %s\n", pl + 1, k_fb_names[t], key_name(b->key[pl][t], false));
            int list[SRC_COUNT];
            const int n = pad_list(b->custom[pl].pad[t], list);
            fprintf(f, "p%d_%s_pad =", pl + 1, k_fb_names[t]);
            for (int i = 0; i < n; i++)
                for (auto& k : k_pad_names) if (k.src == list[i]) { fprintf(f, " %s", k.name); break; }
            fprintf(f, n ? "\n" : " none\n");
        }
        fprintf(f, "p%d_left_stick = %s\n", pl + 1, k_role_names[b->custom[pl].stick[0] % ROLE_COUNT]);
        fprintf(f, "p%d_right_stick = %s\n\n", pl + 1, k_role_names[b->custom[pl].stick[1] % ROLE_COUNT]);
    }
    fprintf(f, "stick_deadzone = %.2f\n\n", b->deadzone);
    auto pad_word = [](int src) { for (auto& k : k_pad_names) if (k.src == src) return k.name; return "none"; };
    for (int i = 0; i < SS_COUNT; i++) {
        fprintf(f, "%s_key = %s\n", k_ss_names[i], key_name(b->ss_key[i], false));
        if (!b->ss_btn[i]) fprintf(f, "%s_pad = none\n", k_ss_names[i]);
        else if (b->ss_hold[i]) fprintf(f, "%s_pad = %s %s\n", k_ss_names[i], pad_word(b->ss_hold[i]), pad_word(b->ss_btn[i]));
        else fprintf(f, "%s_pad = %s\n", k_ss_names[i], pad_word(b->ss_btn[i]));
    }
    fclose(f);
}

void bind_defaults(void) { float dz = g_b.deadzone; defaults(&g_b); g_b.deadzone = dz; bind_save(); }
void bind_save(void) { if (!g_no_save) save(&g_b, fe_path("controls.ini").c_str()); }
int bind_deadzone_percent(void) { return (int)lroundf(g_b.deadzone * 100); }
void bind_set_deadzone_percent(int p) { g_b.deadzone = (float)p / 100.0f; bind_save(); }
// Remappable actions: player * 16 + FB_*.
static int action_pl(int action) { const int p = action / 16; return p >= 0 && p < FE_PLAYERS ? p : 0; }
static int action_fb(int action) { const int t = action % 16; return t < FB_COUNT ? t : 0; }
static int ss_of(int action) { const int i = action - SS_ACTION; return i >= 0 && i < SS_COUNT ? i : -1; }
int bind_pad_count(int action) {
    if (const int i = ss_of(action); i >= 0) return !g_b.ss_btn[i] ? 0 : g_b.ss_hold[i] ? 2 : 1;
    int list[SRC_COUNT];
    return pad_list(layout(action_pl(action)).pad[action_fb(action)], list);
}
const char* bind_pad_at(int action, int i) {
    if (const int s = ss_of(action); s >= 0) {
        if (!g_b.ss_btn[s]) return pad_src_name(SRC_NONE);
        return pad_src_name(g_b.ss_hold[s] && i == 0 ? g_b.ss_hold[s] : g_b.ss_btn[s]);
    }
    int list[SRC_COUNT];
    const int n = pad_list(layout(action_pl(action)).pad[action_fb(action)], list);
    // named as on that player's own controller (else the one used last)
    return pad_src_label(i >= 0 && i < n ? list[i] : SRC_NONE, pad_player_style(action_pl(action)));
}
const char* bind_pad_name(int action) { return bind_pad_at(action, 0); }
const char* bind_key_name(int action) {
    if (const int s = ss_of(action); s >= 0) return key_name(g_b.ss_key[s], true);
    return key_name(g_b.key[action_pl(action)][action_fb(action)], true);
}
// A controller button pressed while remapping: one that is already on this control comes off it; another is
// added. 1 added, 0 taken off, -1 the control is full. (The scheme becomes Custom.)
int bind_toggle_pad(int action, int src) {
    const int pl = action_pl(action), t = action_fb(action);
    const uint32_t bit = 1u << src;
    int list[SRC_COUNT];
    if (!(layout(pl).pad[t] & bit) && pad_list(layout(pl).pad[t], list) >= MAX_PAD_PER) return -1;
    uint32_t* row = editable(pl).pad;
    const int r = row[t] & bit ? 0 : 1;
    row[t] ^= bit;
    bind_save();
    return r;
}
void bind_clear_pad(int action) {
    if (const int s = ss_of(action); s >= 0) { g_b.ss_hold[s] = g_b.ss_btn[s] = SRC_NONE; bind_save(); return; }
    editable(action_pl(action)).pad[action_fb(action)] = 0; bind_save();
}
int bind_set_key(int action, int vk) {
    if (key_reserved(vk) || vk <= 0 || vk > 255) return 0;
    if (const int s = ss_of(action); s >= 0) {      // a save state key can't be a player's key, nor the other way round
        for (int pl = 0; pl < FE_PLAYERS; pl++) for (int t = 0; t < FB_COUNT; t++) if (g_b.key[pl][t] == vk) return 0;
        for (int i = 0; i < SS_COUNT; i++) if (i != s && g_b.ss_key[i] == vk) g_b.ss_key[i] = 0;   // it moves here
        g_b.ss_key[s] = vk;
        bind_save();
        return 1;
    }
    for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_key[i] == vk) return 0;
    g_b.key[action_pl(action)][action_fb(action)] = vk;
    bind_save();
    return 1;
}
// Sticks: index = player * 2 + (0 left, 1 right); value ROLE_*.
int bind_stick(int index) { return layout(index / 2 % FE_PLAYERS).stick[index & 1]; }
void bind_set_stick(int index, int v) {
    editable(index / 2 % FE_PLAYERS).stick[index & 1] = v < 0 || v >= ROLE_COUNT ? ROLE_STICK : v;
    bind_save();
}
int bind_scheme(int player) { return g_b.scheme[player % FE_PLAYERS]; }
void bind_set_scheme(int player, int v) {
    g_b.scheme[player % FE_PLAYERS] = v < 0 || v >= SCHEME_COUNT ? SCHEME_STANDARD : v;
    bind_save();
}

// ---- the save state buttons
int bind_ss_key(int ss) { return ss >= 0 && ss < SS_COUNT ? g_b.ss_key[ss] : 0; }
void bind_ss_pad(int ss, int* hold, int* btn) {
    *hold = ss >= 0 && ss < SS_COUNT ? g_b.ss_hold[ss] : 0;
    *btn = ss >= 0 && ss < SS_COUNT ? g_b.ss_btn[ss] : 0;
}
// "VIEW + RB" (as printed on the pad used last) or "F5", for the menu's hints; "" if none
const char* bind_ss_text(int ss, int pad) {
    static char buf[4][48];
    static int k;
    char* b = buf[k++ & 3];
    b[0] = 0;
    if (ss < 0 || ss >= SS_COUNT) return b;
    if (!pad) { if (g_b.ss_key[ss]) snprintf(b, 48, "%s", key_name(g_b.ss_key[ss], true)); }
    else if (g_b.ss_btn[ss] && g_b.ss_hold[ss]) snprintf(b, 48, "%s + %s", pad_src_name(g_b.ss_hold[ss]), pad_src_name(g_b.ss_btn[ss]));
    else if (g_b.ss_btn[ss]) snprintf(b, 48, "%s", pad_src_name(g_b.ss_btn[ss]));
    return b;
}
static bool game_uses(int src) {
    for (int pl = 0; pl < FE_PLAYERS; pl++)
        for (int t = 0; t < FB_COUNT; t++) if (layout(pl).pad[t] & (1u << src)) return true;
    return false;
}
int bind_set_ss_pad(int ss, int hold, int btn) {
    if (ss < 0 || ss >= SS_COUNT || btn <= 0 || btn >= SRC_COUNT || hold < 0 || hold >= SRC_COUNT || hold == btn) return 0;
    for (int i = 0; i < SS_COUNT; i++)                  // another save state button on the same buttons loses them
        if (i != ss && g_b.ss_btn[i] == btn && g_b.ss_hold[i] == hold) g_b.ss_hold[i] = g_b.ss_btn[i] = SRC_NONE;
    g_b.ss_hold[ss] = hold;
    g_b.ss_btn[ss] = btn;
    bind_save();
    int warn = 0;
    if (!hold && game_uses(btn)) warn |= 1;
    if (hold && hold != SRC_BACK && hold != SRC_START && game_uses(hold)) warn |= 2;
    return warn;
}
int bind_ss_hold(void) {
    for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_btn[i] && g_b.ss_hold[i]) return g_b.ss_hold[i];
    return SRC_NONE;
}
void bind_set_ss_hold(int src) {
    if (src <= 0 || src >= SRC_COUNT) return;
    for (int i = 0; i < SS_COUNT; i++)
        if (g_b.ss_btn[i] && g_b.ss_hold[i]) {
            if (g_b.ss_btn[i] == src) g_b.ss_btn[i] = g_b.ss_hold[i];   // (swap rather than lose the button)
            g_b.ss_hold[i] = src;
        }
    bind_save();
}

// RENIGHT_FAKEKEY="vk[:from[-to]],...": keys (hex Windows key codes) held at those fe_read_host calls (all of them
// if no frames are given), and the players' Start / coin as the game gets them logged as they change. Coin + Start
// is checked this way, without a keyboard in front (after ReFury's FATFURWA_FAKEKEY).
static unsigned g_fake_frame;
static int fake_key(void) { static int on = -1; if (on < 0) on = getenv("RENIGHT_FAKEKEY") != nullptr; return on; }
static bool fake_down(int vk) {
    const char* e = getenv("RENIGHT_FAKEKEY");
    while (e && *e) {
        char* end;
        const int v = (int)strtol(e, &end, 16);
        unsigned a = 0, b = ~0u;
        if (*end == ':') { a = (unsigned)strtoul(end + 1, &end, 10); if (*end == '-') b = (unsigned)strtoul(end + 1, &end, 10); }
        if (v == vk && g_fake_frame >= a && g_fake_frame <= b) return true;
        e = *end == ',' ? end + 1 : nullptr;
    }
    return false;
}
static bool key(int vk) { return vk > 0 && ((fake_key() && fake_down(vk)) || (GetAsyncKeyState(vk) & 0x8000) != 0); }

bool keys_bound_held(void) {
    if (!video_focused()) return false;
    for (auto& pl : g_b.key) for (int vk : pl) if (key(vk)) return true;
    return false;
}

void fe_controls_load(void) {
    defaults(&g_b);
    load(&g_b, fe_path("controls.ini").c_str());
}

// ---------------------------------------------------------------- what the game sees
static bool our_process_focused() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// An analogue stick aims in proportion (fe_read_sticks; input.cpp turns it into the sight's speed): how far it
// is pushed past the dead zone, rescaled so the dead zone's edge is 0 and full tilt is 1.
static void stick_vec(int16_t sx, int16_t sy, float* vx, float* vy) {
    float x = sx / 32767.0f, y = sy / 32767.0f;
    float m = sqrtf(x * x + y * y);
    *vx = *vy = 0;
    if (m <= g_b.deadzone) return;
    float k = (m - g_b.deadzone) / (1.0f - g_b.deadzone);
    if (k > 1) k = 1;
    *vx = x / m * k;
    *vy = -y / m * k;          // the stick's up is the screen's up
}

// Tests: RENIGHT_TEST_HOLD="1600-1606:a,2500-2530:left,..." holds player 1's named controls (the names
// controls.ini uses) during those frames, as if a key bound to them were down; "lsx-" / "lsx+" push the left
// stick left / right and "rsx-" / "rsx+" the right one. Unlike an --input-script, which names the arcade's
// buttons directly, this goes through the player's bindings.
static void test_hold(bool* raw, int16_t* lx, int16_t* rx) {
    static const char* spec = getenv("RENIGHT_TEST_HOLD");
    if (!spec) return;
    const unsigned frame = hw_frame_number();
    for (const char* p = spec; *p;) {
        unsigned f0 = 0, f1 = 0;
        char name[16] = {0};
        if (sscanf(p, "%u-%u:%15[a-z0-9+-]", &f0, &f1, name) == 3 && frame >= f0 && frame < f1) {
            for (int i = 0; i < FB_COUNT; i++) if (!strcmp(name, k_fb_names[i])) raw[i] = true;
            if (!strcmp(name, "lsx-")) *lx = -32767;
            if (!strcmp(name, "lsx+")) *lx = 32767;
            if (!strcmp(name, "rsx-")) *rx = -32767;
            if (!strcmp(name, "rsx+")) *rx = 32767;
        }
        const char* c = strchr(p, ',');
        if (!c) break;
        p = c + 1;
    }
}

// The save state buttons (fe_menu_host.cpp) are a button held with another (Back + RB by default), or one on its own.
// While a hold button is down the game doesn't see it, nor the buttons that go with it, nor Start / Back (the menu
// is Back + Start); when it's let go with nothing pressed alongside, the game gets a short press of it (Back alone
// still puts a coin in, Start alone still starts). A button that is a save state button on its own is the save
// state's only (the menu says so when it's chosen).
static uint32_t back_chords(int pl, uint32_t held) {
    static uint32_t prev[FE_PLAYERS], down[FE_PLAYERS], used[FE_PLAYERS], pulse_bits[FE_PLAYERS];
    static int pulse[FE_PLAYERS];
    const uint32_t newly = held & ~prev[pl];
    prev[pl] = held;
    uint32_t mask = 0;
    for (int s = 1; s < SRC_COUNT; s++) {
        const uint32_t h = 1u << s;
        uint32_t chord = 0;
        for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_btn[i] && g_b.ss_hold[i] == s) chord |= 1u << g_b.ss_btn[i];
        if (!chord) continue;
        chord |= ((1u << SRC_START) | (1u << SRC_BACK)) & ~h;
        if (held & h) {
            if (!(down[pl] & h)) { down[pl] |= h; used[pl] &= ~h; }
            if (newly & chord) used[pl] |= h;
            mask |= chord | h;
        } else if (down[pl] & h) {
            down[pl] &= ~h;
            if (!(used[pl] & h)) { pulse_bits[pl] |= h; pulse[pl] = 3; }   // a few frames: the game counts the press
        }
    }
    for (int i = 0; i < SS_COUNT; i++) if (g_b.ss_btn[i] && !g_b.ss_hold[i]) mask |= 1u << g_b.ss_btn[i];
    held &= ~mask;
    if (pulse[pl] > 0) { pulse[pl]--; held |= pulse_bits[pl]; }
    else pulse_bits[pl] = 0;
    return held;
}

// Coin + Start on the keyboard opens the menu (arcade cabinets: their encoders send the game keys, no Esc or Tab;
// from ReFury). So the coin key reaches the game when it is let go (a few frames, as Back alone on a pad), unless
// Start came with it; Start goes through as usual, except while the coin key is down. Once the menu has been asked
// for, both keys are hidden from the game until both are let go, so nobody joins. menu_host takes the request.
static bool g_menu_chord_request;
bool bind_take_menu_chord(void) { const bool r = g_menu_chord_request; g_menu_chord_request = false; return r; }
static void coin_start_chord(int pl, bool* raw) {
    static bool coin_down[FE_PLAYERS], used[FE_PLAYERS], latched[FE_PLAYERS];
    static int pulse[FE_PLAYERS];
    const bool coin = raw[FB_COIN], start = raw[FB_START];
    raw[FB_COIN] = false;
    if (latched[pl]) {                                   // after the menu opened: nothing until both are let go
        if (!coin && !start) latched[pl] = false;
        raw[FB_START] = false;
        coin_down[pl] = coin;
        return;
    }
    if (coin && start) {
        g_menu_chord_request = latched[pl] = used[pl] = true;
        raw[FB_START] = false;
        coin_down[pl] = true;
        pulse[pl] = 0;
        return;
    }
    if (coin) { if (!coin_down[pl]) used[pl] = false; coin_down[pl] = true; raw[FB_START] = false; }
    else if (coin_down[pl]) { coin_down[pl] = false; if (!used[pl]) pulse[pl] = 3; }   // the game counts the press
    if (pulse[pl] > 0) { pulse[pl]--; raw[FB_COIN] = true; }
}

// A player's controller buttons (the sticks aim through fe_read_sticks).
static void pad_bits(const PadLayout& L, uint32_t held, bool* b) {
    for (int t = 0; t < FB_COUNT; t++) if (held & L.pad[t]) b[t] = true;
}

void fe_read_host(bool p[FE_PLAYERS][10], bool* service, bool* test) {
    if (!fe_window_active()) pad_poll();       // headless: nobody else polls the controllers
    *service = *test = false;
    g_fake_frame++;
    bool blocked = fe_window_active() && menu_host_input_blocked();
    if (!blocked) {
        bool raw[FE_PLAYERS][FB_COUNT] = {};
        bool focused = fake_key() || fe_window_active() ? video_focused() : our_process_focused();
        if (focused) {
            for (int pl = 0; pl < FE_PLAYERS; pl++)
                for (int i = 0; i < FB_COUNT; i++) raw[pl][i] = key(g_b.key[pl][i]);
            for (int pl = 0; pl < FE_PLAYERS; pl++) coin_start_chord(pl, raw[pl]);
            *service = key('9');
            *test = key(VK_F2);
        }
        for (int pl = 0; pl < FE_PLAYERS; pl++) {
            const PadRaw* pad = player_pad(pl);
            int16_t lx = 0, rx = 0;
            if (pl == 0) test_hold(raw[0], &lx, &rx);
            pad_bits(layout(pl), back_chords(pl, pad ? held_sources(pad) : 0), raw[pl]);
            for (int i = 0; i < FB_COUNT; i++) p[pl][i] = raw[pl][i];
            if (fake_key()) {
                static unsigned last[FE_PLAYERS];
                const unsigned m = (unsigned)raw[pl][FB_START] | (unsigned)raw[pl][FB_COIN] << 1;
                if (m != last[pl]) { last[pl] = m; fe_log("test input p%d frame %u: %s%s", pl + 1, g_fake_frame, m & 1 ? "start " : "", m & 2 ? "coin" : ""); }
            }
        }
    }
    if (g_test_pulse > 0) { g_test_pulse--; *test = true; }
}

int fe_stick_speed(void) { return g_settings.stick_speed >= 25 ? g_settings.stick_speed : 100; }

void fe_read_sticks(float v[FE_PLAYERS][2]) {
    for (int pl = 0; pl < FE_PLAYERS; pl++) v[pl][0] = v[pl][1] = 0;
    if (fe_window_active() && menu_host_input_blocked()) return;
    for (int pl = 0; pl < FE_PLAYERS; pl++) {
        const PadRaw* pad = player_pad(pl);
        int16_t sx[2] = {pad ? pad->lx : (int16_t)0, pad ? pad->rx : (int16_t)0};
        int16_t sy[2] = {pad ? pad->ly : (int16_t)0, pad ? pad->ry : (int16_t)0};
        if (pl == 0) { bool dummy[FB_COUNT] = {}; test_hold(dummy, &sx[0], &sx[1]); }
        // the stick pushed further wins when both aim
        const PadLayout& L = layout(pl);
        float best = 0;
        for (int st = 0; st < 2; st++) {
            if (L.stick[st] != ROLE_STICK) continue;
            float x, y;
            stick_vec(sx[st], sy[st], &x, &y);
            if (x * x + y * y > best) { best = x * x + y * y; v[pl][0] = x; v[pl][1] = y; }
        }
    }
}

// ---------------------------------------------------------------- the menu with the game's own controls
// System > Game buttons in the menu (fe_menu_host.cpp): for cabinets and players who only have their game controls.
// Which game control (FB_*) a key is for, for any player; -1 if none.
int bind_game_control_of_key(int vk) {
    if (vk <= 0) return -1;
    for (int pl = 0; pl < FE_PLAYERS; pl++)
        for (int fb = 0; fb < FB_COUNT; fb++)
            if (g_b.key[pl][fb] == vk) return fb;
    return -1;
}
// The game controls (FB_* bits) held on the players' controllers by their own button settings, leaving out the
// buttons in `ignore` (SRC_* bits: the ones the menu already uses for something).
uint32_t pad_game_controls_held(uint32_t ignore) {
    uint32_t m = 0;
    for (int pl = 0; pl < FE_PLAYERS; pl++) {
        const PadRaw* p = player_pad(pl);
        if (!p) continue;
        const uint32_t held = held_sources(p) & ~ignore;
        const PadLayout& L = layout(pl);
        for (int fb = 0; fb < FB_COUNT; fb++) if (L.pad[fb] & held) m |= 1u << fb;
    }
    return m;
}
