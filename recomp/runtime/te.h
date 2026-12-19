/* ReNight: software Triangle Engine and the window that shows the game's frames. */
#pragma once
#include "ppc_ctx.h"

void te_run(u32 start, u32 end);   /* run a command list from start until the read pointer reaches end */
void te_set_dest(u32 buf, u32 width, u32 height, bool bpp32, u32 zbuf);
void te_stats(u32 &tris, u32 &px, u32 &loads, u32 &bad);
void te_state_write();   /* RENIGHT_TESTATE: the pipeline settings used, to work/te_states.txt */

void display_init();
void display_frame(u32 buf, u32 width, u32 height, bool bpp32);   /* show a guest frame buffer */
/* player input, read by the I/O board device each vblank */
struct GunState { int x = 0, y = 0; bool seen = false, trigger = false, sw = false; };
struct InputState { GunState gun[3]; bool start[3] = {}, coin[3] = {}, service = false, test = false; };
InputState input_get();

bool png_write(const char *path, const u32 *bgra, int w, int h);
bool png_write_alpha(const char *path, const u32 *argb, int w, int h);   /* 0xAARRGGBB, not premultiplied */
