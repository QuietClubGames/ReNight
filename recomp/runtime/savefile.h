// Save states in files: the player's save slots (savefile.cpp).
//
// A state is the whole machine (savestate.h) plus the PC's own part of the game: the recompiled game is
// native code, so where it stopped is on the native stack and in the registers. (Online play only saves at the
// one place where the native stack is always the same, netplay.cpp; a player can save at any frame.) A file has
// to work in a later run of the program too, where the stack and the machine's memory can be at other
// addresses. See NOTES.md, "Save states in files". Copied from ReFury (Fatal Fury: Wild Ambition, same board).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Asked for at any time; done at the end of the current frame (between frames, as online play does).
// A load that fails (wrong game version, damaged file) leaves the game as it was.
void savefile_request_save(const std::string& path);
void savefile_request_load(const std::string& path);
bool savefile_busy(void);          // a request is waiting for the end of the frame

// What the last request did, for the front end's messages: 0 nothing yet, 1 saved, 2 loaded, -1 failed
// (savefile_message() says why, in words for the player). Each finished request bumps the counter.
int savefile_last_result(void);
uint32_t savefile_result_count(void);
const char* savefile_message(void);

// The front end's part of each file (a picture and the date, say): asked for while saving, stored at the start
// of the file as is, and read back without loading the state by savefile_peek.
void savefile_set_extra(void (*fn)(std::vector<uint8_t>& out));
enum { SAVEFILE_NONE = 0, SAVEFILE_OK = 1, SAVEFILE_OTHER_VERSION = 2, SAVEFILE_DAMAGED = 3 };
int savefile_peek(const std::string& path, std::vector<uint8_t>& extra);
// While the front end's menu is open the game waits inside video_frame; a save or load asked for there needs
// the end of the frame, so the menu lets go, and after it this function is called: it runs the menu again until
// it asks for another save or load (returns true) or closes (returns false).
void savefile_set_hold(bool (*fn)(void));

// hw_events, at the end of each frame.
void savefile_frame(void* recomp_ctx);

// main.cpp, run_game: where the game's part of the native stack starts (everything below it is saved).
void savefile_set_stack_top(void* top);

// For hw.cpp: where each memory region is in this run (data, size), in a fixed order.
void hw_region_ranges(std::vector<std::pair<uintptr_t, uintptr_t>>& out);
