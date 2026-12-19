// The names this PC version goes by, and the arcade picture it shows, in one place.
#pragma once

#define GAME_NAME      "Evil Night"                // the arcade game: window title, error boxes, file headers
#define GAME_NAME_CAPS "EVIL NIGHT"                // the pause menu's heading
// The pause menu's colours (0xRRGGBBAA), taken from the game's own title art (the attract screen with the
// demon and the woman reading: owner, 2026-12-04): the wall's deep blood-brown for the strip, the fire's
// orange glow for the accent, a darker burnt orange for its far end, near-black ink, warm parchment text.
#define MENU_STRIP     0x4A1007FFu
#define MENU_ACCENT    0xE07A2EFFu
#define MENU_ACCENT2   0xA8401AFFu
#define MENU_INK       0x1A0803FFu
#define MENU_SUBTITLE  0xF3D9B0FFu
#define PRODUCT_NAME   "ReNight"
#define ROM_SET        "evilngt"                   // the MAME set
#define LOG_NAME       "renight.log"               // next to the exe; the run before is kept as LOG_OLD_NAME
#define LOG_OLD_NAME   "renight.old.log"

// The arcade picture: the M2 draws 320x240 (shown on a 4:3 monitor), about 59.94 frames a second (NTSC).
#define ARCADE_W       320
#define ARCADE_H       240
#define ARCADE_HZ      59.94
