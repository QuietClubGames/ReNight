#!/usr/bin/env python3
"""
Make the Setup download (developer machine only):

    python tools/install/make_package.py     -> dist/<Product>-Setup/ and dist/<Product>-Setup.zip

The package holds Setup.exe, a trimmed Python, a trimmed 64-bit clang and this project's source (the PowerPC
translator included). It holds NO game data and nothing made from the game: Setup builds the game from the
player's own 810uba02.chd and evilngt.zip. Needs the developer toolchain on PATH (x86_64-w64-mingw32-clang++,
llvm-mingw) and Pillow (the icon).

setup_art.png (or .jpg / .webp) in the repo root becomes the picture down the right-hand side of the Setup
window (files/setup_art.png); icon_art.png becomes the icon of Setup.exe and of the game. Both would be
official game artwork, if the owner chooses to add them (there are none yet). Without them Setup is a plain
dark window and the icon our own drawing.

Adapted from ReBusters 2nd's, itself from ReLayer's tools/install/make_package.py (Copyright (c) 2026 The ReLayer
project, MIT License). The names (product, exe, version, publisher) are in product.py.
"""
import os
import shutil
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import product  # noqa: E402

DIST = os.path.join(ROOT, "dist")
NAME = product.FILE_NAME + "-Setup"
OUT = os.path.join(DIST, NAME)
FILES = os.path.join(OUT, "files")

# what the build needs from this repo (ReNight isn't a git repository yet: these folders and files, as they are)
SOURCE = ["recomp/runtime", "tools/build.py", "tools/import", "tools/ppcrecomp/elf3do.py", "tools/ppcrecomp/ppc.py",
          "tools/ppcrecomp/recomp.py", "tools/ppcrecomp/overrides_game.txt", "tools/ppcrecomp/overrides_sound.txt",
          "tools/install/build_from_game.py", "tools/install/title_icon.py", "tools/install/product.py", "tools/install/game_files.txt",
          "tools/install/sdl", "LICENSE.md", "licenses"]
NEVER_PACKAGE = (".bin", ".zip", ".chd", ".bmp", ".png", ".wav", ".log", ".ini", ".exe", ".o", ".bak", ".pyc")   # game data, saves, builds
PY_LIB_SKIP = {"test", "idlelib", "tkinter", "turtledemo", "ensurepip", "site-packages", "__pycache__", "lib2to3",
               "pydoc_data", "venv", "unittest", "sqlite3", "curses", "msilib", "distutils"}
PY_DLL_SKIP = ("_tkinter", "tcl", "tk", "_test", "_ctypes_test", "xxlimited", "sqlite3", "_sqlite3", "libcrypto",
               "libssl", "_ssl", "_hashlib")
INCLUDE_SKIP = {"ddk", "GL", "KHR", "gdiplus", "mach-o", "wrl"}


def say(*a):
    print(*a, flush=True)


def toolchain_root():
    clang = shutil.which("x86_64-w64-mingw32-clang++")
    if not clang:
        sys.exit("x86_64-w64-mingw32-clang++ is not on PATH")
    return os.path.dirname(os.path.dirname(os.path.realpath(clang)))


def copy(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)


def copy_tree(src, dst, skip_dirs=(), skip_file=lambda n: False):
    for d, dirs, files in os.walk(src):
        dirs[:] = [x for x in dirs if x not in skip_dirs]
        for f in files:
            if not skip_file(f):
                copy(os.path.join(d, f), os.path.join(dst, os.path.relpath(os.path.join(d, f), src)))


ICON_SIZES = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]


def make_logo_icon(src, ico):
    """The icon from a logo picture (icon_art.* in the repo root): on a black rounded tile, with a thin light
    outline so the logo's dark parts still show against the black."""
    from PIL import Image, ImageDraw, ImageFilter
    big = 1024
    logo = Image.open(src).convert("RGBA")
    box = logo.getchannel("A").getbbox()             # trim empty margins
    if box:
        logo = logo.crop(box)
    k = min(big * 0.94 / logo.width, big * 0.94 / logo.height)
    logo = logo.resize((round(logo.width * k), round(logo.height * k)), Image.LANCZOS)
    tile = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    ImageDraw.Draw(tile).rounded_rectangle((0, 0, big - 1, big - 1), radius=176, fill=(0, 0, 0, 255))
    pos = ((big - logo.width) // 2, (big - logo.height) // 2)
    grown = logo.getchannel("A").filter(ImageFilter.MaxFilter(11)).filter(ImageFilter.GaussianBlur(2))
    outline = Image.new("RGBA", logo.size, (0xD8, 0xDA, 0xE2, 255))
    outline.putalpha(grown)
    tile.alpha_composite(outline, pos)
    tile.alpha_composite(logo, pos)
    tile.resize((256, 256), Image.LANCZOS).save(ico, sizes=ICON_SIZES)
    say(f"icon: {os.path.basename(src)}")
    return ico


def make_icon():
    """The icon for Setup.exe and the game. icon_art.png (or .jpg / .webp) in the repo root, if present, is used (see
    make_logo_icon). Otherwise our own drawing, no game artwork: in the pause menu's colours (product.h), a
    gun sight in the fire's orange over a pale full moon, on the wall's blood-brown."""
    from PIL import Image, ImageDraw
    ico = os.path.join(HERE, "game.ico")
    for ext in (".png", ".jpg", ".jpeg", ".webp"):
        src = os.path.join(ROOT, "icon_art" + ext)
        if os.path.isfile(src):
            return make_logo_icon(src, ico)
    k = 4                                   # drawn 4x larger, then shrunk: smooth edges
    n = 256 * k
    im = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((0, 0, n - 1, n - 1), radius=44 * k, fill=(0x4A, 0x10, 0x07, 255))
    d.rounded_rectangle((3 * k, 3 * k, n - 4 * k, n - 4 * k), radius=41 * k, outline=(0xFF, 0xFF, 0xFF, 40), width=3 * k)
    orange, moon = (0xE0, 0x7A, 0x2E, 255), (0xF3, 0xD9, 0xB0, 255)
    c = n // 2
    m = 60 * k
    d.ellipse((c - m, c - m, c + m, c + m), fill=moon)
    r = 84 * k
    d.ellipse((c - r, c - r, c + r, c + r), outline=orange, width=16 * k)
    for (x0, y0, x1, y1) in ((c - 116 * k, c - 7 * k, c - 46 * k, c + 7 * k), (c + 46 * k, c - 7 * k, c + 116 * k, c + 7 * k),
                             (c - 7 * k, c - 116 * k, c + 7 * k, c - 46 * k), (c - 7 * k, c + 46 * k, c + 7 * k, c + 116 * k)):
        d.rounded_rectangle((x0, y0, x1, y1), radius=5 * k, fill=orange)
    d.ellipse((c - 14 * k, c - 14 * k, c + 14 * k, c + 14 * k), fill=(0x4A, 0x10, 0x07, 255))
    im = im.resize((256, 256), Image.LANCZOS)
    im.save(ico, sizes=ICON_SIZES)
    say("icon: gun sight over the moon (no icon_art picture)")
    return ico


SETUP_RC = """1 ICON "%(ico)s"
1 24 "%(manifest)s"
1 VERSIONINFO
FILEVERSION %(n)s
PRODUCTVERSION %(n)s
FILEOS 0x40004
FILETYPE 0x1
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904B0"
    BEGIN
      VALUE "CompanyName", "%(publisher)s"
      VALUE "FileDescription", "%(product)s Setup"
      VALUE "FileVersion", "%(v)s"
      VALUE "InternalName", "Setup"
      VALUE "LegalCopyright", "%(copyright)s"
      VALUE "OriginalFilename", "Setup.exe"
      VALUE "ProductName", "%(product)s"
      VALUE "ProductVersion", "%(v)s"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"""

MANIFEST = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <assemblyIdentity type="win32" name="%(publisher)s.%(product)s.Setup" version="%(n4)s"/>
  <description>%(product)s Setup</description>
  <dependency>
    <dependentAssembly>
      <assemblyIdentity type="win32" name="Microsoft.Windows.Common-Controls" version="6.0.0.0"
                        processorArchitecture="*" publicKeyToken="6595b64144ccf1df" language="*"/>
    </dependentAssembly>
  </dependency>
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3">
    <security><requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/></requestedPrivileges></security>
  </trustInfo>
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true</dpiAware>
    </windowsSettings>
  </application>
  <compatibility xmlns="urn:schemas-microsoft-com:compatibility.v1">
    <application><supportedOS Id="{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}"/></application>
  </compatibility>
</assembly>
"""


def build_setup_exe(tc, ico):
    clang = os.path.join(tc, "bin", "x86_64-w64-mingw32-clang.exe")
    windres = os.path.join(tc, "bin", "llvm-windres.exe")
    tmp = os.path.join(DIST, "obj")
    os.makedirs(tmp, exist_ok=True)
    v = product.VERSION
    n = (v.split(".") + ["0", "0", "0"])[:4]
    names = {"ico": ico.replace("\\", "/"), "manifest": os.path.join(tmp, "setup.manifest").replace("\\", "/"),
             "n": ",".join(n), "n4": ".".join(n), "v": v, "publisher": product.PUBLISHER,
             "product": product.PRODUCT, "copyright": product.COPYRIGHT}
    with open(os.path.join(tmp, "setup.manifest"), "w", encoding="utf-8") as f:
        f.write(MANIFEST % names)
    # version details (publisher, product, version) as Windows shows them under Properties > Details; an exe
    # without them looks like throwaway malware to antivirus heuristics
    with open(os.path.join(tmp, "setup.rc"), "w", encoding="utf-8") as f:
        f.write(SETUP_RC % names)
    with open(os.path.join(tmp, "product.h"), "w", encoding="utf-8") as f:
        f.write("/* written by make_package.py from product.py */\n")
        for key, val in (("P_PRODUCT", product.PRODUCT), ("P_GAME", product.GAME), ("P_EXE", product.EXE),
                         ("P_PUBLISHER", product.PUBLISHER), ("P_DISPLAY", product.DESCRIPTION),
                         ("P_VERSION", product.VERSION)):
            f.write('#define %s L"%s"\n' % (key, val))
    res = os.path.join(tmp, "setup_res.o")
    subprocess.check_call([windres, "--no-preprocess", "--target=pe-x86-64", os.path.join(tmp, "setup.rc"),
                           "-O", "coff", "-o", res])
    subprocess.check_call([clang, "-O2", "-s", "-municode", "-mwindows", "-Wall", "-I", tmp,
                           os.path.join(HERE, "setup_win32.c"), res,
                           "-o", os.path.join(OUT, "Setup.exe"), "-lcomctl32", "-lcomdlg32", "-lshell32", "-lole32",
                           "-luuid", "-lgdi32", "-luser32", "-ladvapi32"])


def package_source(ico):
    n = 0
    for item in SOURCE:
        p = os.path.join(ROOT, item)
        files = [p] if os.path.isfile(p) else [os.path.join(d, f) for d, dirs, fs in os.walk(p) for f in fs
                                                if "__pycache__" not in d]
        if not files:
            sys.exit(f"{item} is missing")
        for f in files:
            if f.lower().endswith(NEVER_PACKAGE):
                continue
            copy(f, os.path.join(FILES, "source", os.path.relpath(f, ROOT)))
            n += 1
    copy(ico, os.path.join(FILES, "source", "tools", "install", "game.ico"))
    say(f"source: {n} files")


def package_python():
    base = sys.base_prefix
    dst = os.path.join(FILES, "python")
    for f in os.listdir(base):
        if f.lower().endswith((".exe", ".dll")) or f == "LICENSE.txt":
            copy(os.path.join(base, f), os.path.join(dst, f))
    copy_tree(os.path.join(base, "DLLs"), os.path.join(dst, "DLLs"),
              skip_file=lambda n: n.lower().startswith(PY_DLL_SKIP))
    copy_tree(os.path.join(base, "Lib"), os.path.join(dst, "Lib"), skip_dirs=PY_LIB_SKIP)
    # a ._pth file makes this Python ignore any other Python installed on the player's PC
    ver = "python%d%d" % sys.version_info[:2]
    with open(os.path.join(dst, ver + "._pth"), "w") as f:
        f.write("Lib\nDLLs\n")
    say(f"python {sys.version.split()[0]}")


def package_clang(tc):
    dst = os.path.join(FILES, "clang")
    ver = sorted(os.listdir(os.path.join(tc, "lib", "clang")))[-1]
    major = ver.split(".")[0]
    for f in ["clang.exe", "clang++.exe", f"clang-{major}.exe", "x86_64-w64-mingw32-clang.exe",
              "x86_64-w64-mingw32-clang++.exe", "ld.lld.exe", "llvm-windres.exe",
              f"libLLVM-{major}.dll", "libclang-cpp.dll", "libc++.dll", "libunwind.dll", "libwinpthread-1.dll",
              "x86_64-w64-windows-gnu.cfg", "mingw32-common.cfg"]:
        copy(os.path.join(tc, "bin", f), os.path.join(dst, "bin", f))
    copy_tree(os.path.join(tc, "lib", "clang", ver, "include"), os.path.join(dst, "lib", "clang", ver, "include"))
    copy(os.path.join(tc, "lib", "clang", ver, "lib", "windows", "libclang_rt.builtins-x86_64.a"),
         os.path.join(dst, "lib", "clang", ver, "lib", "windows", "libclang_rt.builtins-x86_64.a"))
    # libraries: the static ones the game links, and the import libraries of Windows' own DLLs
    copy_tree(os.path.join(tc, "x86_64-w64-mingw32", "lib"), os.path.join(dst, "x86_64-w64-mingw32", "lib"),
              skip_file=lambda n: n.endswith((".la", ".json")) or n.startswith(("libSDL", "libz.")))
    os.makedirs(os.path.join(dst, "x86_64-w64-mingw32", "include"), exist_ok=True)
    # Windows headers and the C++ standard library headers (include/c++/v1)
    copy_tree(os.path.join(tc, "include"), os.path.join(dst, "include"), skip_dirs=INCLUDE_SKIP,
              skip_file=lambda n: n.endswith(".idl"))
    copy(os.path.join(tc, "LICENSE.TXT"), os.path.join(OUT, "licenses", "LLVM.txt"))
    say(f"clang {ver}")


def package_art():
    """The Setup window's picture, as a PNG no taller than it is ever shown (Setup scales it to the window)."""
    for ext in (".png", ".jpg", ".jpeg", ".webp"):
        src = os.path.join(ROOT, "setup_art" + ext)
        if os.path.isfile(src):
            from PIL import Image
            im = Image.open(src).convert("RGB")
            if im.height > 1400:
                im = im.resize((round(im.width * 1400 / im.height), 1400), Image.LANCZOS)
            im.save(os.path.join(FILES, "setup_art.png"), optimize=True)
            say(f"setup picture: {os.path.basename(src)} {im.width}x{im.height}")
            return
    say("setup picture: none (plain dark window)")


def licenses():
    lic = os.path.join(OUT, "licenses")
    copy(os.path.join(ROOT, "LICENSE.md"), os.path.join(lic, product.PRODUCT + ".md"))
    for f in os.listdir(os.path.join(ROOT, "licenses")):
        copy(os.path.join(ROOT, "licenses", f), os.path.join(lic, f))
    copy(os.path.join(sys.base_prefix, "LICENSE.txt"), os.path.join(lic, "Python.txt"))
    with open(os.path.join(lic, "mingw-w64.txt"), "w") as f:
        f.write("The Windows headers and import libraries are from the mingw-w64 project (https://www.mingw-w64.org/),\n"
                "distributed under the Zope Public License, MIT-style licenses, and public domain dedications.\n"
                "The compiler is llvm-mingw (https://github.com/mstorsjo/llvm-mingw).\n")


README = """{product}: an unofficial PC version of Evil Night (Konami, 1998)
================================================================

{product} is not an emulator. Setup translates the arcade game's own program into a Windows program on your
PC, from your own copy of the game. This download holds no game data: only {product}'s own code and the
open-source tools Setup uses.


WHAT YOU NEED
-------------
- 64-bit Windows 10 or 11, and a graphics card with Direct3D 11.
- Your own, legally obtained copy of the game, as MAME has it:
    810uba02.chd   the Evil Night disc (US version UBA), MAME's CHD (version 5)
    evilngt.zip    the Evil Night ROM set
- About 1 GB of free disk space while installing. The installed game takes about 560 MB (most of it the
  game's music, unpacked from the disc).


INSTALL
-------
1. Unzip this whole folder anywhere.
2. Run Setup.exe.
3. Choose your 810uba02.chd and your evilngt.zip, and where to install. Then press Install.

Setup checks your files, unpacks the game, builds it, makes the pause menu's pictures from the game and adds
shortcuts and an Apps & features entry (untick any of the three to skip it). It takes a few minutes. Nothing is downloaded and no administrator rights are needed. Afterwards
this folder can be deleted.

Setup is not code-signed, so Windows may say "Windows protected your PC": choose More info, then Run anyway.

To update, install a newer version into the same folder: settings, controls, save states and the arcade's
saved memory are kept. To uninstall: Windows Settings > Apps, or Uninstall.exe in the install folder.


HOW TO PLAY
-----------
The game boots like the arcade machine. Insert a coin, then press Start (with Free play on, in the menu's
System page, Start alone is enough). Up to three players; each joins with their own Start.

Each seat has its own gun, as in the arcade cabinet: players 1 and 3 have pistols (6 bullets), player 2 a
pump-action shotgun (4 shells). Shoot off the screen, or press Reload, to reload. The pistols' tilt button
fills a bar and then fires one bullet that goes through everything; the shotgun's pump button reloads it.
Controls > Your seat chooses which seat (and gun) this PC's first player takes.

The mouse:
  Left button fires, right button reloads, middle button is the tilt / pump. The side buttons: back inserts
  a coin, forward presses Start. To change which button does what: menu, Controls.
  For two or three players on mice: menu, Controls, Mice: One per player. Plug in a mouse for each player;
  each mouse's first click claims the next free gun (player 1, 2, 3).

PC light guns (Sinden, GUN4IR and the like) work as mice that point straight at the screen. For a Sinden,
turn on Picture, Light-gun border: a white frame round the picture that the gun needs to find the screen.
Controls, Light-gun outputs sends recoil, ammo and life to Hook of the Reaper (MAME-style network outputs).

Keyboard:
                        Player 1        Player 2        Player 3
  Aim                   Arrow keys      R F D G         I K J L
  Fire / reload / tilt  Z / X / C       A / S / Q       U / O / P
  Start / coin          1 / 5           2 / 6           3 / 7

Controllers (Xbox, PlayStation, Switch and most others): the first one connected is player 1, the second
player 2, the third player 3.
  Standard scheme (default): either stick aims; right trigger or A fires, right bumper or X reloads,
                             left bumper or B is the tilt / pump.
  Face buttons scheme:       A fires, B reloads, X is the tilt / pump.
  Start = Start, Back (View) = coin. Every key and button can be changed in the menu's Controls page.


THE MENU
--------
Back + Start on a controller, or Tab / Esc on the keyboard. The game pauses while it is open. The mouse works
in it: point at a row to choose it, click to change it, click a page's name to go to it, the wheel moves up
and down, right click goes back.

  Save states  eight slots, each with a picture of its moment
  Picture      window / borderless / full screen, window size, monitor, picture shape, enhanced or original
               graphics, quality, frame pacing, graphics card, light-gun border, frame rate counter
  Sound        volume, music, effects, the guns' own speakers, mute, sound output
  Controls     your seat, mice, mouse speed, crosshairs, controller schemes, keys and buttons, light-gun
               outputs
  System       the arcade operator's settings (free play, difficulty, lives, blood colour), the arcade's own
               operator menu, menu style, game buttons in the menu, cheats (infinite lives, ammo, credits;
               off online)

With System > Game buttons in the menu (on by default) each player's own game keys and buttons work the menu
too: aim moves, the trigger chooses, reload goes back, tilt / pump changes page.
  Online       experimental: host a game, join one by address, input delay, leave
  Quit         back to the game, restart, or quit

Other keys: Alt+Enter or F11 window / full screen; F9 enhanced graphics on / off; F2 the arcade's Test
button; 9 the arcade's Service button.

Enhanced graphics redraw the 3D on your graphics card at your screen's resolution.

Save states: F5 saves into the chosen slot, F8 loads it, F6 / F7 choose the slot, F4 undoes a load, F1 opens
the Save states page (on a controller: Back + RB, Back + LB, Back + D-pad left / right, Back + LT, Back + Y).
They are off during online play.


PLAYING ONLINE (EXPERIMENTAL)
-----------------------------
Two players, each on their own PC with their own copy. One hosts, the other joins. The two PCs connect
directly: there is no server or lobby. Each plays with their own mouse, controller or keys (the Player 1
controls on each PC), in the seat chosen in Controls > Your seat (the host keeps theirs; the joiner gets
theirs, or the next free one).

1. Host: menu, Online, Host a game. The game restarts and shows a waiting screen with your address.
2. Joiner: Online, Address to join (the host's address), then Join a game.
3. The game starts from power on for both, with the host's settings. Free play on the host saves coins.

On the same network, use the address on the host's waiting screen. Over the internet the host's router
must forward UDP port 7600 to the host's PC, or both players use a virtual-LAN tool (Tailscale, ZeroTier,
Radmin VPN). Both players need the same version.
It has passed automated tests through simulated bad connections, but has not been played between two
real PCs yet.


YOUR FILES (in the install folder)
----------------------------------
  settings.ini      the menu's settings
  controls.ini      keys, controller buttons and schemes (the comments at its top explain it)
  nvram\\            the arcade's own saved memory: operator settings, high scores, the clock
  saves\\            save states
  game_art_*.png    the pause menu's pictures, made from the game by Setup. Put a picture of your own named
                    menu_art.png here to use it instead.
  renight.log       what happened in the last run (renight.old.log is the run before)
  setup.log         what Setup did
  data\\             the game's files, unpacked from your disc image and zip

To start completely fresh, delete settings.ini, controls.ini and the nvram folder while the game is closed.


IF SOMETHING GOES WRONG
-----------------------
Setup says the disc image or zip is wrong:
  It needs MAME's 810uba02.chd (Evil Night, US version UBA) and evilngt.zip. Other versions of the game
  (Hell Night, other regions) are not supported yet.
The picture looks wrong:
  Press F9 to switch between Enhanced and Original graphics. If Original is right and Enhanced is not,
  update your graphics driver.
The game runs slowly:
  Set Quality to Auto or Performance (Picture page).
No sound:
  Check the Sound page, and which device Windows is playing to.


KNOWN GAPS
----------
- Only Evil Night's US disc (UBA) is supported; Hell Night and the other regions aren't.
- Not yet compared frame by frame with the arcade board; reports of anything that looks or sounds wrong are
  welcome.
- EXPERIMENTAL: PC light guns, several mice at once, three controllers at once and online play have only been
  tested on one PC with simulated devices and a simulated connection, never by real players on real
  hardware. They may not work for you yet; please report what happens.
- Online play is for two players and connects directly (no lobby).
- Setup is not code-signed. Windows only.


REPORTING A PROBLEM
-------------------
Please include renight.log from the install folder (the run before it is renight.old.log), and setup.log if
the problem was with installing. For an online problem, the log from both players helps.

The licenses of {product} and of the tools Setup uses are in the "licenses" folder. {product}'s source is in
files\\source.

{product} is an unofficial fan project, not affiliated with or endorsed by Konami.
Evil Night is a trademark of its owners.
"""


def main():
    tc = toolchain_root()
    if os.path.isdir(OUT):
        shutil.rmtree(OUT)
    os.makedirs(FILES)
    ico = make_icon()
    build_setup_exe(tc, ico)
    package_source(ico)
    package_python()
    package_clang(tc)
    package_art()
    licenses()
    with open(os.path.join(OUT, "README.txt"), "w", newline="\r\n") as f:
        f.write(README.format(product=product.PRODUCT, display=product.DESCRIPTION))
    shutil.rmtree(os.path.join(DIST, "obj"), ignore_errors=True)

    zpath = OUT + ".zip"
    total = 0
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for d, _, files in os.walk(OUT):
            for f in files:
                p = os.path.join(d, f)
                total += os.path.getsize(p)
                z.write(p, os.path.join(NAME, os.path.relpath(p, OUT)))
    say(f"package: {total / 2**20:.0f} MB unpacked, {os.path.getsize(zpath) / 2**20:.0f} MB zipped -> {zpath}")


if __name__ == "__main__":
    main()
