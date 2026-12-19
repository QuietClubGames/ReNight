/* Cheats (System > Cheat: ...; as ReBusters 2nd's): written into the game's memory once a frame, right after the
 * players' controls are read for it, the way MAME's cheats work. Off in online play (both PCs must stay the same)
 * and in the attract demo.
 *   infinite lives    each player in the game: lives (0x1D3275 + n*0x38 + 0x08) never go below the most they
 *                     have had in this game (so a continue's or a bonus's extra lives are kept too)
 *   infinite ammo     each player in the game: bullets / shells (+0x32) kept full (pistols 6, the shotgun 4)
 *   infinite credits  credits (0x1D3119) kept at 9 or more
 * The player blocks are the light-gun outputs' (fe_gun_outputs.cpp: +0x04 1 = in the game; 0x1D28E3 is 0 in the
 * attract demo). Credits found 2026-12-05 from memory dumps (RENIGHT_MEMDUMP) before and after three coins: the
 * one byte that went 0, 1, 2, 3 in the game's work memory. MAME's cheat file is not read or shipped. */
#include "rt.h"
#include "netplay.h"
#include "frontend/frontend.h"

namespace {
constexpr u32 kBlock = 0x1D3275, kStride = 0x38, kNotDemo = 0x1D28E3, kCredits = 0x1D3119;
u8 rd(u32 a) { return guest_ok(a, 1) ? ppc_mem[a] : 0; }
void wr(u32 a, u8 v) { if (guest_ok(a, 1)) ppc_mem[a] = v; }
}

void cheats_frame(void) {
    static u8 most_lives[3];
    const int c = fe_cheats();
    if (!c || netplay_active() || rd(kNotDemo) == 0) { most_lives[0] = most_lives[1] = most_lives[2] = 0; return; }
    for (int n = 0; n < 3; n++) {
        const u32 p = kBlock + n * kStride;
        if (rd(p + 0x04) != 1) { most_lives[n] = 0; continue; }
        if (c & 1) {
            const u8 l = rd(p + 0x08);
            if (l > most_lives[n] && l < 100) most_lives[n] = l;
            else if (l < most_lives[n]) wr(p + 0x08, most_lives[n]);
        }
        if (c & 2) {
            const u8 full = n == 1 ? 4 : 6;      /* player 2's shotgun, the others' pistols */
            if (rd(p + 0x32) < full) wr(p + 0x32, full);
        }
    }
    if ((c & 4) && rd(kCredits) < 9) wr(kCredits, 9);
}
