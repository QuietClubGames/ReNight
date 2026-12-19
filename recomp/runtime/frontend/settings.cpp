// Player settings (settings.ini).
//
// Adapted from ReLayer (port/ui/settings.c), Copyright (c) 2026 The ReLayer project, MIT License
// (see LICENSE-ReLayer.txt in this folder).
#include "../product.h"
#include "settings.h"
#include <cstddef>
#include <cstdio>
#include <cstring>

Settings g_settings;

void settings_defaults(Settings* s) {
    memset(s, 0, sizeof *s);
    s->window_size = 2;            // 1280x960: four screen lines per arcade line
    s->enhanced = 1;
    s->wide_2d = 1;
    s->volume = 100;
    s->music_volume = 100;
    s->effects_volume = 100;
    s->gun_speaker = 50;           // the old "Quiet": see l7a1045.cpp, k_out_mix
    s->bg_sound = 1;               // as before: the sound carries on behind other windows
    s->bg_pause = 0;               // off: the owner doesn't want the game stopping by itself (System page to turn on)
    s->menu_mouse = 1;             // on (owner, 2026-12-04): the players hold a mouse or a gun
    s->menu_style = 2;             // Tabs (owner, 2026-12-04, all five recomps)
    s->region = REGION_USA;        // English by default; Japanese stays selectable
    s->online_delay = 2;
    s->online_port = 7600;
    s->save_slot = 1;
    s->mouse_speed = 100;
    s->show_crosshairs = 1;
    s->gun_flash = 1;
    s->menu_game_buttons = 1;
    s->stick_speed = 100;
    s->mouse_fire = 0; s->mouse_reload = 1; s->mouse_bomb = 2; s->mouse_coin = 3; s->mouse_start = 4;
    for (int p = 0; p < 3; p++) {
        s->mount_dev[p] = p;   // player 1 "Mounted gun 1", player 2 "Mounted gun 2"...
        // trigger button 1, reload 2, tilt / pump 3: also the Global VR Analog Gun's layout
        s->mount_fire[p] = 0; s->mount_reload[p] = 1; s->mount_tilt[p] = 2; s->mount_coin[p] = 32; s->mount_start[p] = 32;
        s->mount_recoil[p] = 1; s->mount_ammo_display[p] = 1; s->mount_steady[p] = 1;
    }
}

int settings_quality_scale(int q) {
    static const int k[] = {0, 2, 3, 4, 6, 8, 1};
    return q >= 0 && q < 7 ? k[q] : 0;
}

const char* settings_region_bios(int region) {
    switch (region) {
    case REGION_JAPAN: return "brom1.bin";
    case REGION_WORLD: return "bios_export.bin";
    case REGION_KOREA: return "bios_korea.bin";
    default: return "bios_us.bin";
    }
}

static const struct { const char* key; size_t ofs; int lo, hi; } k_fields[] = {
    {"display_mode", offsetof(Settings, display_mode), 0, 2},
    {"window_size", offsetof(Settings, window_size), 0, 5},
    {"monitor", offsetof(Settings, monitor), 0, 16},
    {"sides", offsetof(Settings, sides), 0, 2},
    {"picture_shape", offsetof(Settings, aspect), 0, 2},     // (3, widescreen, not offered for this game)
    {"widescreen_hud_edges", offsetof(Settings, hud_edges), 0, 1},
    {"widescreen_2d", offsetof(Settings, wide_2d), 0, 1},
    {"enhanced_graphics", offsetof(Settings, enhanced), 0, 1},
    {"quality", offsetof(Settings, quality), 0, 6},
    {"screen_filter", offsetof(Settings, filter), 0, 4},
    {"frame_pacing", offsetof(Settings, pacing), 0, 1},
    {"graphics_card", offsetof(Settings, gpu), 0, 16},
    {"show_fps", offsetof(Settings, show_fps), 0, 1},
    {"volume", offsetof(Settings, volume), 0, 100},
    {"music_volume", offsetof(Settings, music_volume), 0, 100},
    {"effects_volume", offsetof(Settings, effects_volume), 0, 100},
    {"mute", offsetof(Settings, mute), 0, 1},
    {"gun_speaker_volume", offsetof(Settings, gun_speaker), 0, 100},   // (was "gun_speaker": Off / Quiet / Full, see settings_set)
    {"sound_in_background", offsetof(Settings, bg_sound), 0, 1},
    {"pause_in_background", offsetof(Settings, bg_pause), 0, 1},
    {"pause_menu_style", offsetof(Settings, menu_style), 0, 2},   // (was "menu_style": renamed so earlier installs start on Tabs once)
    {"menu_mouse", offsetof(Settings, menu_mouse), 0, 1},
    {"region", offsetof(Settings, region), 0, REGION_COUNT - 1},
    {"online_delay", offsetof(Settings, online_delay), 0, 6},
    {"online_port", offsetof(Settings, online_port), 1024, 65535},
    {"save_slot", offsetof(Settings, save_slot), 1, 8},
    {"mice", offsetof(Settings, mice), 0, 1},
    {"mouse_speed", offsetof(Settings, mouse_speed), 25, 400},
    {"seat", offsetof(Settings, seat), 0, 2},
    {"gun_flash", offsetof(Settings, gun_flash), 0, 2},
    {"show_crosshairs", offsetof(Settings, show_crosshairs), 0, 1},
    {"gun_outputs", offsetof(Settings, gun_outputs), 0, 1},
    {"menu_game_buttons", offsetof(Settings, menu_game_buttons), 0, 1},
    {"cheat_lives", offsetof(Settings, cheat_lives), 0, 1},
    {"cheat_ammo", offsetof(Settings, cheat_ammo), 0, 1},
    {"cheat_credits", offsetof(Settings, cheat_credits), 0, 1},
    {"stick_speed", offsetof(Settings, stick_speed), 25, 300},
    {"gun_border", offsetof(Settings, gun_border), 0, 3},
    {"mouse_fire", offsetof(Settings, mouse_fire), 0, 5},
    {"mouse_reload", offsetof(Settings, mouse_reload), 0, 5},
    {"mouse_bomb", offsetof(Settings, mouse_bomb), 0, 5},
    {"mouse_coin", offsetof(Settings, mouse_coin), 0, 5},
    {"mouse_start", offsetof(Settings, mouse_start), 0, 5},
    // mounted guns, per player (fe_mounted.cpp; buttons 0-31 = button 1-32, 32 = none)
#define MOUNTED_KEYS(n, p) \
    {"p" #n "_gun_type", offsetof(Settings, gun_type[p]), 0, 1}, \
    {"p" #n "_mounted_device", offsetof(Settings, mount_dev[p]), 0, 7}, \
    {"p" #n "_mounted_axes", offsetof(Settings, mount_axes[p]), 0, 3}, \
    {"p" #n "_mounted_reverse_x", offsetof(Settings, mount_flip_x[p]), 0, 1}, \
    {"p" #n "_mounted_reverse_y", offsetof(Settings, mount_flip_y[p]), 0, 1}, \
    {"p" #n "_mounted_fire", offsetof(Settings, mount_fire[p]), 0, 32}, \
    {"p" #n "_mounted_reload", offsetof(Settings, mount_reload[p]), 0, 32}, \
    {"p" #n "_mounted_tilt", offsetof(Settings, mount_tilt[p]), 0, 32}, \
    {"p" #n "_mounted_coin", offsetof(Settings, mount_coin[p]), 0, 32}, \
    {"p" #n "_mounted_start", offsetof(Settings, mount_start[p]), 0, 32}, \
    {"p" #n "_mounted_recoil", offsetof(Settings, mount_recoil[p]), 0, 1}, \
    {"p" #n "_mounted_ammo_display", offsetof(Settings, mount_ammo_display[p]), 0, 1}, \
    {"p" #n "_mounted_steady", offsetof(Settings, mount_steady[p]), 0, 3}, \
    {"p" #n "_mounted_cal_left", offsetof(Settings, mount_cal[p][0]), 0, 65535}, \
    {"p" #n "_mounted_cal_top", offsetof(Settings, mount_cal[p][1]), 0, 65535}, \
    {"p" #n "_mounted_cal_right", offsetof(Settings, mount_cal[p][2]), 0, 65535}, \
    {"p" #n "_mounted_cal_bottom", offsetof(Settings, mount_cal[p][3]), 0, 65535},
    MOUNTED_KEYS(1, 0)
    MOUNTED_KEYS(2, 1)
    MOUNTED_KEYS(3, 2)
#undef MOUNTED_KEYS
};

// The one setting that is text: an address for online play. Only the characters an address can have are kept.
static void set_address(Settings* s, const char* v) {
    size_t n = 0;
    for (; *v && n + 1 < sizeof s->online_address; v++) {
        const char c = *v;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == ':' || c == '-') s->online_address[n++] = c;
        else if (c >= 'A' && c <= 'Z') s->online_address[n++] = (char)(c + 32);
    }
    s->online_address[n] = 0;
}
void settings_set_address(Settings* s, const char* v) { set_address(s, v); }

// Sound output: a device name (spaces and all; control characters and the line's end left out).
void settings_set_audio_device(Settings* s, const char* v) {
    size_t n = 0;
    for (; *v && *v != '\r' && *v != '\n' && n + 1 < sizeof s->audio_device; v++)
        if ((unsigned char)*v >= 32) s->audio_device[n++] = *v;
    while (n && s->audio_device[n - 1] == ' ') n--;
    s->audio_device[n] = 0;
}

// Mounted guns: a device's Windows path (no control characters; the line's end left out).
void settings_set_mount_path(Settings* s, int player, const char* v) {
    if (player < 0 || player > 2) return;
    char* d = s->mount_path[player];
    size_t n = 0;
    for (; *v && *v != '\r' && *v != '\n' && n + 1 < sizeof s->mount_path[0]; v++)
        if ((unsigned char)*v >= 32) d[n++] = *v;
    while (n && d[n - 1] == ' ') n--;
    d[n] = 0;
}

static int set_field(Settings* s, const char* key, int v) {
    for (auto& f : k_fields)
        if (!strcmp(key, f.key)) {
            if (v < f.lo) v = f.lo;
            if (v > f.hi) v = f.hi;
            *(int*)((char*)s + f.ofs) = v;
            return 1;
        }
    return 0;
}

int settings_set(Settings* s, const char* kv) {
    char key[64];
    int v;
    char text[128];
    if (sscanf(kv, " %63[^= ] = %127s", key, text) == 2 && !strcmp(key, "online_address")) { set_address(s, text); return 1; }
    if (sscanf(kv, " %63[^= ] =", key) == 1 && key[0] == 'p' && key[1] >= '1' && key[1] <= '3' && !strcmp(key + 2, "_mounted_path")) {
        const char* t = strchr(kv, '=') + 1;
        while (*t == ' ') t++;
        settings_set_mount_path(s, key[1] - '1', t);
        return 1;
    }
    if (sscanf(kv, " %63[^= ] =", key) == 1 && !strcmp(key, "sound_output")) {
        const char* t = strchr(kv, '=') + 1;
        while (*t == ' ') t++;
        settings_set_audio_device(s, t);
        return 1;
    }
    if (sscanf(kv, " %63[^= ] = %d", key, &v) != 2) return 0;
    // Gun speaker was a choice (0 Off, 1 Quiet, 2 Full) before it became a slider: the same levels on the slider
    if (!strcmp(key, "gun_speaker")) { static const int k_old[3] = {0, 50, 100}; s->gun_speaker = k_old[v < 0 ? 0 : v > 2 ? 2 : v]; return 1; }
    return set_field(s, key, v);
}

int settings_load(Settings* s, const char* path) {
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    char line[512];   // (a mounted gun's Windows path can be long)
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#') continue;
        settings_set(s, line);
    }
    fclose(f);
    return 1;
}

int settings_save(const Settings* s, const char* path) {
    FILE* f = fopen(path, "w");
    if (!f) return 0;
    fprintf(f, "# " GAME_NAME " settings (written by the in-game menu: Tab / Esc, or Back + Start on a pad)\n"
               "# region: 0 Japan (Japanese), 1 USA (English), 2 World (English)\n");
    for (auto& k : k_fields) fprintf(f, "%s = %d\n", k.key, *(const int*)((const char*)s + k.ofs));
    if (s->online_address[0]) fprintf(f, "online_address = %s\n", s->online_address);
    if (s->audio_device[0]) fprintf(f, "sound_output = %s\n", s->audio_device);
    for (int p = 0; p < 3; p++)
        if (s->mount_path[p][0]) fprintf(f, "p%d_mounted_path = %s\n", p + 1, s->mount_path[p]);
    fclose(f);
    return 1;
}
