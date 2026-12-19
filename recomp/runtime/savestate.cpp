/* ReNight: save states in files (savefile.h is the front end's side: slots, quick save and load, undo).
 *
 * A state is, byte for byte:
 *   - the game's clock (rt_time) when it was made;
 *   - the game's 64 MB of memory;
 *   - the runtime's variables: sections .rtdata and .rtbss (rtstate.h);
 *   - the part of the save state area in use (arena.h): every object the runtime made (threads, items, the
 *     OS calls' records, the sound chips' voices...) and every game thread's PC stack, with the thread stopped
 *     in it exactly where it was.
 * It is made and loaded in the scheduler between threads (savestate_service), when every game thread is
 * stopped at a wait. Everything it holds is at the same address in every run of the same program (the
 * program is linked at a fixed address, the memory and area are put at fixed addresses), so a state also
 * loads in a later run, provided the program is exactly the one that made it (a fingerprint of its code).
 * What belongs to the PC and this run (the window, the sound device, open files, the log) is not in it.
 *
 * Tests: RENIGHT_STATEFILE="save:N:path;load:M:path" saves / loads at frame N / M (each once). */
#include "savestate.h"
#include "rt.h"
#include "arena.h"
#include "hw.h"
#include "te_hd.h"
#include "frontend/frontend.h"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
void audio_check(const char *when);   /* (audio.cpp, tests) */

extern "C" IMAGE_DOS_HEADER __ImageBase;
void audio_lock();       /* audio.cpp: keeps the sound thread out of the game's sound state */
void audio_unlock();
void te_hd_reset();      /* te.cpp: forget what was recorded for the graphics card */

namespace {

constexpr char MAGIC[8] = {'R', 'E', 'N', 'I', 'G', 'H', 'T', 'S'};
constexpr uint32_t FORMAT = 1;

struct Header {
    char magic[8];
    uint32_t format, flags;
    uint64_t build;                  /* fingerprint of the program's code */
    uint64_t arena_base, guest_base;
    uint64_t mem_len, data_len, bss_len, arena_len;
    uint32_t extra_len, reserved;    /* the front end's part (picture, date), stored as is after this header */
    uint64_t body_len, packed_len;   /* the rest, packed (lz_pack) */
};

bool g_disabled;
void (*g_extra_fn)(std::vector<uint8_t> &) = nullptr;
bool (*g_hold_fn)(void) = nullptr;
std::string g_save_path, g_load_path;
int g_result = 0;
uint32_t g_results = 0;
std::string g_message;

void finish(int result, const std::string &msg) {
    g_result = result; g_results++; g_message = msg;
    rt_log("[state] %s\n", msg.c_str());
}

/* ---- packing: a small LZ77 (the LZ4 idea), from ReBusters 2nd ---- */
std::vector<uint8_t> lz_pack(const uint8_t *src, size_t n) {
    std::vector<uint8_t> out;
    out.reserve(n / 8 + 64);
    std::vector<uint32_t> table(1 << 16, 0xFFFFFFFFu);
    auto hash = [&](size_t at) { uint32_t v; memcpy(&v, src + at, 4); return (v * 2654435761u) >> 16; };
    auto put_len = [&](size_t len) { for (; len >= 255; len -= 255) out.push_back(255); out.push_back((uint8_t)len); };
    size_t anchor = 0, i = 0;
    while (i + 12 <= n) {
        const uint32_t h = hash(i);
        const size_t cand = table[h];
        table[h] = (uint32_t)i;
        if (cand != 0xFFFFFFFFu && i - cand <= 65535 && !memcmp(src + cand, src + i, 4)) {
            size_t m = 4;
            while (i + m < n && src[cand + m] == src[i + m]) m++;
            const size_t lit = i - anchor;
            out.push_back((uint8_t)((lit < 15 ? lit : 15) << 4 | (m - 4 < 15 ? m - 4 : 15)));
            if (lit >= 15) put_len(lit - 15);
            out.insert(out.end(), src + anchor, src + i);
            const size_t off = i - cand;
            out.push_back((uint8_t)off); out.push_back((uint8_t)(off >> 8));
            if (m - 4 >= 15) put_len(m - 4 - 15);
            i += m;
            anchor = i;
        } else i++;
    }
    const size_t lit = n - anchor;
    out.push_back((uint8_t)((lit < 15 ? lit : 15) << 4));
    if (lit >= 15) put_len(lit - 15);
    out.insert(out.end(), src + anchor, src + n);
    return out;
}

bool lz_unpack(const uint8_t *in, size_t n, std::vector<uint8_t> &out, size_t want) {
    out.resize(want);
    size_t i = 0, o = 0;
    auto get_len = [&](size_t len) -> size_t {
        if (len != 15) return len;
        for (;;) { if (i >= n) return SIZE_MAX; const uint8_t b = in[i++]; len += b; if (b != 255) return len; }
    };
    while (i < n) {
        const uint8_t tok = in[i++];
        const size_t lit = get_len(tok >> 4);
        if (lit == SIZE_MAX || lit > n - i || lit > want - o) return false;
        memcpy(out.data() + o, in + i, lit);
        i += lit; o += lit;
        if (i == n) break;
        if (n - i < 2) return false;
        const size_t off = in[i] | (size_t)in[i + 1] << 8;
        i += 2;
        size_t m = get_len(tok & 15);
        if (m == SIZE_MAX || !off || off > o) return false;
        m += 4;
        if (m > want - o) return false;
        for (size_t k = 0; k < m; k++, o++) out[o] = out[o - off];
    }
    return o == want;
}

/* ---- where things are ---- */
const IMAGE_NT_HEADERS *nt() { return (const IMAGE_NT_HEADERS *)((const uint8_t *)&__ImageBase + __ImageBase.e_lfanew); }

bool section(const char *name, uint8_t *&at, size_t &len) {
    const IMAGE_NT_HEADERS *n = nt();
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(n);
    /* The linker can leave several sections of one name (a .rtbss with initialised bytes and a .rtbss without):
       take them all, as one range from the first's start to the last's end, provided no other section lies in
       between (the rest is the page padding after a section, which is mapped too). */
    uint32_t lo = ~0u, hi = 0;
    for (int i = 0; i < n->FileHeader.NumberOfSections; i++)
        if (!strncmp((const char *)sec[i].Name, name, 8)) {
            lo = std::min<uint32_t>(lo, sec[i].VirtualAddress);
            hi = std::max<uint32_t>(hi, sec[i].VirtualAddress + std::max<uint32_t>(sec[i].Misc.VirtualSize, 1));
        }
    if (lo >= hi) return false;
    for (int i = 0; i < n->FileHeader.NumberOfSections; i++)
        if (strncmp((const char *)sec[i].Name, name, 8) && sec[i].VirtualAddress < hi && sec[i].VirtualAddress + sec[i].Misc.VirtualSize > lo)
            return false;
    at = (uint8_t *)&__ImageBase + lo;
    len = hi - lo;
    return true;
}

uint64_t build_fingerprint() {
    static uint64_t h = 0;
    if (h) return h;
    h = 1469598103934665603ull;
    const IMAGE_NT_HEADERS *n = nt();
    const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(n);
    for (int i = 0; i < n->FileHeader.NumberOfSections; i++) {
        if (!(sec[i].Characteristics & IMAGE_SCN_MEM_EXECUTE)) { h ^= sec[i].Misc.VirtualSize; h *= 1099511628211ull; continue; }
        const uint8_t *p = (const uint8_t *)&__ImageBase + sec[i].VirtualAddress;
        const size_t len = sec[i].Misc.VirtualSize & ~(size_t)7;
        for (size_t j = 0; j < len; j += 8) { uint64_t w; memcpy(&w, p + j, 8); h ^= w; h *= 1099511628211ull; }
    }
    h ^= (uint64_t)(uintptr_t)&__ImageBase;
    return h ? h : 1;
}

/* ---- files ---- */
bool write_file(const std::string &path, const std::vector<uint8_t> &data) {
    const std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    if (fclose(f) != 0 || !ok) { remove(tmp.c_str()); return false; }
    if (!MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { remove(tmp.c_str()); return false; }
    return true;
}
bool read_file(const std::string &path, std::vector<uint8_t> &out) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    _fseeki64(f, 0, SEEK_END);
    const long long n = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    out.resize(n > 0 ? (size_t)n : 0);
    const bool ok = n > 0 && fread(out.data(), 1, out.size(), f) == out.size();
    fclose(f);
    return ok;
}
template <class T> void put(std::vector<uint8_t> &b, const T &v) { const uint8_t *p = (const uint8_t *)&v; b.insert(b.end(), p, p + sizeof v); }

void do_save() {
    uint8_t *data, *bss;
    size_t data_len, bss_len;
    if (!section(".rtdata", data, data_len) || !section(".rtbss", bss, bss_len)) return finish(-1, "Save states aren't built into this program");
    std::vector<uint8_t> body;
    double clock;
    size_t used;
    {
        audio_lock();   /* (the sound thread works on the same state) */
        if (getenv("RENIGHT_STATECHECK")) { audio_check("save"); }
        clock = rt_time();
        used = arena_used();
        body.reserve(sizeof clock + PPC_MEM_SIZE + data_len + bss_len + used);
        put(body, clock);
        body.insert(body.end(), ppc_mem, ppc_mem + PPC_MEM_SIZE);
        body.insert(body.end(), data, data + data_len);
        body.insert(body.end(), bss, bss + bss_len);
        body.insert(body.end(), (const uint8_t *)ARENA_BASE, (const uint8_t *)ARENA_BASE + used);
        audio_unlock();
    }
    const std::vector<uint8_t> packed = lz_pack(body.data(), body.size());
    if (getenv("RENIGHT_STATECHECK")) {   /* (tests: the packing gives back what it was given) */
        std::vector<uint8_t> back;
        const bool ok = lz_unpack(packed.data(), packed.size(), back, body.size());
        size_t at = 0;
        while (ok && at < body.size() && back[at] == body[at]) at++;
        rt_log("[statecheck pack: %s, first difference at %zu of %zu]\n", ok ? "unpacks" : "doesn't unpack", at, body.size());
    }
    std::vector<uint8_t> extra;
    if (g_extra_fn) g_extra_fn(extra);

    Header h = {};
    memcpy(h.magic, MAGIC, 8);
    h.format = FORMAT;
    h.build = build_fingerprint();
    h.arena_base = ARENA_BASE; h.guest_base = (uintptr_t)ppc_mem;
    h.mem_len = PPC_MEM_SIZE; h.data_len = data_len; h.bss_len = bss_len; h.arena_len = used;
    h.extra_len = (uint32_t)extra.size();
    h.body_len = body.size();
    h.packed_len = packed.size();
    std::vector<uint8_t> out;
    out.reserve(sizeof h + extra.size() + packed.size());
    put(out, h);
    out.insert(out.end(), extra.begin(), extra.end());
    out.insert(out.end(), packed.begin(), packed.end());
    if (write_file(g_save_path, out))
        finish(1, "Saved (frame " + std::to_string(hw_frame_number()) + ", " + std::to_string((out.size() + 512 * 1024) >> 20) + " MB)");
    else finish(-1, "Could not write the save file");
}

/* Checks the file and puts the game back as it was. Leaves the game untouched if the file can't be used. */
void do_load() {
    std::vector<uint8_t> file;
    if (!read_file(g_load_path, file)) return finish(-1, "No save there");
    Header h;
    if (file.size() < sizeof h) return finish(-1, "The save file is damaged");
    memcpy(&h, file.data(), sizeof h);
    if (memcmp(h.magic, MAGIC, 8) || h.format != FORMAT) return finish(-1, "Not a save file for this game");
    if (h.build != build_fingerprint()) return finish(-1, "This save is from another version of ReNight");
    uint8_t *data, *bss;
    size_t data_len, bss_len;
    if (!section(".rtdata", data, data_len) || !section(".rtbss", bss, bss_len)) return finish(-1, "Save states aren't built into this program");
    if (h.arena_base != ARENA_BASE || h.guest_base != (uintptr_t)ppc_mem || h.mem_len != PPC_MEM_SIZE || h.data_len != data_len ||
        h.bss_len != bss_len || h.arena_len > ARENA_RESERVE || h.flags ||
        h.body_len != sizeof(double) + h.mem_len + h.data_len + h.bss_len + h.arena_len ||
        file.size() != sizeof h + h.extra_len + h.packed_len)
        return finish(-1, "The save file is damaged");
    std::vector<uint8_t> body;
    if (!lz_unpack(file.data() + sizeof h + h.extra_len, h.packed_len, body, h.body_len)) return finish(-1, "The save file is damaged");
    file.clear(); file.shrink_to_fit();
    if (!arena_commit(h.arena_len)) return finish(-1, "Not enough memory to load this save");

    // From here on the game is replaced.
    const uint8_t *p = body.data();
    double clock;
    memcpy(&clock, p, sizeof clock); p += sizeof clock;
    audio_lock();
    arena_lock();
    memcpy(ppc_mem, p, PPC_MEM_SIZE); p += PPC_MEM_SIZE;
    memcpy(data, p, data_len); p += data_len;
    memcpy(bss, p, bss_len); p += bss_len;
    memcpy((void *)ARENA_BASE, p, h.arena_len);
    arena_unlock();
    audio_unlock();
    rt_time_set(clock);
    te_hd_reset();
    if (getenv("RENIGHT_STATECHECK")) { audio_check("load"); }
    finish(2, "Loaded (frame " + std::to_string(hw_frame_number()) + ")");
}

/* Tests: RENIGHT_STATEFILE=save:N:path or load:N:path (several, separated by ';') at frame N, each once. */
void test_requests() {
    static std::vector<std::pair<uint32_t, std::string>> list;   /* second = "s"/"l" + path */
    static bool parsed = false;
    if (!parsed) {
        parsed = true;
        if (const char *e = getenv("RENIGHT_STATEFILE")) {
            std::string s = e;
            size_t at = 0;
            while (at < s.size()) {
                size_t end = s.find(';', at);
                if (end == std::string::npos) end = s.size();
                const std::string item = s.substr(at, end - at);
                const size_t c1 = item.find(':'), c2 = c1 == std::string::npos ? c1 : item.find(':', c1 + 1);
                if (c2 != std::string::npos)
                    list.push_back({(uint32_t)strtoul(item.c_str() + c1 + 1, nullptr, 10), item.substr(0, 1) + item.substr(c2 + 1)});
                at = end + 1;
            }
        }
    }
    for (auto &[frame, what] : list)
        if (frame <= hw_frame_number() && !what.empty()) {
            if (what[0] == 's') g_save_path = what.substr(1);
            else g_load_path = what.substr(1);
            what.clear();
            break;
        }
}

} // namespace

void savestate_disable() { g_disabled = true; }
uint64_t savestate_build_id() { return build_fingerprint(); }   /* (online play: both players run the same build) */

void savestate_service() {
    HostAlloc host;    /* (nothing here belongs to the game's state) */
    test_requests();
    if (g_save_path.empty() && g_load_path.empty()) return;
    if (g_disabled) {
        g_save_path.clear(); g_load_path.clear();
        return finish(-1, "Save states can't be used in this run (see renight.log)");
    }
    /* A save, then a load (both at once: undo keeps the game from before a load). Then, if the menu is open,
       it carries on here until it asks for another save or load, or closes. */
    do {
        if (!g_save_path.empty()) { do_save(); g_save_path.clear(); }
        if (!g_load_path.empty()) { do_load(); g_load_path.clear(); }
    } while (g_hold_fn && g_hold_fn() && savefile_busy());
}

/* ---- the front end's side (savefile.h) ---- */
void savefile_set_extra(void (*fn)(std::vector<uint8_t> &out)) { g_extra_fn = fn; }
void savefile_set_hold(bool (*fn)(void)) { g_hold_fn = fn; }
void savefile_request_save(const std::string &path) { HostAlloc host; g_save_path = path; }
void savefile_request_load(const std::string &path) { HostAlloc host; g_load_path = path; }
bool savefile_busy(void) { return !g_save_path.empty() || !g_load_path.empty(); }
int savefile_last_result(void) { return g_result; }
uint32_t savefile_result_count(void) { return g_results; }
const char *savefile_message(void) { return g_message.c_str(); }

int savefile_peek(const std::string &path, std::vector<uint8_t> &extra) {
    HostAlloc host;
    extra.clear();
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return SAVEFILE_NONE;
    Header h;
    int r = SAVEFILE_DAMAGED;
    if (fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, MAGIC, 8) && h.format == FORMAT && h.extra_len < (16u << 20)) {
        extra.resize(h.extra_len);
        if (fread(extra.data(), 1, extra.size(), f) == extra.size()) r = h.build == build_fingerprint() ? SAVEFILE_OK : SAVEFILE_OTHER_VERSION;
        else extra.clear();
    }
    fclose(f);
    return r;
}

/* ---- online play's snapshots (savestate.h): the game at each frame boundary, kept in memory for a rollback.
   Only what changed is copied. `shadow` is the game's memory as at the newest snapshot; when the next one is
   taken, the pages written since (Windows' write watch on the guest memory and the area) go into the older
   snapshot's undo list with their contents from the shadow, and the shadow takes their new contents. Putting
   snapshot k back: the pages written since the newest come back from the shadow, then each newer snapshot's
   undo list is applied, newest first, down to k's. The runtime's variables (a few KB) are copied whole. ---- */
namespace {
struct Region { uint8_t *base; size_t size; std::vector<uint8_t> shadow; };
struct Snap { uint32_t frame; std::vector<uint8_t> vars; std::vector<uint8_t *> pages; std::vector<uint8_t> undo; };
Region g_reg[2];
std::vector<Snap> g_snaps;     /* oldest first; consecutive boundaries */
bool g_snap_ready;
std::vector<void *> g_dirty;
size_t g_snap_pages, g_snap_count;
const size_t PAGE = 4096;

bool vars_span(uint8_t *&d, size_t &dl, uint8_t *&b, size_t &bl) { return section(".rtdata", d, dl) && section(".rtbss", b, bl); }
void vars_get(std::vector<uint8_t> &out) {
    uint8_t *d, *b; size_t dl, bl;
    if (!vars_span(d, dl, b, bl)) return;
    out.resize(dl + bl);
    memcpy(out.data(), d, dl); memcpy(out.data() + dl, b, bl);
}
void vars_put(const std::vector<uint8_t> &in) {
    uint8_t *d, *b; size_t dl, bl;
    if (!vars_span(d, dl, b, bl) || in.size() != dl + bl) return;
    memcpy(d, in.data(), dl); memcpy(b, in.data() + dl, bl);
}
void regions_now() {
    g_reg[0].base = ppc_mem; g_reg[0].size = PPC_MEM_SIZE;
    g_reg[1].base = (uint8_t *)ARENA_BASE; g_reg[1].size = arena_committed();
    for (Region &r : g_reg) if (r.shadow.size() < r.size) r.shadow.resize(r.size, 0);
}
/* the pages of r written since the last call (and the watch reset) */
void dirty_pages(Region &r) {
    g_dirty.resize(r.size / PAGE + 1);
    ULONG_PTR n = g_dirty.size();
    DWORD gran;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, r.base, r.size, g_dirty.data(), &n, &gran)) n = 0;
    g_dirty.resize(n);
}
}   // namespace

void snap_reset() { HostAlloc host; g_snaps.clear(); g_snap_ready = false; }
size_t snap_pages_copied() { return g_snap_pages; }

bool snap_take(uint32_t frame) {
    HostAlloc host;
    audio_lock();
    regions_now();
    if (!g_snap_ready) {   /* (the first: the shadow is the whole memory) */
        for (Region &r : g_reg) { memcpy(r.shadow.data(), r.base, r.size); ResetWriteWatch(r.base, r.size); }
        g_snaps.clear();
        g_snap_ready = true;
    } else {
        Snap *prev = g_snaps.empty() ? nullptr : &g_snaps.back();
        if (prev) { prev->pages.clear(); prev->undo.clear(); }
        for (Region &r : g_reg) {
            dirty_pages(r);
            for (void *pv : g_dirty) {
                uint8_t *p = (uint8_t *)pv;
                uint8_t *sh = r.shadow.data() + (p - r.base);
                if (prev) { prev->pages.push_back(p); prev->undo.insert(prev->undo.end(), sh, sh + PAGE); }
                memcpy(sh, p, PAGE);
                g_snap_pages++;
            }
        }
    }
    Snap s;
    s.frame = frame;
    vars_get(s.vars);
    g_snaps.push_back(std::move(s));
    if (g_snaps.size() > 16) g_snaps.erase(g_snaps.begin());   /* (the oldest's undo list goes with it) */
    g_snap_count++;
    audio_unlock();
    return true;
}

/* the newest snapshot at or before `frame`; 0 if none */
uint32_t snap_find(uint32_t frame) {
    for (size_t i = g_snaps.size(); i-- > 0;) if (g_snaps[i].frame <= frame) return g_snaps[i].frame;
    return 0;
}

bool snap_restore(uint32_t frame) {
    HostAlloc host;
    size_t k = g_snaps.size();
    for (size_t i = g_snaps.size(); i-- > 0;) if (g_snaps[i].frame == frame) { k = i; break; }
    if (k == g_snaps.size()) return false;
    audio_lock();
    arena_lock();
    regions_now();
    for (Region &r : g_reg) {   /* back to the newest snapshot */
        dirty_pages(r);
        for (void *pv : g_dirty) { uint8_t *p = (uint8_t *)pv; memcpy(p, r.shadow.data() + (p - r.base), PAGE); }
    }
    for (size_t j = g_snaps.size() - 1; j-- > k;) {   /* then back through the newer ones' undo lists */
        const Snap &s = g_snaps[j];
        for (size_t i = 0; i < s.pages.size(); i++) {
            uint8_t *p = s.pages[i];
            Region &r = p >= g_reg[0].base && p < g_reg[0].base + g_reg[0].size ? g_reg[0] : g_reg[1];
            memcpy(p, s.undo.data() + i * PAGE, PAGE);
            memcpy(r.shadow.data() + (p - r.base), p, PAGE);
        }
    }
    vars_put(g_snaps[k].vars);
    g_snaps.resize(k + 1);
    g_snaps[k].pages.clear(); g_snaps[k].undo.clear();
    for (Region &r : g_reg) ResetWriteWatch(r.base, r.size);   /* (our own writes don't count) */
    arena_unlock();
    audio_unlock();
    te_hd_reset();
    return true;
}
