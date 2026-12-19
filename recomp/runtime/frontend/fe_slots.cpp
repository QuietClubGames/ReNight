// Save states for the player: 8 slots with a picture each, quick save and quick load, and undo for a load.
//
// The state itself is runtime/savefile.cpp's (the whole machine plus the game's place in the recompiled code,
// valid in later runs). This file adds what the player sees: the slot files in the "saves" folder next to the
// exe, a small picture of the moment and the date stored at the start of each file, the slot the quick keys
// use (settings.ini save_slot), and the messages.
//
//   quick save   F5, or Back + RB            into the chosen slot
//   quick load   F8, or Back + LB            from the chosen slot (the game from before the load is kept: undo)
//   choose slot  F6 / F7, or Back + D-pad left / right
//   undo a load  F4, or Back + LT            back to the game as it was before the last load (again: redo)
//   the slots    F1, or Back + Y             the menu's SAVES page: all 8 with their pictures
// Off during online play: both players' games must stay the same.
// (Back is the controller's View / Share / Select / − button.) Copied from ReFury, which has the same design.
#include "fe_internal.h"
#include "settings.h"
#include "ui.h"
#include "../savefile.h"
#include "../netplay.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>

namespace {

constexpr char EXTRA_MAGIC[4] = {'R', 'B', 'X', '1'};
struct ExtraHead {
    char magic[4];
    int64_t when;               // time() when saved
    char reserved[16];
    uint16_t w, h;              // the picture (BGR) after this header, w x h; 0 x 0 = none
};

struct Info {
    int state = SAVEFILE_NONE;  // SAVEFILE_*
    int64_t when = 0;
    char when_text[48] = "";
    bool picture = false;
};
Info g_info[NUM_SLOTS + 1];      // [1..8]
bool g_info_read = false;

// the picture of the frame being saved (slots_take_picture)
bool g_pic_want = false;
std::vector<uint8_t> g_pic;
int g_pic_w = 0, g_pic_h = 0;

enum { OP_NONE, OP_SAVE, OP_LOAD, OP_UNDO };
int g_op = OP_NONE, g_op_slot = 0;
uint32_t g_op_count = 0;         // savefile_result_count() when it was asked for

std::string saves_dir() { return fe_path("saves"); }
std::string slot_path(int n) { char b[32]; snprintf(b, sizeof b, "\\slot%d.state", n); return saves_dir() + b; }
std::string undo_path() { return saves_dir() + "\\undo.state"; }
std::string undo_next_path() { return saves_dir() + "\\undo_next.state"; }

void make_dir() { CreateDirectoryA(saves_dir().c_str(), nullptr); }

void refresh(int n) {
    Info& in = g_info[n];
    std::vector<uint8_t> extra;
    in = Info();
    in.state = savefile_peek(slot_path(n), extra);
    ExtraHead h;
    if (in.state != SAVEFILE_NONE && extra.size() >= sizeof h && !memcmp(extra.data(), EXTRA_MAGIC, 4)) {
        memcpy(&h, extra.data(), sizeof h);
        in.when = h.when;
        const time_t t = (time_t)h.when;
        struct tm lt;
        if (localtime_s(&lt, &t) == 0) {
            SYSTEMTIME st = {};
            st.wYear = (WORD)(lt.tm_year + 1900); st.wMonth = (WORD)(lt.tm_mon + 1); st.wDay = (WORD)lt.tm_mday;
            st.wHour = (WORD)lt.tm_hour; st.wMinute = (WORD)lt.tm_min;
            char d[32] = "", tm[16] = "";
            GetDateFormatA(LOCALE_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, d, sizeof d);
            GetTimeFormatA(LOCALE_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, tm, sizeof tm);
            snprintf(in.when_text, sizeof in.when_text, "%s  %s", d, tm);
        }
        const size_t px = (size_t)h.w * h.h * 3;
        if (h.w && h.h && h.w <= THUMB_W && h.h <= THUMB_H && extra.size() >= sizeof h + px) {
            uip_thumb_set(n - 1, extra.data() + sizeof h, h.w, h.h);
            in.picture = true;
        }
    }
    if (!in.picture) uip_thumb_set(n - 1, nullptr, 0, 0);
}

void refresh_all() {
    g_info_read = true;
    for (int n = 1; n <= NUM_SLOTS; n++) refresh(n);
}

// savefile.cpp asks for this while saving: the date and the picture go at the start of the file.
void make_extra(std::vector<uint8_t>& out) {
    ExtraHead h = {};
    memcpy(h.magic, EXTRA_MAGIC, 4);
    h.when = (int64_t)time(nullptr);
    if (!g_pic.empty()) { h.w = (uint16_t)g_pic_w; h.h = (uint16_t)g_pic_h; }
    out.resize(sizeof h);
    memcpy(out.data(), &h, sizeof h);
    out.insert(out.end(), g_pic.begin(), g_pic.end());
}

// savefile.cpp, after a save or a failed load asked for from the menu (the game waits in the menu): keep the
// menu going until it asks for the next save or load (true) or closes (false).
bool hold(void) {
    if (!ui_menu_wants_pause()) return false;
    fe_hold_paused();
    return savefile_busy();
}

const char* state_word(int state) {
    return state == SAVEFILE_OTHER_VERSION ? "from another version of the game" : state == SAVEFILE_DAMAGED ? "damaged" : "empty";
}

void popup(int n, const char* line) {
    char title[32];
    snprintf(title, sizeof title, "Slot %d", n);
    ui_slot_popup(n - 1, title, line);
}

} // namespace

void slots_init(void) {
    savefile_set_extra(make_extra);
    savefile_set_hold(hold);
}

int slots_allowed(void) { return !netplay_active(); }
int slots_selected(void) { return g_settings.save_slot >= 1 && g_settings.save_slot <= NUM_SLOTS ? g_settings.save_slot : 1; }

int slot_state(int n) {
    if (!g_info_read) refresh_all();
    return n >= 1 && n <= NUM_SLOTS ? g_info[n].state : SAVEFILE_NONE;
}
const char* slot_when(int n) {
    if (!g_info_read) refresh_all();
    return n >= 1 && n <= NUM_SLOTS ? g_info[n].when_text : "";
}
int slot_has_picture(int n) { return n >= 1 && n <= NUM_SLOTS && g_info[n].picture; }

bool slots_picture_wanted(void) { return g_pic_want; }

// A copy of the frame being saved, shrunk to THUMB_H lines (BGRA in, BGR kept). `aspect` is the shape it is
// shown in (the arcade's pixels aren't square).
void slots_take_picture(const uint8_t* bgra, int pitch, int w, int h, float aspect) {
    g_pic_want = false;
    if (!bgra || w <= 0 || h <= 0) return;
    int tw = (int)(THUMB_H * aspect + 0.5f), th = THUMB_H;
    if (tw > THUMB_W) { tw = THUMB_W; th = (int)(THUMB_W / aspect + 0.5f); }
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    g_pic.assign((size_t)tw * th * 3, 0);
    g_pic_w = tw; g_pic_h = th;
    for (int y = 0; y < th; y++) {
        const int y0 = y * h / th, y1 = std::max(y0 + 1, (y + 1) * h / th);
        for (int x = 0; x < tw; x++) {
            const int x0 = x * w / tw, x1 = std::max(x0 + 1, (x + 1) * w / tw);
            uint32_t sb = 0, sg = 0, sr = 0, n = 0;
            for (int yy = y0; yy < y1; yy++) {
                const uint8_t* p = bgra + (size_t)yy * pitch + (size_t)x0 * 4;
                for (int xx = x0; xx < x1; xx++, p += 4) { sb += p[0]; sg += p[1]; sr += p[2]; n++; }
            }
            uint8_t* d = &g_pic[((size_t)y * tw + x) * 3];
            d[0] = (uint8_t)(sb / n); d[1] = (uint8_t)(sg / n); d[2] = (uint8_t)(sr / n);
        }
    }
}

static bool busy_or_off(void) {
    if (!slots_allowed()) { ui_toast("Save states are off during online play"); return true; }
    if (g_op != OP_NONE || savefile_busy()) return true;
    return false;
}

void slot_save(int n) {
    if (n < 1 || n > NUM_SLOTS || busy_or_off()) return;
    make_dir();
    g_pic.clear();
    g_pic_want = true;             // the frame on screen now (taken while it is drawn, before the menu goes on it)
    g_op = OP_SAVE; g_op_slot = n; g_op_count = savefile_result_count();
    savefile_request_save(slot_path(n));
}

void slot_load(int n) {
    if (n < 1 || n > NUM_SLOTS || busy_or_off()) return;
    const int st = slot_state(n);
    if (st != SAVEFILE_OK) {
        char b[96];
        snprintf(b, sizeof b, "Slot %d is %s", n, state_word(st));
        ui_toast(b);
        return;
    }
    make_dir();
    g_op = OP_LOAD; g_op_slot = n; g_op_count = savefile_result_count();
    savefile_request_save(undo_path());     // the game as it is now, for undo
    savefile_request_load(slot_path(n));
}

void slot_delete(int n) {
    if (n < 1 || n > NUM_SLOTS) return;
    DeleteFileA(slot_path(n).c_str());
    refresh(n);
    char b[48];
    snprintf(b, sizeof b, "Slot %d deleted", n);
    ui_toast(b);
}

void slots_quick_save(void) { slot_save(slots_selected()); }
void slots_quick_load(void) { slot_load(slots_selected()); }

void slots_undo(void) {
    if (busy_or_off()) return;
    std::vector<uint8_t> extra;
    if (savefile_peek(undo_path(), extra) != SAVEFILE_OK) { ui_toast("No load to undo"); return; }
    g_op = OP_UNDO; g_op_slot = 0; g_op_count = savefile_result_count();
    savefile_request_save(undo_next_path());   // so undo again puts the load back (redo)
    savefile_request_load(undo_path());
}

void slots_step(int dir) {
    int n = slots_selected() + dir;
    if (n < 1) n = NUM_SLOTS;
    if (n > NUM_SLOTS) n = 1;
    g_settings.save_slot = n;
    fe_settings_changed();
    const int st = slot_state(n);
    popup(n, st == SAVEFILE_OK ? slot_when(n) : st == SAVEFILE_NONE ? "Empty" : st == SAVEFILE_OTHER_VERSION ? "Another version" : "Damaged");
}

// Once per displayed frame: what the last save or load did.
void slots_frame(void) {
    if (g_op == OP_NONE || savefile_busy() || savefile_result_count() == g_op_count) return;
    const int r = savefile_last_result();
    const int op = g_op, n = g_op_slot;
    g_op = OP_NONE;
    char b[96];
    if (op == OP_SAVE) {
        refresh(n);
        if (r == 1) popup(n, "Saved");
        else { snprintf(b, sizeof b, "Slot %d: %s", n, savefile_message()); ui_toast(b); }
    } else if (op == OP_LOAD) {
        if (r == 2) {
            const char *k = bind_ss_text(SS_UNDO, 0), *p = bind_ss_text(SS_UNDO, 1);
            if (*k && *p) snprintf(b, sizeof b, "Loaded   (undo: %s / %s)", k, p);
            else if (*k || *p) snprintf(b, sizeof b, "Loaded   (undo: %s)", *k ? k : p);
            else snprintf(b, sizeof b, "Loaded");
            popup(n, b);
        }
        else { snprintf(b, sizeof b, "Slot %d: %s", n, savefile_message()); ui_toast(b); }
    } else if (op == OP_UNDO) {
        if (r == 2) {
            MoveFileExA(undo_next_path().c_str(), undo_path().c_str(), MOVEFILE_REPLACE_EXISTING);
            ui_toast("Load undone");
        } else ui_toast(savefile_message());
    }
}
