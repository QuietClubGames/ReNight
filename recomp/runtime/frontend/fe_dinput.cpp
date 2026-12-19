// Mounted guns: a joystick's X and Y axes read through DirectInput, which applies the calibration saved in
// Windows' own game controller settings (joy.cpl: Properties > Settings > Calibrate). Arcade mounted guns such
// as the Global VR Analog Gun only use part of their axes' range, and are set up by calibrating them there.
// SDL (fe_input.cpp) finds and names the devices and reads their buttons; this reads the two axes of a device
// given by its path (SDL_JoystickPathForIndex, the same \\?\HID#... path DirectInput reports), when DirectInput
// knows it. Otherwise the caller keeps SDL's own reading.
//
// dinput8.dll is loaded at run time (nothing is linked), with a small data format of our own: X and Y only.
#define DIRECTINPUT_VERSION 0x0800
#include <windows.h>
#include <dinput.h>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

void fe_log(const char* fmt, ...);

namespace {

// (the GUIDs dinput8.lib / dxguid.lib would give, under names of our own)
const GUID k_iid_di8w = {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
const GUID k_guid_x = {0xA36D02E0, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};
const GUID k_guid_y = {0xA36D02E1, 0xC9F3, 0x11CF, {0xBF, 0xC7, 0x44, 0x45, 0x53, 0x54, 0x00, 0x00}};

struct State { LONG x, y; };
DIOBJECTDATAFORMAT g_objs[2] = {
    {&k_guid_x, 0, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0},
    {&k_guid_y, 4, DIDFT_AXIS | DIDFT_ANYINSTANCE, 0},
};
DIDATAFORMAT g_format = {sizeof(DIDATAFORMAT), sizeof(DIOBJECTDATAFORMAT), DIDF_ABSAXIS, sizeof(State), 2, g_objs};

IDirectInput8W* g_di;
bool g_tried;

struct Open { std::wstring path; IDirectInputDevice8W* dev = nullptr; ULONGLONG retry = 0; bool logged = false; };
Open g_open[8];

bool init() {
    if (g_tried) return g_di != nullptr;
    g_tried = true;
    HMODULE h = LoadLibraryA("dinput8.dll");
    if (!h) return false;
    typedef HRESULT(WINAPI * CreateFn)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    auto create = reinterpret_cast<CreateFn>(reinterpret_cast<void*>(GetProcAddress(h, "DirectInput8Create")));
    if (!create || FAILED(create(GetModuleHandleW(nullptr), DIRECTINPUT_VERSION, k_iid_di8w, (void**)&g_di, nullptr))) {
        g_di = nullptr;
        fe_log("[input] DirectInput not available: mounted guns use SDL's reading (calibrate them in the game)");
    }
    return g_di != nullptr;
}

std::wstring widen(const char* s) {
    std::wstring w;
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, nullptr, 0);
    if (n > 1) { w.resize(n - 1); MultiByteToWideChar(CP_UTF8, 0, s, -1, &w[0], n); }
    return w;
}

struct Find { const std::wstring* path; GUID guid; bool found; };
BOOL CALLBACK enum_cb(LPCDIDEVICEINSTANCEW inst, LPVOID ctx) {
    Find* f = static_cast<Find*>(ctx);
    IDirectInputDevice8W* d = nullptr;
    if (FAILED(g_di->CreateDevice(inst->guidInstance, &d, nullptr)) || !d) return DIENUM_CONTINUE;
    DIPROPGUIDANDPATH gp = {};
    gp.diph.dwSize = sizeof gp;
    gp.diph.dwHeaderSize = sizeof gp.diph;
    gp.diph.dwHow = DIPH_DEVICE;
    const bool ok = SUCCEEDED(d->GetProperty(DIPROP_GUIDANDPATH, &gp.diph));
    d->Release();
    if (ok && _wcsicmp(gp.wszPath, f->path->c_str()) == 0) { f->guid = inst->guidInstance; f->found = true; return DIENUM_STOP; }
    return DIENUM_CONTINUE;
}

IDirectInputDevice8W* open(const std::wstring& path) {
    Find f{&path, {}, false};
    g_di->EnumDevices(DI8DEVCLASS_GAMECTRL, enum_cb, &f, DIEDFL_ATTACHEDONLY);
    if (!f.found) return nullptr;
    IDirectInputDevice8W* d = nullptr;
    if (FAILED(g_di->CreateDevice(f.guid, &d, nullptr)) || !d) return nullptr;
    // (no SetCooperativeLevel: non-exclusive and in the background, so the gun is also read behind other windows)
    if (FAILED(d->SetDataFormat(&g_format))) { d->Release(); return nullptr; }
    for (DWORD ofs : {0ul, 4ul}) {
        DIPROPRANGE r = {};
        r.diph.dwSize = sizeof r;
        r.diph.dwHeaderSize = sizeof r.diph;
        r.diph.dwObj = ofs;
        r.diph.dwHow = DIPH_BYOFFSET;
        r.lMin = 0;
        r.lMax = 65535;
        d->SetProperty(DIPROP_RANGE, &r.diph);
        DIPROPDWORD z = {};                         // no dead zone or saturation of our own: the whole calibrated travel
        z.diph.dwSize = sizeof z;
        z.diph.dwHeaderSize = sizeof z.diph;
        z.diph.dwObj = ofs;
        z.diph.dwHow = DIPH_BYOFFSET;
        z.dwData = 0;
        d->SetProperty(DIPROP_DEADZONE, &z.diph);
    }
    d->Acquire();
    return d;
}

}   // namespace

// Joystick place `slot` (0-7) at `path`: its X and Y as 0-65535 with Windows' calibration applied. false: not a
// device DirectInput knows (the caller then keeps SDL's reading).
bool di_read_xy(int slot, const char* path, int raw[2]) {
    if (slot < 0 || slot > 7 || !path || !*path || !init()) return false;
    Open& o = g_open[slot];
    const std::wstring w = widen(path);
    if (o.path != w) {
        if (o.dev) { o.dev->Unacquire(); o.dev->Release(); }
        o = Open{};
        o.path = w;
    }
    if (!o.dev) {
        const ULONGLONG now = GetTickCount64();
        if (now < o.retry) return false;
        o.dev = open(w);
        if (!o.dev) { o.retry = now + 2000; return false; }
        if (!o.logged) { fe_log("[input] mounted gun at %s: read through DirectInput (Windows calibration)", path); o.logged = true; }
    }
    State s = {};
    o.dev->Poll();
    HRESULT hr = o.dev->GetDeviceState(sizeof s, &s);
    if (hr == DIERR_INPUTLOST || hr == DIERR_NOTACQUIRED) {
        o.dev->Acquire();
        o.dev->Poll();
        hr = o.dev->GetDeviceState(sizeof s, &s);
    }
    if (FAILED(hr)) {
        o.dev->Release();
        o.dev = nullptr;
        o.retry = GetTickCount64() + 2000;
        return false;
    }
    raw[0] = s.x < 0 ? 0 : s.x > 65535 ? 65535 : (int)s.x;
    raw[1] = s.y < 0 ? 0 : s.y > 65535 ? 65535 : (int)s.y;
    return true;
}
