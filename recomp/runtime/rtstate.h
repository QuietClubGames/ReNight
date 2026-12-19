/* ReNight: include this after a runtime file's other #includes. From there to the end of the file, its
 * variables (globals and function-local statics alike) go into the sections .rtdata and .rtbss, which a save
 * state writes and a load puts back byte for byte (savestate.cpp). Their memory is in the area (arena.h).
 *
 * RT_HOST marks a variable that belongs to this PC and this run instead (a file handle, the sound device, a
 * lock, data read from disk, the log): it is left out of save states, and whatever it allocates must be
 * allocated under a HostAlloc (arena.h). */
#pragma once
#include "arena.h"

#define RT_HOST __attribute__((section(".data")))

#pragma clang section bss = ".rtbss" data = ".rtdata"
