# Licences

This project contains no game data and nothing made from the game. Evil Night is a trademark of its owners;
this is an unofficial fan project, not affiliated with or endorsed by Konami.

## This project's own code

Everything not listed below: MIT License.

    Copyright (c) 2026 The ReNight project

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in all
    copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

## Code that follows MAME

These parts follow MAME (https://www.mamedev.org/) closely and keep the licence of the MAME source they follow.
Each file's header names its source.

| Files | From MAME | Licence |
| --- | --- | --- |
| `recomp/runtime/te.cpp`, `hd_te.cpp` (the Triangle Engine's command format, registers and pixel pipeline) | `src/mame/konami/3dom2_te.cpp` (Philip Bennett) | BSD-3-Clause: `licenses/BSD-3-Clause.txt` |
| `recomp/runtime/audio.cpp` (the gun board's ADPCM decoding) | `src/devices/sound/ymz280b.cpp` (Aaron Giles) | BSD-3-Clause |
| `tools/import/renight_import.cpp` (how a CHD lays out a disc) | `src/lib/util/chd.cpp`, `chdcodec.cpp` (Aaron Giles) | BSD-3-Clause |

## Other parts

| Part | Licence |
| --- | --- |
| `recomp/runtime/frontend/*` and `tools/install/setup_win32.c`: adapted from ReLayer (by way of ReBusters 2nd), Copyright (c) 2026 The ReLayer project | MIT: `licenses/ReLayer-MIT.txt` |
| `tools/install/sdl/SDL2.dll` (SDL 2.30.10, the official release), which the game uses to read controllers, Copyright (C) 1997-2024 Sam Lantinga | zlib: `licenses/LICENSE-SDL2.txt` |
| `tools/install/sdl/gamecontrollerdb.txt`, the community list of controllers (SDL_GameControllerDB) | zlib: `licenses/LICENSE-SDL_GameControllerDB.txt` |
