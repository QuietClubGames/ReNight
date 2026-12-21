<div align="center">

<img src="docs/images/icon.png" alt="" width="96">

# ReNight

**Evil Night, rebuilt for Windows.**<br>
An unofficial PC version of Konami's 1998 light-gun shooter for the Konami M2.

[![Latest release](https://img.shields.io/github/v/release/QuietClubGames/ReNight?include_prereleases&label=download&style=for-the-badge&color=e07a2e)](../../releases)
[![Downloads](https://img.shields.io/github/downloads/QuietClubGames/ReNight/total?style=for-the-badge&color=4c8bf5)](../../releases)
![Windows](https://img.shields.io/badge/Windows-10%20%2F%2011-0078D6?style=for-the-badge&logo=windows&logoColor=white)
[![Licence](https://img.shields.io/badge/licence-MIT%20%2B%20MAME's-6e7781?style=for-the-badge)](LICENSE.md)

**[Download](../../releases)** · [Install](#install) · [How to play](#how-to-play) · [Guns, mice and controllers](#guns-mice-and-controllers) · [The menu](#the-menu) · [Playing online](#playing-online-experimental) · [Troubleshooting](#troubleshooting)

<img src="docs/images/hero.png" alt="The butcher with his chainsaw, three players, enhanced graphics" width="820">

</div>

> [!IMPORTANT]
> ReNight does **not** include the game. You need your own legally obtained copy, as MAME has it:
> `810uba02.chd` (the Evil Night disc, US version UBA) and `evilngt.zip` (the Evil Night ROM set). Setup builds
> the game from them on your PC. The download contains only ReNight's own code and the open-source tools it uses.

> [!TIP]
> **The pause menu:** press **Tab** or **Esc** (on a controller, **Back + Start**; on an arcade cabinet,
> **Coin + Start**). Inside the menu the mouse works too: point at something to choose it, click to change it.

> [!WARNING]
> **This is an early test release.** In automated tests the game plays from power on to the ending with three
> players, on all three of the game's routes. **PC light guns, mounted guns, several mice at once, three controllers at once
> and online play are experimental:** they have only been tested on one PC with simulated devices and a
> simulated internet connection, never by real players on real hardware. Reports of how they work for you are
> very welcome.

## Contents

- [What ReNight adds](#what-renight-adds)
- [The game](#the-game)
- [What you need](#what-you-need)
- [Install](#install)
- [How to play](#how-to-play)
- [Guns, mice and controllers](#guns-mice-and-controllers)
- [The menu](#the-menu)
- [Arcade settings](#arcade-settings)
- [Save states](#save-states)
- [Playing online (experimental)](#playing-online-experimental)
- [Your files](#your-files)
- [Troubleshooting](#troubleshooting)
- [Known gaps](#known-gaps)
- [For developers](#for-developers)
- [About and credits](#about-and-credits)

## What ReNight adds

| | |
|---|---|
| **No light gun needed** | The mouse is your gun: point and click to fire, right-click to reload, middle-click for the pistols' tilt shot or the shotgun's pump. |
| **Up to three players** | Each player can have their own mouse, controller or set of keys, in the seat (and gun) they choose. |
| **PC light guns** | Sinden, GUN4IR and the like point straight at the screen, with a white-border option for Sinden, the sights can be hidden, and guns with recoil can kick on every shot (through Hook of the Reaper). *(Experimental.)* |
| **Mounted guns** | Arcade guns fixed to a cabinet, through an encoder or Arduino board: the sight sits exactly where the gun points, with reversed axes, calibration, steady aim and up to three guns on one board; Global VR guns kick and show their ammo by themselves. *(Experimental.)* |
| **Controllers** | **Most pads work**: Xbox, PlayStation, Switch, 8BitDo, arcade sticks and other USB pads (through SDL), for all three players. The stick aims faster the further you push it, two ready-made layouts, full remapping. |
| **Sharper 3D** | The 3D is redrawn on your graphics card at your screen's resolution, with Auto quality that steps down on slower cards. Or keep the arcade's own 320 × 240 picture (F9 switches). |
| **Your screen, your way** | Window, borderless or exclusive full screen; sharp, smooth, scanlines, or the look of an arcade monitor (**CRT**, flat or curved). |
| **Save states** | Eight slots with a picture of each moment. Quick save F5, quick load F8, undo a load with F4; on a controller, hold Back with a bumper. They survive quitting the game. |
| **Arcade settings in a menu** | Free play, difficulty, lives, blood colour, and the arcade's own operator menu. |
| **Online co-op (experimental)** | Two players over the internet or a home network, with rollback. See [Playing online](#playing-online-experimental). |
| **Native** | Not an emulator: Setup translates the arcade's own PowerPC program into a Windows program on your PC, and ReNight provides what the arcade board did: the 3D chip, the sound, the disc drive, the guns. |

<div align="center">
<img src="docs/images/skeletons.png" alt="Skeletons in the mansion's corridors" width="400"> <img src="docs/images/brute.png" alt="A brute with a boulder" width="400">
<img src="docs/images/jaws.png" alt="A monster's open jaws" width="400"> <img src="docs/images/gargoyle.png" alt="The gargoyle in the graveyard" width="400">
</div>

## The game

*Evil Night* is a light-gun shooter that Konami released in arcades in 1998 on its M2 board (in Japan it is
*Hell Night*). Up to three players, each with a gun, fight their way through a mansion full of monsters. Players 1 and 3
have pistols with a tilt button for a charged shot; player 2 has a pump-action shotgun. The heroes are Henry
Jones, Alicia Sevigny and Joe Hamilton.

<div align="center">
<img src="docs/images/play1.png" alt="A zombie in the mansion's hall of pillars" width="400"> <img src="docs/images/play2.png" alt="A dark corridor in the mansion; a door bursts open beside a zombie" width="400">
</div>

## What you need

- 64-bit Windows 10 or 11, and a graphics card with Direct3D 11.
- Your own copy of the game, as MAME has it: `810uba02.chd` (MAME's CHD, version 5) and `evilngt.zip`.
- About 1 GB of free disk space while installing. The installed game takes about 560 MB (most of it the
  game's music, unpacked from the disc).

## Install

1. Download `ReNight-Setup.zip` from [Releases](../../releases) and unzip the whole folder anywhere.
2. Run `Setup.exe`.
3. Choose your `810uba02.chd` and your `evilngt.zip`, and where to install. Then press **Install**.

Setup checks your files, unpacks the game, builds it, makes the pause menu's pictures from the game and adds
shortcuts and an entry in Windows' installed programs (Apps & features); untick any of the three to skip it.
It takes a minute or two (longer on an older PC). Nothing is downloaded and no administrator
rights are needed. Afterwards the Setup folder can be deleted.

Setup is not code-signed, so Windows may say "Windows protected your PC": choose **More info**, then
**Run anyway**.

**Updating:** install a newer version into the same folder. Settings, controls and the arcade's
saved memory are kept. Save states made in an older version can't be loaded in a newer one, so finish a saved
game first.<br>
**Uninstalling:** Windows Settings > Apps, or `Uninstall.exe` in the install folder (the only way if you
unticked the Apps & features entry). It asks whether to keep your settings and saves.

## How to play

The game boots like the arcade machine. Insert a coin, then press Start (with **Free play** on, on the menu's
System page, Start alone is enough). Up to three players; each joins with their own Start.

Each seat has its own gun, as in the arcade cabinet: players 1 and 3 have **pistols** (6 bullets), player 2 a
**pump-action shotgun** (4 shells). Shoot off the screen, or press Reload, to reload. The pistols' **tilt**
button fills a bar and then fires one bullet that goes through everything; the shotgun's **pump** reloads it.
**Controls > Your seat** chooses which seat (and gun) this PC's first player takes.

## Guns, mice and controllers

**The mouse:** left button fires, right button reloads, middle button is the tilt / pump. The side buttons:
back inserts a coin, forward presses Start. For two or three players on mice: **Controls > Mice: One per
player**; each mouse's first click claims the next free gun.

**PC light guns** *(experimental)* (Sinden, GUN4IR and the like) work as mice that point straight at the
screen. For a Sinden, turn on **Picture > Light-gun border**. **Controls > Light-gun outputs** sends recoil,
ammo and life to [Hook of the Reaper](https://github.com/Fusion-Lightguns/Hook-Of-The-Reaper), the
way MAME does (its network outputs, on this PC only, port 8000), so recoil guns kick on every shot. Hook of the
Reaper needs a game file for `evilngt`: download [evilngt.txt](extras/hook_of_the_reaper/evilngt.txt) (also
attached to each release) and put it in its game files folder. The outputs are `MSOP_P1_Recoil`,
`MSOP_P1_Damage`, `MSOP_P1_Ammo` and `MSOP_P1_Life`, and the same for P2 and P3. **Controls > Show
crosshairs** hides the game's sights for players who aim with a real gun.

**Mounted guns** *(experimental)* (arcade cabinets): guns fixed to the cabinet that tell the game where they
point through two potentiometers, wired to a board Windows sees as a game controller (an Ultimarc encoder, an
Arduino such as a Pro Micro, a modified USB pad board). ReNight reads the gun's two axes and puts the sight exactly
where it points, the way the cabinet does. In **Controls > Show: Mounted guns**, for each **Player**:

- **Gun type:** *Mounted gun*. (Mice, light guns and controllers keep working as before for everyone else.)
- **Mounted device:** which game controller is that player's gun (*Mounted gun 1* is the first Windows lists).
  The gun itself is remembered, so it stays that player's when other devices are plugged in or out. If it isn't
  plugged in, no other device is used in its place.
- **Axes:** most boards put the first gun on axes 1 and 2 (X and Y). A board carrying two or three guns puts the
  next ones on 3 and 4, 5 and 6: give each player the same device with their own axes.
- **Reverse X / Reverse Y:** for guns wired the other way round.
- **Reading:** what the gun reports now and which buttons are held: move the gun and press its buttons to see
  which number each one is.
- **Steady aim:** ignores the smallest movements of the gun so the sight doesn't shake (Off, Light, Medium,
  Strong).
- **Calibrate:** the menu closes; aim at the top-left corner of the picture and pull the trigger, then at the
  bottom-right. Not needed if the gun is already calibrated in Windows and reaches every edge: ReNight reads guns
  with the calibration saved in Windows' game controller settings (Properties > Settings > Calibrate).
- **Mounted: trigger, reload, tilt / pump, insert coin, Start:** which of the board's buttons does each (button 1
  fires, 2 reloads and 3 is the pistols' tilt or the shotgun's pump unless you change them). Shooting off the
  screen reloads too, as on the cabinet.

A board chosen as a mounted gun is not also used as a controller. Recoil and ammo displays work through Hook of
the Reaper as above. **Global VR Analog Guns** (USB 04B4 / 6870) are recognised by themselves, and ReNight drives
the gun's own **recoil** (a kick on every shot) and its two-digit **ammo display** (the bullets or shells left, 00
when not playing) with no other program. Each can be turned off for each player: **Gun's own recoil** and **Gun's
ammo display**. Nothing kicks during the attract demo. Thanks to **Brad-D**, whose mounted-gun build for
[ReBusters 2nd](https://github.com/QuietClubGames/ReBusters2nd/issues/7) is where these came from.

**Controllers** (Xbox, PlayStation, Switch and most others): the first one connected is player 1, the second
player 2, the third player 3. Controllers are read through [SDL](https://www.libsdl.org/) and
[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB), so most pads and arcade sticks are
recognised with their buttons named as printed on them.

| | Standard scheme (default) | Face buttons scheme |
|---|---|---|
| Aim | either stick | either stick |
| Fire | right trigger or A | A |
| Reload | right bumper or X | B |
| Tilt / pump | left bumper or B | X |
| Start / coin | Start / Back | Start / Back |

**Keyboard:**

| | Player 1 | Player 2 | Player 3 |
|---|---|---|---|
| Aim | Arrow keys | R F D G | I K J L |
| Fire / reload / tilt | Z / X / C | A / S / Q | U / O / P |
| Start / coin | 1 / 5 | 2 / 6 | 3 / 7 |

Every key and button can be changed on the menu's **Controls** page. The Start and coin keys are the top row's
1-3 and 5-7 by their place on the keyboard, so they are the same keys on AZERTY, QWERTZ and other layouts.

## The menu

<img src="docs/images/menu_tabs.png" alt="The pause menu: the sections as tabs across the top, the Picture page's settings below" width="420" align="right">

Press **Tab** or **Esc** on the keyboard, or **Back + Start** on a controller. The game pauses while the menu
is open. The sections are **tabs** along a blood-brown band across the top; the chosen section's settings are
in the panel below, with one of the game's characters (cut out of your own disc by Setup) faint behind them.

| | Controller | Keyboard | Mouse |
|---|---|---|---|
| Change tab | LB / RB | Q / E | Click the tab |
| Choose a setting | D-pad or stick up / down | Up / down | Point at it |
| Change it | Left / right, or A | Left / right, or Enter | Click it (‹ › step a value) |
| Peek at the game | Hold Y | Hold P | Hold the middle button |
| Back to the game | B or Start | Esc or Tab | Click RESUME, or right click |

**Arcade cabinet:** a player's Coin + Start keys pressed together also open the menu (for cabinets whose
controls send only the game keys). Coin alone still inserts a coin, when it is let go.

On a PlayStation pad A is Cross, B is Circle, Y is Triangle and LB / RB are L1 / R1. What each button does
right now is always along the bottom of the menu, and with the mouse those hints are buttons too.

With **System > Game buttons in the menu** (on by default) each player's own game keys and buttons work the
menu too: aim moves, the trigger chooses, reload goes back, tilt / pump changes tab. Start and coin do nothing
there.

<br clear="right">

<img src="docs/images/hints.png" alt="The hints along the bottom: keyboard, then controller" width="820">

*The hints along the bottom: keyboard above, controller below.*

Hold **Y** (**P** on the keyboard) to **peek**: the menu fades away and the paused game shows full size with the
settings as they are now; let go and the menu comes back where it was.

**Prefer the earlier menus?** They're still there, in **System > Menu style**: **Two steps** (the sections down
the left: choose one, A to go in, B to come back) or **Quick** (the same strip on the left, worked like the tabs).

<img src="docs/images/menu.png" alt="The Picture page, with the screen filter's preview card" width="400"> <img src="docs/images/peek.png" alt="Peek: the menu faded away, the paused game full size" width="400">
<img src="docs/images/sound.png" alt="The Sound page" width="400"> <img src="docs/images/system.png" alt="The System page" width="400">
<img src="docs/images/saves.png" alt="The Save states page" width="400"> <img src="docs/images/controls.png" alt="The Controls page" width="400">
<img src="docs/images/quit.png" alt="The Quit box" width="400">

*Left to right: choosing a screen filter shows the paused game through it on a big card; holding Y (P) to peek;
the Sound page; the System page; the Save states page; the Controls page; the Quit box.*

| Section | What's there |
|---|---|
| **Resume** | Straight back to the game |
| **Save states** | Eight slots with pictures and dates: Enter (A) load, F5 (X) save here, Delete (Y) delete. Saving over a filled slot replaces it at once; deleting asks for a second press |
| **Picture** | Window / borderless / full screen, window size, monitor, picture shape, enhanced or original graphics, quality (Auto, Low for handhelds, and up), screen filter (with a preview card showing the paused game through it), frame pacing, graphics card, light-gun border, gun flash, frame-rate counter |
| **Sound** | Volume, Music and Effects, the guns' own speakers, mute, sound in the background, sound output (Automatic or any of the PC's speakers, headphones, TVs) |
| **Controls** | Your seat, mice (one player, or one per player), show crosshairs, light-gun outputs, mounted guns, controller schemes, keys and buttons for each player |
| **System** | The arcade's settings (free play, difficulty, lives, blood colour), the arcade's operator menu, pause in the background (off unless you turn it on), Menu style (Tabs, Two steps or Quick), Menu mouse, Game buttons in the menu (on), cheats (infinite lives, ammo, credits; off online) |
| **Online** | Experimental. Host a game, join one by address, input delay, leave |
| **Quit** | A small box: back to the game, restart the game, or quit to the desktop |

| Key | Does |
|---|---|
| Alt+Enter or F11 | Window / full screen |
| F9 | Enhanced graphics on / off |
| F2 | The arcade's Test button (operator menu) |
| 9 | The arcade's Service button |

## Arcade settings

<img src="docs/images/title.png" alt="The title screen" width="400" align="right">

The arcade's own operator settings are on the menu's **System** page, so there is no need to go into the
arcade's test menu (it is still there: **System > Arcade operator menu**, or F2):

- **Free play**: Start alone begins a game, no coins needed.
- **Difficulty**: 1 (easiest) to 8 (hardest); 4 is the arcade's normal.
- **Lives**: 2 to 5.
- **Blood colour**: red, blue, lightning or dark blue.

They are saved in the arcade's own memory (`nvram\` in the install folder), as the operator menu would. In
online play the host's are used.

<br clear="right">

## Save states

<img src="docs/images/saves.png" alt="The Save states page" width="420" align="right">

| | Keyboard | Controller |
|---|---|---|
| Quick save (into the chosen slot) | F5 | Back + RB |
| Quick load (from the chosen slot) | F8 | Back + LB |
| Choose the slot | F6 / F7 | Back + D-pad left / right |
| Undo a load (press again to redo) | F4 | Back + LT |
| Open the Save states page | F1 | Back + Y |

Save states are off during online play.

<br clear="right">

## Playing online *(experimental)*

Two players, each on their own PC with their own copy. One hosts, the other joins; the PCs connect directly
(no server or lobby). Each plays in the seat chosen in **Controls > Your seat** (the joiner gets the next free
one if the host has it).

1. Host: **Online > Host a game**. The game restarts and shows a waiting screen with your address.
2. Joiner: **Online > Address to join** (the host's address), then **Join a game**.
3. The game starts from power on for both, with the host's settings.

Over the internet the host's router must forward **UDP port 7600**, or both players use a virtual-LAN tool
(Tailscale, ZeroTier, Radmin VPN). Both need the same version. It has passed automated tests through
simulated bad connections, but has not been played between two real PCs yet.

## Your files

In the install folder:

| File | What it is |
|---|---|
| `settings.ini` | the menu's settings |
| `controls.ini` | keys, controller buttons and schemes |
| `nvram\` | the arcade's own saved memory: operator settings, high scores, the clock |
| `saves\` | save states |
| `game_art_*.png` | the pause menu's pictures, made from the game by Setup (a `menu_art.png` of your own is used instead) |
| `renight.log` | what happened in the last run (`renight.old.log` is the run before) |
| `setup.log` | what Setup did |
| `data\` | the game's files, unpacked from your disc image and zip |

To start completely fresh, delete `settings.ini`, `controls.ini` and the `nvram` folder while the game is closed.

## Troubleshooting

- **Setup says the disc image or zip is wrong:** it needs MAME's `810uba02.chd` (Evil Night, US version UBA)
  and `evilngt.zip`. Hell Night and the other regions aren't supported yet.
- **The picture looks wrong:** press F9 to switch between Enhanced and Original graphics. If Original is
  right and Enhanced is not, update your graphics driver.
- **The game runs slowly:** set **Picture > Quality** to Auto: it starts sharp and steps down by itself if your
  graphics card can't keep full speed. On a handheld PC or an older laptop choose **Low** (the arcade's own
  resolution). Original graphics (F9) is lighter still. If it is still slow, please report it with `renight.log`:
  every 10 seconds it notes the speed and how long each frame took.
- **Steam Deck and Linux:** ReNight is made for Windows, but should run through Steam's Proton. Add `Setup.exe`
  to Steam as a non-Steam game, force a Proton version in its Compatibility settings and install; then do the
  same for `ReNight.exe` in the install folder. Set **Quality** to Low (or keep Auto) and use borderless full
  screen. Not tested on a Deck by us: reports and logs welcome.
- **Dark parts of the picture flash pale blue with every shot:** the arcade does that on purpose, so its light
  guns can see dark parts of the screen. ReNight leaves it out of Enhanced graphics and keeps it in Original;
  change that with **Picture > Gun flash**.
- **No sound:** check Volume and Mute on the Sound page, and **Sound output** there (Automatic follows Windows).
- **My second mouse moves player 1's sight:** set **Controls > Mice** to **One per player**, then click once
  with each mouse in turn: the first click claims the next free gun. **Choose mice again** starts over.
- **My controller isn't detected, or its buttons are in odd places:** press any button on it (pads that aren't
  in the controller list wait for a first press), then set its buttons on the Controls page. A newer
  `gamecontrollerdb.txt` from SDL_GameControllerDB in the install folder may know it. Steam can take over
  PlayStation and Switch pads while it runs (Steam Input); if a pad acts oddly with Steam open, turn Steam Input
  off for that pad or close Steam.
- **The arcade's settings keep resetting, or it says RTC / EEPROM INITIALIZE:** that is the arcade setting up
  its memory on the first start, and again if `nvram\` was deleted or damaged. It only happens once.

When reporting a problem, please include `renight.log` (and `renight.old.log`), and `setup.log` if it was
about installing.

## Known gaps

- Only Evil Night's US disc (UBA) is supported.
- Not yet compared frame by frame with the arcade board.
- *Experimental:* PC light guns, several mice at once, three controllers and online play have only been
  tested on one PC with simulated devices and a simulated connection.
- Setup is not code-signed. Windows only.

## For developers

- [docs/DEVELOPING.md](docs/DEVELOPING.md): building from source, the tools, the test options.
- [NOTES.md](NOTES.md): the working diary. It records what was found in the game and the hardware, and why
  things are the way they are.

## About and credits

ReNight is made the same way as [ReBusters 2nd](https://github.com/QuietClubGames/ReBusters2nd),
[ReFury](https://github.com/QuietClubGames/ReFury), [ReSho 64](https://github.com/QuietClubGames/ReSho64),
[ReBuriki](https://github.com/QuietClubGames/ReBuriki) and [ReLayer](https://github.com/QuietClubGames/ReLayer):
the arcade program is translated into a native Windows program (a *static recompilation*), and portable code
stands in for the arcade hardware. The M2 needed its own PowerPC translator, written for ReNight.

Made with Claude, Anthropic's AI model. It stands on [MAME](https://www.mamedev.org/) and its Konami M2 driver
(the Triangle Engine and the gun board's sound follow it closely), [SDL](https://www.libsdl.org/) and
[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB) for controllers, and the front end of
ReBusters 2nd and ReLayer. The light-gun outputs build on code jackiebrown098 contributed to ReBusters 2nd.
Licences: [LICENSE.md](LICENSE.md).

<sub>A fan project, not affiliated with or endorsed by Konami. Evil Night and Hell Night are trademarks of their
owners.</sub>
