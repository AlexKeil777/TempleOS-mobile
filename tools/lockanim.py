"""lockanim.py - TempleOS's logo, kernel/lockscreen.png, for the boot screen and
the lock screen.

The boot screen has it in a band at the top, its sky fading to black at the
bottom, animated: the sword sways from side to side and the gulls beat their
wings.  The picture is taken apart into layers (back to front): the sky, the
sword (blade, crossguard and grip, with what the other layers hid of it drawn
in), the two pans with their strings, the beam, the lettering, the gulls.
Where things are is known for this one picture (its hash below); another
picture is shown still, with only the fade.

The lock screen has it without the sky, in front of God's words
(kernel/phoneui.c), the lettering in the middle of the panel: lock_logo().

frames() renders every frame of one loop of the animation; header() stores
the first frame whole and each next frame as the pixels that change
(kernel/phoneui.c plays them), then the lock screen's logo.
"""
import hashlib
import math
import random

import png

W, H = 360, 340          # the band, in TempleOS pixels: 4x4 panel pixels each, the panel's full width
LOGO_X, LOGO_Y = 5, 24   # where the picture goes in it (the panel's top rows are behind its rounded corners)
FADE = 200               # the sky fades from this row of the band to black at its last
FRAMES = 40              # one loop: 4 s at the 10 frames a second phoneui.c plays
SWAY, PIVOT = 6, 222     # how far the sword's tip goes to each side, and the crossguard's row
BLADE = 0.76             # the blade's slant: TempleOS pixels to the right for each row up
FLAP_FRAMES, FLAP = 8, 2  # a wing beat: frames, and how far (TempleOS pixels) a wing tip goes up and down
KNOWN = "8a82043a5b28fe63d890d4c29801d2734f0b77b0af403155f6eb0fcc93c76525"

VGA = [(0, 0, 0), (0, 0, 170), (0, 170, 0), (0, 170, 170), (170, 0, 0), (170, 0, 170), (170, 85, 0), (170, 170, 170),
       (85, 85, 85), (85, 85, 255), (85, 255, 85), (85, 255, 255), (255, 85, 85), (255, 85, 255), (255, 255, 85),
       (255, 255, 255)]
BLACK, CYAN, BROWN, LTGRAY, DKGRAY, LTCYAN, YELLOW, WHITE = 0, 3, 6, 7, 8, 11, 14, 15
BAYER = [[0, 8, 2, 10], [12, 4, 14, 6], [3, 11, 1, 9], [15, 7, 13, 5]]


def load(path):
    """-> the picture as rows of TempleOS colors (the nearest of the 16)"""
    w, h, px = png.load(path)
    near = {}
    rows = []
    for y in range(h):
        row = []
        for x in range(w):
            p = px(x, y)
            if p not in near:
                near[p] = min(range(16), key=lambda i: sum((a - b) ** 2 for a, b in zip(VGA[i], p)))
            row.append(near[p])
        rows.append(row)
    return rows


def sky(bg):
    """The band without the picture: bg, fading through cyan to black (ordered dither)."""
    levels = [bg, CYAN, BLACK] if bg == LTCYAN else [bg, BLACK]
    out = []
    for y in range(H):
        t = min(1.0, max(0.0, (y - FADE) / (H - 1 - FADE))) * (len(levels) - 1)
        i = int(t)
        out.append([levels[min(i + (t - i > (BAYER[y % 4][x % 4] + 0.5) / 16), len(levels) - 1)] for x in range(W)])
    return out


def components(pts):
    """8-connected groups of a set of points"""
    pts, out = set(pts), []
    while pts:
        stack, comp = [pts.pop()], []
        while stack:
            x, y = stack.pop()
            comp.append((x, y))
            for d in ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (1, -1), (-1, 1), (-1, -1)):
                q = (x + d[0], y + d[1])
                if q in pts:
                    pts.remove(q)
                    stack.append(q)
        out.append(comp)
    return out


def layers(img):
    """Take the known picture apart: {name: {(x, y): color}} in picture coordinates."""
    h, w = len(img), len(img[0])
    at = lambda x, y: img[y][x] if 0 <= x < w and 0 <= y < h else LTCYAN
    near = lambda x, y: {at(x + dx, y + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1)}
    L = {"beam": {}, "left": {}, "right": {}, "text": {}, "birds": [], "back": {}}
    # The beam: the gold triangle, apex (171, 41), with the strings' knots in it.
    for y in range(30, 72):
        for x in range(95, 252):
            if img[y][x] in (YELLOW, BROWN):
                L["beam"][x, y] = img[y][x]
    # The strings: black between the beam and the lettering's top.  Under the
    # lettering's row, black that touches the lettering's colors is lettering.
    for y in range(60, 117):
        for x in range(88, 263):
            if img[y][x] == BLACK and (y < 100 or not near(x, y) & {YELLOW, BROWN, DKGRAY}):
                L["left" if x < 175 else "right"][x, y] = BLACK
    for y in range(70, 117):  # the left pan's middle string, where a gull hides it
        L["left"][106, y] = BLACK
    # The pans: gold under the lettering's row that has brown in it (the letters are plain yellow).
    gold = {(x, y) for y in range(105, h) for x in range(w) if img[y][x] in (YELLOW, BROWN) and y < 146}
    pan_px = set()
    for comp in components(gold):
        if any(img[y][x] == BROWN for x, y in comp):
            pan_px |= set(comp)
    # The lettering: what is left of black, gray and yellow in its rows.
    for y in range(105, 146):
        for x in range(40, w):
            if img[y][x] in (BLACK, DKGRAY, YELLOW) and (x, y) not in pan_px and (x, y) not in L["left"] \
                    and (x, y) not in L["right"]:
                L["text"][x, y] = img[y][x]
    # The gulls: small white and gray groups above the lettering (the sword is one large one).
    light = [(x, y) for y in range(h) for x in range(w) if img[y][x] in (WHITE, LTGRAY)]
    for comp in components(light):
        if len(comp) < 200 and max(y for x, y in comp) < 112 and max(x for x, y in comp) < 200:
            L["birds"].append({(x, y): img[y][x] for x, y in comp})
    taken = set(L["beam"]) | set(L["left"]) | set(L["right"]) | set(L["text"]) | pan_px
    for b in L["birds"]:
        taken |= set(b)
    for y in range(h):
        for x in range(w):
            if (x, y) not in taken and img[y][x] != LTCYAN:
                L["back"][x, y] = img[y][x]
    # Behind the beam, the strings and the lettering the sword goes on: copied
    # from further up along the blade, the first place nothing covers it.
    for (x, y) in taken:
        for k in range(1, 60):
            q = (x + round(BLADE * k), y - k)
            if q not in taken:
                if q in L["back"] and L["back"][q] in (WHITE, LTGRAY):
                    L["back"][x, y] = L["back"][q]
                break
    # New pans, whole: gold bowls hanging under the strings, mostly behind the lettering as before.
    rnd = random.Random(9)
    for side, (x0, x1) in (("left", (92, 117)), ("right", (232, 258))):
        for y, inset in zip(range(116, 141), [0] * 18 + [1, 1, 2, 3, 4, 6, 9]):  # a bowl: round at the bottom
            for x in range(x0 + inset, x1 + 1 - inset):
                L[side][x, y] = BROWN if rnd.random() < 0.45 else YELLOW
    return L


def frames(path, sway=SWAY):
    """-> the band's frames, lists of rows of TempleOS colors: the sword's tip
    sways sway pixels to each side, the gulls flap"""
    raw = open(path, "rb").read()
    img = load(path)
    base = sky(img[0][0])
    if hashlib.sha256(raw).hexdigest() != KNOWN or len(img[0]) + LOGO_X > W or len(img) + LOGO_Y > H:
        f = [r[:] for r in base]
        for y, row in enumerate(img[:H - LOGO_Y]):
            for x, c in enumerate(row[:W - LOGO_X]):
                if c != img[0][0]:
                    f[y + LOGO_Y][x + LOGO_X] = c
        return [f]
    L = layers(img)
    out = []
    for n in range(FRAMES):
        wave = math.sin(2 * math.pi * n / FRAMES)
        slide = lambda y: round((PIVOT - y) * sway / PIVOT * wave)  # the sword sways as one: its rows slide
        f = [r[:] for r in base]

        def put(px):
            for (x, y), c in px.items():
                X, Y = x + LOGO_X, y + LOGO_Y
                if 0 <= X < W and 0 <= Y < H:
                    f[Y][X] = c

        put({(x + slide(y), y): c for (x, y), c in L["back"].items()})
        for part in ("left", "right", "beam", "text"):
            put(L[part])
        for i, b in enumerate(L["birds"]):
            xs = [x for x, y in b]
            cx, hw = sum(xs) / len(xs), max(1, (max(xs) - min(xs)) / 2)
            s = math.sin(2 * math.pi * n / FLAP_FRAMES + 2.1 * i)
            put({(x, y - round(FLAP * s * min(1, abs(x - cx) / hw))): c for (x, y), c in b.items()})
        out.append(f)
    return out


def lock_logo(path):
    """The lock screen's logo: the picture without its sky, in its own colors,
    but the balance's strings drawn whole and light gray: dotted black over the
    words they look like holes in the screen.
    -> (scale, (x, y), rows of hex digits, '.' where the logo is not): each
    pixel scale x scale panel pixels, as many as fit with the lettering in the
    middle of the panel; (x, y) the lettering's middle in panel pixels from the
    logo's top left."""
    img = load(path)
    px = {(x, y): c for y, row in enumerate(img) for x, c in enumerate(row) if c != img[0][0]}
    mid = px
    if hashlib.sha256(open(path, "rb").read()).hexdigest() == KNOWN:
        mid = layers(img)["text"]
        letters = {p for p, c in mid.items() if c == YELLOW}
        edge = lambda x, y: any((x + i, y + j) in letters for i in range(-2, 3) for j in range(-2, 3))
        for x, y in [p for p, c in px.items() if c == BLACK and not edge(*p)]:  # not the letters' edges: strings, knots
            for d in range(4):  # each dot, and down over the gap to the next
                if d == 0 or (x, y + d) not in px:
                    px[x, y + d] = LTGRAY
    x0, x1 = min(x for x, y in px), max(x for x, y in px) + 1
    y0, y1 = min(y for x, y in px), max(y for x, y in px) + 1
    mx = (min(x for x, y in mid) + max(x for x, y in mid) + 1) / 2
    my = (min(y for x, y in mid) + max(y for x, y in mid) + 1) / 2
    scale = int(min(2 * W / max(mx - x0, x1 - mx), 4 * H / (y1 - y0)))  # half the panel's width each side; the band's height
    rows = ["".join("%x" % px[x, y] if (x, y) in px else "." for x in range(x0, x1)) for y in range(y0, y1)]
    return scale, (round((mx - x0) * scale), round((my - y0) * scale)), rows


def header(path):
    """logo.h for kernel/phoneui.c: the boot screen's first frame as rows of hex
    digits, then for each frame the pixels that change into the next one,
    (y * W + x) << 4 | color; then the lock screen's logo, rows of hex digits
    and '.' where it is not."""
    fr = frames(path)
    n = len(fr)
    diff, at = [], []
    for k in range(n):
        at.append(len(diff))
        a, b = fr[k], fr[(k + 1) % n]
        diff += [(y * W + x) << 4 | b[y][x] for y in range(H) for x in range(W) if a[y][x] != b[y][x]]
    at.append(len(diff))
    scale, (mx, my), lock = lock_logo(path)
    rows = lambda img: ",\n".join('"' + "".join("%x" % c for c in r) + '"' for r in img)
    nums = lambda v: ",".join("0x%x" % i for i in v) or "0"
    return (f"// Generated by build.py (tools/lockanim.py) from kernel/lockscreen.png.\n#pragma once\n#include <stdint.h>\n"
            f"#define LOGO_W {W}\n#define LOGO_H {H}\n#define LOGO_FRAMES {n}\n"
            f"static const char logo[LOGO_H][LOGO_W + 1] = {{\n{rows(fr[0])}}};\n"
            f"static const uint32_t logo_at[LOGO_FRAMES + 1] = {{{nums(at)}}};\n"
            f"static const uint32_t logo_diff[] = {{{nums(diff)}}};\n"
            f"#define LOCK_SCALE {scale}\n#define LOCK_W {len(lock[0])}\n#define LOCK_H {len(lock)}\n"
            f"#define LOCK_MID_X {mx}\n#define LOCK_MID_Y {my}\n"
            "static const char lock_logo[LOCK_H][LOCK_W + 1] = {\n" + ",\n".join(f'"{r}"' for r in lock) + "};\n")


if __name__ == "__main__":  # a check: the sword moves, the beam stays, the gulls move, the fade reaches black; the lock screen's logo
    import sys
    fr = frames(sys.argv[1])
    assert len(fr) == FRAMES and all(len(f) == H and len(f[0]) == W for f in fr)
    changed = lambda a, b, y0, y1, x0, x1: sum(a[y][x] != b[y][x] for y in range(y0, y1) for x in range(x0, x1))
    q = FRAMES // 4  # the sword at its furthest
    assert changed(fr[0], fr[1], LOGO_Y + 55, LOGO_Y + 90, LOGO_X + 0, LOGO_X + 80) > 0, "the gulls"
    assert fr[0][H - 1].count(BLACK) == W and fr[0][0].count(LTCYAN) == W
    assert changed(fr[0], fr[q], LOGO_Y + 105, LOGO_Y + 140, LOGO_X + 48, LOGO_X + 76) == 0, "the T stays"
    assert changed(fr[0], fr[q], LOGO_Y, LOGO_Y + 40, LOGO_X + 230, LOGO_X + 290) > 50, "the sword's tip"
    assert changed(fr[0], fr[q], LOGO_Y + 30, LOGO_Y + 72, LOGO_X + 100, LOGO_X + 200) == 0, "its beam stays"
    tip = lambda f: min(x for x in range(W) if f[LOGO_Y + 10][x] in (WHITE, LTGRAY))
    assert tip(fr[q]) - tip(fr[0]) == round((PIVOT - 10) * SWAY / PIVOT), "a quarter turn on, the blade is over"
    scale, (mx, my), lock = lock_logo(sys.argv[1])
    assert scale == 4 and "b" not in "".join(lock), "4x4 panel pixels a pixel, without the sky"
    near = lambda x, y: {r[i] for r in lock[max(0, y - 2):y + 3] for i in range(max(0, x - 2), x + 3) if i < len(r)}
    assert all("e" in near(x, y) for y, r in enumerate(lock) for x, c in enumerate(r) if c == "0"), \
        "no black but the lettering's edges"
    assert sum(r.count("7") for r in lock[60:115]) > 300, "the strings, gray"
    print("lockanim ok:", len(header(sys.argv[1])) // 1024, "KB of header; the lock screen's logo",
          len(lock[0]), "x", len(lock), "at", scale, "with the lettering's middle at", (mx, my))
