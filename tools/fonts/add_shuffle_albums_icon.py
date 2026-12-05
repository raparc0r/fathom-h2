#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""
Add Home's Shuffle all albums icon to the cut-down icon font (assets/fonts/TablerIcons-Home.ttf),
drawn here in the Tabler Icons' style, as add_podcast_icon.py draws the Podcasts one (a 24-unit
grid, 2-unit strokes with round ends): Tabler's arrows-shuffle (Shuffle all songs' icon), its two
tails two albums, 6-unit squares with corners of 1 one above the other (as layout-grid's), the
arrows a unit to the right to make room for them.

    python3 tools/fonts/add_shuffle_albums_icon.py IN.ttf OUT.ttf [CODEPOINT]

CODEPOINT (hex) is where it goes: E001 by default (app/ui/ui_internal.h: SHUFFLE_ALBUMS_ICON).
Run on a font that already has it, it's replaced. Standard library only; the font's other
glyphs are kept byte for byte (the writing is add_podcast_icon.py's).
"""
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import add_podcast_icon   # noqa: E402

R = add_podcast_icon.STROKE   # half the stroke width, in grid units


def capsule(p0, p1, steps=8):
    """A straight 2-unit stroke from p0 to p1 (grid y grows downwards), round ends."""
    (x0, y0), (x1, y1) = p0, p1
    a = math.atan2(y1 - y0, x1 - x0)
    pts = [(x1 + R * math.cos(a - math.pi / 2 + math.pi * i / steps),
            y1 + R * math.sin(a - math.pi / 2 + math.pi * i / steps)) for i in range(steps + 1)]
    pts += [(x0 + R * math.cos(a + math.pi / 2 + math.pi * i / steps),
             y0 + R * math.sin(a + math.pi / 2 + math.pi * i / steps)) for i in range(steps + 1)]
    return pts


def disc(x, y, steps=16):
    return [(x + R * math.cos(2 * math.pi * i / steps), y + R * math.sin(2 * math.pi * i / steps)) for i in range(steps)]


def arc(cx, cy, r, a0, a1, steps=12):
    """A stroked arc round (cx, cy), from angle a0 to a1 (degrees, y down: 90 is straight down),
    round ends: its band and a dot at each end"""
    band = [(cx + (r + R) * math.cos(math.radians(a0 + (a1 - a0) * i / steps)),
             cy + (r + R) * math.sin(math.radians(a0 + (a1 - a0) * i / steps))) for i in range(steps + 1)]
    band += [(cx + (r - R) * math.cos(math.radians(a1 + (a0 - a1) * i / steps)),
              cy + (r - R) * math.sin(math.radians(a1 + (a0 - a1) * i / steps))) for i in range(steps + 1)]
    ends = [disc(cx + r * math.cos(math.radians(a)), cy + r * math.sin(math.radians(a))) for a in (a0, a1)]
    return [band] + ends


def polyline(pts):
    return [capsule(pts[i], pts[i + 1]) for i in range(len(pts) - 1)]


def square(x0, y0, x1, y1, rad):
    """A square's outline, round corners of `rad`: its sides and its corners, each a stroke"""
    c = polyline([(x0 + rad, y0), (x1 - rad, y0)]) + polyline([(x1, y0 + rad), (x1, y1 - rad)])
    c += polyline([(x1 - rad, y1), (x0 + rad, y1)]) + polyline([(x0, y1 - rad), (x0, y0 + rad)])
    c += arc(x1 - rad, y0 + rad, rad, -90, 0, 4)[:1] + arc(x1 - rad, y1 - rad, rad, 0, 90, 4)[:1]
    c += arc(x0 + rad, y1 - rad, rad, 90, 180, 4)[:1] + arc(x0 + rad, y0 + rad, rad, 180, 270, 4)[:1]   # (the sides' ends round them)
    return c


def contours():
    d = 1                                             # (the arrows a unit to the right of Tabler's)
    c = []
    # "M3 7h3a5 5 0 0 1 5 5a5 5 0 0 0 5 5h5": from the top album down to the bottom right
    c += arc(6 + d, 12, 5, -90, 0, 16) + arc(16 + d, 12, 5, 180, 90, 16)
    c += polyline([(16 + d, 17), (21, 17)])
    # "M21 7h-5a4.978 4.978 0 0 0 -3 1" and "m-4 8a4.984 4.984 0 0 1 -3 1h-3": from the bottom
    # album up to the top right, gone under the other at the crossing
    c += polyline([(21, 7), (16 + d, 7)])
    c += arc(16 + d, 12, 5, math.degrees(math.atan2(-4, -3)) % 360, 270, 8)
    c += arc(6 + d, 12, 5, math.degrees(math.atan2(4, 3)), 90, 8)
    # the arrowheads: "M18 4l3 3l-3 3", "M18 20l3 -3l-3 -3"
    c += polyline([(18, 4), (21, 7), (18, 10)])
    c += polyline([(18, 14), (21, 17), (18, 20)])
    # the albums, where the tails were
    c += square(1, 4, 7, 10, 1) + square(1, 14, 7, 20, 1)
    return c


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit('usage: add_shuffle_albums_icon.py IN.ttf OUT.ttf [CODEPOINT]')
    add_podcast_icon.main(sys.argv[1], sys.argv[2], int(sys.argv[3], 16) if len(sys.argv) > 3 else 0xE001, contours())
