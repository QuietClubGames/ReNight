// Light-gun outputs (Controls > Light-gun outputs; settings gun_outputs, off by default): recoil, damage, ammo
// and life for each player, sent the way MAME sends its "network outputs", so that Hook of the Reaper (and other
// programs that read MAME's outputs) can fire a light gun's recoil or rumble.
//
// From ReBusters 2nd (where it is based on code contributed by jackiebrown098, its GitHub issue 4); the game side
// (where Evil Night keeps ammo and lives) is ReNight's own.
//
// A TCP server on 127.0.0.1 port 8000 (this PC only), up to 8 programs at once. Each gets "mame_start = evilngt",
// "pause = 0/1" and every output's current value, then a line "NAME = value" whenever one changes, and
// "mame_stop = 1" when the setting is turned off or the game closes. The outputs (n = 1, 2, 3):
//   MSOP_Pn_Recoil  1 for 40 ms for each shot the player fires (at least 80 ms apart; a shot fired during the
//                   gap is sent after it, never a burst of old shots)
//   MSOP_Pn_Damage  1 for 100 ms when that player loses a life
//   MSOP_Pn_Ammo    bullets (pistols, 6) or shells (player 2's shotgun), 0 when not playing
//   MSOP_Pn_Life    lives left, 0 when not playing
// Nothing fires while paused (menu, background pause, moving the window), in the attract demo, or online.
// The shots and ammo are also worked out when the setting is off: a mounted Global VR Analog Gun gets its own
// recoil and ammo display from them (fe_mounted.cpp, as in ReBusters 2nd 0.1.13).
//
// Evil Night's memory (found 2026-12-04 by comparing memory dumps, RENIGHT_MEMDUMP): one 0x38-byte block per
// player at 0x1D3275 + n*0x38: +0x04 1 = in the game, +0x08 lives, +0x1C shots fired (counts up for each real
// shot), +0x32 bullets / shells. 0x1D28E3 is 0 while the attract demo plays (1 otherwise).
//
// Diagnostics: env RENIGHT_GUN_OUTPUT_TRACE logs every change and the memory values.
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include "fe_internal.h"
#include "settings.h"
#include "../hw.h"
#include "../netplay.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

void rt_log(const char* fmt, ...);
uint8_t hw_ram_byte(uint32_t addr);         // display.cpp: a byte of the game's memory
bool hw_gun_trigger(int player);            // display.cpp: that player's trigger is held (PC input, 0-2)

namespace {

constexpr int kPlayers = 3;
constexpr int kPort = 8000;
constexpr uint32_t kBlock = 0x1D3275, kStride = 0x38, kNotDemo = 0x1D28E3;

struct Output { const char* name; int value; };
Output g_out[kPlayers * 4] = {
    {"MSOP_P1_Recoil", 0}, {"MSOP_P1_Damage", 0}, {"MSOP_P1_Ammo", 0}, {"MSOP_P1_Life", 0},
    {"MSOP_P2_Recoil", 0}, {"MSOP_P2_Damage", 0}, {"MSOP_P2_Ammo", 0}, {"MSOP_P2_Life", 0},
    {"MSOP_P3_Recoil", 0}, {"MSOP_P3_Damage", 0}, {"MSOP_P3_Ammo", 0}, {"MSOP_P3_Life", 0},
};

struct Client { SOCKET socket; std::string pending; };
std::vector<Client> g_clients;
SOCKET g_listener = INVALID_SOCKET;
bool g_wsa;            // WSAStartup done
bool g_failed;         // could not open the port; tried again only when the setting is turned off and on
bool g_trace;
int g_pause = 0;

struct Player { bool active = false; int ammo = 0, life = 0, shots = 0; ULONGLONG recoil_end = 0, damage_end = 0, next_shot = 0; bool pending = false; };
Player g_players[kPlayers];
uint32_t g_last_frame;

std::string line(const char* name, int value) { return std::string(name) + " = " + std::to_string(value) + "\r"; }

void broadcast(const char* name, int value) {
    for (auto& c : g_clients) c.pending += line(name, value);
}

void set(int i, int value) {
    if (g_out[i].value == value) return;
    g_out[i].value = value;
    broadcast(g_out[i].name, value);
    if (g_trace) rt_log("[gun-output] %s = %d\n", g_out[i].name, value);
}

// take new connections, send what is waiting, drop programs that have gone
void pump(bool accept_new) {
    if (accept_new)
        for (int n = 0; n < 8; n++) {
            SOCKET s = accept(g_listener, nullptr, nullptr);
            if (s == INVALID_SOCKET) break;
            u_long nonblocking = 1;
            int yes = 1;
            if (g_clients.size() >= 8 || ioctlsocket(s, FIONBIO, &nonblocking) == SOCKET_ERROR) { closesocket(s); continue; }
            setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof yes);
            Client c{s, "mame_start = evilngt\r"};
            c.pending += line("pause", g_pause);
            for (auto& o : g_out) c.pending += line(o.name, o.value);
            g_clients.push_back(std::move(c));
            rt_log("[gun-output] a program connected\n");
        }
    for (auto it = g_clients.begin(); it != g_clients.end();) {
        bool dead = it->pending.size() > 65536;
        char buf[512];
        const int r = recv(it->socket, buf, sizeof buf, 0);   // (anything sent to us is ignored)
        if (r == 0 || (r == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK)) dead = true;
        if (!dead && !it->pending.empty()) {
            const int n = send(it->socket, it->pending.data(), (int)it->pending.size(), 0);
            if (n > 0) it->pending.erase(0, n);
            else if (n == 0 || WSAGetLastError() != WSAEWOULDBLOCK) dead = true;
        }
        if (dead) { closesocket(it->socket); it = g_clients.erase(it); }
        else ++it;
    }
}

void stop() {
    if (g_listener == INVALID_SOCKET) return;
    for (int i = 0; i < kPlayers * 4; i++) set(i, 0);
    broadcast("mame_stop", 1);
    for (int i = 0; i < 10; i++) {
        pump(false);
        bool waiting = false;
        for (auto& c : g_clients) waiting |= !c.pending.empty();
        if (!waiting) break;
        Sleep(5);
    }
    for (auto& c : g_clients) { shutdown(c.socket, SD_SEND); closesocket(c.socket); }
    g_clients.clear();
    closesocket(g_listener);
    g_listener = INVALID_SOCKET;
    for (auto& p : g_players) p = Player{};
    rt_log("[gun-output] stopped\n");
}

void at_exit() {
    stop();
    if (g_wsa) WSACleanup();
}

void start() {
    if (!g_wsa) {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data)) { g_failed = true; return; }
        g_wsa = true;
        atexit(at_exit);
    }
    g_listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(kPort);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    u_long nonblocking = 1;
    if (g_listener == INVALID_SOCKET || bind(g_listener, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == SOCKET_ERROR ||
        listen(g_listener, 8) == SOCKET_ERROR || ioctlsocket(g_listener, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        rt_log("[gun-output] could not open port %d (error %d; is another program using it?)\n", kPort, WSAGetLastError());
        if (g_listener != INVALID_SOCKET) closesocket(g_listener);
        g_listener = INVALID_SOCKET;
        g_failed = true;
        return;
    }
    rt_log("[gun-output] listening on 127.0.0.1:%d\n", kPort);
}

}   // namespace

void mounted_feedback_frame(const bool shot[3], const int ammo[3], bool allowed);   // fe_mounted.cpp

// Every displayed frame. The shots and ammo are worked out whether or not the setting is on: mounted Global VR
// guns get their recoil and ammo display from them directly (fe_mounted.cpp).
void gun_outputs_frame(bool paused) {
    bool net = g_settings.gun_outputs != 0;
    if (!net) { stop(); g_failed = false; }
    else if (g_listener == INVALID_SOCKET && !g_failed) start();
    net = net && g_listener != INVALID_SOCKET;
    if (net) pump(true);
    bool shot[kPlayers] = {};
    static int display[kPlayers];
    static const bool trace = getenv("RENIGHT_GUN_OUTPUT_TRACE") != nullptr;   // (also with the setting off)
    g_trace = trace;

    const uint32_t frame = hw_frame_number();
    const ULONGLONG now = GetTickCount64();
    const bool blocked = paused || netplay_active();
    if (g_pause != (int)blocked) { g_pause = blocked; broadcast("pause", g_pause); }
    const bool fresh = frame != g_last_frame;
    const bool went_back = frame < g_last_frame;     // (the machine restarted)
    g_last_frame = frame;
    const bool playing = !blocked && hw_ram_byte(kNotDemo) != 0;

    for (int i = 0; i < kPlayers; i++) {
        Player& p = g_players[i];
        const int o = i * 4;
        const uint32_t b = kBlock + i * kStride;
        const bool joined = hw_ram_byte(b + 0x04) == 1;
        const int life = hw_ram_byte(b + 0x08);
        const int shots = hw_ram_byte(b + 0x1C);
        const int ammo = hw_ram_byte(b + 0x32);
        const bool trigger = hw_gun_trigger(i);
        const bool active = playing && joined && life > 0 && life < 100;
        if (g_trace && fresh && (p.ammo != ammo || p.life != life || p.active != active || p.shots != shots))
            rt_log("[gun-ram] frame %u P%d active %d ammo %d life %d shots %d trigger %d\n", frame, i + 1, (int)active, ammo, life, shots, (int)trigger);
        if (blocked || !playing || went_back || !active) {
            p.recoil_end = 0;
            p.next_shot = 0;
            p.pending = false;
            if (blocked || !playing || went_back) p.damage_end = 0;
        }
        if (fresh && playing && !went_back && p.active) {
            if (life < p.life) p.damage_end = now + 100;
            // a shot: the game counted one more, or a bullet went (only while this player's trigger is held, so
            // the demo and a save state being loaded never kick)
            if (active && trigger && (shots != p.shots || ammo < p.ammo)) p.pending = true;
        }
        if (!trigger) p.pending = false;
        if (active && trigger && !went_back && p.pending && now >= p.next_shot && now >= p.recoil_end && !g_out[o].value) {
            p.recoil_end = now + 40;
            p.next_shot = now + 80;
            p.pending = false;
            shot[i] = true;
        }
        // a Global VR gun's two-digit display: the bullets or shells left (pistols 6, the shotgun 4), 00 when not
        // playing (the demo included); unchanged while paused
        if (!blocked) display[i] = active ? (ammo > 99 ? 99 : ammo) : 0;
        set(o, now < p.recoil_end);
        set(o + 1, now < p.damage_end);
        set(o + 2, active ? ammo : 0);
        set(o + 3, active ? life : 0);
        p.active = active;
        p.ammo = ammo;
        p.life = life;
        p.shots = shots;
    }
    if (net) pump(false);
    // the outputs go by cabinet position; the mounted guns by the PC's players (Controls > Your seat: the PC's
    // first player takes that position, the others the remaining ones in order, as display.cpp seat_of)
    bool pc_shot[kPlayers];
    int pc_display[kPlayers];
    const int seat = g_settings.seat >= 0 && g_settings.seat < kPlayers ? g_settings.seat : 0;
    for (int k = 0; k < kPlayers; k++) {
        int at = seat;
        if (k > 0) { int n = 0; for (at = 0; at < kPlayers; at++) if (at != seat && ++n == k) break; }
        pc_shot[k] = shot[at];
        pc_display[k] = display[at];
    }
    mounted_feedback_frame(pc_shot, pc_display, !netplay_active());
}
