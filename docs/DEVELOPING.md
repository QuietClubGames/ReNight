# Developing ReNight

ReNight is a static recompilation of Konami's *Evil Night* (Konami M2, 1998). The game's two PowerPC
programs on the disc (`launchMe.M2`, the game, and `sound`, the sound program) are translated to C by this
project's own translator (`tools/ppcrecomp`), and compiled with a hand-written runtime that stands in for the
M2 board and its operating system. The front end (window, menus, controls, save states, online play) comes
from [ReBusters 2nd](https://github.com/QuietClubGames/ReBusters2nd). `NOTES.md` is the project diary: what
was found, how, and what is still open. This page is the short version of how to build and test.

Nothing made from the game is ever committed or shipped. The repository holds no game code or data; builds
are made from your own `810uba02.chd` and `evilngt.zip`.

The PC version's name, "ReNight", is in two places: `recomp/runtime/product.h` and `tools/install/product.py`.

## Layout

| Path | What |
|---|---|
| `tools/import/renight_import.cpp` | Unpacks the disc's files, the music and the gun board's sound ROM from the CHD and zip into `data/`, checked against `tools/install/game_files.txt` |
| `tools/ppcrecomp/` | The PowerPC translator: `elf3do.py` reads the M2's ELF files, `ppc.py` decodes, `recomp.py` writes C; `overrides_*.txt` correct what it can't find by itself; `test_ppc.py`, `test_fpu.py` test it |
| `tools/build.py` | The developer build: import, translate, compile, link `work/build/renight.exe` |
| `recomp/runtime/` | The runtime: start-up and OS calls (`rt_main.cpp`, `hle_kernel.cpp`, `hle_gfx.cpp`), the Triangle Engine (`te.cpp`, the arcade picture; `hd_te.cpp`, the graphics-card renderer), sound (`audio.cpp`), frames and input (`display.cpp`), save states (`savestate.cpp`, `arena.cpp`), online play (`netplay.cpp`), menu pictures (`menu_art.cpp`), cheats (`cheats.cpp`), names and colours (`product.h`) |
| `recomp/runtime/frontend/` | The PC front end from ReBusters 2nd: window and Direct3D 11, the pause menu, controls, mice and light guns, save slots, light-gun outputs |
| `tools/install/` | The installer: `setup_win32.c`, `build_from_game.py` (what Setup runs), `title_icon.py` (the icon), `make_package.py`, names in `product.py` |
| `extras/hook_of_the_reaper/` | The game file for Hook of the Reaper (light-gun recoil) |
| `licenses/`, `LICENSE.md` | Licences |

## What you need

- Windows 10 or 11, 64-bit.
- [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (`clang`, `clang++`, `llvm-windres`). `tools/build.py`
  looks for it where the original machine keeps it (the `CLANG` line at its top): change that line to yours.
- Python 3.11 or newer (Pillow as well, for packaging).
- Your own `810uba02.chd` and `evilngt.zip`, in the repository folder (or pass `--chd` and `--zip`).

## Building

    python tools/build.py                 # import (first time only), translate (first time only), compile, link
    python tools/build.py --regen         # translate the two programs again (after changing the translator)

The result is `work/build/renight.exe`, run from the repository folder. The same steps as Setup, into a folder
of your choice:

    python tools/install/build_from_game.py --chd 810uba02.chd --zip evilngt.zip --dest dist/dev

## Running and testing

Command-line options: `--netplay-host PORT`, `--netplay-join ADDRESS[:PORT]`, `--netplay-delay N`,
`--make-menu-art` and `--make-title-picture` (what Setup uses to make the menu's pictures and the icon).

Automated runs are driven by environment variables (all `RENIGHT_...`; each is described where it is read):

- `DETERMINISTIC=1` repeatable runs (with `NO_SAVE=1` the saved memory is neither read nor written),
  `NOWINDOW=1`, `NOSOUND=1`, `QUIT_AT=N`, `LOG=file`.
- `AUTOPLAY="frame+len:what,..."` scripted coins, starts, triggers and aim; `TEST_KEYS="frame:key,..."` key presses by displayed frame; `FAKEKEY="vk:from-to,..."`
  keys held as the game reads them (Coin + Start tests); `TEST_MICE`, `TEST_HOLD`.
- `HASH=N` a fingerprint of the game's memory every N frames (two runs, or two online copies, must agree);
  `MEMDUMP="f1,f2"` the whole memory at those frames; `STATECHECK` save-state round trips.
- `SHOTS=N` the arcade picture every N frames, `WINSHOTS=N` the window; `MENU_TEST="page[@Row][-peek|-list][:pad][:frame]"`
  and `WINDOW=WxH` photograph a menu page (the README's pictures are made this way, at 1600x900).
- `SET="key=value;..."` changes `settings.ini` values for one run.
- `NET_SIM`, `NET_SEAT`, `NET_TRACE` for online tests through a simulated connection.

## Packaging

    python tools/install/make_package.py

makes `dist/ReNight-Setup/` and `dist/ReNight-Setup.zip`: Setup.exe, a trimmed Python, a trimmed clang and this
project's source (the list is at the top of `make_package.py`). Test it by unzipping somewhere clean and running

    Setup.exe /chd=<chd> /zip=<zip> /dest=<folder> /silent /noshortcuts /noregister

(from PowerShell or cmd: Git Bash turns the `/` switches into paths). `setup.log` in the folder says what it did.
