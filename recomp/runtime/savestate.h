/* ReNight: save states (savestate.cpp). The front end's side is savefile.h (slots, quick save / load). */
#pragma once
#include "savefile.h"

/* rt_main.cpp's scheduler, between threads: makes or loads a state that was asked for */
void savestate_service();
/* start-up: the fixed addresses weren't free, so states can't be made in this run */
void savestate_disable();

/* online play's snapshots (in memory, at frame boundaries, taken and put back in the scheduler between threads):
   snap_take for each boundary in order; snap_restore(f) puts back the snapshot of frame f and forgets newer ones */
void snap_reset();
bool snap_take(uint32_t frame);
uint32_t snap_find(uint32_t frame);   /* the newest snapshot at or before frame (0: none) */
bool snap_restore(uint32_t frame);
size_t snap_pages_copied();
