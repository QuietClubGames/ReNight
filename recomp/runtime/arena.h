/* ReNight: the game side's memory, kept where a save state can find it (arena.cpp).
 *
 * Save states (savestate.cpp) write the game's memory, the runtime's variables (sections .rtdata and .rtbss,
 * see rtstate.h) and everything the runtime allocated (this area) to a file, and loading puts them back
 * byte for byte. For that to work in a later run too:
 *   - the area and the game's 64 MB are at fixed addresses (pointers into them stay right);
 *   - the program is linked at a fixed address (no ASLR: return addresses and function pointers stay right);
 *   - everything a saved variable points to is in the area, and nothing outside saved state points into it.
 *
 * So every C++ allocation (operator new) made on the PC's main thread goes into the area, except while
 * HostAlloc is in force: code that keeps its memory in places that are not saved (the front end, the
 * graphics-card renderer, the display and input code, data loaded from disk) runs under a HostAlloc. The
 * sound thread allocates in the area while it works out the game's sound (audio.cpp). */
#pragma once
#include <cstddef>
#include <cstdint>

constexpr uintptr_t ARENA_BASE = 0x0000100000000000ull;   /* 16 TB: well clear of where Windows puts things */
constexpr size_t ARENA_RESERVE = 4ull << 30;
constexpr uintptr_t GUEST_MEM_BASE = 0x0000110000000000ull;

bool arena_init();                     /* reserve the area (at start-up); false: save states can't work */
bool arena_ready();
void *fixed_alloc(uintptr_t at, size_t size);   /* committed memory at a fixed address (the game's memory) */

/* the part of the area in use: [ARENA_BASE, ARENA_BASE + arena_used()) */
size_t arena_used();
size_t arena_committed();               /* (online play's snapshots: the part with memory behind it) */
bool arena_commit(size_t used);        /* make sure the first `used` bytes can be written (before a load) */

/* while one of these exists on this thread, allocations go to the C runtime's heap instead */
struct HostAlloc {
    HostAlloc();
    ~HostAlloc();
    HostAlloc(const HostAlloc &) = delete;
    HostAlloc &operator=(const HostAlloc &) = delete;
    bool was;
};
/* on another thread (the sound thread): allocations go to the area while one of these exists */
struct GameAlloc {
    GameAlloc();
    ~GameAlloc();
    GameAlloc(const GameAlloc &) = delete;
    GameAlloc &operator=(const GameAlloc &) = delete;
    bool was;
};
void arena_main_thread_on();           /* main(): from here on the main thread allocates in the area */
bool arena_on_here();                 /* this thread allocates in the area now */
void arena_lock();                     /* held while a load replaces the area */
void arena_unlock();
