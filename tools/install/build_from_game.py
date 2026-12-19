#!/usr/bin/env python3
"""
Build a playable Evil Night from the player's own disc image and ROM set: the step Setup runs on their PC.

    python tools/install/build_from_game.py --chd 810uba02.chd --zip evilngt.zip --dest "D:/Games/ReNight"

1. check the disc image and the ROM set, and unpack what the game reads    (tools/import: the disc's files,
   the music, the gun board's sound ROM), each file checked against game_files.txt
2. translate the game's two PowerPC programs to C                           (tools/ppcrecomp, plain Python)
3. compile and link                                                         (64-bit clang, in parallel)
4. start the new game once without a window to make sure it boots
5. make the icon from the title screen and link the game again with it     (renight --make-title-picture,
   title_icon.py; if that fails the game keeps the plain icon)
6. make the pause menu's pictures from the game                             (renight --make-menu-art)
7. copy the game and its data to --dest   (settings, controls, save states and the arcade's saved memory there are kept)

Nothing made from the game is ever shipped: this script makes it on the player's machine. Lines starting with
"@@" are for Setup: "@@progress <0-100> <text>", "@@error <text>", "@@done <path to exe>".

Everything is written under <dest>/_build (removed afterwards) and <dest>; the source folder is only read.
Adapted from ReBusters 2nd's build_from_rom.py.
"""
import argparse
import concurrent.futures
import ctypes
import os
import shutil
import subprocess
import sys
import time
import traceback
import zipfile
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(SRC, "tools"))
import product  # noqa: E402
import build as devbuild  # noqa: E402  (tools/build.py: the stand-ins for OS calls not done yet)

NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)   # no console windows flashing up under Setup
LIBS = ["winmm", "gdi32", "user32", "d3d11", "dxgi", "ole32", "ws2_32", "shell32", "advapi32", "windowscodecs",
        "uuid", "dwmapi"]
# the two programs on the disc that get translated: name, file, extra recomp.py arguments (as tools/build.py)
MODULES = [("game", "launchMe.M2", []),
           ("sound", "sound", ["--text-base", "0x03c00000", "--import-base", "0x000c0000"])]
# MAME's disc image of Evil Night (US, UBA): the SHA1 its CHD header records for the whole disc
CHD_SHA1 = "e570470c1cbfe187d5bba8125616412f386264ba"
ZIP_SOUND_ROM = (0x400000, 0x05112D3A)     # 810a03.16h, the gun board's sound samples: the one file the game reads


def say(*parts):
    print(*parts, flush=True)


def progress(pct, text):
    say(f"@@progress {int(pct)} {text}")


_cleanup = []     # the scratch folder, removed if the build stops (unless --keep-work)
SCRATCH = "_build"
SCRATCH_MARK = ".setup-scratch"     # in <dest>/_build: Setup made this folder, so Setup may delete it


def fail(text):
    say(f"@@error {text}")
    for d in _cleanup:
        shutil.rmtree(d, ignore_errors=True)
    sys.exit(1)


def plain_path_hint(path):
    if path.isascii():
        return ""
    return " Try an install folder whose path has only plain English letters, such as C:\\Games\\" + product.PRODUCT + "."


def run(cmd, cwd, what, env=None, hint="", timeout=None):
    """Run a step, echoing its output into the log; stop with a readable error if it fails."""
    say("> " + " ".join(os.path.basename(c) if i == 0 else c for i, c in enumerate(cmd)))
    p = subprocess.run(cmd, cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                       encoding="utf-8", errors="replace", creationflags=NO_WINDOW, timeout=timeout)
    if p.stdout:
        say(p.stdout.rstrip())
    if p.returncode != 0:
        fail(f"{what} failed (see setup.log).{hint}")
    return p.stdout or ""


def total_ram_gb():
    class MS(ctypes.Structure):
        _fields_ = [("len", ctypes.c_ulong), ("load", ctypes.c_ulong), ("total", ctypes.c_ulonglong),
                    ("avail", ctypes.c_ulonglong), ("pf_total", ctypes.c_ulonglong), ("pf_avail", ctypes.c_ulonglong),
                    ("v_total", ctypes.c_ulonglong), ("v_avail", ctypes.c_ulonglong), ("ext", ctypes.c_ulonglong)]
    try:
        m = MS()
        m.len = ctypes.sizeof(MS)
        ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m))
        return m.total / 2**30
    except Exception:
        return 8.0


def find_tool(folder, name):
    """<folder>/name or <folder>/bin/name; without a folder, look on PATH (developer machine)."""
    if folder:
        for p in (os.path.join(folder, name), os.path.join(folder, "bin", name)):
            if os.path.isfile(p):
                return p
        return None
    return shutil.which(name)


# ------------------------------------------------------------------ 1. the player's files
def check_inputs(chd, zp):
    """Before anything is unpacked: the disc image is MAME's Evil Night CHD (by the SHA1 in its header) and the zip
    holds the gun board's sound ROM (by CRC, whatever its name)."""
    try:
        with open(chd, "rb") as f:
            head = f.read(124)
    except OSError:
        fail(f"{os.path.basename(chd)} can't be read.")
    if head[:8] != b"MComprHD":
        fail(f"{os.path.basename(chd)} is not a MAME disc image (CHD). Choose MAME's 810uba02.chd.")
    version = int.from_bytes(head[12:16], "big")
    if version != 5:
        fail(f"{os.path.basename(chd)} is an old kind of CHD (version {version}). Setup needs MAME's current "
             "810uba02.chd (CHD version 5).")
    if head[84:104].hex() != CHD_SHA1:
        fail(f"{os.path.basename(chd)} is not the Evil Night disc this needs (its checksum is different). "
             "Choose MAME's 810uba02.chd (Evil Night, US version UBA).")
    try:
        z = zipfile.ZipFile(zp)
    except (OSError, zipfile.BadZipFile):
        fail(f"{os.path.basename(zp)} can't be read as a zip file. Is the download complete?")
    found = [i for i in z.infolist() if (i.file_size, i.CRC) == ZIP_SOUND_ROM]
    z.close()
    if not found:
        fail(f"{os.path.basename(zp)} is not the Evil Night ROM set this needs: the gun board's sound ROM "
             "810a03.16h is missing or different. Choose MAME's evilngt.zip.")
    return found[0].filename


def crc_of(path):
    c = 0
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 22)
            if not b:
                return c
            c = zlib.crc32(b, c)


def check_unpacked(data):
    """Every file tools/import unpacked, against game_files.txt (path, size, CRC-32)."""
    want = []
    for line in open(os.path.join(HERE, "game_files.txt"), encoding="utf-8"):
        if line.strip() and not line.startswith("#"):
            rel, size, crc = line.rstrip("\n").rsplit(" ", 2)
            want.append((rel, int(size), int(crc, 16)))
    total = sum(s for _, s, _ in want)
    done = 0
    for rel, size, crc in want:
        p = os.path.join(data, *rel.split("/"))
        if not os.path.isfile(p) or os.path.getsize(p) != size or crc_of(p) != crc:
            say(f"{rel}: missing or different")
            fail("The game's files didn't come out of the disc image correctly (the CHD may be damaged). "
                 "Download or copy 810uba02.chd again, then press Try again.")
        done += size
        progress(12 + 8 * done / total, "Checking the game's files")


def unpack(chd, zp, build, clangxx, data):
    src = os.path.join(SRC, "tools", "import", "renight_import.cpp")
    exe = os.path.join(build, "renight_import.exe")
    run([clangxx, "-O2", "-std=c++17", "-w", src, "-o", exe, "-static"], build, "Preparing the unpacker")
    progress(6, "Unpacking the game from your disc image (about half a minute)")
    run([exe, chd, zp, data], build, "Unpacking the disc image", timeout=1800,
        hint=" The disc image or zip may be damaged: copy or download them again, then press Try again.")
    check_unpacked(data)


# ------------------------------------------------------------------ 2. translate
def translate(data, build, env):
    gens = {}
    for name, file, extra in MODULES:
        gen = os.path.join(build, "gen", name)
        run([sys.executable, os.path.join(SRC, "tools", "ppcrecomp", "recomp.py"), os.path.join(data, "files", file),
             gen, "--name", name, "--overrides", os.path.join(SRC, "tools", "ppcrecomp", "overrides_%s.txt" % name)]
            + extra, build, "Translating the game's code", env)
        gens[name] = gen
    return gens


# ------------------------------------------------------------------ 3. compile + link
def compile_all(build, clangxx, gens, jobs):
    rt = os.path.join(SRC, "recomp", "runtime")
    fe = os.path.join(rt, "frontend")
    odir = os.path.join(build, "obj")
    os.makedirs(odir, exist_ok=True)
    stubs = os.path.join(build, "hle_stubs.cpp")
    wanted, missing = devbuild.write_stubs(gens["game"], gens["sound"], rt, stubs)
    say(f"{len(wanted)} OS calls, {len(missing)} stand-ins")
    clang = os.path.join(os.path.dirname(clangxx), "x86_64-w64-mingw32-clang.exe")
    inc = ["-I", rt, "-I", gens["game"], "-I", gens["sound"]]
    tasks = []     # the same compilers and settings as tools/build.py (without the debugging information)
    for gen in (gens["game"], gens["sound"]):
        for f in sorted(os.listdir(gen)):
            if f.endswith(".c"):
                tasks.append([clang, "-O2", "-w", "-fwrapv", "-c", os.path.join(gen, f)] + inc)
    for f in sorted(os.listdir(rt)):
        if f.endswith(".cpp"):
            tasks.append([clangxx, "-O1", "-std=c++20", "-w", "-fwrapv", "-c", os.path.join(rt, f)] + inc)
    tasks.append([clangxx, "-O1", "-std=c++20", "-w", "-fwrapv", "-c", stubs] + inc)
    for f in sorted(os.listdir(fe)):
        if f.endswith(".cpp"):
            tasks.append([clangxx, "-O2", "-std=c++20", "-w", "-c", os.path.join(fe, f)] + inc)
    tasks.sort(key=lambda t: -os.path.getsize(t[t.index("-c") + 1]))   # biggest first: the slowest don't finish last

    def one(cmd):
        src = cmd[cmd.index("-c") + 1]
        obj = os.path.join(odir, os.path.basename(src).rsplit(".", 1)[0] + ".o")
        p = subprocess.run(cmd + ["-o", obj], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                           errors="replace", creationflags=NO_WINDOW)
        return src, obj, p.returncode, p.stdout

    objs, done = [], 0
    with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as ex:
        for f in concurrent.futures.as_completed([ex.submit(one, t) for t in tasks]):
            src, obj, rc, out = f.result()
            done += 1
            if out.strip():
                say(out.rstrip())
            if rc != 0:
                fail(f"Compiling {os.path.basename(src)} failed (see setup.log).")
            objs.append(obj)
            progress(26 + 56 * done / len(tasks), f"Compiling the game ({done} of {len(tasks)})")
    return sorted(objs)


# The manifest makes Windows (10 version 1903 and later) give the game its file paths as UTF-8, so it runs from
# folders whose names have characters outside the PC's own code page; and declares it DPI-aware, so Windows
# doesn't draw it small and stretch it on a display scaled to 125% or more.
GAME_MANIFEST = """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<assembly xmlns="urn:schemas-microsoft-com:asm.v1" manifestVersion="1.0">
  <application xmlns="urn:schemas-microsoft-com:asm.v3">
    <windowsSettings>
      <activeCodePage xmlns="http://schemas.microsoft.com/SMI/2019/WindowsSettings">UTF-8</activeCodePage>
      <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true</dpiAware>
      <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
    </windowsSettings>
  </application>
</assembly>
"""

GAME_RC = """%(icon)s
1 24 "game.manifest"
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
      VALUE "FileDescription", "%(description)s"
      VALUE "FileVersion", "%(v)s"
      VALUE "InternalName", "%(product)s"
      VALUE "LegalCopyright", "%(copyright)s"
      VALUE "OriginalFilename", "%(exe)s"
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


def resource_object(build, clangxx, ico=None):
    """The game's icon (made from the title screen, else tools/install/game.ico, make_package.py's drawing) and
    version details."""
    windres = os.path.join(os.path.dirname(clangxx), "llvm-windres.exe")
    if not os.path.isfile(windres):
        return []
    ico = ico or os.path.join(HERE, "game.ico")
    have_icon = os.path.isfile(ico)
    if have_icon:
        shutil.copyfile(ico, os.path.join(build, "game.ico"))
    with open(os.path.join(build, "game.manifest"), "w", encoding="ascii") as f:
        f.write(GAME_MANIFEST)
    v = product.VERSION
    with open(os.path.join(build, "game.rc"), "w", encoding="ascii") as f:
        f.write(GAME_RC % {
            "icon": '1 ICON "game.ico"' if have_icon else "",
            "n": ",".join((v.split(".") + ["0", "0", "0"])[:4]), "v": v, "publisher": product.PUBLISHER,
            "description": product.DESCRIPTION, "product": product.PRODUCT, "copyright": product.COPYRIGHT,
            "exe": product.EXE})
    p = subprocess.run([windres, "--no-preprocess", "--target=pe-x86-64", "game.rc", "-O", "coff", "-o", "game_res.o"],
                       cwd=build, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace",
                       creationflags=NO_WINDOW)
    if p.returncode != 0:
        say("icon and version details skipped: " + p.stdout.strip())
        return []
    return [os.path.join(build, "game_res.o")]


def link_command(build, clangxx, objs, exe, ico=None):
    objs = objs + resource_object(build, clangxx, ico)
    rsp = os.path.join(build, "link.rsp")
    with open(rsp, "w") as f:
        for o in objs:
            f.write('"' + o.replace("\\", "/") + '"\n')
    # -static: the C++ runtime goes into the exe (no DLLs to ship); -mwindows: no console window;
    # --no-dynamicbase: the program loads at the same address every run, as save states need (arena.h)
    return [clangxx, "-static", "-mwindows", "-Wl,--no-dynamicbase", "@" + rsp, "-o", exe] + ["-l" + l for l in LIBS]


def link(build, clangxx, objs, exe):
    run(link_command(build, clangxx, objs, exe), build, "Linking the game")


# ------------------------------------------------------------------ 4./5. try it, make the menu's pictures
def stage_game(stage, exe_tmp, data, gens):
    """The install as it will be, in <dest>/_build/stage: the exe, data\\ (and the two program images in it)."""
    os.makedirs(stage, exist_ok=True)
    shutil.copyfile(exe_tmp, os.path.join(stage, product.EXE))
    shutil.move(data, os.path.join(stage, "data"))
    for name in ("game", "sound"):
        shutil.copyfile(os.path.join(gens[name], name + "_image.bin"), os.path.join(stage, "data", name + "_image.bin"))


def try_game(stage):
    """Start the new game without a window or sound for 600 frames (about 10 seconds of the arcade's time)."""
    exe = os.path.join(stage, product.EXE)
    env = dict(os.environ, RENIGHT_NOWINDOW="1", RENIGHT_NOSOUND="1", RENIGHT_NO_SAVE="1", RENIGHT_QUIT_AT="600")
    p = subprocess.run([exe], cwd=stage, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                       errors="replace", creationflags=NO_WINDOW, timeout=300)
    log = os.path.join(stage, "renight.log")
    text = open(log, encoding="utf-8", errors="replace").read() if os.path.isfile(log) else ""
    say("\n".join(text.splitlines()[-12:]))
    if p.returncode != 0 or "[quit at frame 600]" not in text:
        fail("The game was built but did not start correctly (see setup.log)." + plain_path_hint(stage))


def make_title_icon(stage, build, clangxx, objs, exe_tmp):
    """The game's icon from the player's own title screen (title_icon.py): the new game saves its title screen
    (renight --make-title-picture: a new machine, headless, a few seconds), the logo is cut out onto a square,
    and the game is linked again with it, so its exe, shortcuts, window and taskbar button show it. Anything going
    wrong only means the plain icon, so it never stops the install."""
    exe = os.path.join(stage, product.EXE)
    try:
        p = subprocess.run([exe, "--make-title-picture"], cwd=stage, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors="replace", creationflags=NO_WINDOW, timeout=300)
        log = os.path.join(stage, "renight.log")
        text = open(log, encoding="utf-8", errors="replace").read() if os.path.isfile(log) else ""
        say("\n".join(l for l in text.splitlines() if "[title picture]" in l))
        picture = os.path.join(stage, "title_picture.png")
        if p.returncode != 0 or not os.path.isfile(picture):
            say("icon: the title screen wasn't saved (the plain icon instead)")
            return
        import title_icon
        ico = os.path.join(build, "title_icon.ico")
        title_icon.icon_from_title(picture, ico)
        os.remove(picture)
        exe_icon = os.path.join(build, "with_icon.exe")   # (linked quietly: a failure here must not stop Setup)
        p = subprocess.run(link_command(build, clangxx, objs, exe_icon, ico), cwd=build, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, errors="replace", creationflags=NO_WINDOW)
        if p.returncode != 0 or not os.path.isfile(exe_icon):
            say("icon: linking with it failed (the plain icon instead): " + p.stdout.strip()[-400:])
            return
        shutil.copyfile(exe_icon, exe)
        say("icon: made from the title screen")
    except Exception as e:                    # (an icon is not worth failing the install over)
        say(f"icon: the plain icon ({e})")


def make_menu_art(stage):
    """The pause menu's pictures (game_art_N.png), made from the game itself (renight --make-menu-art: about 40
    seconds, no window on screen). Anything going wrong only means a plain menu, so it never stops the install."""
    exe = os.path.join(stage, product.EXE)
    try:
        p = subprocess.run([exe, "--make-menu-art"], cwd=stage, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                           text=True, errors="replace", creationflags=NO_WINDOW, timeout=600)
        log = os.path.join(stage, "renight.log")
        text = open(log, encoding="utf-8", errors="replace").read() if os.path.isfile(log) else ""
        say("\n".join(l for l in text.splitlines() if "[menu art]" in l or "menu art from frame" in l))
        if p.returncode != 0:
            say("menu pictures: not made (a plain menu instead)")
    except Exception as e:                    # (a picture is not worth failing the install over)
        say(f"menu pictures: not made ({e})")


# ------------------------------------------------------------------ 6. install
def check_dest(dest):
    """Setup deletes and replaces things inside its install folder (data, _build), so it only installs into a folder
    that is new, empty, already holds this game, or holds only what a stopped install left. Anything else is
    refused."""
    if not os.path.isdir(dest) or os.path.isfile(os.path.join(dest, product.EXE)):
        return
    ours = {"setup.log", "settings.ini", "controls.ini", "nvram", "saves"}   # (what uninstalling keeps)
    if os.path.isfile(os.path.join(dest, SCRATCH, SCRATCH_MARK)):
        ours.add(SCRATCH.lower())
    others = [n for n in os.listdir(dest) if n.lower() not in ours]
    if others:
        say(f"the install folder has other files in it: {others[:8]}")
        fail(f"{dest} already has other files in it. Choose an empty or new folder for the game, for example "
             f"{os.path.join(dest, product.PRODUCT)}")


def install(stage, dest):
    exe = os.path.join(dest, product.EXE)
    if os.path.exists(exe):                       # before touching anything: can the old game be replaced?
        try:
            open(exe, "ab").close()
        except OSError:
            fail(f"{product.PRODUCT} is running. Close the game, then press Try again.")
    target = os.path.join(dest, "data")           # the game's data: the one folder that is replaced
    if os.path.isdir(target):
        try:
            shutil.rmtree(target)
        except OSError as e:
            say(f"{target}: {e}")
            fail(f"Setup couldn't replace the old game data in {target}. Close anything that has that folder "
                 "open, then press Try again.")
    shutil.move(os.path.join(stage, "data"), target)
    shutil.copyfile(os.path.join(stage, product.EXE), exe)
    # the pause menu's pictures: this build's replace any from before (game_art_1.png ...)
    for n in os.listdir(dest):
        if n.lower().startswith("game_art_") and n.lower().endswith(".png"):
            os.remove(os.path.join(dest, n))
    for n in sorted(os.listdir(stage)):
        if n.lower().startswith("game_art_") and n.lower().endswith(".png"):
            shutil.copyfile(os.path.join(stage, n), os.path.join(dest, n))
    # Controller support (SDL2 and the community list of controllers, tools/install/sdl): next to the game, which
    # loads them at start. Without them it reads Xbox controllers only.
    for f in ("SDL2.dll", "gamecontrollerdb.txt"):
        src = os.path.join(HERE, "sdl", f)
        if os.path.isfile(src):
            try:
                shutil.copyfile(src, os.path.join(dest, f))
            except OSError as e:
                say(f"{f}: not installed ({e}); Xbox controllers only")
    return exe


# ------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--chd", required=True, help="MAME's 810uba02.chd (the Evil Night disc)")
    ap.add_argument("--zip", required=True, help="MAME's evilngt.zip")
    ap.add_argument("--dest", required=True, help="folder to install the game into")
    ap.add_argument("--clang", help="folder with x86_64-w64-mingw32-clang++.exe (default: PATH)")
    ap.add_argument("--jobs", type=int, default=0, help="parallel compiles (default: by CPU count and memory)")
    ap.add_argument("--keep-work", action="store_true", help="keep the intermediate files in <dest>/_build")
    ap.add_argument("--no-art", action="store_true", help="skip making the menu's pictures (tests)")
    a = ap.parse_args()

    t0 = time.time()
    chd = os.path.abspath(a.chd)
    zp = os.path.abspath(a.zip)
    dest = os.path.abspath(a.dest)
    clangxx = find_tool(a.clang, "x86_64-w64-mingw32-clang++.exe")
    if not clangxx:
        fail("Setup's files folder is incomplete (the compiler is missing). Unzip the whole Setup download again.")
    jobs = a.jobs or max(1, min(os.cpu_count() or 2, int(total_ram_gb() / 1.0)))   # up to ~1 GB per compile
    build = os.path.join(dest, SCRATCH)
    say(f"{product.PRODUCT} {product.VERSION} build: chd={chd} zip={zp} dest={dest} clang={clangxx} "
        f"jobs={jobs} python={sys.executable}")

    progress(1, "Checking your files")
    check_dest(dest)
    sound_rom = check_inputs(chd, zp)
    say(f"disc image: Evil Night (SHA1 {CHD_SHA1}); sound ROM in the zip: {sound_rom}")
    if os.path.isdir(build):
        shutil.rmtree(build)
    os.makedirs(build)
    open(os.path.join(build, SCRATCH_MARK), "w").close()
    if not a.keep_work:
        _cleanup.append(build)

    data = os.path.join(build, "data")
    unpack(chd, zp, build, clangxx, data)

    progress(21, "Translating the game's code to C")
    env = dict(os.environ)
    env["PATH"] = os.path.dirname(clangxx) + os.pathsep + env.get("PATH", "")
    gens = translate(data, build, env)

    progress(26, "Compiling the game")
    objs = compile_all(build, clangxx, gens, jobs)

    progress(83, "Linking")
    exe_tmp = os.path.join(build, product.EXE)
    link(build, clangxx, objs, exe_tmp)

    progress(85, "Testing the new game")
    stage = os.path.join(build, "stage")
    stage_game(stage, exe_tmp, data, gens)
    try_game(stage)

    if not a.no_art:
        progress(86, "Making the game's icon from its title screen")
        make_title_icon(stage, build, clangxx, objs, exe_tmp)
        progress(87, "Making the menu's pictures from the game (about a minute)")
        make_menu_art(stage)
    progress(97, "Installing")
    exe = install(stage, dest)
    if not a.keep_work:
        shutil.rmtree(build, ignore_errors=True)
    say(f"built in {time.time() - t0:.0f} s")
    progress(100, "Done")
    say(f"@@done {exe}")


if __name__ == "__main__":
    try:
        main()
    except subprocess.TimeoutExpired:
        fail("A step took far too long and was stopped (see setup.log).")
    except OSError as e:                         # anything not handled where it happened
        say(traceback.format_exc())
        if e.errno == 28 or getattr(e, "winerror", 0) in (39, 112):
            fail("The disk is full. Setup needs about 1 GB free in the install folder.")
        if isinstance(e, PermissionError):
            fail("Setup isn't allowed to write to the install folder. Choose a folder of your own, such as one "
                 "in Documents or on another drive.")
        fail(f"Setup couldn't write its files: {e.strerror or e} (see setup.log).")
    except Exception:
        say(traceback.format_exc())
        fail("Setup ran into a problem it didn't expect (see setup.log).")
