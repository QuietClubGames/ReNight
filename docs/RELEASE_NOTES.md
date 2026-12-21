# ReNight release notes

## 0.1.3

- **Apps & features is now a choice.** Setup has a third tickbox next to the two shortcut ones: untick it and
  nothing is written to the Windows registry, so the game doesn't appear in Windows' installed programs. It can
  still be uninstalled with `Uninstall.exe` in its folder, which Setup now always puts there. From the command
  line, `Setup.exe /noregister` does the same.

Same install as before: download `ReNight-Setup.zip`, run `Setup.exe` and install into the same folder. Your
settings, controls and save memory are kept. Save states made in an older version may not load in a newer
one, so finish a saved game first.

## 0.1.2

- **The health pickup no longer makes a burst of loud static.** It is one of three sounds the arcade plays through
  its gun speakers uncompressed, and ReNight read them as compressed. It is now the short chime it should be.
- **69 other effects sound cleaner:** they drifted off centre as they played, and the loudest parts of most were cut
  off.
- **No more thin lines where textures meet** (Enhanced graphics, plainest at 4K): down the snake boss's body, on
  steps, doors and walls. The smoothing picked up colour from the texture's opposite edge.
- Also in Enhanced graphics: a blue-green speck on the snake boss and a thin black crack in a wall are gone.

Thanks to **SegataNoKen** for the report and the video (issue #1).

Same install as before: download `ReNight-Setup.zip`, run `Setup.exe` and install into the same folder. Your
settings, controls and save memory are kept. Save states made in an older version can't be loaded in a newer one
(the 0.1.1 notes were wrong about that), so finish a saved game first.

## 0.1.1

- **Mounted guns** *(experimental)*, as in ReBusters 2nd: for arcade cabinets whose guns are fixed to the cabinet
  and wired to a board that Windows sees as a game controller (an Ultimarc encoder, an Arduino, a modified USB pad
  board). **Controls > Show: Mounted guns**, for each player: Gun type *Mounted gun*, which device (remembered by
  the device itself, so it stays with its player when other devices are plugged in or out), which two axes (boards
  can carry two or three guns), Reverse X / Y, a live reading, Steady aim, Calibrate (or Windows' own
  calibration), and which button is trigger, reload, tilt / pump, coin and Start. The sight goes exactly where the
  gun points; shooting off the screen reloads, as on the cabinet.
- **Global VR Analog Guns** are recognised by themselves: ReNight kicks the gun's own recoil on every shot and
  shows the bullets or shells left on its two-digit display, with no other program. Nothing kicks during the
  attract demo. Thanks to **Brad-D**, whose mounted-gun build for ReBusters 2nd is where these came from.
- **No more black frames at the final boss:** with Gun flash off (the default in Enhanced graphics), each shot at
  the graveyard boss showed a black frame, because there the arcade's flash frame has nothing in it but the flash.
  The picture before it now stays on screen instead.
- A new README with screenshots.

*Mounted guns: tested with a pretend gun, not yet a real one.*

Same install as before: download `ReNight-Setup.zip`, run `Setup.exe` and install into the same folder. Your
settings, controls and save memory are kept.

## 0.1.0 (first test release)

ReNight is an unofficial PC version of **Evil Night** (Konami, 1998, Konami M2). It does not include the game:
you need your own legally obtained copy as MAME has it, the disc image `810uba02.chd` and the ROM set
`evilngt.zip`. Setup turns them into a native Windows program on your PC.

**Download:** `ReNight-Setup.zip`. Unzip it, run `Setup.exe` and choose your two files. Setup isn't code-signed,
so Windows may say "Windows protected your PC": choose **More info**, then **Run anyway**.

### What's in it

- **The whole game, running natively:** the game's PowerPC program translated into a Windows program, with the
  M2's 3D chip, sound, disc drive and guns provided by ReNight.
- **Enhanced graphics:** the 3D redrawn on your graphics card at your screen's resolution, with Auto quality
  that steps down on slower cards and a Low setting for handhelds. F9 switches to the arcade's own picture.
  Screen filters (sharp, smooth, scanlines, CRT, CRT curved), window / borderless / full screen.
  The arcade's pale flash of the dark background with every shot (for its light guns) is left out of Enhanced
  graphics and kept in Original: **Picture > Gun flash**.
- **Up to three players** with mice (one per player), PC light guns, controllers (SDL, most pads) or the
  keyboard. Keys by their place on any keyboard layout.
- **The pause menu** (Tab or Esc; Back + Start on a pad; Coin + Start on an arcade cabinet's keys), in the Tabs
  style, with Peek, the filter preview card and pictures of the game's characters made from your own disc.
- **Save states:** eight slots with pictures, quick save / load, undo a load.
- **The arcade's settings** on the System page (free play, difficulty, lives, blood colour) and its own
  operator menu; cheats (infinite lives, ammo, credits; off online).
- **Light-gun outputs** for recoil guns through Hook of the Reaper (`evilngt.txt` attached).
- **Online play** for two players *(experimental)*.

> [!WARNING]
> **Experimental:** online play, PC light guns, several mice and three controllers have only been tested on
> one PC with simulated devices and connections. Please report how they work for you, with `renight.log`.
