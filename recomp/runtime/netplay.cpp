/* ReNight: online play over a direct UDP link (netplay.h; NOTES.md, "Online play"). Adapted from ReBusters 2nd's
 * netplay.cpp (same packets and lobby), in lockstep for now: no frame is played on a guess.
 *
 * Frames and controls. display.cpp calls netplay_frame(F) at the boundary where the frame counter becomes F.
 * This player's controls read there are used for frame F + delay and sent at once, so with a connection faster
 * than the delay the other side has them in time and the game never waits. Frames 1..delay: nothing pressed.
 *
 * Checks. Every CHECK_EVERY frames each side takes a fingerprint of the game's memory at the boundary and sends
 * it; a difference is logged ("OUT OF STEP") with the frame. */
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "rt.h"
#include "te.h"
#include "hw.h"
#include "arena.h"
#include "game_funcs.h"
#include "netplay.h"
#include "savestate.h"
#include "frontend/frontend.h"

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

extern bool rt_det, det_paced, te_skip_drawing;
extern time_t rt_det_date;
uint64_t savestate_build_id();
void gfx_bitmaps(std::vector<std::pair<u32, u32>> &out);   /* hle_gfx.cpp */

namespace {

constexpr uint32_t MAGIC = 0x314E4552;      // "REN1"
constexpr uint32_t PROTO = 1;
constexpr uint32_t HIST = 1024;             // frames of controls remembered (a power of two)
constexpr uint32_t CHECK_EVERY = 60;        // frames between the two games comparing their memory
constexpr double TIMEOUT_MS = 10000;
constexpr int MAX_PRED = 8;                 // frames played on a guess, at most
constexpr double FRAME_MS = 1000.0 / 30.0;  // the game's own frame (it draws 30 a second)
constexpr int SAVE_BYTES = 0x2000 + 0x2000 + 128;   // knvram, rtc, eeprom
constexpr int NV_CHUNK = 1024, NV_CHUNKS = (SAVE_BYTES + NV_CHUNK - 1) / NV_CHUNK;

enum : uint8_t { T_HELLO = 1, T_CONFIG, T_NV, T_READY, T_START, T_INPUT, T_BYE };

#pragma pack(push, 1)
struct Hdr { uint32_t magic; uint8_t type; };
struct Hello { Hdr h; uint32_t proto; uint64_t build, content; uint8_t seat; };
struct Config { Hdr h; uint8_t ok, delay, host_seat, join_seat, chunks; int64_t date; char reason[96]; };
struct NvChunk { Hdr h; uint16_t index, len; uint8_t data[NV_CHUNK]; };
struct Check { uint32_t frame; uint64_t hash; };
struct InputPkt {
    Hdr h;
    uint32_t frame;        // the sender's current frame
    uint32_t ack;          // the sender has the receiver's controls up to this frame
    uint32_t first;        // frame of in[0]
    uint32_t t_send;       // sender's clock (ms), echoed back for the ping
    uint32_t t_echo;       // the receiver's t_send most recently seen, and
    uint16_t hold;         //   how long ago that was (ms)
    uint8_t count, pad;
    Check checks[3];       // the sender's latest memory fingerprints
    uint32_t in[64];
};
#pragma pack(pop)

double now_ms() {
    static LARGE_INTEGER freq, start;
    LARGE_INTEGER t;
    if (!freq.QuadPart) { QueryPerformanceFrequency(&freq); QueryPerformanceCounter(&start); }
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - start.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

// ---------------------------------------------------------------- the link
SOCKET g_sock = INVALID_SOCKET;
sockaddr_in g_peer = {};
bool g_have_peer = false;

// RENIGHT_NET_SIM=delay_ms,jitter_ms,loss_percent[,seed]: a bad connection for tests, applied to what this copy
// sends.
struct Sim { bool on = false; double delay = 0, jitter = 0, loss = 0; uint64_t rng = 0x9E3779B97F4A7C15ull; } g_sim;
struct Delayed { double at; std::vector<uint8_t> data; };
std::vector<Delayed> g_delayed;
double sim_rand() {
    g_sim.rng ^= g_sim.rng << 13; g_sim.rng ^= g_sim.rng >> 7; g_sim.rng ^= g_sim.rng << 17;
    return (double)(g_sim.rng >> 11) / (double)(1ull << 53);
}
void raw_send(const void* p, int len) {
    if (g_have_peer) sendto(g_sock, (const char*)p, len, 0, (const sockaddr*)&g_peer, sizeof g_peer);
}
void send_pkt(const void* p, int len) {
    if (!g_sim.on) { raw_send(p, len); return; }
    if (sim_rand() * 100.0 < g_sim.loss) return;
    g_delayed.push_back({now_ms() + g_sim.delay + sim_rand() * g_sim.jitter,
                         std::vector<uint8_t>((const uint8_t*)p, (const uint8_t*)p + len)});
}
void flush_sim() {
    if (g_delayed.empty()) return;
    const double t = now_ms();
    for (size_t i = 0; i < g_delayed.size();) {
        if (g_delayed[i].at <= t) { raw_send(g_delayed[i].data.data(), (int)g_delayed[i].data.size()); g_delayed.erase(g_delayed.begin() + i); }
        else i++;
    }
}
int recv_pkt(uint8_t* buf, int cap, sockaddr_in* from) {
    int fl = sizeof *from;
    const int got = recvfrom(g_sock, (char*)buf, cap, 0, (sockaddr*)from, &fl);
    return got > 0 ? got : 0;     // nothing waiting, or an error such as "port unreachable" from an earlier send
}
bool same_addr(const sockaddr_in& a, const sockaddr_in& b) {
    return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
}
template <class T> T make(uint8_t type) { T t; memset(&t, 0, sizeof t); t.h.magic = MAGIC; t.h.type = type; return t; }

// ---------------------------------------------------------------- the session
struct Net {
    bool active = false, host = false, peer_left = false;
    int delay = 2, seat[2] = {0, 1};     // seat[0] the host's, seat[1] the joiner's
    uint32_t local[HIST] = {}, remote[HIST] = {};
    uint32_t local_have = 0;       // our controls are known up to this frame
    uint32_t remote_have = 0;      // theirs have arrived up to this frame
    uint32_t peer_ack = 0;         // they have ours up to this frame
    uint32_t sampled = 0;          // newest boundary where our controls were read
    uint32_t frame_in[2] = {};     // the current frame's controls: the host's, the joiner's
    uint32_t used[HIST] = {};      // the other player's controls each frame was played with (maybe a guess)
    uint32_t applied = 0;          // newest frame whose controls the game has been given (on this timeline)
    uint32_t wrong_from = 0;       // earliest frame played with a wrong guess (0 = none)
    bool replaying = false, service = false;
    uint32_t replay_until = 0, replay_from = 0;
    double restore_ms = 0;
    uint32_t rollbacks = 0, replayed = 0, deepest = 0, guessed = 0;
    double replay_ms = 0, replay_t0 = 0, replay_worst = 0, snap_ms = 0;
    uint32_t peer_frame = 0; double peer_frame_at = 0;
    uint32_t echo_t = 0; double echo_at = 0;
    double rtt = -1, last_recv = 0;
    Check mine[16] = {}, theirs[16] = {};
    struct Pending { uint32_t frame; uint64_t hash; } pend[8] = {};   // fingerprints waiting for every earlier frame to be confirmed
    uint32_t mine_n = 0, theirs_n = 0, compared = 0, checks_ok = 0, checks_bad = 0, first_bad = 0;
    uint32_t waits = 0; double wait_ms = 0;
    std::vector<uint8_t> saved;    // the host's save memory: knvram, rtc, eeprom
} n;

uint64_t mem_fingerprint() {
    uint64_t h[4] = {1469598103934665603ull, 0x9E3779B97F4A7C15ull, 0xC2B2AE3D27D4EB4Full, 0x165667B19E3779F9ull};
    // left out: the screen and z buffers (hle_gfx.cpp: they depend on the renderer, and replayed frames aren't drawn)
    static std::vector<std::pair<u32, u32>> skip;
    gfx_bitmaps(skip);
    std::vector<uint8_t> out(1u << 20, 0);   /* (one bit per 32 bytes of the first 32 MB) */
    for (auto &b : skip) for (uint32_t a = b.first & ~31u; a < b.first + b.second && a < (32u << 20); a += 32) out[a >> 8] |= (uint8_t)(1u << ((a >> 5) & 7));
    for (uint32_t i = 0; i + 32 <= (32u << 20); i += 32) {
        if (out[i >> 8] >> ((i >> 5) & 7) & 1) continue;
        uint64_t w[4];
        memcpy(w, ppc_mem + i, 32);
        for (int k = 0; k < 4; k++) h[k] = (h[k] ^ w[k]) * 1099511628211ull;
    }
    return h[0] ^ (h[1] * 3) ^ (h[2] * 5) ^ (h[3] * 7);
}

void bye() {
    if (!n.active || !g_have_peer) return;
    Hdr b = {MAGIC, T_BYE};
    for (int i = 0; i < 3; i++) raw_send(&b, sizeof b);
}

// The session is over (the other player left, or the link dropped). With a window: say so, and go back to
// ordinary play, which means starting the game again. Without one (tests): stop with the message.
[[noreturn]] void stop(const char* why) {
    rt_log("[netplay] %s (frame %u)\n", why, hw_frame_number());
    netplay_finish();
    if (!fe_window_active() || getenv("RENIGHT_QUIT_AT")) { fflush(nullptr); ExitProcess(1); }   /* (tests: no dialog) */
    fe_stall_end();
    while (!fe_dialog_frame("THE ONLINE GAME HAS ENDED", why, "Enter", "Back to ordinary play")) {}
    fe_relaunch("");
}

void compare_checks() {
    for (uint32_t i = 0; i < 16; i++) {
        const Check& a = n.mine[i];
        if (!a.frame || a.frame <= n.compared) continue;
        for (uint32_t j = 0; j < 16; j++) {
            if (n.theirs[j].frame != a.frame) continue;
            if (n.theirs[j].hash == a.hash) n.checks_ok++;
            else if (!n.checks_bad++) {
                n.first_bad = a.frame;
                rt_log("[netplay] OUT OF STEP: the two games' memory differs at frame %u\n", a.frame);
            }
            n.compared = std::max(n.compared, a.frame);
        }
    }
}

void handle(const uint8_t* buf, int len) {
    Hdr h;
    if (len < (int)sizeof h) return;
    memcpy(&h, buf, sizeof h);
    if (h.magic != MAGIC) return;
    if (h.type == T_BYE) { n.peer_left = true; return; }
    if (h.type != T_INPUT) return;
    InputPkt p;
    const int fixed = (int)offsetof(InputPkt, in);
    if (len < fixed) return;
    memset(&p, 0, sizeof p);
    memcpy(&p, buf, std::min(len, (int)sizeof p));
    if (p.count > 64 || len < fixed + p.count * 4) return;
    const double t = now_ms();
    n.last_recv = t;
    if (p.frame >= n.peer_frame) { n.peer_frame = p.frame; n.peer_frame_at = t; }
    if (p.ack > n.peer_ack && p.ack <= n.local_have) n.peer_ack = p.ack;
    if (p.t_echo) {
        const double sample = (double)(uint32_t)((uint32_t)t - p.t_echo) - p.hold;
        if (sample >= 0 && sample < 5000) n.rtt = n.rtt < 0 ? sample : n.rtt * 0.9 + sample * 0.1;
    }
    n.echo_t = p.t_send; n.echo_at = t;
    for (int i = 0; i < p.count; i++) {
        const uint32_t f = p.first + (uint32_t)i;
        if (f != n.remote_have + 1) continue;          // already have it, or a gap (it will be sent again)
        n.remote[f % HIST] = p.in[i];
        n.remote_have = f;
        if (f <= n.applied && n.used[f % HIST] != p.in[i] && (!n.wrong_from || f < n.wrong_from)) n.wrong_from = f;
    }
    for (const Check& c : p.checks) {
        if (!c.frame) continue;
        bool known = false;
        for (const Check& k : n.theirs) known |= k.frame == c.frame;
        if (!known) n.theirs[n.theirs_n++ % 16] = c;
    }
    compare_checks();
}

void poll() {
    flush_sim();
    uint8_t buf[2048];
    sockaddr_in from;
    for (int got; (got = recv_pkt(buf, sizeof buf, &from)) > 0;)
        if (g_have_peer && same_addr(from, g_peer)) handle(buf, got);
}

void send_inputs(uint32_t frame) {
    InputPkt p = make<InputPkt>(T_INPUT);
    const double t = now_ms();
    p.frame = frame;
    p.ack = n.remote_have;
    p.first = n.peer_ack + 1;
    const uint32_t count = std::min<uint32_t>(64, n.local_have - n.peer_ack);
    p.count = (uint8_t)count;
    for (uint32_t i = 0; i < count; i++) p.in[i] = n.local[(p.first + i) % HIST];
    p.t_send = (uint32_t)t ? (uint32_t)t : 1;
    p.t_echo = n.echo_t;
    p.hold = (uint16_t)std::min(65535.0, std::max(0.0, t - n.echo_at));
    for (uint32_t i = 0; i < 3 && i < n.mine_n; i++) p.checks[i] = n.mine[(n.mine_n - 1 - i) % 16];
    send_pkt(&p, (int)offsetof(InputPkt, in) + (int)count * 4);
}

uint64_t fnv(uint64_t h, const void* p, size_t len) {
    for (size_t i = 0; i < len; i++) h = (h ^ ((const uint8_t*)p)[i]) * 1099511628211ull;
    return h;
}
uint64_t file_hash(uint64_t h, const char* path) {
    std::vector<uint8_t> d;
    if (FILE* f = fopen(path, "rb")) {
        uint8_t buf[65536];
        for (size_t got; (got = fread(buf, 1, sizeof buf, f)) > 0;) h = fnv(h, buf, got);
        fclose(f);
    } else h = fnv(h, "none", 4);
    return h;
}
// what both players' games must have alike: the game program as loaded, and the sound data whose lengths the
// game hears back (gun speaker samples, CD music)
uint64_t content_hash() {
    uint64_t h = fnv(1469598103934665603ull, ppc_mem + GAME_TEXT_BASE, GAME_IMAGE_SIZE);
    h = file_hash(h, "data/810a03.16h");
    h = file_hash(h, "data/music.txt");
    return h;
}

// the save memory as the game's devices would read it from rt_nv_dir() (hle_kernel.cpp)
std::vector<uint8_t> read_saved() {
    std::vector<uint8_t> d(SAVE_BYTES, 0);
    memset(d.data() + 0x4000, 0xff, 128);
    struct { const char* file; size_t at, len; } parts[] = {{"knvram.bin", 0, 0x2000}, {"rtc.bin", 0x2000, 0x2000}, {"eeprom.bin", 0x4000, 128}};
    for (auto& p : parts)
        if (FILE* f = fopen((std::string(rt_nv_dir()) + "/" + p.file).c_str(), "rb")) { fread(d.data() + p.at, 1, p.len, f); fclose(f); }
    return d;
}

const char* g_error = "";
bool fail(const char* msg) { g_error = msg; return false; }

uint32_t pack_gun(const GunState& g, bool start, bool coin) {
    return (uint32_t)std::clamp(g.x, 0, 639) | (uint32_t)std::clamp(g.y, 0, 239) << 10 | (g.seen ? 1u << 18 : 0) |
           (g.trigger ? 1u << 19 : 0) | (g.sw ? 1u << 20 : 0) | (start ? 1u << 21 : 0) | (coin ? 1u << 22 : 0);
}
void unpack_gun(uint32_t w, InputState& in, int seat) {
    GunState& g = in.gun[seat];
    g.x = (int)(w & 0x3ff); g.y = (int)(w >> 10 & 0xff);
    g.seen = w >> 18 & 1; g.trigger = w >> 19 & 1; g.sw = w >> 20 & 1;
    in.start[seat] = w >> 21 & 1; in.coin[seat] = w >> 22 & 1;
}

} // namespace

bool netplay_active(void) { return n.active; }
bool netplay_replaying(void) { return n.replaying; }
bool netplay_is_host(void) { return n.host; }
int netplay_my_seat(void) { return n.seat[n.host ? 0 : 1]; }
uint32_t netplay_pack(const InputState& in, int seat) { return pack_gun(in.gun[seat], in.start[seat], in.coin[seat]); }
void netplay_inputs(InputState& in) {
    in = InputState{};
    unpack_gun(n.frame_in[0], in, n.seat[0]);
    unpack_gun(n.frame_in[1], in, n.seat[1]);
}

bool netplay_saved_data(const char* name, std::vector<uint8_t>& data) {
    if (!n.active || n.saved.size() != SAVE_BYTES) return false;
    const std::string s = name;
    if (s == "knvram") data.assign(n.saved.begin(), n.saved.begin() + 0x2000);
    else if (s == "rtc") data.assign(n.saved.begin() + 0x2000, n.saved.begin() + 0x4000);
    else if (s == "eeprom") data.assign(n.saved.begin() + 0x4000, n.saved.end());
    else return false;
    return true;
}
bool netplay_keep_files(void) { return !n.active || n.host; }

void netplay_finish(void) {
    static bool done = false;
    if (done || !n.active) return;
    done = true;
    rt_log("[netplay] %s, seat %d, delay %d: waited %u times (%.0f ms in all), ping %.0f ms; %u frames on a guess, "
           "%u rollbacks, %u frames played again (deepest %u, %.2f ms a frame, longest rollback %.1f ms); snapshots %.2f ms a frame, "
           "%zu pages copied\n", n.host ? "host" : "joined", netplay_my_seat() + 1, n.delay, n.waits, n.wait_ms, n.rtt < 0 ? 0.0 : n.rtt,
           n.guessed, n.rollbacks, n.replayed, n.deepest, n.replayed ? n.replay_ms / n.replayed : 0.0, n.replay_worst,
           n.sampled ? n.snap_ms / n.sampled : 0.0, snap_pages_copied());
    rt_log("[netplay] memory compared with the other player %u times: %u the same, %u different%s\n",
           n.checks_ok + n.checks_bad, n.checks_ok, n.checks_bad,
           n.checks_bad ? (" (first at frame " + std::to_string(n.first_bad) + ")").c_str() : "");
    bye();
}

void netplay_idle(void) {
    if (!n.active) return;
    static double last = 0;
    poll();
    const double t = now_ms();
    if (t - last < 50) return;
    last = t;
    send_inputs(n.sampled);
}

const char* netplay_status(void) {
    static char s[128];
    if (!n.active) return "";
    if (n.rtt < 0) snprintf(s, sizeof s, "Connected: you are player %d", netplay_my_seat() + 1);
    else snprintf(s, sizeof s, "Player %d    ping %.0f ms", netplay_my_seat() + 1, n.rtt);
    return s;
}

int netplay_ping(void) { return n.active && n.rtt >= 0 ? (int)(n.rtt + 0.5) : -1; }

// This PC's address on its own network: the one a packet to the internet would leave from. (Asking Windows
// which that is sends nothing.)
const char* netplay_local_address(void) {
    static char ip[64] = "unknown";
    static double checked = -1e9;
    if (now_ms() - checked < 5000) return ip;
    checked = now_ms();
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return ip;
    const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s != INVALID_SOCKET) {
        sockaddr_in to = {}, me = {};
        to.sin_family = AF_INET; to.sin_port = htons(53);
        inet_pton(AF_INET, "192.0.2.1", &to.sin_addr);
        int len = sizeof me;
        if (!connect(s, (sockaddr*)&to, sizeof to) && !getsockname(s, (sockaddr*)&me, &len) && me.sin_addr.s_addr)
            inet_ntop(AF_INET, &me.sin_addr, ip, sizeof ip);
        closesocket(s);
    }
    WSACleanup();
    return ip;
}

bool netplay_start(const NetplayOptions& opt, const char** error) {
    HostAlloc host;   /* (nothing here is in save states) */
    static char reason[160];
    *error = "";
    auto failed = [&](bool) { *error = g_error; if (g_sock != INVALID_SOCKET) { closesocket(g_sock); g_sock = INVALID_SOCKET; } return false; };

    if (const char* e = getenv("RENIGHT_NET_SIM")) {
        unsigned long long seed = 0;
        if (sscanf(e, "%lf,%lf,%lf,%llu", &g_sim.delay, &g_sim.jitter, &g_sim.loss, &seed) >= 1) {
            g_sim.on = true;
            g_sim.rng ^= seed * 0x2545F4914F6CDD1Dull + GetCurrentProcessId();
            rt_log("[netplay] simulated connection: %.0f ms + up to %.0f ms, %.0f%% of packets lost\n", g_sim.delay, g_sim.jitter, g_sim.loss);
        }
    }
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa)) return failed(fail("Windows networking could not be started."));
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) return failed(fail("A network connection could not be opened."));
    u_long nonblocking = 1;
    ioctlsocket(g_sock, FIONBIO, &nonblocking);

    const uint64_t content = content_hash(), build = savestate_build_id();
    uint8_t buf[2048];
    sockaddr_in from;
    const double t0 = now_ms();
    const bool headless = !fe_window_active();
    const int want_seat = std::clamp(opt.seat, 0, 2);

    if (opt.host) {
        sockaddr_in me = {};
        me.sin_family = AF_INET; me.sin_addr.s_addr = htonl(INADDR_ANY); me.sin_port = htons((u_short)opt.port);
        if (bind(g_sock, (sockaddr*)&me, sizeof me)) {
            snprintf(reason, sizeof reason, "Port %d is already in use on this PC,\nperhaps by another copy of the game.", opt.port);
            return failed(fail(reason));
        }
        rt_log("[netplay] hosting on UDP port %d, waiting for the other player\n", opt.port);
        static char lobby[400];
        snprintf(lobby, sizeof lobby,
                 "Waiting for the other player to join.\n \n"
                 "On the same network, they join:    %s\n"
                 "Over the internet they need your public address, and your\n"
                 "router must forward UDP port %d to this PC.", netplay_local_address(), opt.port);
        n.saved = read_saved();
        Config cfg = make<Config>(T_CONFIG);
        cfg.ok = 1; cfg.delay = (uint8_t)std::clamp(opt.delay, 0, 15); cfg.chunks = NV_CHUNKS;
        cfg.host_seat = (uint8_t)want_seat;
        const time_t now = time(nullptr);
        struct tm lt = {};
        localtime_s(&lt, &now);
        cfg.date = (int64_t)_mkgmtime(&lt);         // the host's local time, as if it were UTC
        double last = -1e9;
        for (bool ready = false; !ready;) {
            for (int got; (got = recv_pkt(buf, sizeof buf, &from)) > 0;) {
                Hdr h;
                if (got < (int)sizeof h) continue;
                memcpy(&h, buf, sizeof h);
                if (h.magic != MAGIC) continue;
                if (h.type == T_HELLO && got >= (int)sizeof(Hello) && !g_have_peer) {
                    Hello he;
                    memcpy(&he, buf, sizeof he);
                    Config no = make<Config>(T_CONFIG);
                    if (he.proto != PROTO || he.build != build)
                        snprintf(no.reason, sizeof no.reason, "The two players have different versions of ReNight.");
                    else if (he.content != content)
                        snprintf(no.reason, sizeof no.reason, "The two players' game files differ.");
                    if (no.reason[0]) {
                        rt_log("[netplay] turned a player away: %s\n", no.reason);
                        sendto(g_sock, (const char*)&no, sizeof no, 0, (sockaddr*)&from, sizeof from);
                        continue;
                    }
                    // the seat they asked for, or (the host's) the next one round
                    int js = std::clamp((int)he.seat, 0, 2);
                    if (js == want_seat) js = (want_seat + 1) % 3;
                    cfg.join_seat = (uint8_t)js;
                    g_peer = from; g_have_peer = true;
                    char ip[64] = "";
                    inet_ntop(AF_INET, &from.sin_addr, ip, sizeof ip);
                    rt_log("[netplay] a player is joining from %s (seat %d)\n", ip, js + 1);
                } else if (h.type == T_READY && g_have_peer && same_addr(from, g_peer)) ready = true;
            }
            if (g_have_peer && now_ms() - last > 200) {
                last = now_ms();
                raw_send(&cfg, sizeof cfg);
                for (int i = 0; i < NV_CHUNKS; i++) {
                    NvChunk c = make<NvChunk>(T_NV);
                    c.index = (uint16_t)i; c.len = (uint16_t)std::min(NV_CHUNK, SAVE_BYTES - i * NV_CHUNK);
                    memcpy(c.data, n.saved.data() + i * NV_CHUNK, c.len);
                    raw_send(&c, sizeof c);
                }
            }
            if (headless && now_ms() - t0 > 60000) return failed(fail("Nobody joined."));
            if (fe_dialog_frame("HOSTING AN ONLINE GAME", lobby, "Esc", "Cancel") == 2) return failed(fail(""));
        }
        Hdr start = {MAGIC, T_START};
        for (int i = 0; i < 3; i++) raw_send(&start, sizeof start);
        n.delay = cfg.delay; rt_det_date = (time_t)cfg.date;
        n.seat[0] = cfg.host_seat; n.seat[1] = cfg.join_seat;
    } else {
        std::string addr = opt.join ? opt.join : "";
        int port = opt.port;
        const size_t colon = addr.rfind(':');
        if (colon != std::string::npos) { port = atoi(addr.c_str() + colon + 1); addr.resize(colon); }
        addrinfo hints = {}, *res = nullptr;
        hints.ai_family = AF_INET; hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(addr.c_str(), std::to_string(port).c_str(), &hints, &res) || !res) {
            snprintf(reason, sizeof reason, "The address \"%s\" was not found.", addr.c_str());
            return failed(fail(reason));
        }
        memcpy(&g_peer, res->ai_addr, sizeof g_peer);
        freeaddrinfo(res);
        g_have_peer = true;
        rt_log("[netplay] joining %s, port %d\n", addr.c_str(), port);
        static char lobby[200];
        snprintf(lobby, sizeof lobby, "Looking for the game at  %s  (port %d).\n \nThe host should be on the waiting screen.", addr.c_str(), port);
        Hello he = make<Hello>(T_HELLO);
        he.proto = PROTO; he.build = build; he.content = content; he.seat = (uint8_t)want_seat;
        Config cfg = {};
        bool have_cfg = false, have_chunk[NV_CHUNKS] = {}, started = false;
        std::vector<uint8_t> nvbuf(SAVE_BYTES, 0);
        double last = -1e9;
        while (!started) {
            for (int got; (got = recv_pkt(buf, sizeof buf, &from)) > 0;) {
                Hdr h;
                if (got < (int)sizeof h || !same_addr(from, g_peer)) continue;
                memcpy(&h, buf, sizeof h);
                if (h.magic != MAGIC) continue;
                if (h.type == T_CONFIG && got >= (int)sizeof(Config)) {
                    memcpy(&cfg, buf, sizeof cfg);
                    cfg.reason[sizeof cfg.reason - 1] = 0;
                    if (!cfg.ok) { snprintf(reason, sizeof reason, "%s", cfg.reason); return failed(fail(reason)); }
                    have_cfg = true;
                } else if (h.type == T_NV && got >= (int)offsetof(NvChunk, data)) {
                    NvChunk c;
                    memset(&c, 0, sizeof c);
                    memcpy(&c, buf, std::min(got, (int)sizeof c));
                    if (c.index < NV_CHUNKS && c.len == std::min(NV_CHUNK, SAVE_BYTES - c.index * NV_CHUNK)) {
                        memcpy(nvbuf.data() + c.index * NV_CHUNK, c.data, c.len);
                        have_chunk[c.index] = true;
                    }
                } else if ((h.type == T_START || h.type == T_INPUT) && have_cfg) started = true;
            }
            bool all = have_cfg;
            for (bool b : have_chunk) all &= b;
            if (now_ms() - last > (all ? 100 : 250)) {
                last = now_ms();
                if (all) { Hdr r = {MAGIC, T_READY}; raw_send(&r, sizeof r); }
                else raw_send(&he, sizeof he);
            }
            if (!all) started = false;
            if (now_ms() - t0 > 30000)
                return failed(fail("There was no answer from that address.\n \nCheck the address, that the host is on the waiting screen,\nand (over the internet) that their router lets the port through."));
            if (fe_dialog_frame("JOINING AN ONLINE GAME", lobby, "Esc", "Cancel") == 2) return failed(fail(""));
        }
        n.saved = nvbuf;
        n.delay = cfg.delay; rt_det_date = (time_t)cfg.date;
        n.seat[0] = cfg.host_seat; n.seat[1] = cfg.join_seat;
    }

    n.host = opt.host;
    n.local_have = n.remote_have = n.peer_ack = (uint32_t)n.delay;   // frames 1..delay: nothing pressed, by agreement
    n.last_recv = now_ms();
    n.active = true;
    rt_det = true;
    det_paced = !headless;
    atexit(netplay_finish);
    rt_log("[netplay] connected: %s, seat %d (the other player seat %d), input delay %d frames\n", n.host ? "hosting" : "joined",
           netplay_my_seat() + 1, n.seat[n.host ? 1 : 0] + 1, n.delay);
    fe_dialog_off();
    static char hello[64];
    snprintf(hello, sizeof hello, "Connected: you are player %d", netplay_my_seat() + 1);
    fe_toast(hello);
    return true;
}

/* A frame boundary, on the game's thread: this player's controls are read (for frame + delay) and sent, then the
   game steps out to the scheduler (netplay_service) and comes back here, perhaps in an earlier frame (a rollback
   puts back the snapshot taken at that frame's boundary, which is this same point), and the frame's controls are
   set. */
void netplay_frame(uint32_t frame) {
    if (!n.active) return;
    {
        HostAlloc host;
        if (!n.replaying && n.sampled < frame) {       // first time at this boundary: our controls, for frame + delay
            n.sampled = frame;
            extern InputState input_get_local();
            const uint32_t bits = netplay_pack(input_get_local(), netplay_my_seat());
            for (uint32_t f = n.local_have + 1; f <= frame + (uint32_t)n.delay; f++) n.local[f % HIST] = bits;
            n.local_have = frame + (uint32_t)n.delay;
        }
        if (!n.replaying) send_inputs(frame);
    }
    n.service = true;
    thread_yield();
    // (here again after the scheduler's netplay_service, in this frame or, after a rollback, an earlier one)
    const uint32_t f = hw_frame_number();
    const uint32_t mine = f <= n.local_have ? n.local[f % HIST] : 0;
    const uint32_t theirs = n.remote[(f <= n.remote_have ? f : n.remote_have) % HIST];   // or a guess: the last seen
    if (f > n.remote_have && !n.replaying) n.guessed++;
    n.used[f % HIST] = theirs;
    n.applied = f;
    n.frame_in[n.host ? 0 : 1] = mine;
    n.frame_in[n.host ? 1 : 0] = theirs;
}

/* Memory checks: a fingerprint of the game at a check boundary counts once every earlier frame has been played
   with the real controls (all have arrived, and none was guessed wrong); until then it waits in `pend`, and a
   rollback to before it drops it (the replay works it out again). */
static void publish_checks() {
    for (auto &p : n.pend)
        if (p.frame && n.remote_have + 1 >= p.frame && (!n.wrong_from || n.wrong_from >= p.frame)) {
            n.mine[n.mine_n++ % 16] = {p.frame, p.hash};
            p.frame = 0;
            compare_checks();
        }
}
static void note_check(uint32_t frame) {
    if (frame % CHECK_EVERY == 0) {
        auto *slot = &n.pend[0];
        for (auto &p : n.pend) if (p.frame == frame || !p.frame || p.frame < slot->frame) { slot = &p; if (p.frame == frame) break; }
        *slot = {frame, mem_fingerprint()};
    }
    publish_checks();
}

/* rt_main.cpp's scheduler, between threads, after a boundary: waits for the other player's controls if they're
   too far behind, puts a snapshot back if a guess turned out wrong, and takes this boundary's snapshot. */
void netplay_service(void) {
    if (!n.active || !n.service) return;
    HostAlloc host;
    n.service = false;
    const uint32_t frame = hw_frame_number();
    if (n.replaying) {
        note_check(frame);
        if (frame < n.replay_until) { const double t = now_ms(); snap_take(frame); n.snap_ms += now_ms() - t; return; }
        n.replaying = false;                           // back at the present
        te_skip_drawing = false;
        const double took = now_ms() - n.replay_t0;
        n.replay_ms += took;
        n.replay_worst = std::max(n.replay_worst, took);
        if (getenv("RENIGHT_NET_TRACE")) rt_log("[netplay] rollback to %u: %u frames again in %.1f ms (putting back %.1f ms)]" "%c", n.replay_from, frame - n.replay_from, took, n.restore_ms, 10);
    }
    const double t0 = now_ms();
    double resent = t0;
    bool waited = false;
    for (;;) {
        poll();
        if (n.peer_left) stop("The other player left the game.");
        // a wrong guess for a frame already played: back to that frame's snapshot, and play on from there
        if (n.wrong_from && n.wrong_from < frame) {
            const uint32_t k = n.wrong_from;
            if (snap_find(k) != k) stop("The game could not be put back far enough (internal).");
            n.replay_t0 = now_ms();
            snap_restore(k);                           // the frame counter is k again
            te_skip_drawing = true;
            n.restore_ms = now_ms() - n.replay_t0;
            n.rollbacks++;
            n.replayed += frame - k;
            n.deepest = std::max(n.deepest, frame - k);
            n.replaying = true;
            n.replay_until = frame;
            n.replay_from = k;
            n.wrong_from = 0;
            for (auto &p : n.pend) if (p.frame > k) p.frame = 0;   // worked out on a wrong guess: again in the replay
            return;
        }
        if (frame <= n.remote_have) break;                                    // their controls are here
        if (frame - n.remote_have <= (uint32_t)MAX_PRED) break;               // play on with a guess
        waited = true;
        const double t = now_ms();
        if (t - resent > 8) { send_inputs(frame); resent = t; }
        if (t - n.last_recv > TIMEOUT_MS) stop("The connection to the other player was lost.");
        if (t - t0 > 400) fe_stall_frame("Waiting for the other player");      // long enough to be worth saying
        else { fe_wait_pump(); Sleep(1); }
    }
    fe_stall_end();
    if (waited) { n.waits++; n.wait_ms += now_ms() - t0; }
    note_check(frame);
    const double t = now_ms();
    snap_take(frame);
    n.snap_ms += now_ms() - t;
    // a side that is ahead of the other gives it a moment (each works that out from the frame numbers it is sent)
    if (n.rtt >= 0 && n.peer_frame) {
        const double theirs = n.peer_frame + (now_ms() - n.peer_frame_at + n.rtt / 2) / FRAME_MS;
        const double ahead = (double)frame - theirs;
        if (ahead > 0.5) {
            const double t1 = now_ms();
            Sleep((DWORD)std::min(8.0, ahead * 3.0));
            rt_time_skip((now_ms() - t1) / 1000.0);   // (so the real-time pacing doesn't make it up again)
        }
    }
}
