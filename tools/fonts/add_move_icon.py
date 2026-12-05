#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""
Add the icon of a Home item being moved (Settings > Interface > Home screen items, after Menu)
to the cut-down icon font (assets/fonts/TablerIcons-Home.ttf): Tabler's arrows-up-down, drawn
here from its path as add_shuffle_albums_icon.py draws (a 24-unit grid, 2-unit strokes with
round ends): an arrow up on the left, one down on the right.

    python3 tools/fonts/add_move_icon.py IN.ttf OUT.ttf [CODEPOINT]

CODEPOINT (hex) is where it goes: E002 by default (app/ui/ui_internal.h: MOVE_ICON). Run on a
font that already has it, it's replaced; the font's other glyphs are kept byte for byte.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import add_podcast_icon            # noqa: E402
import add_shuffle_albums_icon     # noqa: E402

polyline = add_shuffle_albums_icon.polyline


def contours():
    c = []
    c += polyline([(7, 3), (7, 21)])                 # "M7 3l0 18"
    c += polyline([(10, 6), (7, 3), (4, 6)])         # "M10 6l-3 -3l-3 3"
    c += polyline([(20, 18), (17, 21), (14, 18)])    # "M20 18l-3 3l-3 -3"
    c += polyline([(17, 21), (17, 3)])               # "M17 21l0 -18"
    return c


if __name__ == '__main__':
    if len(sys.argv) < 3:
        sys.exit('usage: add_move_icon.py IN.ttf OUT.ttf [CODEPOINT]')
    add_podcast_icon.main(sys.argv[1], sys.argv[2], int(sys.argv[3], 16) if len(sys.argv) > 3 else 0xE002, contours())
