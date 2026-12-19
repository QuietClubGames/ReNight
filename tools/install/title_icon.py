"""The game's icon, made by Setup on the player's PC from their own disc (nothing here holds any artwork).

The new game is run once more, headless (`ReNight.exe --make-title-picture`): it starts as a new machine in
repeatable mode and saves the title screen (320x240; the frame where the logo shows best) as title_picture.png. Its EVIL NIGHT logo is
cut out with the clouds round it, fitted across a square (the strip of clouds above and below continued by
mirroring), given rounded corners, and written as a 256 / 48 / 32 / 24 / 16 pixel .ico. Setup links the game
with it, so the exe, its shortcuts, the window's title bar and the taskbar all show it. If anything here goes
wrong the game keeps the plain icon (tools/install/game.ico). Plain Python only: Setup's trimmed Python has no
imaging library. (After ReFury's and ReSho 64's rom_art.py.)

    title_icon.py <title_picture.png> <out.ico> [preview.png]      (by hand: the last also writes a preview)
"""
import struct
import sys
import zlib

ICON_SIZES = (256, 48, 32, 24, 16)
# the logo with a little cloud round it, in the 320x240 title screen; the copyright and credit lines below
# (from y 188) are left out
CUT = (28, 52, 292, 162)             # x0, y0, x1, y1 (the logo and the axe behind it; "PRESS START" blinks below)


def read_png(path):
    """(width, height, rows of (r, g, b) tuples) of an 8-bit RGB or RGBA PNG (not interlaced)."""
    d = open(path, "rb").read()
    if d[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("not a PNG")
    pos, idat, w = 8, b"", 0
    while pos < len(d):
        n, t = struct.unpack_from(">I4s", d, pos)
        body = d[pos + 8:pos + 8 + n]
        if t == b"IHDR":
            w, h, depth, ctype, _, _, inter = struct.unpack(">IIBBBBB", body)
            if depth != 8 or ctype not in (2, 6) or inter:
                raise ValueError("PNG type %d/%d not read here" % (depth, ctype))
            bpp = 3 if ctype == 2 else 4
        elif t == b"IDAT":
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = w * bpp
    rows, prev = [], bytearray(stride)
    for y in range(h):
        f = raw[y * (stride + 1)]
        line = bytearray(raw[y * (stride + 1) + 1:(y + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - bpp] if i >= bpp else 0
            b = prev[i]
            c = prev[i - bpp] if i >= bpp else 0
            if f == 1: line[i] = (line[i] + a) & 255
            elif f == 2: line[i] = (line[i] + b) & 255
            elif f == 3: line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c; pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append([(line[x * bpp], line[x * bpp + 1], line[x * bpp + 2]) for x in range(w)])
        prev = line
    return w, h, rows


def resize(rows, nw, nh):
    """Box-filter resize (each new pixel the average of the old ones under it)."""
    sh, sw = len(rows), len(rows[0])
    out = []
    for oy in range(nh):
        y0 = oy * sh // nh; y1 = max(y0 + 1, (oy + 1) * sh // nh)
        line = []
        for ox in range(nw):
            x0 = ox * sw // nw; x1 = max(x0 + 1, (ox + 1) * sw // nw)
            r = g = b = 0
            for yy in range(y0, y1):
                row = rows[yy]
                for xx in range(x0, x1):
                    p = row[xx]; r += p[0]; g += p[1]; b += p[2]
            c = (y1 - y0) * (x1 - x0)
            line.append((r // c, g // c, b // c))
        out.append(line)
    return out


def smooth_grow(rows, n):
    """A small square picture grown to n x n with straight-line blending between its pixels (no blocks)."""
    s = len(rows)
    out = []
    for oy in range(n):
        fy = (oy + 0.5) * s / n - 0.5
        y0 = min(s - 1, max(0, int(fy))); y1 = min(s - 1, y0 + 1); ty = min(1.0, max(0.0, fy - y0))
        line = []
        for ox in range(n):
            fx = (ox + 0.5) * s / n - 0.5
            x0 = min(s - 1, max(0, int(fx))); x1 = min(s - 1, x0 + 1); tx = min(1.0, max(0.0, fx - x0))
            a, b, c, d = rows[y0][x0], rows[y0][x1], rows[y1][x0], rows[y1][x1]
            line.append(tuple(int((a[i] * (1 - tx) + b[i] * tx) * (1 - ty) + (c[i] * (1 - tx) + d[i] * tx) * ty)
                              for i in range(3)))
        out.append(line)
    return out


def png_bytes(rows, rounded=True):
    """An RGBA PNG of a square picture, its corners rounded off (the icon's shape)."""
    n = len(rows)
    rad = max(2, n * 3 // 16) if rounded else 0
    raw = bytearray()
    for y, row in enumerate(rows):
        raw.append(0)
        for x, (r, g, b) in enumerate(row):
            a = 255
            if rad:
                cx = rad - x if x < rad else x - (n - 1 - rad) if x > n - 1 - rad else 0
                cy = rad - y if y < rad else y - (n - 1 - rad) if y > n - 1 - rad else 0
                if cx > 0 and cy > 0:
                    dist = (cx * cx + cy * cy) ** 0.5
                    a = 0 if dist > rad + 0.5 else 255 if dist < rad - 0.5 else int(255 * (rad + 0.5 - dist))
            raw += bytes((r, g, b, a))

    def chunk(t, data):
        return struct.pack(">I", len(data)) + t + data + struct.pack(">I", zlib.crc32(t + data) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", len(rows[0]), n, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def write_ico(pictures, path):
    """pictures: {size: PNG bytes}. Windows Vista and later read PNG images inside an .ico."""
    sizes = sorted(pictures, reverse=True)
    head = struct.pack("<HHH", 0, 1, len(sizes))
    off = 6 + 16 * len(sizes)
    entries, data = b"", b""
    for s in sizes:
        png = pictures[s]
        entries += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(png), off + len(data))
        data += png
    with open(path, "wb") as f:
        f.write(head + entries + data)


def square_from_title(title_png):
    w, h, rows = read_png(title_png)
    if (w, h) != (320, 240):
        raise ValueError("the title picture is %dx%d" % (w, h))
    x0, y0, x1, y1 = CUT
    cut = [row[x0:x1] for row in rows[y0:y1]]
    # the logo's red, orange and yellow letters: a wrong frame (black, a demo scene) has few or none
    fire = sum(1 for row in cut for (r, g, b) in row if r > 200 and 60 < g < 230 and b < 90)
    if fire < 3000:
        raise ValueError("no EVIL NIGHT logo in the title picture (%d logo-coloured pixels)" % fire)
    side = 256
    strip = resize(cut, side, (y1 - y0) * side // (x1 - x0))
    # the square behind it: clouds from the corner above the logo (no writing there), spread over the square, blurred
    # by shrinking and growing again, and darkened so the logo stands out
    sky = [row[0:CUT[1]] for row in rows[0:CUT[1]]]     # (a square of cloud from the top-left corner)
    back = smooth_grow(resize(sky, 13, 13), side)
    back = [[(r * 150 // 256, g * 150 // 256, b * 150 // 256) for (r, g, b) in row] for row in back]
    top = (side - len(strip)) // 2
    feather = 14                       # the strip's top and bottom edges fade into the clouds
    for y, row in enumerate(strip):
        k = min(256, 256 * min(y + 1, len(strip) - y) // feather)
        out = back[top + y]
        back[top + y] = [tuple((s * k + o * (256 - k)) // 256 for s, o in zip(sp, op)) for sp, op in zip(row, out)]
    return back


def icon_from_title(title_png, ico_path, preview=None):
    big = square_from_title(title_png)
    pictures = {256: png_bytes(big)}
    for n in ICON_SIZES[1:]:
        pictures[n] = png_bytes(resize(big, n, n))
    write_ico(pictures, ico_path)
    if preview:   # (by hand, for checking: the sizes side by side on a grey card)
        open(preview, "wb").write(pictures[256])


if __name__ == "__main__":
    icon_from_title(sys.argv[1], sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
    print("wrote", sys.argv[2])
