#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""The pictures of Fathom's cassette theme, Side B (assets/themes/Side B): an old
portable cassette player,
drawn here so they are nobody else's work and can be drawn again.

    python3 tools/themes/cassette_art.py

Python alone (png.py).
"""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import png  # noqa: E402
from png import clamp, disc, rounded, shade  # noqa: E402

THEMES = os.path.join(HERE, "..", "..", "assets", "themes")
OUT = None                    # the theme's folder, while it is drawn


def noise(x, y, seed=0):
    """Deterministic value in -1..1 for a pixel (same everywhere it's asked)."""
    n = (x * 374761393 + y * 668265263 + seed * 2147483647) & 0xFFFFFFFF
    n = ((n ^ (n >> 13)) * 1274126177) & 0xFFFFFFFF
    return ((n ^ (n >> 16)) & 0xFFFF) / 32767.5 - 1.0


def smooth(x, y, scale, seed):
    """Soft value noise, -1..1, for gentle wear."""
    gx, gy = x / scale, y / scale
    x0, y0 = int(gx), int(gy)
    fx, fy = gx - x0, gy - y0
    fx, fy = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy)
    a, b = noise(x0, y0, seed), noise(x0 + 1, y0, seed)
    c, d = noise(x0, y0 + 1, seed), noise(x0 + 1, y0 + 1, seed)
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy


def mix(a, b, t):
    return tuple(clamp(a[i] * (1 - t) + b[i] * t) for i in range(3))


# The cassette's colours. Side B: worn black plastic, a dark label in light ink,
# an amber highlighter. Every picture is drawn from these.
PALETTES = {
    "Side B": dict(
        PUTTY=(46, 43, 40),        # the player's worn black plastic
        SMOKE=(20, 18, 17),
        SHELL=(33, 30, 28),
        LABEL=(58, 52, 45),        # the label's dark paper
        RULE=(86, 77, 66), ORANGE=(196, 112, 40), RED=(160, 60, 40),
        WINDOW=(13, 12, 11), PACK=(74, 50, 34), HUB=(206, 199, 186),
        PAPER=(36, 33, 30),        # the insert's dark paper
        KEYFACE=(74, 70, 64), KEYEDGE=(36, 33, 30), INK=(222, 212, 192),
        RECESS_LIT=14, SCREW=(92, 87, 80), SCREW_SLOT=(30, 28, 26),
        COUNTER=(16, 14, 13), COUNTER_RIM=(-30, 14), SLOT=(22, 20, 18), SLOT_RIM=-30,
        KEY_DOWN=22, KEY_DOWN_TOP=-28, KEY_LIT=(238, 104, 72),
        HUB_SPOKE=(122, 116, 106), HUB_RIM=(160, 153, 140), BAND_LINE=-26,
        MARGIN=(150, 64, 52), HEART=(226, 86, 64),
        HIGHLIGHTER=(232, 178, 66), HL_INK=(0.86, 0.06, 0.03), HL_STREAK=0.07,
        PAUSED_DOWN=("pause",)),           # paused: PAUSE alone down (the owner, 2026-12-03)
}
globals().update(PALETTES["Side B"])


def putty(x, y):
    """The body, at screen coordinates under the header (y from 0)."""
    k = noise(x, y, 1) * 3.5 + smooth(x, y, 23, 2) * 4 + smooth(x, y, 61, 3) * 3
    k += (y / 212.0) * -6          # a little darker towards the bottom
    return shade(PUTTY, k)


# ---------------------------------------------------------------- deck.png
REEL_C = [(112, 114), (208, 114)]
WIN = (80, 97, 239, 131)


# The tape packs: area kept as it winds from the left reel to the right (r_l^2 + r_r^2 the same)
PACK_FULL, PACK_EMPTY, PACK_STEPS = 27, 16, 8


def pack_radii(t):
    """The left and right packs' radii a fraction t (0 to 1) of the way through the tape."""
    a, b = PACK_FULL ** 2, PACK_EMPTY ** 2
    return math.sqrt(a - t * (a - b)), math.sqrt(b + t * (a - b))


def deck_pixel(x, y, radii=(PACK_FULL, PACK_EMPTY)):
    c = putty(x, y)
    # the door's recess, with a lit lower edge
    t = rounded(x, y, 4, 2, 315, 167, 7)
    if t:
        rc = shade(SMOKE, noise(x, y, 4) * 2)
        if y >= 166:
            rc = shade(PUTTY, RECESS_LIT)
        c = mix(c, rc, t)
    # the shell
    t = rounded(x, y, 9, 6, 310, 163, 6)
    if t:
        sc = shade(SHELL, noise(x, y, 5) * 2.5 + smooth(x, y, 30, 6) * 2)
        if y <= 7:
            sc = shade(SHELL, 14)
        # the lower part, a lighter moulded trapezoid
        if 137 <= y <= 163:
            inset = (163 - y) * 0.4      # wider towards the foot: / \
            if 60 + inset <= x <= 259 - inset:
                sc = shade(SHELL, 12 + noise(x, y, 7) * 2)
                for hx0, hx1 in ((86, 94), (120, 132), (188, 200), (226, 234)):
                    if hx0 <= x <= hx1 and 150 <= y <= 158:
                        sc = (28, 25, 23)
        c = mix(c, sc, t)
    # screws
    for sx, sy in ((14, 11), (305, 11), (14, 157), (305, 157), (160, 157)):
        t = disc(x, y, sx + 0.5, sy + 0.5, 3.2)
        if t:
            scc = SCREW
            if abs((x - sx) - (y - sy)) <= 0 and abs(x - sx) <= 2:
                scc = SCREW_SLOT
            c = mix(c, scc, t)
    # the label
    if 22 <= x <= 297 and 10 <= y <= 135:
        lc = shade(LABEL, noise(x, y, 8) * 2.5 + smooth(x, y, 17, 9) * 2.5)
        # worn corners: the paper a little darker towards the edges
        edge = min(x - 22, 297 - x, y - 10, 135 - y)
        if edge < 3:
            lc = shade(lc, -(3 - edge) * 4)
        if y in (41, 67, 87) and 88 <= x <= 294:
            lc = mix(lc, RULE, 0.9)
        if 88 <= y <= 91:              # the stripes, just under the last line
            lc = shade(ORANGE, noise(x, y, 10) * 3)
        elif 92 <= y <= 94:
            lc = shade(RED, noise(x, y, 11) * 3)
        c = lc
    # the window and the tape inside it
    t = rounded(x, y, *WIN, 4)
    if t:
        wc = shade(WINDOW, noise(x, y, 12) * 1.5)
        for (cx, cy), r in zip(REEL_C, radii):
            p = disc(x, y, cx, cy, r)
            if p:
                wc = mix(wc, shade(PACK, noise(x, y, 13) * 3), p)
        # a faint glare across the smoked window
        g = (x - WIN[0]) - (y - WIN[1]) * 1.6
        if 60 <= g <= 74:
            wc = shade(wc, 9)
        c = mix(c, wc, t)
    # the tape counter's window
    if 10 <= x <= 111 and 172 <= y <= 207:
        if x <= 11 or x >= 110 or y <= 173 or y >= 206:
            c = shade(PUTTY, COUNTER_RIM[0] if (y <= 173 or x <= 11) else COUNTER_RIM[1])
        else:
            base = COUNTER
            # the drums' curve: lighter towards the window's middle edges
            if y <= 177:
                base = shade(base, -10 + (y - 174) * 3)
            elif y >= 202:
                base = shade(base, -10 + (205 - y) * 3)
            c = base
    return c


def make_deck():
    w, h = 320, 212
    px = [deck_pixel(x, y) for y in range(h) for x in range(w)]
    png.write(os.path.join(OUT, "deck.png"), w, h, px)


PACK_W, PACK_COLS = 60, 4                 # a pack's frame: 60 px across the window's 35 rows, 4 frames a row


def make_packs():
    """pack-l.png and pack-r.png: the window around each reel, its pack PACK_STEPS sizes from the start of the
    tape to its end (the layout picks the frame by how far the song has got; the hubs turn over them)."""
    top, h = WIN[1], WIN[3] - WIN[1] + 1
    rows = PACK_STEPS // PACK_COLS
    for name, (cx, _) in (("pack-l.png", REEL_C[0]), ("pack-r.png", REEL_C[1])):
        x0 = cx - PACK_W // 2
        W, H = PACK_W * PACK_COLS, h * rows
        px = [None] * (W * H)
        for f in range(PACK_STEPS):
            radii = pack_radii(f / (PACK_STEPS - 1.0))
            ox, oy = (f % PACK_COLS) * PACK_W, (f // PACK_COLS) * h
            for y in range(h):
                for x in range(PACK_W):
                    px[(oy + y) * W + ox + x] = deck_pixel(x0 + x, top + y, radii)
        png.write(os.path.join(OUT, name), W, H, px)


# ---------------------------------------------------------------- keys
KX, KY, KW, KH = 120, 170, 192, 40
KEY_TOP, KEY_W, KEY_H = 2, 34, 35   # one key alone: at (KX + 3 + i * 38, KY + 2)
KEYS = ["rew", "play", "ff", "stop", "pause"]


def symbol(name, x, y):
    """Is (x, y), relative to the key face's centre, in its symbol?"""
    def tri(px, py, x0, w, h):   # right-pointing triangle from x0
        return x0 <= px <= x0 + w and abs(py) <= (h / 2) * (1 - (px - x0) / w)

    def ltri(px, py, x0, w, h):
        return x0 - w <= px <= x0 and abs(py) <= (h / 2) * (1 - (x0 - px) / w)
    if name == "play":
        return tri(x, y, -4, 9, 10)
    if name == "ff":
        return tri(x, y, -7, 7, 9) or tri(x, y, 0, 7, 9)
    if name == "rew":
        return ltri(x, y, 7, 7, 9) or ltri(x, y, 0, 7, 9)
    if name == "stop":
        return -4 <= x <= 4 and -4 <= y <= 4
    if name == "pause":
        return (-5 <= x <= -2 or 2 <= x <= 5) and -5 <= y <= 5
    return False


def key_pixel(x, y, down):
    """Absolute screen coords (under the header)."""
    c = putty(x, y)
    lx, ly = x - KX, y - KY
    # the slot the keys stand in
    if 0 <= lx < KW and 1 <= ly <= 38:
        c = shade(PUTTY, SLOT_RIM) if ly <= 2 else SLOT
    for i, name in enumerate(KEYS):
        k0 = 3 + i * 38
        if not (k0 <= lx <= k0 + 33):
            continue
        pressed = name in down
        top = 7 if pressed else 2
        face_end = 33 if pressed else 28
        edge_end = 35 if pressed else 36
        sym_c = (14 if pressed else 16)
        if top <= ly <= face_end:
            fc = shade(KEYFACE, noise(x, y, 20) * 2 - (KEY_DOWN if pressed else 0))
            if ly == top and not pressed:
                fc = shade(fc, 16)
            if pressed and ly <= top + 1:
                fc = shade(fc, KEY_DOWN_TOP)
            if lx in (k0, k0 + 33):
                fc = shade(fc, -18)
            if symbol(name, lx - (k0 + 16.5), ly - (top + sym_c - 2 + (1 if pressed else 0))):
                fc = KEY_LIT if (pressed and name in ("play", "pause")) else INK
            c = fc
        elif face_end < ly <= edge_end:
            c = shade(KEYEDGE, -(ly - face_end) * 6 - (10 if pressed else 0))
    return c


def make_keys():
    for fname, down in (("keys.png", ()), ("keys-play.png", ("play",)),
                        ("keys-pause.png", PAUSED_DOWN)):
        px = [key_pixel(KX + x, KY + y, down) for y in range(KH) for x in range(KW)]
        png.write(os.path.join(OUT, fname), KW, KH, px)
    # REW and FF pressed down while Prev or Next is held: that key alone, laid over
    # whichever row shows (a key looks the same whatever the others do), only the
    # rows a press changes (2 to 36: the face up, the face down and its edge).
    for fname, name in (("key-prev-down.png", "rew"), ("key-next-down.png", "ff")):
        k0 = 3 + KEYS.index(name) * 38
        px = [key_pixel(KX + k0 + x, KY + KEY_TOP + y, (name,))
              for y in range(KEY_H) for x in range(KEY_W)]
        png.write(os.path.join(OUT, fname), KEY_W, KEY_H, px)


# ---------------------------------------------------------------- the reels' hubs
HUB_R = 15


def hub_pixel(x, y, angle):
    cx = cy = HUB_R
    col = [0, 0, 0]
    n = 0
    for sy in range(4):
        for sx in range(4):
            px, py = x + (sx + 0.5) / 4 - cx, y + (sy + 0.5) / 4 - cy
            r = math.hypot(px, py)
            if r > 14.2:
                continue
            n += 1
            a = math.atan2(py, px) - angle
            # six teeth pointing inwards, and six spokes' holes in the ring
            rel = (a % (math.pi / 3)) - math.pi / 6
            if r > 9:
                spoke = 10.6 < r < 12.6 and abs(rel) < 0.17
                cc = HUB_SPOKE if spoke else (HUB if r < 13.4 else HUB_RIM)
            elif r > 5.2 and abs(rel * r) < 1.25:
                cc = HUB
            else:
                cc = (22, 20, 18)
            for i in range(3):
                col[i] += cc[i]
    if not n:
        return (0, 0, 0, 0)
    return (clamp(col[0] / n), clamp(col[1] / n), clamp(col[2] / n), clamp(255 * n / 16))


def make_hubs(frames=8):
    size = 2 * HUB_R
    cols = 4
    rows = frames // cols
    W, H = size * cols, size * rows
    px = [None] * (W * H)
    for f in range(frames):
        # counterclockwise, as a tape played forward turns both reels
        angle = -f * (math.pi / 3) / frames
        ox, oy = (f % cols) * size, (f // cols) * size
        for y in range(size):
            for x in range(size):
                px[(oy + y) * W + ox + x] = hub_pixel(x, y, angle)
    png.write(os.path.join(OUT, "hub.png"), W, H, px)
    still = [hub_pixel(x, y, 0) for y in range(size) for x in range(size)]
    png.write(os.path.join(OUT, "hub-still.png"), size, size, still)


# ---------------------------------------------------------------- header band
def make_band():
    w, h = 320, 28
    px = []
    for y in range(h):
        for x in range(w):
            c = shade(PUTTY, noise(x, y + 500, 1) * 3.5 + smooth(x, y + 500, 23, 2) * 4 + 6 - y * 0.25)
            if y == 0:
                c = shade(c, 14)
            if y == 27:
                c = shade(PUTTY, BAND_LINE)
            px.append(c)
    png.write(os.path.join(OUT, "band.png"), w, h, px)


# ---------------------------------------------------------------- the insert's paper
def make_paper(margin=False):
    w, h = 320, 212
    px = []
    for y in range(h):
        for x in range(w):
            c = shade(PAPER, noise(x, y, 30) * 2.5 + smooth(x, y, 19, 31) * 2 + smooth(x, y, 80, 32) * 2.5)
            if margin and x in (29, 32):
                c = mix(c, MARGIN, 0.85)
            if y >= 208:
                c = shade(ORANGE, noise(x, y, 33) * 3) if y <= 209 else shade(RED, noise(x, y, 34) * 3)
            px.append(c)
    png.write(os.path.join(OUT, "paper.png"), w, h, px)


# ---------------------------------------------------------------- the heart: a red-pen doodle
def make_heart():
    w, h = 14, 13
    px = []
    for y in range(h):
        for x in range(w):
            cov = 0
            for sy in range(4):
                for sx in range(4):
                    u = (x + (sx + 0.5) / 4 - 7) / 6.2
                    v = -(y + (sy + 0.5) / 4 - 5.5) / 6.2
                    if (u * u + v * v - 0.5) ** 3 - u * u * v ** 3 * 1.4 <= 0:
                        cov += 1
            px.append(HEART + (clamp(255 * cov / 16),))
    png.write(os.path.join(OUT, "heart.png"), w, h, px)


# ---------------------------------------------------------------- the highlighter stroke
def make_highlight(row_h, name, x0=34, x1=314):
    w = 320
    px = []
    for y in range(row_h):
        for x in range(w):
            a = 0.0
            # a chisel tip: the ends slant, the stroke a little uneven
            top = 3 + smooth(x, 0, 40, 40) * 1.2
            bot = row_h - 3 + smooth(x, 9, 37, 41) * 1.2
            slant = (y - row_h / 2) * 0.35
            if x0 + slant <= x <= x1 + slant and top <= y <= bot:
                a = HL_INK[0] + HL_INK[1] * smooth(x, y * 7, 5, 42) + HL_INK[2] * noise(x, y, 43)
                # heavier where the pen started and stopped
                if x < x0 + slant + 5 or x > x1 + slant - 4:
                    a += 0.14
                # dry streaks along the stroke
                if abs(y - (row_h * 0.33)) < 0.8 or abs(y - row_h * 0.7) < 0.6:
                    a -= HL_STREAK
                # soft edges
                d = min(y - top, bot - y)
                if d < 1:
                    a *= 0.5 + d * 0.5
            px.append(HIGHLIGHTER + (clamp(255 * max(0.0, min(1.0, a))),))
    png.write(os.path.join(OUT, name), w, row_h, px)


def draw(theme):
    global OUT
    globals().update(PALETTES[theme])
    OUT = os.path.join(THEMES, theme)
    os.makedirs(OUT, exist_ok=True)
    make_deck()
    make_packs()
    make_keys()
    make_hubs()
    make_band()
    make_heart()
    make_paper(margin=True)
    make_highlight(29, "highlight.png", x1=300)
    make_highlight(41, "highlight-home.png", x1=300)


if __name__ == "__main__":
    for name in sys.argv[1:] or sorted(PALETTES):
        draw(name)
        print(os.path.normpath(os.path.join(THEMES, name)))
