# ReNight (Evil Night recomp): working notes

Started 2026-12-04. Sibling of ReFury, ReSho 64, ReBuriki, ReBusters 2nd and ReLayer; the shared plan is
`D:\Recomp Shared\TRACKER.md`. Nothing is committed or released without the owner's OK.

## The game files (checked 2026-12-04)

- `evilngt.zip` (MAME's set): `636a01.8q` (M2 boot ROM, PowerPC code), `810a03.16h` (YMZ280B sound samples on
  the gun sub-board), `m48t58y.9n` (timekeeper), `93c46.7k` (EEPROM). All match MAME except both `93c46.7k`
  files (Evil Night and Hell Night), which are older dumps than MAME's current "calibrated guns" ones. Not a
  problem: ReNight can write its own EEPROM defaults.
- `810uba02.chd`: Evil Night, US ver UBA, exactly MAME's disc (SHA1 e570470c...). `chdman verify` passed.
  Track 1 is data (28,310 sectors, Mode 1); tracks 2 to 27 are CD audio (the music, probably).

## Hardware: Konami M2

Two PowerPC 602 CPUs, the 3DO M2 chipset (BDA: Triangle Engine for 3D, MPEG, DSP sound, CD-ROM by ATAPI),
YMZ280B on the gun board. MAME driver: `src/mame/konami/konamim2.cpp` (+ `src/devices/machine/3dom2*`).
Not MIPS, so N64Recomp (used by the HNG64 recomps) can't be used: ReNight needs a PowerPC translator.

## Game data: from the player's CHD and zip (tools/import, 2026-12-04)

The finished ReNight needs only the player's own `810uba02.chd` and `evilngt.zip` (no chdman, nothing
extracted by hand). The first `tools/build.py` compiles `tools/import/renight_import.cpp` and runs it once:

    renight_import <810uba02.chd> <evilngt.zip> data      (about 4 seconds)

    data/files/...     the disc's files (3DO "Opera" filesystem on track 1), listing in data/files.txt
    data/music.bin     audio tracks 2-27, 16-bit little-endian stereo (449 MB); music.txt: track, first frame, frames
    data/810a03.16h    the gun board's YMZ280B sample ROM, from the zip

After that neither the CHD nor the zip is needed. The importer has its own decoders: CHD v5 hunk map
(Huffman + RLE), cdlz (LZMA + Deflate subcode), cdzl (Deflate), cdfl (FLAC + Deflate), zip Deflate. Checked
byte for byte against chdman's extractcd output (disc files, all of the music) and the zip's ROM. CD audio is
big-endian inside a CHD; music.bin is swapped to little-endian. Each CHD track starts on a 4-frame boundary;
track 2's FRAMES includes its 150-frame pregap (as in chdman's .bin). `tools/opera_extract.py` is the older
Python version of the file system part.

48 files, 49.6 MB. The main ones:

| File | What it is |
|---|---|
| `launchMe.M2` | **The game.** 3DO-style PowerPC ELF (e_machine 17), *relocatable*: 506 KB code, 354 KB data, 9.4 MB bss |
| `sound` | The sound program (PowerPC ELF, 104 KB code), started by the game; uses the M2 audio folio (instruments, mixer) |
| `System.m2/Programs/acio`, `reddonor`, `Drivers/*.driver` | Konami I/O board (guns, coins), RTC and drive helpers, small ELFs |
| `os*bin.bin`, `ose*bin.bin`, `st*bin.bin` | Stage data packs (offset tables at the start) |
| `cpt*bin.bin` | Six packs of 0x4480-byte records (probably pictures, e.g. the character select or cut-scene frames) |
| `namebin.bin` | M2 textures (`CAT `/`TXTR`/`M2TX` chunks): good place to look for menu art |
| `sddata/t00.bin` ... | Sound banks (`CBD2`, `ADP4` sample formats) |

### Why this is good news for a recomp

- **The game is a relocatable ELF.** Every pointer in code and data has a relocation entry (`.rela.text`,
  `.rela.data`), so we know exactly which words are addresses. The translator doesn't have to guess
  (the hardest part of the MIPS recomps).
- **It talks to the hardware through the M2 operating system (Portfolio), by name.** The game imports only
  about 78 OS calls (kernel, filesystem, gstate, graphics): threads, signals, messages, memory, raw files,
  device stacks, and the GS_* calls that send Triangle Engine command lists. The sound program adds about 25
  audio-folio calls. So, like the other recomps' "kernel functions", these can be written in C++ on the PC side
  (high-level), instead of emulating the boot ROM and the OS.
- The game's own functions have no names (only the OS imports and compiler helpers like `_savegprs_*`).

### What will be the most work

1. **PowerPC translator**: ELF -> C, one function at a time, using the relocations. PowerPC 602 is 32-bit with
   single-precision floats (no double hardware), so the instruction set to cover is modest.
2. **Triangle Engine**: the game builds TE command lists itself (GS_SendList etc.). They need to be turned
   into Direct3D 11 draws (the "Enhanced" renderer of the other recomps). MAME's 3dom2 device is the reference.
3. **The OS calls**: threads (`CreateThread`, the second CPU via `IsMasterCPU`), messages, file reads from the
   disc image, the audio folio (instruments and mixer from `sddata`), CD audio for the music tracks.
4. **Guns/I/O**: the Konami I/O board driver (`kacio`), timekeeper and EEPROM.

Then the PC side copied from ReBusters 2nd (menu design A, save states, settings, Setup, mouse and gun
support, online play).

## The PowerPC translator (tools/ppcrecomp, started 2026-12-04)

    python tools/ppcrecomp/recomp.py data/files/launchMe.M2 work/gen/game --name game
    python tools/ppcrecomp/test_ppc.py        (randomised instruction check, needs clang)

- `elf3do.py` links the ELF at our own addresses (text 0x00100000, then data, then bss; import slots of
  0x400 bytes from 0x00080000) and applies the M2 toolchain's relocation numbers (186 ADDR32, 164 LO,
  165 HI, 166 HA, 196/198 LO/HA to an import, 202 REL24 to an import).
- **Import names:** a relocation's symbol for an import is (module index in `.imp3do` << 16) | ordinal.
  Module order in this game: filesystem, kernel, gstate, graphics. The names in `.symtab` (all with value 0)
  are listed in the order the imports are *first used* in the file, which is how names are matched to
  ordinals. Checked: every GS_* lands on gstate, AddViewToViewList on graphics, file calls on filesystem.
  The OS modules inside the boot ROM (60 ELFs, 27 with export tables) are stripped, so the ROM can't name them.
- **Code and constants share .text** (strings like "FLASH TEST %1.2f" sit between functions). So functions
  are found by following control flow from the entry point, call targets and code pointers; a pointer seed
  only counts as a function if its code decodes cleanly (470 were data). Unreferenced library functions are
  picked up after a function's end or at a `stwu r1,-n(r1)` prologue (103 kept).
- `_restgprs_NN_l` / `_restfprs_NN_l` (kernel helpers) restore registers *and return to the caller*, so a
  `bl` to one ends the function.
- **Jump tables** are the ADDR32 words inside .text; a `bctr` becomes a C `switch` over the table the function
  loaded with lis/addi (28 switches), falling back to an indirect call.
- Result for `launchMe.M2`: 1,726 functions, 123,000+ instructions, **nothing untranslated**, 94% of .text
  covered (the rest is strings and constants). All files compile with clang `-Wall` without warnings.
  `test_ppc.py`: 4,000 random integer/compare/rotate/carry/CR cases match an independent Python model
  (and it does catch bugs: an injected carry bug gave 134 failures).
- The CPU state and memory helpers are in `recomp/runtime/ppc_ctx.h`. Guest memory is one 64 MB block,
  big-endian loads and stores.
- Not tested yet: loads/stores, floating point (the 602 is single-precision; `op 59` math is rounded to
  float), branch conditions with CTR. Not done yet: the runtime (`ppc_call` table lookup, the 78 + 25 OS
  calls as HLE_*), the second CPU, and running anything.

## The runtime (recomp/runtime, started 2026-12-04)

    python tools/build.py [--regen] [--chd X --zip Y]   -> work/build/renight.exe (clang from the retcomm
                                           toolchain; unpacks data/ first if it isn't there)
    work\build\renight.exe [disc folder]   (default data/files; run from D:\ReNight; log in renight.log; RENIGHT_TRACE=1 logs every OS call)

- `rt_main.cpp`: 64 MB guest memory, the game image at 0x00100000, a heap from 0x00C00000 for AllocMem /
  stacks / item structures, `ppc_call` (binary search of the function table, import slots -> HLE), items,
  threads on Windows fibers. Threads switch when they wait; the translator also puts `PPC_LOOP` on every
  backward branch, so a spinning thread gives way to higher-priority ones (Portfolio is preemptive).
- `hle_kernel.cpp`: kernel, C library, files (read from the extracted disc), devices; `hle_gfx.cpp`: gstate
  stand-ins (lists are collected, nothing drawn yet). `tools/build.py` makes logging stand-ins for any OS
  call not written yet (none are hit so far).
- `tools/ppcrecomp/overrides_game.txt`: game library functions the PC side replaces (device stack opening;
  the text-drawing functions are wrapped so the log shows the text on screen).
- Facts found while getting it to boot:
  - Item types are Portfolio's: task 0x105, message 0x109, message port 0x10A, IOReq 0x10E, device 0x10F.
    `FindItem(0x105, NULL)` means "the calling task". ItemNode is 36 bytes; message data at +44/+48.
  - IOInfo (36 bytes, at IOReq+52): command word, options, user, offset (+12), send buf/len (+16/+20),
    recv buf/len (+24/+28). Commands: 195 block read, 196 block write.
  - FileInfo: byte count at +8.
  - Diab save/restore helpers save FPRs as singles (4 bytes).
  - Devices: `kacio` (I/O board: 0x02001001 18-byte and 1 12-byte input reads each vblank; 0x02001005 the
    mask ROM sum, must end A599); `sio` (Konami 003461 at 11K: the board clock, answers 0x02004000 with
    "M" YYMMDDhhmmss weekday checksum CRLF); `rtc` and `knvram` (8 KB battery memory, saved in
    work/nvram/; knvram's 195/196 count 16-bit words, see "Operator settings"; knvram 0x02003001/0x02003000 write/read 16 bytes of the 93C46 EEPROM); `timer`
    (0x00040005 waits N vblanks).
  - The sound program is started with OpenModule("sound") + CreateTask and talks on "SoundPort" /
    "MainPort". A stand-in answers for now.
- **Status:** the game passes its whole power-on self-test (DEVICE, RTC, EEPROM, MASK ROM CHECK), shows the
  WARNING screen and cycles through attract mode, loading stage packs from the disc (runs 3+ minutes, no
  unhandled calls). No sound yet.

## Graphics (started 2026-12-04)

- `te.cpp`: a software Triangle Engine following MAME's `src/mame/konami/3dom2_te.cpp` (BSD-3, Philip
  Bennett): register writes, short vertices (x y [rgba] [w] [u*w v*w]), strips/fans, texture loads into
  TRAM/PIP, texel formats, the texture blender and the destination blender, z buffer, written into the
  game's 320x240 16-bit frame buffer in guest memory. `display.cpp`: a plain Win32 window (4:3, 960x720).
- Each frame: `GS_SetDestBuffer` (alternates two bitmaps), `GS_BeginFrame`, `GS_SendList` (drawn there),
  `GS_EndFrame` (shown there). Lists start with a z-clear quad (w = 0) and a black quad.
- Found: the game never sets TxtCntl (0x46400), which picks TRAM or PIP for MMDMA copies; MAME then copies
  nothing. With neither bit set, ReNight copies to TRAM (the font and all pictures need it).
- Debug: `RENIGHT_SHOTS=30` saves every 30th frame to work/shots/; `RENIGHT_TEDUMP=<frame>` logs that
  frame's list (registers, vertices, texture state); `RENIGHT_NOWINDOW=1`.
- Checked pictures: WARNING screen, character intros, title screen, film-style intro, Parental Advisory /
  Konami logo, chapter titles, gameplay (mansion hall, enemies, HUD), continue and GAME OVER all look right.
- Screen bitmaps are 32-bit (Portfolio bitmap type 2; the game reads the screen back as 32-bit). Treating them
  as 16-bit caused the doubled, noisy film intro. The z buffer is 16-bit.
- GState layout as Mercury uses it: +0 = list-full callback (called with r3 = GState; ReNight's gives
  the list more room, see "Flicker, seams and wobble"), +4 = list end, +8 = write pointer. `rt_host_func` gives host functions a
  guest address for such pointers.
- Missing body parts (fixed 2026-12-04, found by the owner): the game starts building the next frame's list
  before it calls `GS_EndFrame` for the frame being shown. When that list filled up, ReNight drew it at once,
  into the frame about to be shown: its z-clear and black quad wiped whatever that frame drew last (Alicia's
  chest and face at character select, a whole third character, models in play). The first
  fix copied a full list aside and drew it first; that caused the flicker found on 2026-12-16 and is gone: a
  list now simply stays in one piece ("Flicker, seams and wobble").
- `RENIGHT_TE_PROBE=x,y,frame` (320x240 pixel, frame as in work/shots names) logs every write to that pixel
  in te.cpp, and with the window open, the graphics card's triangles over it (with corners for untextured ones).
- Mercury (the 3D engine) chains its pipeline stages with `mtlr rX; blr`, so blr is sometimes a jump. The
  translator handles it: a function that sets LR remembers its entry LR; its blr returns only when LR still
  holds that, otherwise it runs the code at LR (`PPC_BLR` in ppc_ctx.h). Without this the 3D world was black.
- Clock: rtc device commands 0x02005000 (read) / 0x02005001 (set) move a C `struct tm` (36 bytes).
- 30 frames a second exactly (measured 2026-12-04 with both renderers, `[30.0 frames a second]` in the log):
  the game waits two vblanks per frame. Not a slowdown.

## Input (2026-12-04)

- kacio command 0x02001001 returns 18 bytes: gun X[3] (u16, 0-639) at +0, gun Y[3] (0-239) at +8, byte 16 =
  triggers (bits 0-2) and gun switches (bits 4-6). X = Y = 0 keeps the last position. Command 1 returns 12
  bytes: +0 bit 0x80 start 1, 0x04 start 3, 0x08 coin 3; +2 bit 0x80 start 2; +10: 0x01 coin 1, 0x02 coin 2,
  0x10 service, 0x400 test. (Start 3 found 2026-12-04 by trying each bit of words 0 and 1 in a game: only 0x04
  let player 3 join; 0x08 adds a credit, the I/O CHECK screen's COIN MECH SWITCH3.) The game keeps these words
  at 0x1D3178 and "just pressed" bits at 0x1D31DA + 6n.
  All active high. Found from the game's I/O CHECK screen (f_0014831C).
- Reload is an off-screen shot: X = Y = 0 with the trigger pulled refills the clip (6). MAME reports
  off-screen the same way.
- The weapons go by seat (there is no character choice, only a course): players 1 and 3 have pistols (6
  bullets), player 2 a pump-action shotgun (4 shells). Gun switch bits 4/6 are the pistols' tilt switch: held,
  it fills the bar under the bullets and then gives one penetrating shot (a big silver bullet). Bit 5 is the
  shotgun's pump: it refills the shells at once (an off-screen shot does too). Checked in play 2026-12-04.
  On the PC the third gun control is "Tilt / pump" (middle mouse button by default).
- PC controls (display.cpp):
  - Mouse or light gun = player 1: left fires. The outer 2 pixels of the picture and anywhere outside it count
    as off-screen, so a light gun reloads by shooting off the screen. Right button reloads (sends an off-screen
    shot: 2 frames pointing away with the trigger up, then 4 with it pulled).
  - XInput controllers 1-3 = players 1-3: either stick or the d-pad moves a crosshair (drawn by ReNight),
    right trigger or A fires, right bumper or X reloads, Start starts, Back adds a coin. Moving the mouse gives
    player 1's gun back to the mouse.
  - Keys: 1/2 start, 5/6 coin, 9 service, F2 test, F11 or Alt+Enter full screen.
  - `RENIGHT_AUTOPLAY="frame+len:what,..."` (coin1 coin2 start1 start2 trigN reloadN swN test service, N = player 1-3
    gunN=x;y).
- Several mice / light guns (Raw Input, display.cpp): each device becomes the next free player's gun on its
  first left click. Light guns (absolute positions) point where they point. One ordinary mouse uses the
  Windows pointer; two or more each move their own crosshair and the pointer is kept in the window.
  Software-made input (null device, some light gun tools) counts as one more device.
  Test hook: `RENIGHT_TEST_GUNS="F+N:D:x,y,buttons;..."` (made-up light gun D; x,y -1 = off-screen).
- Checked: coin, start, course select, shooting scores, reload (button and off-screen shot), death, continue,
  GAME OVER; two made-up light guns as players 1 and 2 (both fire, player 2 reloads off-screen and scores).
  Controllers and real light guns not tried yet. Three players checked 2026-12-04: player 3's coin and Start
  join them in a running game (green 3P, a pistol, shots score).
- Controls > Your seat (settings `seat`, 0-2): the PC's first player (mouse, first gun or controller) takes that
  cabinet position and so its weapon; the PC's other players take the remaining seats in order (display.cpp
  `seat_of`; sights take the seat's colour). Autoplay names cabinet seats directly. Checked: seat 2 alone joins
  as 2P with the shotgun. Online play will need the same idea per machine (the host hands out seats).

## Sound (2026-12-04)

- The disc's `sound` program is translated like the game (work/gen/sound, text at 0x03c00000, imports from
  0x000c0000, `tools/ppcrecomp/overrides_sound.txt`) and started as a task by CreateTask("sound"). It kept its
  symbol table, so its functions have names (SampleOut, YMZout, CDPlay, SD_Recieve...); the translator puts
  them in comments. New relocation 197 (import ADDR16_HI). Threads made with priority 0 get the creator's.
- `audio.cpp` is the M2 audio folio: templates, instruments, knobs, samples, attachments, a 44.1 kHz graph
  pulled from the line-out mixer, output by waveOut. Tag numbers and instrument behaviour from the M2 SDK
  (archive.org "M2 OS Src PreRelease", includes/audio/audio.h; M2 2.7 manuals vol 3 "DSP Instruments"):
  12 NAME, 13 MASTER, 16 TEMPLATE, 17 INSTRUMENT, 18 SLAVE, 23 CHANNELS, 24 FRAMES, 35 NUMBYTES, 36 ADDRESS,
  45 START_AT, 47/48 compression ratio/type, 49 NUMBITS, 57 DELAY_LINE, 78 AMPLITUDE_FP, 79 SAMPLE_RATE_FP,
  81 DETUNE_FP. Mixer spec = in<<24 | out<<16 | flags (1 amplitude, 2 line out); gain part = out*in_count+in.
  filter_3d: y = Feed*x + Beta*x(n-3) + Alpha*y(n-1). Audio clock 44100/184 Hz.
  - CBD2: byte n signed; even n restarts from 0; add n^3/64 (FFmpeg cbd2; plain deltas drift into millions).
  - ADP4: IMA ADPCM, high nibble first (low-first clips 16x more). The difference is (2n+1)*step/8 rounded DOWN
    after the sign (2026-12-20): rounded towards 0, as the usual decoder does, all 69 samples climbed off centre
    (end offset 7893 on average) and 482 values were cut off; now 164 and none.
- Music: the "atapi" device's commands 0x02002000 status (16 bytes, byte 1: 0x11 playing, 0x12 paused, 0x13
  finished), 0x02002001 play track, 0x02002002 0 pause / 1 resume, 0x02002003 mono, 0x02002004 volume
  0-255, 0x02002006 reset. Played from data/music.bin + music.txt (little-endian 16-bit), unpacked from
  the player's CHD.
- Gun speakers: the "reddonor" device drives the gun board's YMZ280B. 0x02007000 sends 28 bytes: voice,
  start, end, loop start, loop end (byte addresses), FN pitch (44.1 kHz*(FN+1)/256), level, pan, and the sample's
  format: 0 stop, 1 4-bit ADPCM as MAME's ymz280b (high nibble first), 2 8-bit, 3 16-bit low byte first. Never
  looped: the disc's reddonor driver writes (mode << 5) & 0x60 | 0x80 | FN bit 8 to the key-on register.
  (Until 0.1.1 all were played as ADPCM and 2 as looped. Issue #1: the health pickup, table entry 0, is 16-bit,
  so it was 4.5 s of static instead of a 1.1 s chime. Entry 86 is 16-bit and entry 110 8-bit, the other 128 ADPCM.) Command 2 reads "voices ended",
  0x02007001 stops all. Samples from 810a03.16h in MAME's evilngt.zip (data/810a03.16h). Mixed into the main output at half level (a menu setting later, like
  ReBusters 2nd's gun speaker option).
- `RENIGHT_RECORD=file.wav` records what is played; `RENIGHT_NOSOUND`, `RENIGHT_NOCD` for tests.
- Next: the Direct3D 11 renderer and the menu; reading the CHD and zip directly.

## Menu colours (owner's pick, 2026-12-04)

First "Blood and bone" (mockups in `work/mockups/menu/`); then, the same day, the owner asked for the colours
of the game's title art (the demon and the woman reading): strip 4A1007 (blood-brown wall), accent E07A2E
(fire orange), second accent A8401A (burnt orange), ink 1A0803, text F3D9B0 (parchment). In `product.h`.
Art in the strip: Evil Night's characters, read from the player's disc at run time (TRACKER section 3 rules).

## The PC front end (from ReBusters 2nd, 2026-12-04)

- `recomp/runtime/frontend/` is ReBusters 2nd's: window, Direct3D 11 presenter, pause menu (Tabs / Two steps /
  Quick styles), settings.ini, keyboard, controllers through SDL2 (SDL2.dll + gamecontrollerdb.txt ship next
  to the exe; XInput if SDL2 is missing), mice and light guns through Raw Input, toasts, frame counter.
  `product.h` holds the names, the 320x240 / 59.94 Hz picture and the menu colours; `renight_fe.cpp` answers
  what the front end asks (online play, menu art and operator settings say "not yet").
- Gun buttons in the menu: Trigger, Reload (an off-screen shot), Tilt (the pistol's tilt switch, one bullet
  at a time). The bindings file keys are `trigger`, `reload`, `tilt`.
- `rt_time` is the game's clock: time the menu holds the game (or a window drag) is taken out
  (`rt_time_skip`), so the game doesn't race to catch up afterwards.
- Tests: `RENIGHT_WINSHOTS=n` saves the window every n frames (shot_N.bmp shows frame N+1: it is saved at the
  next present); `RENIGHT_MENU_TEST=page[:frame]` (display, audio, controls, system...) saves
  work/build/menu_test_<page>.bmp and quits.

## Enhanced graphics: the graphics-card renderer (hd_te.cpp, 2026-12-04)

- `te.cpp` records every triangle (float vertices) with the TE settings in force (`HdState`, one per run of
  triangles sharing them) and its texture already decoded by `get_texel` (`HdTex`, r | ssb << 8, g, b, a in
  16 bits each; cached by a hash of format, TRAM bits, PIP and constants). `te_hd.h` is the interface.
- `hd_te.cpp` draws them with Direct3D 11 at the window's resolution: one render target per guest frame
  buffer (the game alternates two) and one depth buffer per z buffer, all kept from frame to frame, as the
  game clears them itself by drawing. Position w = 1 so every value is interpolated straight across the
  screen, as on the chip; depth is the chip's 16-bit w, compared the chip's way (ZCNTL: Evil Night uses
  "greater passes" and the z-clear "write, don't draw").
- The pixel shader is te.cpp's texture blend and destination blend in integer maths. Blends that read the
  frame buffer (ug 0x20, alpha blends) use dual-source blending: the shader gives the part not depending on
  the old pixel and the factor the old pixel is multiplied by. Anything the shader can't do exactly is
  logged once as "[hd] the game asked for something drawn approximately" (nothing so far).
- Found: on the RTX 5070 Ti a draw with colour writes off also lost the depth the pixel shader wrote, so the
  game's z-clears did nothing and figures standing where the last frame's were vanished (the woman in the
  mansion doorway). Such draws now write colour with a blend that keeps the old colour.
- While the graphics card draws, the CPU renderer stops (`te_software = false`: "0 pixels" in the frame
  log). It runs again for Original graphics, frame dumps (`RENIGHT_SHOTS`), `RENIGHT_HD_CPU=1`, or if the
  game ever loads a texture from a frame buffer (`te_fb_texture_seen`, logged).
- Quality: Auto (window resolution, 4x anti-aliasing, steps down by itself when the graphics card is slow:
  ReBusters' steps; "late" here means over 50 ms, as the game shows 30 frames a second), Low (320x240, no
  anti-aliasing), 2x..8x presets. GPU timing in the log's performance lines. F9 switches Enhanced/Original.
- ReNight draws its own sights over the picture at 320x240 (an overlay texture).
- Checked against the CPU picture frame for frame (`RENIGHT_HD_CPU=1 RENIGHT_SHOTS=300 RENIGHT_WINSHOTS=300`):
  RTC check, course select, intro, gameplay, continue, game over all match, with sharper 3D.
- Tests: `RENIGHT_HD=0` off; `RENIGHT_HD_DEBUG` 1 = no depth test, 2 = no discards, 4 = textured triangles
  pink; `RENIGHT_TE_PROBE=x,y,frame` logs every triangle (both renderers) and every chip pixel write at that
  pixel.

## Save states (savestate.cpp, arena.cpp, 2026-12-04)

- A state is the whole game as the PC holds it, written byte for byte: the clock, the 64 MB of guest memory,
  the runtime's variables, and everything the runtime allocated for the game. A load puts all of it back, so
  every guest thread, the sound program's state and the drawing lists come back exactly. Checked: same run
  (save at frame 900, load at 1500: the 600 frames after match pixel for pixel) and a fresh run loading a
  file (matches the first run's pictures), in the attract demo and the play scenes, with both renderers.
- What makes it possible:
  - Fixed addresses (`arena.h`): guest memory at 0x0000110000000000, the "area" (4 GB reserved, used as
    needed) at 0x0000100000000000, the exe at its fixed base (`-Wl,--no-dynamicbase` in tools/build.py). A
    state only loads into the exact same build (the build fingerprint hashes the code).
  - `operator new/delete` are replaced: on the game's own thread (and the sound thread's render, `GameAlloc`)
    allocations go to the area; anything that belongs to this PC and this run allocates under a `HostAlloc`
    (display, input, the front end, the graphics-card renderer, the sound device, disk data).
  - `rtstate.h`, included after a runtime file's other includes, puts that file's globals and statics into
    sections .rtdata/.rtbss, which a state saves; `RT_HOST` marks ones that belong to this run (file handles,
    locks, the sound device, the log) and stay out.
  - Guest threads no longer run on Windows fibers (whose stacks and registers a save couldn't reach): each has
    a 1 MB PC stack in the area and `rn_swap` (asm in rt_main.cpp) switches stacks; the scheduler sets the
    TEB stack limits on each switch and checks a canary at the stack bottom.
  - Saving and loading happen in the scheduler between threads (`savestate_service`), with the sound lock
    held. After a load the clock carries on from the saved time and the graphics-card renderer drops what it
    had recorded (`te_hd_reset`).
  - Open disc files: the game's handles keep the path and position (`RawFile`); the PC's FILE*s are a small
    cache outside the state, so a load in a fresh run reopens them.
- File: header "RENIGHTS" (format 1, build, addresses, lengths), the front end's extra block (slot picture),
  then the body LZ-packed (about 6 MB).
- Test hook: `RENIGHT_STATEFILE="save:N:path;load:M:path"` (frames as in work/shots names).
- Fixed 2026-12-04: the linker made two sections named .rtbss (one with 4 initialised bytes, one without) and
  a state only kept the first, so a load into a run at a different point (another copy, or the same copy far
  from the save) broke the sound program's tables (crash in CreateItemVA / the knob map). `section()` now takes
  every section of the name as one range. The frame counter (display.cpp `frame_no`) is now in states too.
  Checked: a save at frame 1800 loaded into fresh copies at frames 100 and 1000 plays on identical to the
  original to frame 3600 (GAME OVER). `RENIGHT_STATECHECK=1` checks the sound tables and the packing.

## Crash after GAME OVER: command lists written past their end (fixed 2026-12-04)

- After GAME OVER the attract mode loads the high-score stage (sttbin.bin); its drawing writes a whole batch of
  commands into the list before checking for a full list (f_00116BD8 writes 10 words with no check). With 4 KB
  of room after each list it ran into the next heap block, the screen bitmap's record (at 0x00C65180), so the
  game drew to address 0 and soon crashed in its 3D object walk (f_001676AC). Lists now have 256 KB of room
  (`LIST_SLACK`, hle_gfx.cpp), and running past it is logged. Checked: a two-player game to GAME OVER, the
  high-score table and the attract cycle after it, 8800 frames without a crash.
- Found with tools added for it, kept: a crash handler (rt_main.cpp `crash_report`) that logs the exception,
  the guest thread and the PC call chain (`llvm-addr2line -e work/build/renight.exe <addresses>`; the exe's
  addresses are fixed); `RENIGHT_WATCH="addr:frame"` (a write trap on 128 guest bytes from that frame);
  te.cpp's own memory accesses are range-checked and a stray one is logged instead of crashing; GS_EndFrame logs
  if a screen bitmap's record ever changes. Save states are handy here: save just before, then each try takes
  seconds (a state only loads into the build that made it).

## Light guns (from ReBusters 2nd, 2026-12-04)

- PC light guns (Sinden, GUN4IR and the like) act as mice that report positions: they point straight at the
  picture, and get no drawn sight. Display > Light-gun border draws the white frame a Sinden needs.
- Controls > Show crosshairs (settings `show_crosshairs`, on): off hides ReNight's sights for mice and
  controllers too (the arcade game draws none).
- Controls > Light-gun outputs (settings `gun_outputs`, off): `frontend/fe_gun_outputs.cpp`, MAME-style network
  outputs on 127.0.0.1:8000 for Hook of the Reaper: `MSOP_Pn_Recoil` (each shot), `_Damage` (a life lost),
  `_Ammo`, `_Life`, for players 1-3, "mame_start = evilngt". Evil Night's memory: a 0x38-byte block per
  player at 0x1D3275 + n*0x38 (+0x04 in the game, +0x08 lives, +0x1C shots fired, +0x32 bullets/shells);
  0x1D28E3 is 0 during the attract demo. Recoil only counts while that player's PC trigger is held. Checked
  with a stand-in listener: one recoil per shot, ammo 6-5-4-3-2. Not tried with a real gun or Hook of the
  Reaper. `RENIGHT_GUN_OUTPUT_TRACE=1` logs every change.
- Test hooks: `RENIGHT_MEMDUMP="F1,F2"` writes the game's first 32 MB to work/mem_F.bin at those frames;
  autoplay takes trigN, reloadN, swN and gunN=x;y for players 1-3.

## Operator settings and the saved memory (2026-12-05)

- The menu's System page shows and changes four of the arcade's operator settings: Free play, Difficulty,
  Lives, Blood colour (renight_fe.cpp, `hw_game_option_*`). They live in a 112-byte block at 0xB2D3A8, saved
  at knvram 0: +0 checksum, +2 0xFFFF minus it, +4 difficulty 0-7, +6 lives 0-3 (2-5 lives), +8 blood
  (0 red, 1 blue, 2 lightning, 3 dark blue), +0x10 free play; +0x38 on three floats (0.75, 0.75, 1.0). The
  checksum (f_001448E8) is the byte sum of all 112 bytes with +0 = 0 and +2 = 0xFFFF. A change writes the
  block and knvram.bin straight away, as the operator menu's SAVE AND EXIT. Greyed out online (the host's are used).
- Two bugs meant no setting ever lasted past a restart, even ones made in the arcade's own operator menu:
  - The `sio` status (command 2) answered 0. The start-up (f_00144F60) wipes and sets up the clock chip's
    memory and the settings unless its low two bits are set, so every start said RTC INITIALIZE COMPLETE
    and EEPROM INITIALIZE COMPLETE. It now answers 3 when the saved memory is good (work/nvram/rtc.bin is
    there and the knvram block's checksum agrees), 0 otherwise, so a first start (or a bad file) still
    gets the game's own setup.
  - knvram counts in 16-bit words: the game reads and writes the block as "56". As bytes only half was
    kept, and the normal start-up's check then stops on "EEPROM CHECK 7K BAD". Files from before
    2026-12-05 hold the half block, so the first start with this build sets everything up once more.
- Checked: each of the four set from the PC menu (test keys and a test mouse click on the SYSTEM tab), then a
  restart, shows the new value on the arcade's GAME OPTIONS / COIN OPTIONS screens; a start with no
  work/nvram sets up once, then starts normally; the old files set up once; the two-copy online test still
  agrees (41 of 41 memory checks).
- Test hook fix: `RENIGHT_WINSHOTS` while the menu is open now saves work/shots/menu_NNNNN.bmp by displayed
  frame (it used to keep overwriting the paused frame's shot).

## Menu art (2026-12-05)

- Looked for the game's art (attract mode, its textures, a game started): the title and the heroes' introduction
  cards (Henry Jones, Alicia Sevigny, Joe Hamilton; the card sheet also names an unused "Liv Danes") are
  full-screen pictures at the arcade's 320x240, figure and background in one, tiled from 80x80 textures. No
  character select (a game goes straight to COURSE SELECT). They would be soft at menu size.
- The 3D figures are not: on black in the attract are Liv (the woman in the red dress) and the three heroes running
  toward the camera. `renight.exe --make-menu-art` (menu_art.cpp) plays the attract in repeatable mode from a new
  machine (`g_nv_scratch`: empty saved memory, nothing read or written, so the first-start setup always runs and
  the frames never move) as fast as it can, and at frames 1770, 2210 and 2256 (`RENIGHT_ART_FRAMES` to try others)
  `hd_te_capture` draws the frame again at 8x the arcade's size without anti-aliasing, reads back colour and depth,
  keeps what isn't at the background's depth (the depth most of the picture has), halves it (smooth edges), drops
  the rows of the game's CREDIT(S) line and crops. Saved as game_art_1-3.png next to the exe (see-through PNG,
  `png_write_alpha`); about 40 s. It uses the graphics-card renderer whatever Picture > Graphics says
  (video_picture_has_3d false), and needs Direct3D 11.
- The menu (fe_ui_d3d11.cpp) loads game_art_N.png when there is no menu_art.png of the player's own, and shows one
  each time it opens, faint behind the panel (the shared design's picture style).
- Checked: two runs make byte-identical files; same with Graphics: Original in settings.ini (and the file left
  as it was); work/nvram unchanged; the menu shows the three in turn. Setup (not built yet) is to run it once, as
  ReBusters' Setup makes its title art; nothing made from the game goes in the download.

## Setup, the installed layout and the README (2026-12-05)

- `tools/install/` is ReBusters 2nd's installer, changed for a disc image and a zip: `setup_win32.c` (Setup.exe
  and, copied as Uninstall.exe, the uninstaller), `make_package.py` (the download), `product.py` (names,
  version 0.1.0), `build_from_game.py` (what Setup runs on the player's PC), `game_files.txt`, `sdl/`.
  No N64Recomp: the translator is ReNight's own Python (tools/ppcrecomp), so the package is Setup.exe, a trimmed
  Python, a trimmed llvm-mingw clang and the source (60 files, no game data): 313 MB unpacked, 78 MB zipped.
  ReNight isn't a git repository yet, so `make_package.py` takes a fixed list of folders and files (SOURCE).
- Setup asks for MAME's `810uba02.chd` and `evilngt.zip` (looks next to Setup, one folder up and in
  Downloads), in the menu's colours (orange accent, warm near-black), with our own icon: an orange gun sight
  over a pale moon on the blood-brown tile (no game art).
- `build_from_game.py`: the CHD must be a version 5 CHD whose header SHA1 is MAME's (e570470c...) and the zip
  must hold the gun board's sound ROM (by size and CRC, any name); then tools/import unpacks into
  `<dest>/_build/data` and every file is checked against `game_files.txt` (path, size, CRC-32 of the 52 files
  a good import gives, so a damaged CHD is caught); recomp.py translates both programs; clang compiles with
  tools/build.py's flags (no -g) in parallel and links with `-mwindows`, the icon, version details and the
  UTF-8 / DPI manifest; the new game runs 600 frames headless; `--make-menu-art` makes game_art_1-3.png; then
  data\, the exe, the art and SDL2 go into the folder. Settings, controls, saves and nvram\ are never touched.
  `--keep-work`, `--no-art` for tests. The stand-in list of OS calls is shared with tools/build.py
  (`write_stubs`).
- The installed layout: `ReNight.exe`, `data\` (the disc's files, music.bin/.txt, 810a03.16h, and the two
  program images game_image.bin / sound_image.bin), `nvram\` (knvram, rtc, eeprom), settings.ini,
  controls.ini, saves\, game_art_N.png, SDL2.dll, gamecontrollerdb.txt, renight.log (+ renight.old.log, the run
  before: new for every run, dev included). At start (`find_install`, rt_main.cpp) an exe with
  `data\game_image.bin` beside it works from its own folder (`rt_installed`); otherwise it is the dev tree
  (work/gen, work/nvram), as before. `rt_nv_dir()` is the saved memory's folder for hle_kernel and netplay.
- Making the menu's art under Setup shows no window: `FeOptions.hidden` (set while `g_making_art`) makes the
  window without WS_VISIBLE and stops the display settings from showing it; it is also never paused for focus.
- Uninstall removes the exe, data\, the art, the logs, SDL2 and an interrupted _build; settings.ini,
  controls.ini, nvram\ and saves\ only if asked (/purge when silent).
- `README.md` (for the repository) and the download's `README.txt` (in make_package.py) describe ReNight
  rather than ReBusters: the two files it needs, the three seats and their guns, the menu's pages as they
  are, save state keys, online play, the files in the install folder. No screenshots yet.
- `LICENSE.md` and `licenses/`: MIT for ReNight's code; BSD-3-Clause for the parts that follow MAME
  (3dom2_te.cpp for te.cpp / hd_te.cpp, ymz280b.cpp, chd.cpp); ReLayer's MIT for the front end and Setup;
  zlib for SDL2 and its controller list.
- Checked (automated, `Setup.exe /chd= /zip= /dest= /silent /noshortcuts /noregister`, the packaged Python and
  clang): a full install in 47 s on this PC (28 threads); the three pictures byte-identical to the dev
  build's; the installed game started from C:\ with a window ran 900 frames, wrote its log and nvram\ in its
  own folder, read controllers through SDL, and a second run kept the saved memory (no INITIALIZE); its menu
  shows the art and "nvram folder". Installing again over it kept nvram\ and settings.ini and removed _build.
  The zip given as the disc image stops with "is not a MAME disc image (CHD)"; a CHD with 64 bytes changed
  stops while unpacking ("bad flac residual") with "may be damaged: copy or download them again". Uninstall /silent left only
  nvram\, saves\ and settings.ini; /purge left nothing of ReNight's. The dev build's online test still agrees
  (49 of 49 memory comparisons, 31 hashes).
- Not tried: shortcuts and the Apps entry (they would change this PC's desktop and registry; the code is
  ReBusters' unchanged), a PC without the developer tools, a slower PC, a non-English folder name, a CHD
  damaged so that it still unpacks (game_files.txt is there for that).

## Game buttons in the menu, keys on other layouts, cheats, and the sound slowing the game down (2026-12-05)

From ReBusters 2nd's 2026-12-05 changes (TRACKER section 6: 6a, 6b, 6f-style cheats, the 6e check). The rest of
ReBusters' newer menu work was already here (Tabs the default under pause_menu_style, Save states page saving
over a filled slot at once, Music / Effects sliders, Show crosshairs, Light-gun outputs).

**System > Game buttons in the menu** (settings menu_game_buttons, on; same row name and ini key as the other
recomps). ReBusters' code as it is: fe_menu_host.cpp (keys: the `default:` of the menu's key switch; pads:
`pad_game_controls_held`, leaving out the buttons the menu already uses) and fe_input.cpp
(`bind_game_control_of_key`, `pad_game_controls_held`). Directions move, trigger chooses, reload goes back,
tilt / pump next page; Start and coin nothing. A key that is already a menu key keeps only that job (so player
2's S stays "save here" and Q stays previous page). Tested windowed with RENIGHT_TEST_KEYS (hex key codes): C
(P1 tilt) changed page, F (P2 down) moved down, X (P1 reload) resumed; pictures in work/menugame.

**Keys on other layouts** (fe_input.cpp, ReBusters' code): the default Start / coin keys come from the top
row's scan codes (MapVirtualKeyW 02-0A), and symbol keys are shown with the character of the player's own
layout. Unchanged on this PC's layout; other layouts not tried here.

**Cheats** (System page, all off, greyed out online; cheats.cpp, called from display.cpp right after a frame's
controls are read). Not in the attract demo (0x1D28E3 = 0). Player blocks as the light-gun outputs': 0x1D3275 +
n*0x38, +0x04 1 = in the game.
- Infinite lives: +0x08 never goes below the most the player has had in this game.
- Infinite ammo: +0x32 kept full (6 for the pistols, 4 for player 2's shotgun).
- Infinite credits: 0x1D3119 kept at 9 or more. Found with RENIGHT_MEMDUMP before and after three coins: the
  one game byte that went 0, 1, 2, 3.
- MAME's cheat file isn't read or shipped.
- Tested headless (work/cheat/check.py, new test switch RENIGHT_SET="key=value;..."): without cheats and
  without reloading, player 1 ran dry at frame 1900 and was out by 2200. With lives + ammo, lives stayed 3
  and ammo 6 to frame 3600. With credits, Start with no coin began player 1's and player 2's games.

**Does the sound skip gunshots or hits (6e)?** No. The sound program's SampleOut has 5 voices with a priority
rule: a free voice, else the least important one is taken, else the effect is skipped (or its fallback sample
from the table at 0x3C1E3B8 is tried). A temporary probe in the translated SampleOut, three players firing
for 7,700 frames with cheats keeping them in: 3,794 effect requests, every one got a voice; none skipped. The
guns' own speakers are the YMZ280B (separate, not counted). Nothing built.

**Fixed: the game slowed down the longer it was played** (an older bug, from the first sound work on
2026-12-04).
- The sound program makes a new sampler instrument, sample and attachment for each effect, and deletes them
  when it is over or cut off (PortOff). DeleteItem never reached audio.cpp. So every dead instrument stayed
  wired into the mixer, and all of them were worked out at every output sample.
- A windowed game with three players dropped from 30 frames a second to 5 by frame 7,000. Headless runs had
  been slowing down too.
- Now rt_main.cpp item_delete calls `audio_delete_item`, which:
  - unplugs the instrument from the mixer;
  - removes its attachments and knobs;
  - frees the sample's decoded sound.
- The sound program goes on asking where a deleted attachment is (SampleOut, before the voice is reused).
  It is told where it stopped (`gone_where`, the last 256), as before, so the game behaves exactly the same:
  the memory hashes of a scripted game match the old behaviour (RENIGHT_KEEP_AUDIO_ITEMS=1) at all 37 checks.
- What you hear changes in one way. The old code let an effect play on after the game had cut it off.
  Attachments 10f2, 10f7 and so on are a repeating effect restarted every 0.57 s, deleted halfway through
  its sample, and they kept sounding underneath. Deleting stops them now, as on the M2.
  RENIGHT_KEEP_AUDIO_ITEMS logs these "audio ghost" lines; RENIGHT_AUDIO_DELETE_LOG lists the deletes.
- Checked:
  - three players windowed: 30.0 frames a second for all 8,000 frames;
  - online on this PC, 49 of 49 memory comparisons the same;
  - online through a simulated bad connection (60 ms + 20 ms jitter + 5% loss): 258 rollbacks, 39 of 39
    the same;
  - quick save at 1600 and load at 2000 with RENIGHT_STATECHECK: 0 bad.
- Work files: work/snddrop (ab.sh compares with the old behaviour).

## The icon from the title screen, and the README pictures (2026-12-05)

- Setup makes the game's icon from the player's own disc (after ReFury). build_from_game.py runs the new
  game once more, `ReNight.exe --make-title-picture`: a new machine (g_nv_scratch), repeatable mode, no
  window, no sound, no saving. From frame 1800 (TITLE_FRAME in rt_main.cpp) display.cpp scores each frame by
  the logo's fire colours and keeps the best; once the logo has gone again or held for two seconds it writes
  that frame as title_picture.png and quits (RENIGHT_TITLE_FRAME=N saves frame N as it is, for tests).
  A fixed frame did not work: a new machine first initialises its clock and memory and plays the intro film,
  so on a fresh install the title shows at frame 2260; the dev folder's run shows it from 1800 on.
- tools/install/title_icon.py (plain Python: Setup's Python has no imaging library) cuts the logo out
  (CUT = 28,52 - 292,162), checks the logo's fire colours are there (at least 3000 pixels; a black or demo
  frame fails), puts it across a square of blurred, darkened cloud from the screen's top-left corner, rounds
  the corners and writes 256/48/32/24/16 px PNGs into an .ico. Setup then links the game again with it
  (build/with_icon.exe). Anything going wrong is logged and the game keeps the plain icon (game.ico).
- Resource id 1 is the icon, which the window class loads, so the exe in Explorer, the shortcuts, the title
  bar and the taskbar all show it. Setup.exe keeps its plain tile.
- tools/build.py links work/build/title_icon.ico into the dev build if it is there, else game.ico.
- At 24 and 16 px the logo is too wide to read: it is a fiery band.
- README pictures: work/readme/shots.sh (1600x900, three players, RENIGHT_MENU_TEST). The menu test now
  waits for 45 frames and 0.8 s of real time before its picture: the menu's fade-in runs on real time and
  with pacing off 45 frames could pass first, so the pictures came out half faded.
- RENIGHT_MENU_TEST's last ":N" is the frame only when a number follows (so "display:pad" works).

## Coin + Start opens the menu (tracker 6h, 2026-12-05)

- fe_input.cpp coin_start_chord(), ReFury's design, for all three players' keyboard keys: the coin key reaches the
  game when it is let go (3 frames) unless Start came while it was down; Start goes through except while the coin
  key is down; both down = the menu opens and both keys are hidden from the game until both are let go.
- RENIGHT_FAKEKEY="vk:from-to,..." holds keys at fe_read_host calls (they lag the displayed frames, which
  RENIGHT_TEST_KEYS uses) and logs Start / coin as the game gets them.
- Tested in a window: P1 coin alone (a press at release), P2 Start alone (goes through), P3 coin then Start and
  P2 Start then coin (menu, no credit, no game started, keys held after Esc stay hidden). Online test 83 of 83 the same.

## Release check against the other recomps (2026-12-07)

- Compared the menus of ReFury, ReSho 64, ReBuriki and ReBusters 2nd row by row, and their README and release
  notes up to ReBusters 0.1.11, ReLayer 0.1.11 and ReBuriki 0.1.8. What the others have and ReNight lacked is
  mostly fighting-game rules or settings Evil Night's operator menu doesn't have (its GAME OPTIONS are only
  difficulty, lives and blood colour; COIN OPTIONS free play): all four are on the System page already.
- Added:
  - extras/hook_of_the_reaper/evilngt.txt, the Hook of the Reaper game file (ReBusters' bbust2.txt layout:
    recoil, ammo, life and damage for three players; ReNight sends no Reload or Credits outputs).
  - Alt or Alt+Space no longer opens the window's menu (WM_SYSCOMMAND SC_KEYMENU ignored, from ReLayer): a
    cabinet's encoder may send Alt as a game key.
  - docs/DEVELOPING.md, docs/RELEASE_NOTES.md; README sections The game, Arcade settings, the Hook of the Reaper
    file, more troubleshooting (second mouse, controllers, the first start's setup), About and credits, and
    gameplay pictures at the top.
- Left out: Swap controllers (ReSho 64; ReNight has Your seat and pads join in order), region / language /
  BIOS choices (only the US disc), Players 2 / 3 (Evil Night has no such operator setting; all three can join).

## Flicker, seams and wobble (2026-12-07 to 2026-12-17)

Owner's reports: pillars flashing, a black line or tear, a black seam by player 3, odd lettering at startup.

- **Flicker (both pictures): the game writes into its list late.** It leaves a gap near the start of a frame's
  command list for its background quad and fills it in when the frame is nearly done. ReNight's lists were small,
  and when one filled up the code copied it aside and started again at the same address, so the late write landed
  on commands of the next part: the score display, an enemy or a pillar was missing for one frame. Now each list
  has 2 MB of room (`LIST_ROOM`, hle_gfx.cpp) plus slack, "list full" moves the limit on (`gs_more_room`), and a
  list is drawn in one piece. The log's frame line ends with "longest list N bytes": under 180 KB over whole games.
- **The chip's rule for which pixels a triangle covers** (te.cpp `draw_triangle`, from MAME's setup_triangle /
  walk_edges): corners cut to whole pixels, rows top <= y < bottom, in a row left <= x < right, sampled at the
  pixel's own (x, y). The old rasterizer's inclusive edges drew some pixels twice. Colours are cut to 0-255 at the
  corners; see-through (SSB) under bilinear filtering is a weighted majority.
- **What the Original picture keeps:** dotted black pixels along some ceiling and floor joints. The arcade's own
  models have corners part-way along a neighbour's edge, and the game rounds every corner to a whole pixel, so the
  two edges differ by a fraction (checked with the corners of both sides at frame 3199 of the watched game: edge
  (15,43)-(145,80), corner (81,62), where the edge is at 61.8).
- **Wobble (Enhanced): exact corners.** Mercury rounds corners to whole arcade pixels by adding and taking off a
  bias (0x4c(r4)), at 11 transform and 11 clipping sites. "@address name" lines in overrides_game.txt make the
  translator call `HOOK_<name>` before an instruction; `HOOK_VtxPair` / `HOOK_VtxClip` note each corner's exact
  place (a table found by rounded x, y and w), and the list recorded for the graphics card takes it back. The
  game's memory is untouched.
- **... and surfaces seen edge-on.** The game leaves out triangles that face away, judged by the rounded corners
  (26 places, `HOOK_FaceTest...`). One that only rounds to nothing (the side of a nose) would leave a sliver open
  with exact corners, showing what is behind: the heroes had black lines down their noses. `exact_facing` keeps
  such a triangle's corners on their whole pixels, so its neighbours meet as on the arcade.
- **Seams (Enhanced): the gap fill.** The scenery's cut edges don't always meet; through the hairline gaps the black
  the screen was cleared to showed, crawling along the pillars. Before each solid 3D surface a copy grown by half
  an arcade pixel is drawn with its depth squashed to almost nothing (`FILL_DEPTH`), so anything the game really
  draws there, before or after, covers it. At sharp corners it grows no more than 0.75 pixel (more made spikes
  round the figures), and it is off while the menu pictures are cut out.
- Also in Enhanced: depth comes from the rasterizer, colour and texture are taken inside the surface (centroid),
  far surfaces use averaged (mip-mapped, anisotropic) textures, overlapping shot flashes add up (the arcade's
  strictly-nearer test cuts black specks into them; the Original keeps those), and lettering, sprites and cut-outs
  are worked out for every anti-aliasing sample (`FINE`): at window sizes that aren't a whole multiple of 320x240
  the startup lettering had strokes of uneven width. The gap in "CREDI T(S)" is the game's own font spacing.
- Test options: RENIGHT_HD_NOGROW=1 (no gap fill), RENIGHT_HD_NOFAR=1 (no averaged textures),
  RENIGHT_HD_NOEXACT=1 (rounded corners), RENIGHT_TRACE_AT="from-to" (OS calls of those frames),
  RENIGHT_SHOTS / RENIGHT_WINSHOTS="n@from-to", RENIGHT_SHOTDIR=folder, RENIGHT_HIDDEN=1 (the window is never
  shown), RENIGHT_FAST=1 (a repeatable run with a window isn't held to real time), and in RENIGHT_AUTOPLAY
  "from+len:play1" (player 1 sweeps the screen shooting, reloads, presses Start now and then).

- **The flash for the guns.** On the frame of a shot the game (f_00106338) draws the background sheet at 512x384 in the
  operator menu's FLASH BRIGHTNESS colour (floats at 0x2B72D8) so the cabinet's guns can sense dark areas; black corridor
  ends flicker pale blue. Picture > Gun flash (`gun_flash`: 0 off, 1 Original graphics only = default, 2 on) draws the
  usual background instead, in te.cpp `gun_flash`, for the picture only.
- Checked 2026-12-17, every frame (work/flick/watch*.py): course B to frame 40,000 in both pictures, attract mode and a
  normal game to GAME OVER (12,000 each): no score-display blinks, 0 unknown commands.
- Gun flash proven (course A, one player, Original every frame to 8,000): with it on, 274 frames show the flash
  colour, 100 of them big areas (frames 3065-3290, the dark corridor); off, none, and the game's memory is the
  same either way (the hashes differ only on frames where the picture in memory does). In Original the flash also
  lights the arcade's own pixel gaps down the pillars as dotted pale-blue lines: part of the "pillars flashing".
  Enhanced, frames 3050-3150: on, 14 flash frames; default and off, none.
- **Repeat runs that differed: a controller.** The runs that played differently all logged "controller 1
  connected: 8BitDo ...": a pad switched on next to the PC steered the test (pads are read without the window in
  front). A scripted run (RENIGHT_AUTOPLAY) now ignores controllers (fe_input.cpp pad_init; RENIGHT_REAL_PADS=1
  keeps them). After that 28 runs side by side, some next to three windowed runs, all gave the same hashes.
- Newest build (2026-12-17): online test (work/nettest.sh 3000) 49/49 memory compares the same, 31 hash checks
  the same; save at 1600 and load at 300: the same hashes from 1700 to 2400, statecheck 0 bad; menu art made
  from a new folder: three clean pictures.
- Newest build, three players, Enhanced, every frame 1,000-14,000 on courses A, B and C (work/flick/rn.sh +
  watch3.py): 0 score-display blinks, 0 blank frames, 0 unknown commands. "Bright flashes" (600-800 a course) are the
  game's own: blue gore, the blinking RELOAD YOUR GUN, scene cuts. The 2 dark flashes on B: blue gore, and one black
  frame between two diary pages of a cutscene (6,661), the same in Original. The flicker on those pages is the game's
  own old-film effect.
- Setup download rebuilt 2026-12-17 and installed silently (66 s; run Setup.exe from PowerShell, not Git Bash, which
  turns /silent into a path). The installed game, once its new machine has initialised, gives the same memory
  hashes as the dev build; its menu art is byte-identical.
- Full games to frame 250,000 (three players, Original, courses A/B/C, 2026-12-17): all three ran to the end without a crash. Each reached a course RESULT screen and went on into new games; course A showed the ending text. 0 unknown drawing commands in the frame counters. The 5 'TE: unknown instruction 00000020' lines near frame 98,400 also appear in the oldest baseline logs, so they are the game's own and nothing new. The pale-blue whole frames on the contact sheets are the arcade gun flash (default on in Original graphics).

## Repeatable play and online play (started 2026-12-04)

- Repeatable mode (`RENIGHT_DETERMINISTIC=1`, always on online): the game's clock (`rt_time`) is no longer the
  PC's. It moves on 0.5 ms each time PPC_LOOP's budget runs out (DET_SLICE; `=N` sets N microseconds), 0.2 us
  per time-base read, and when every thread waits it jumps to the next wake-up. It is in the saved state.
  With a window it is held to real time in the scheduler's idle (`det_pace`); headless runs go flat out
  (about 4x). The game keeps its own 30 frames a second either way. The date the game sees is fixed
  (1 January 2026, UTC; online the host's local time) plus the game's clock (`rt_wall_time`).
- Sound in repeatable mode: the game's thread works the mix out itself up to the game's clock (`audio_advance`,
  from the scheduler and each loop slice), so "voices ended", CD status and sample positions come at the same
  point of the game every time; the sound card's thread only plays a ring of what has been mixed, indexed by
  output frame number (`det_play`, keeps about two buffers behind; the frame-rate line in the log counts how
  often it ran dry: 0 in tests).
- Checked: two headless runs with the same autoplay (coin, start, shooting, GAME OVER, 3600 frames) have the
  same memory at every 100th frame; a save loaded mid-game continues identically.
- Test hooks: `RENIGHT_HASH=N` (memory checksum in the log every N frames), `RENIGHT_QUIT_AT=F`,
  `RENIGHT_LOG=file`.
- Online play (netplay.cpp, from ReBusters 2nd's: same lobby screens, packets and Online page). Each PC's player
  is one cabinet seat; its controls (one 32-bit word: aim, on-screen, trigger, tilt/pump, start, coin) are sent
  and used `delay` frames later. The host keeps its "Your seat"; the joiner gets the seat it asked for, or the
  next one round if the host has it. Both start from power-on with the host's knvram/rtc/eeprom (the joiner's
  own files are not written), date and delay; the hello checks the build and a hash of the game program and the
  sound data the game hears back (810a03.16h, music.txt).
- Rollback. At each frame boundary (display.cpp, after the frame counter moves on) the game's thread reads and
  sends this player's controls, then yields; the scheduler's `netplay_service` (no thread running) waits only if
  the other player is more than MAX_PRED (8) frames behind, takes a snapshot of the boundary, or, if a guess for
  an earlier frame turned out wrong, puts that frame's snapshot back. The game's thread then resumes at that same
  yield, in whichever frame it now is, and gets that frame's controls (the other player's, or the last ones seen
  as a guess). Frames played again are not drawn or shown (`te_skip_drawing`, display.cpp returns early) and the
  real-time pacing stands aside.
- Snapshots (savestate.cpp `snap_*`): the guest memory and the area are reserved with MEM_WRITE_WATCH; a shadow
  copy holds the newest snapshot, and each snapshot keeps an undo list of the pages written before the next one
  (Windows' write watch). The runtime's variables are copied whole. About 0.2-0.5 ms a frame; putting one back
  0.2-0.6 ms; a replayed frame about 5-9 ms (two copies sharing this PC).
- Sound needs nothing special: the mix is worked out on the game's thread up to the game's clock and the ring
  is indexed by output frame, so frames played again overwrite what hasn't been played yet; a sound from a
  wrong guess that has already played stays played.
- Memory checks: every 60 frames a fingerprint (first 32 MB, leaving out the screen and z buffers, which depend
  on the renderer and aren't drawn in replays) waits until every earlier frame is confirmed, then is sent and
  compared ("OUT OF STEP" in the log if they differ). A side that runs ahead of the other sleeps a little and
  tells the pacing so (`rt_time_skip`).
- Command line: `--netplay-host PORT`, `--netplay-join ADDRESS[:PORT]`, `--netplay-delay N`;
  `RENIGHT_NET_SEAT=1-3` (tests), `RENIGHT_NET_SIM=delay_ms,jitter_ms,loss%` (a bad connection),
  `RENIGHT_NET_TRACE=1` (each rollback in the log). `work/nettest.sh FRAMES ["ENV=..."]` runs a host and a joiner
  on this PC with their own autoplay (`NW=RENIGHT_NO_SAVE=1` in front: with windows).
- Checked 2026-12-04, host seat 1 and joiner seat 2 (shotgun), both join and score:
  - this PC's own network, 3000 frames: no waiting, every comparison the same;
  - simulated 60 ms + 20 ms jitter + 5% loss each way (ping about 190 ms), 2400 frames, headless: no waiting,
    about 130 rollbacks each (deepest 5 frames, longest 37 ms), 39 of 39 comparisons the same;
  - with windows, sound and the graphics-card renderer, simulated 40 ms + 20 ms + 3%: 30 frames a second,
    sound never ran dry, every comparison the same.
  - Not tried: two real PCs, over the internet, the pause menu during a game, three players.
- With a ping above twice the delay (2 frames = 67 ms) one side plays nearly every frame on a guess; that is
  what rollback is for, but a higher delay means fewer corrections.

## Mounted guns (from ReBusters 2nd 0.1.12 and 0.1.13, 2026-12-19)

- Ported from ReBusters 2nd's commits 0f5bd55 (0.1.12, its GitHub issue 7) and 11c222f (0.1.13, Global VR Analog
  Guns from Brad-D's build): `frontend/fe_mounted.cpp` and `fe_dinput.cpp` as they are, the joystick reading in
  `fe_input.cpp`, `fe_read_guns` in `fe_mice.cpp` (mounted guns after the mice, their position wins), settings and
  the Controls page (Show: Mounted guns; per player Gun type, Mounted device, Axes, Reverse X / Y, Steady aim,
  Gun's own recoil, Gun's ammo display, Reading, Calibrate, Clear calibration, and the buttons).
- ReNight's differences: the buttons are Evil Night's: Mounted: trigger, reload, tilt / pump (FeGun btn 0-2, which
  display.cpp gives the game as trigger, reload and the tilt switch / pump), insert coin, Start. Defaults button 1,
  2, 3, coin and Start none; that is also the Global VR gun's layout, so ReBusters' "set the Global VR buttons"
  step is left out. settings.ini: `pN_gun_type`, `pN_mounted_device`, `_axes`, `_reverse_x`, `_reverse_y`,
  `_fire`, `_reload`, `_tilt` (ReBusters: `_pump`, `_bomb`), `_coin`, `_start`, `_recoil`, `_ammo_display`,
  `_steady`, `_cal_left/top/right/bottom`, `_path`. Shooting off the screen still reloads: a gun aimed past the
  edge (or a calibrated corner) sits on the edge, which display.cpp counts as off the screen.
- Global VR feedback: `fe_gun_outputs.cpp` keeps ReNight's addresses and its "no recoil or damage in the attract
  demo" (0x1D28E3); it now works out shots and ammo every frame whether or not Light-gun outputs is on and hands
  them to `mounted_feedback_frame`. The display shows the bullets or shells (6 in a full pistol, 4 in the
  shotgun), 00 when not playing and in the demo (ReBusters shows its 16-bit ammo, at most 99). The outputs go by
  cabinet position and the mounted guns by the PC's players, so they are matched through Controls > Your seat.
- Test hooks (as ReBusters', renamed): `RENIGHT_TEST_JOY="F:I:x,y,buttons;..."` makes up joystick I's reading
  from frame F (the PC's own devices are then never read as mounted guns; each change of a mounted gun's sight
  or buttons goes to the log; the focus is not needed, for hidden-window runs); `RENIGHT_TEST_GLOBALVR=1` (the
  test guns are Global VR guns, their reports go to the log); `RENIGHT_TEST_CALIBRATE=N`; `RENIGHT_CTL_VIEW=4`
  opens Controls on Mounted guns for `RENIGHT_MENU_TEST`. `RENIGHT_GUN_OUTPUT_TRACE` now traces with the setting
  off too. `RENIGHT_MENU_TEST=controls@Mounted: Start` now works for row labels with a colon.
- Checked (hidden window or none, made-up gun): 25% / 25% puts the sight at 160,60 of 640x240 and the crosshair
  there in the picture; Reverse X gives 479,60; calibration 10000,8000 to 50000,40000 then 30000,24000 gives
  320,120; Steady aim Strong holds +-1.2% still and still reaches the edge; coin and Start from the gun start a
  game; the trigger fires (ammo 6 -> 5, one kick report per shot), the reload button and an off-screen shot fill
  the pistol (6), seat 2's pump reloads the shotgun (3 -> 4, display 04); attract demo with the trigger held: 0
  kicks, display 00. settings.ini round trip of every new key (and a long Windows path) identical. With no
  mounted gun, the deterministic 5000-frame autoplay's memory hashes are the same as before. Not tried with a
  real mounted gun or a real Global VR gun.

## Gun flash frames with nothing else (2026-12-19)

- Found from the README screenshot runs: with Gun flash off (Enhanced's default) the graveyard boss (course A, from
  about frame 101,300 in the three-player autoplay) gave a black frame (no HUD either) with about one shot in five:
  84 of frames 101,300-101,700, in 0.1.0 too.
- What the game does there (logged with a debug build): every frame starts with a full-screen 320x240 sheet that
  only sets the z buffer (flags 0x50000, user-gen 0x68f, z control 0x2a, depth 0). On a shot's frame the 512x384
  flash sheet follows (no z), then the whole scene (~1,900 triangles) - and every scene pixel fails the z test
  (220,000 rejected against the usual 90,000; only the 76,800 pixels of the sheets written). So the arcade's frame
  is the flash alone, on purpose. In the corridors (course A, frames 3,000-3,300) the scene after the flash passes and
  draws over it, with the flash showing only through gaps.
- Three wrong tries first (counting triangles between frames shown: the game starts the next frame before this one
  is shown; leaving out a flash drawn after other triangles; counting any triangle after the flash as showing).
- Now te.cpp keeps the depth each full-screen sheet clears the z buffer to, and, for the graphics card and the CPU
  picture, the frame buffer whose latest picture is a left-out flash. A later triangle into that buffer clears it
  only if it could pass the z test over the cleared depth at some depth between its corners (DB_ZCNTL bits for
  nearer / equal / farther), or has no z test. display.cpp, showing a buffer still marked, shows the frame before
  again (the CPU picture is kept without the sights, which are drawn fresh; the graphics card shows its last frame).
- Checked (build 1520ec9, 0.1.1): boss frames 101,300-101,700 in Original (flash off) and Enhanced (default): 0 black
  frames (84 before), the 84 shot frames show the frame before; memory hashes at frame 100,000 as before; corridor
  frames 3,000-3,300 (Original, flash off) byte-identical to the build before.

## Thin lines where pictures meet (issue #1, 2026-12-20)

- Enhanced only, any screen shape, plainest at 4K: a thin line of the wrong colour along the middle of mirrored
  surfaces (the snake boss's body, the mansion step and double door on course A). A surface that shows its texture
  from edge to edge reaches half a texel past the last one, and the bilinear filter (and the averaged far sizes)
  wrapped round to the texture's opposite edge. Under a pixel at 320x240, so the Original renderer is left alone.
- `edge_range` (hd_te.cpp) gives each triangle the texels it may use; `edges_join` leaves textures whose opposite
  edges match (they tile without a join) as they were. `RENIGHT_HD_NOEDGE=1` turns it off, to compare.
- The snake's skin pictures have one cyan see-through dot in the bottom left corner (the artists' marker colour), a
  coloured speck on its body, one pixel on the arcade too. `drop_corner_mark` averages such a lone corner dot away,
  Enhanced only. It also lets the gap filler work on those surfaces: a black crack down a wall on course B
  (frame 34800 of the autoplay) is closed. Tried and taken out: keeping every see-through texel's colour out of the filter. It lost the soft
  dark edges of pillars, blades and the saw, which the arcade has.
- Left as they are: hard joins on some walls (the mansion's outside wall, course A). The wall repeats a strip of a
  larger picture (u 0.5 to 23.5 of 128) whose two sides don't match; the arcade shows the same.
- `RENIGHT_GUN_SOUND_LOG=1` logs every gun-speaker sound.
- Checked for 0.1.2: autoplay to frame 45,000 on courses A, B and C, 441 pictures against the build without the
  fixes; the installed Setup's memory hashes and recorded sound match the dev build to frame 15,700 (course C,
  health pickup at 249.883 s).

## 2026-12-21: Setup's Apps & features tickbox (0.1.3)

A third box in Setup's shortcut row (ReSho64 #5, done for every recomp at once): unticked = `/noregister`, no
registry write. Uninstall.exe is always copied. Playing from the zip (done for the HNG64 recomps and ReLayer) was
left out here: only one 4 MB sound ROM comes from evilngt.zip; the rest comes from the CHD.
