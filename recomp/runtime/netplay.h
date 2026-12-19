// Online play for two players over a direct UDP link (netplay.cpp; NOTES.md, "Online play").
//
// Both copies run in repeatable mode (rt_main.cpp's game clock: the same controls give the same game), start
// from power-on with the host's save memory and date, and feed the game the same controls for every frame:
// each PC's player is one cabinet seat, whose controls are sent to the other PC and used a few frames later
// (the input delay). While the other player's controls for a frame have not arrived yet the game carries on
// with a guess (the last ones seen); when the real ones turn out different, the game is put back to its
// snapshot from that frame and the frames since are played again, not shown (a rollback).
//
// A player's controls for a frame are one 32-bit word (netplay_pack): the gun's X (bits 0-9, 0-639) and Y
// (10-17, 0-239), on the screen (18), trigger (19), tilt / pump switch (20), start (21), coin (22).
#pragma once
#include <stdint.h>

struct NetplayOptions {
    bool host = false;            // --netplay-host PORT
    const char* join = nullptr;   // --netplay-join ADDRESS[:PORT]
    int port = 7600;
    int delay = 2;                // --netplay-delay N: frames between pressing and the game seeing it (the host's)
    int seat = 0;                 // the cabinet seat this player asks for (Controls > Your seat)
};

// Before the game starts (the window is open): waits for the other player, checks both have the same game and
// build, and gives the joiner the host's save memory, date and delay. Returns false (with a message in *error,
// "" when the player cancelled) if that fails.
bool netplay_start(const NetplayOptions& opt, const char** error);

bool netplay_active(void);
bool netplay_replaying(void);     // playing frames again after a rollback: nothing is shown
bool netplay_is_host(void);
int netplay_my_seat(void);        // this PC's cabinet seat (0-2)

// display.cpp, at each frame boundary once the frame counter has moved on: this player's controls are read
// (for frame + delay) and sent, then the game steps out to the scheduler (netplay_service) and comes back,
// perhaps in an earlier frame after a rollback, and the frame's controls are set.
void netplay_frame(uint32_t frame);
// rt_main.cpp's scheduler, between threads: the rest of the boundary's work (waiting, rollback, snapshots).
void netplay_service(void);
// display.cpp's input_get while online: both players' controls for the current frame, in their seats.
struct InputState;
void netplay_inputs(struct InputState& in);
// this player's own controls for a frame (display.cpp: the PC's first player, in its seat)
uint32_t netplay_pack(const struct InputState& in, int seat);

// hle_kernel.cpp: the save memory the game opens ("knvram", "rtc", "eeprom"). Online, both PCs use the
// host's (returns true and fills `data`); the joiner's own files are left alone (netplay_keep_files false).
#include <vector>
bool netplay_saved_data(const char* name, std::vector<uint8_t>& data);
bool netplay_keep_files(void);

// While this copy stands still on purpose (its pause menu is open): keeps telling the other copy it is there.
void netplay_idle(void);
// At exit: the session's numbers in the log and a goodbye to the other player.
void netplay_finish(void);
// For the Online page: who this player is and the ping ("" when not playing online); the ping in ms (-1
// unknown); and this PC's address on its own network.
const char* netplay_status(void);
int netplay_ping(void);
const char* netplay_local_address(void);
