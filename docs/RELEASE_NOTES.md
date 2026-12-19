# ReNight release notes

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
