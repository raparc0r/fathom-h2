#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""fathom_theme_check: check a Fathom theme on any computer.

    python3 fathom_theme_check.py [--strict] [--mockup DIR [--fonts FONTS | --no-fonts]] THEME...

THEME is a theme's folder (holding theme.ini, its layouts and pictures) or a
NAME.theme file. It needs Python 3 and nothing else: this one file is the
whole checker.

--mockup DIR also writes DIR/THEME.svg: a sheet of pictures of what the theme
would look like (Home, three lists, Now Playing in six states), made from
its files alone. Open it in a browser. It is a sketch: places, sizes, colours
and pictures are right. The text is drawn in Fathom's own fonts, from a
`fonts` folder next to this file (as in the theme kit) or Fathom's source's
assets/fonts; --fonts names another folder (fathom/assets/fonts on the card),
--no-fonts uses none. Without them it is drawn in whatever font the viewer
has, measured as the player's (a theme's own font is always used).

It says what the player would: an ERROR is a theme that can't be used, or a
layout it would not use (the screen then looks as Fathom's own); a WARN is a
legibility warning the theme loads with. Exit status 1 with an error (with
--strict, with a warning too), else 0.

Two things only the player checks, when it lists the theme: that a font of the
theme's own has the accented letters, and that a picture's pixels can be read
(here its size comes from the start of its file).

The rules are those of the player's own reader (app/ui/theme.c and
app/ui/layout.c); the two are run on the same cases by Fathom's tests.
"""
import base64
import math
import os
import re
import struct
import sys

# ---------------------------------------------------------------- the names

LAYOUT_FORMAT = 1
THEME_FORMAT = 1                   # theme.ini's [theme] format (theme.h)
SCREEN_W, SCREEN_H, HEADER_H = 320, 240, 28
HEADER_H_MIN, HEADER_H_MAX = 16, 40   # a theme's header.layout may make the header this high ([screen] height)
FOOTER_H = 40                      # a footer's height when its layout doesn't say ([screen] height, 12 to 80)


class Header:
    """The header's place and size, as a theme's header.layout says ([screen] height, place, show): every other
    screen's area (Now Playing's, the lists', Home's ...) is what it leaves of the screen, under it or above it.
    With off, there is no header on any screen, and each has the whole 320 x 240."""
    def __init__(self, h=HEADER_H, bottom=False, off=False):
        self.h, self.bottom, self.off = h, bottom, off

    def area_y(self):
        return 0 if self.off or self.bottom else self.h

    def area_h(self):
        return SCREEN_H - (0 if self.off else self.h)

    def __eq__(self, other):
        return (self.h, self.bottom, self.off) == (other.h, other.bottom, other.off)


STANDARD_HEADER = Header()
# the header the screens are read for (layout.c: layout_use_header): the theme's being checked or drawn, else the standard
_header = [STANDARD_HEADER]


def header_in_use():
    return _header[0]


def area_h():
    """The height of the area every screen has beside the header in use (a list's, Home's, Now Playing's with it)."""
    return _header[0].area_h()
FILE_MAX = 16 * 1024
MAX_ELEMS, MAX_WHEN, MAX_STATES, POOL = 48, 4, 6, 3072
PICTURE_BUDGET = 600 * 1024
PICTURE_FILE_MAX = 512 * 1024
FOLDER_NAME_MAX = 117              # a theme folder's name (the player keeps "NAME/theme.ini" in 128 bytes)
FILE_NAME_MAX = 127                # ...and a NAME.theme file's
FONT_FILE_MAX = 2 * 1024 * 1024    # a theme's own font file (theme.h: THEME_FONT_FILE_MAX)
ICON_FILE_MAX = 64 * 1024          # an icon's file (THEME_ICON_FILE_MAX)
MAX_MISTAKES = 50                  # a file is read no further after this many
MAX_BARS = 4                       # progress bars in a layout
MAX_METERS = 2                     # spectrum meters in a layout
PICTURES_MAX = 48                  # different pictures a theme names (as the player keeps)
PICTURE_NAME_MAX = 95              # bytes in a picture's name
MIN_PX = 15

# file -> the screen's name, the size of its area
SCREENS = {"nowplaying.layout": ("Now Playing", SCREEN_W, SCREEN_H - HEADER_H),
           "header.layout": ("the header", SCREEN_W, HEADER_H),
           "footer.layout": ("the footer", SCREEN_W, 40),
           "list.layout": ("a list", SCREEN_W, SCREEN_H - HEADER_H),
           "home.layout": ("Home", SCREEN_W, SCREEN_H - HEADER_H),
           "albums.layout": ("a list of albums", SCREEN_W, SCREEN_H - HEADER_H),
           "songs.layout": ("a list of songs", SCREEN_W, SCREEN_H - HEADER_H),
           "settings.layout": ("Settings", SCREEN_W, SCREEN_H - HEADER_H),
           "artists.layout": ("a list of artists", SCREEN_W, SCREEN_H - HEADER_H),
           "stations.layout": ("Radio and Podcasts", SCREEN_W, SCREEN_H - HEADER_H)}
# the lists: list.layout every list's; the others a kind of list's own, list.layout's where the theme hasn't it
LISTS = ("list.layout", "home.layout", "albums.layout", "songs.layout", "settings.layout", "artists.layout", "stations.layout")
KIND_LISTS = LISTS[2:]
# the lists whose rows have covers (or a station's or show's picture), and those that are numbered; who has neither
HAS_COVERS = ("list.layout", "albums.layout", "songs.layout", "stations.layout")
HAS_NUMBERS = ("list.layout", "albums.layout", "songs.layout", "artists.layout")
WHOSE = {"home.layout": "Home's rows", "settings.layout": "Settings' rows", "artists.layout": "lists of artists",
         "stations.layout": "Radio's and Podcasts' rows"}
ICONS_W = 132
ROWS_MIN, ROWS_MAX, ROW_H_MIN, MAX_DECOR = 3, 16, 9, 8
PX_SIZES_MAX = 6                 # text sizes of its own (font = a number) a layout may use
THEME_PX_SIZES_MAX = 24          # ...and a theme's layouts together (the player keeps a font for each)
# Home as tiles ("[list] tiles = 3"): tile rows a screen (and when rows isn't said), a tile's least size, its
# padding, the space between its icon and name, its icon's sizes, and the icon's least with the song under the name
TILE_ROWS_MIN, TILE_ROWS_MAX, TILE_ROWS = 2, 4, 3
TILE_MIN_W, TILE_MIN_H = 48, 40
TILE_PAD, TILE_SPACE, TILE_ICON_MIN, TILE_ICON_MAX, TILE_DETAIL_ICON = 4, 2, 16, 72, 24
# albums.layout's grid ([list] tiles = 2, 3 or 4): its covers never larger than the library's large one (layout.h)
GRID_COVER_MAX = 136
# [theme] preview: the theme list's picture of a theme, at most this large (theme.h), not in the pictures' budget
PREVIEW_W, PREVIEW_H, PREVIEW_FILE_MAX = 160, 120, 128 * 1024

COVER, COVER_MIN, COVER_MAX = 34, 20, 72   # a list's covers in rows: px, unless [list] cover says


def cover_px(cover, row_h):
    """A list's covers in rows of row_h px: cover px (None: COVER) in rows as high; in lower rows the row's height
    less 2, down to COVER_MIN; 0 in rows lower still (none)."""
    n = COVER if cover is None else cover
    if row_h >= n:
        return n
    return row_h - 2 if row_h - 2 >= COVER_MIN else 0


# (name, where): "ANY" on every screen, "NP" on Now Playing, "HDR" in the header, "HDRFTR" in the header and the
# footer, "LIST" in a list's rows (and
# Home's). As app/ui/layout_names.def.
CALLS = [("title", "NP"), ("artist", "NP"), ("album", "NP"), ("position", "NP"), ("remaining", "NP"),
         ("length", "NP"), ("format", "NP"), ("codec", "NP"), ("bits", "NP"), ("rate", "NP"), ("output", "NP"),
         ("next", "NP"), ("next_title", "NP"), ("queue", "NP"), ("index", "NP"), ("count", "NP"), ("track", "NP"),
         ("disc", "NP"), ("year", "NP"), ("state", "NP"), ("clock", "ANY"), ("battery", "ANY"), ("screen", "HDRFTR"), ("place", "HDRFTR"),
         ("sleep", "ANY"), ("volume", "ANY"), ("album_artist", "NP"), ("genre", "NP"), ("composer", "NP"), ("bitrate", "NP"),
         ("file", "NP"), ("folder", "NP"), ("date", "ANY"), ("weekday", "ANY"), ("next_artist", "NP"), ("next_album", "NP"),
         ("percent", "NP"), ("clock24", "ANY"), ("clock12", "ANY"), ("lyric", "NP"), ("lyric_next", "NP"), ("volume_db", "ANY")]
FLAGS = [("active", "NP"), ("playing", "ANY"), ("paused", "ANY"), ("stopped", "ANY"), ("radio", "NP"),
         ("podcast", "NP"), ("live", "NP"), ("connecting", "NP"), ("cover", "NP"), ("scrubbing", "NP"),
         ("shuffle", "ANY"), ("repeat", "ANY"), ("repeat_one", "ANY"), ("stop_after", "NP"), ("bitperfect", "NP"),
         ("next", "NP"), ("queue", "NP"), ("eq", "ANY"), ("charging", "ANY"), ("bluetooth", "ANY"), ("wifi", "ANY"),
         ("selected", "LIST"), ("current", "LIST"), ("odd", "LIST"), ("favourite", "NP"), ("lossless", "NP"),
         ("hires", "NP"), ("low_battery", "ANY"), ("headphones", "ANY"), ("line_out", "ANY"), ("sleep", "ANY"),
         ("prev_key", "ANY"), ("next_key", "ANY"), ("artist", "NP"), ("album", "NP"), ("track", "NP"), ("disc", "NP"),
         ("year", "NP"), ("album_artist", "NP"), ("genre", "NP"), ("composer", "NP"), ("bitrate", "NP"), ("bits", "NP"),
         ("opens_more", "LIST"), ("lyric", "NP")]
CALL_WHERE, FLAG_WHERE = dict(CALLS), dict(FLAGS)
# Fathom's icons in Home's items and a list's rows, which a list's [icon_images] may give a picture of the theme's
# (as layout_names.def's LAYOUT_ICON_IMAGE), and a row's icons' column at most (LAYOUT_ICON_IMAGE_W_MAX)
ICON_IMAGES = ["now_playing", "shuffle", "search", "albums", "artists", "album_artists", "songs", "playlists",
               "favourites", "recent", "history", "radio", "settings", "genres", "composers", "years", "folders",
               "podcasts", "shuffle_albums", "update", "smart_playlist", "moving"]
ICON_IMAGE_W_MAX, ICON_UNKNOWN_MAX = 48, 4
# [pane] (home.layout's): its picture's px, what is kept inside its edges; the rows between the margins at least, and
# warned of under (layout.h: LAYOUT_PANE_*, LAYOUT_ROWS_W_*)
PANE_SIZE_MIN, PANE_SIZE_MAX, PANE_INSET = 34, 200, 4
ROWS_W_MIN, ROWS_W_READ = 40, 100
PANE_KEYS = "x, y, w, h, show, size, radius, bg, border, border_color, name, font, color"
# (the footer and the header know Now Playing's calls and states: what plays, under a list and over every screen)
WHERE = dict({"nowplaying.layout": ("ANY", "NP", "NPONLY"), "header.layout": ("ANY", "NP", "HDR", "HDRFTR"),
                  "footer.layout": ("ANY", "NP", "FTR", "HDRFTR")},
             **{f: ("ANY", "LIST") for f in LISTS})

KINDS = ["box", "text", "image", "cover", "progress", "icons", "meter", "dial", "backdrop"]
# the screens a kind is for (boxes and images: every screen; the icons on Now Playing need header = hide: finish)
KIND_WHERE = {"text": ("NP", "HDR"), "cover": ("NPONLY",), "progress": ("NP", "HDR"), "icons": ("NPONLY", "HDR"),
              "meter": ("NPONLY",), "dial": ("NP", "HDR"), "backdrop": ("NPONLY",)}
COLORS = ["bg", "surface", "text", "text_muted", "select_bg", "select_fg", "signal", "info", "mode", "battery",
          "warning", "danger", "artist", "album", "chip_bg", "chip_fg", "art", "art_dim", "art_text"]
ART = ("art", "art_dim", "art_text")   # the cover's colours; with none (the checker's case), from the theme's signal
FONTS = ["meta", "body", "sub", "title", "head", "value"]
SOURCES = ["position", "battery", "volume", "level", "level_left", "level_right"]
# the status icons a row may leave out ("hide = shuffle, wifi"); as the player's LAYOUT_ICONS
ICONS_HIDE = ["play", "shuffle", "repeat", "bluetooth", "wifi", "charging"]

ALL = set(KINDS)
# the keys, in the order the player lists them, and the kinds each is for
KEYS = [("x", ALL), ("y", ALL), ("w", {"box", "text", "progress", "meter", "backdrop"}),
        ("h", {"box", "text", "progress", "icons", "meter", "backdrop"}),
        ("right", ALL), ("bottom", ALL), ("when", ALL), ("opacity", ALL),
        ("bg", {"box", "text", "cover", "progress", "meter", "backdrop"}), ("color", {"text", "cover", "progress", "icons", "meter", "dial", "image"}),
        ("radius", {"box", "text", "image", "cover", "progress", "meter", "backdrop"}), ("border", {"box", "text", "image", "cover", "progress"}),
        ("border_color", {"box", "text", "image", "cover", "progress"}),
        ("text", {"text"}), ("font", {"text", "progress"}), ("align", {"text"}), ("valign", {"text"}), ("wrap", {"text"}),
        ("lines", {"text"}), ("overflow", {"text"}), ("pad", {"text"}), ("between", {"text"}), ("gives_way_to", {"text"}),
        ("file", {"image"}), ("size", {"cover", "dial"}), ("shadow", {"cover"}), ("pause", {"cover"}),
        ("source", {"progress", "image", "dial"}), ("style", {"progress"}), ("segments", {"progress", "meter"}), ("gap", {"progress", "icons", "meter"}),
        ("marker", {"progress"}), ("marker_color", {"progress"}), ("knob", {"progress"}),
        ("ends_before", {"text"}), ("left_of", {"icons"}), ("space", {"text", "icons"}), ("below", {"text", "box", "image"}),
        ("right_of", {"image"}), ("level_with", {"image"}), ("face", {"text", "progress"}), ("frames", {"image"}), ("fps", {"image"}), ("columns", {"image"}),
        ("case", {"text"}), ("hide", {"icons"}), ("bars", {"meter"}), ("peak", {"meter", "progress"}), ("peak_color", {"meter", "progress"}), ("play_color", {"icons"}),
        ("from", {"dial"}), ("to", {"dial"}), ("hand", {"dial"}), ("dot", {"dial"}), ("inner", {"dial"}), ("spin", {"cover"}), ("chars", {"progress"}),
        ("letter_space", {"text"}), ("line_space", {"text"}), ("shadow_color", {"cover"}), ("shadow_offset", {"cover"}),
        ("pause_image", {"cover"}), ("pause_color", {"cover"}), ("steps", {"image"}),
        ("bg_to", {"box", "text", "progress"}), ("color_to", {"progress"}), ("gradient", {"box", "text", "progress"}),
        ("image", {"progress"}), ("bg_image", {"progress"}), ("direction", {"progress"}),
        ("blur", {"backdrop"}), ("dim", {"backdrop"})]
KEY_KINDS = dict(KEYS)
# What an element's keys set, by the kind of value each takes: a whole number (the attribute, least, most), a
# colour (the attribute: play_color, peak_color and pause_color are the marker's), yes or no, one of some words,
# another element's name (kept until every element is read)
ELEM_NUMBERS = {"x": ("x", 0, SCREEN_W), "right": ("right", 0, SCREEN_W), "y": ("y", 0, SCREEN_H),
                "bottom": ("bottom", 0, SCREEN_H), "w": ("w", 1, SCREEN_W), "opacity": ("opacity", 0, 100),
                "from": ("frm", -360, 360), "to": ("to", -360, 360), "spin": ("spin", 1, 60), "dot": ("dot", 1, 24),
                "inner": ("inner", 0, 120), "bars": ("bars", 2, 32), "border": ("border", 0, 8), "lines": ("lines", 2, 6),
                "pad": ("pad", 0, 40), "letter_space": ("letter_space", -4, 20), "line_space": ("line_space", -8, 20),
                "space": ("space", 0, 40), "shadow_offset": ("shadow_offset", 1, 16), "segments": ("segments", 2, 64),
                "frames": ("frames", 2, 32), "fps": ("fps", 1, 12), "columns": ("columns", 1, 32), "steps": ("steps", 2, 32),
                "gap": ("gap", 0, 8), "blur": ("blur", 1, 10), "dim": ("dim", 0, 90)}
ELEM_COLOURS = {"bg": "bg", "color": "color", "border_color": "border_color", "marker_color": "marker_color",
                "peak_color": "marker_color", "play_color": "marker_color", "pause_color": "marker_color",
                "shadow_color": "shadow_color", "bg_to": "bg_to", "color_to": "color_to"}
ELEM_YES_NO = ("wrap", "peak", "pause", "marker")
ELEM_CHOICES = {"align": ["left", "center", "right"], "valign": ["top", "middle", "bottom", "caps"],
                "overflow": ["dots", "scroll", "clip"], "hand": ["dot", "needle"], "shadow": ["theme", "none", "hard"],
                "style": ["theme", "bar", "segments", "text"], "gradient": ["vertical", "horizontal"],
                "direction": ["right", "left", "up", "down"]}
ELEM_NAMES = {"gives_way_to": "ref_gives", "ends_before": "ref_ends", "left_of": "ref_left", "level_with": "ref_level"}
# ...and a kind, as a message names it ("a text has no file")
A_KIND = {"box": "a box", "text": "a text", "image": "an image", "cover": "the cover", "progress": "a progress bar",
          "icons": "the icons' row", "meter": "a meter", "dial": "a dial", "backdrop": "a backdrop"}
STATE_KEYS = {"color", "bg", "opacity", "text", "file", "border_color", "x", "y", "right", "bottom"}
# [list]'s keys that are a whole number (the attribute, least, most), or yes and no (the attribute, and whether it
# holds a "no"), and Home's tiles' keys (refused in another list's layout)
LIST_NUMBERS = {"gap": ("gap", 0, 12), "margin_left": ("margin", 0, 240), "margin_right": ("margin_r", 0, 240),
                "top": ("top", 0, 40), "bottom": ("bottom", 0, 80), "mark_edge_w": ("mark_edge_w", 1, 8),
                "text_right": ("text_right", -10, 120), "text_left": ("text_left", 0, 40), "plain_left": ("plain_left", 0, 40), "tile_top": ("tile_top", 0, 60), "tile_pad": ("tile_pad", 0, 40),
                "tile_line_space": ("tile_line_space", -8, 12), "tile_icon": ("tile_icon", TILE_ICON_MIN, TILE_ICON_MAX)}
LIST_YES_NO = {"number": ("number", False), "tile_wrap": ("tile_wrap", False), "icons": ("no_icons", True),
               "mark": ("no_mark", True)}
LIST_TILE_KEYS = ("tile_icon", "tile_top", "tile_pad", "tile_wrap", "tile_line_space")

SPACE = " \t\n\r\x0b\x0c"


# ---------------------------------------------------------------- colours as the panel shows them

def rgb565(rgb):
    r, g, b = (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF
    r = ((r >> 3) << 3) | (r >> 5)
    g = ((g >> 2) << 2) | (g >> 6)
    b = ((b >> 3) << 3) | (b >> 5)
    return (r << 16) | (g << 8) | b


def _channel(c8):
    c = c8 / 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def luminance(rgb):
    rgb = rgb565(rgb)
    return (0.2126 * _channel((rgb >> 16) & 0xFF) + 0.7152 * _channel((rgb >> 8) & 0xFF) +
            0.0722 * _channel(rgb & 0xFF))


def contrast(a, b):
    """WCAG contrast between two colours, after each is reduced to the panel's RGB565."""
    la, lb = luminance(a), luminance(b)
    if la < lb:
        la, lb = lb, la
    return (la + 0.05) / (lb + 0.05)


def parse_hex(v):
    if len(v) != 7 or v[0] != "#" or any(c not in "0123456789abcdefABCDEF" for c in v[1:]):
        return None
    return int(v[1:], 16)


def as_text(s):
    """A file's text as it is read here, its bytes one for one (as the player has them), as the characters they
    are in UTF-8: what the mock-up draws and the messages show. (A str already of other characters is left.)"""
    try:
        return s.encode("latin-1").decode("utf-8", "replace")
    except UnicodeEncodeError:
        return s


def as_path(name):
    """A file's name as theme.ini or a layout gives it (its bytes one for one) as the path the system opens: the
    same bytes. (A str already of other characters is left.)"""
    try:
        return os.fsdecode(name.encode("latin-1"))
    except UnicodeEncodeError:
        return name


def code_points(s):
    """How many characters s's bytes are in UTF-8, counted as the player counts them: every byte that doesn't
    carry on the one before."""
    return sum((ord(ch) & 0xC0) != 0x80 for ch in s)


def c_int(v):
    """A whole number as C's strtol reads one that fills the text; None if it isn't. (Past 30 digits, as
    strtol, the largest there is: Python won't read more than 4300 digits, and every caller clamps.)"""
    if not re.fullmatch(r"[+-]?[0-9]+", v, re.A):
        return None
    digits = v.lstrip("+-").lstrip("0")
    if len(digits) > 30:
        return -(2 ** 63) if v.startswith("-") else 2 ** 63 - 1
    return int(v)


# ---------------------------------------------------------------- theme.ini (app/ui/theme.c)

REQUIRED = ["bg", "surface", "text", "text_muted", "select_bg", "select_fg", "signal"]
ICON_KEYS = ["play", "pause", "shuffle", "repeat", "repeat_one", "charging", "stop", "bluetooth", "wifi"]
VETTED_FONTS = ["atkinson", "arkpixel", "galmuri", "vt323"]
ROLES = ["meta", "body", "sub", "title", "head"]
SHAPES = {"selection": ["pill", "bar"], "corner": ["round", "stepped", "square"], "shadow": ["none", "hard"],
          "progress": ["bar", "segments"], "cursor": ["none", "arrow"], "playing": ["dot", "equalizer"],
          "motion": ["smooth", "stepped"]}
# ...what each takes, as theme.c says it of another value
SHAPES_SAY = {"selection": "pill or bar", "corner": "round, stepped or square", "radius": "0 to 20 px", "shadow": "none or hard",
              "progress": "bar or segments", "cursor": "none or arrow", "playing": "dot or equalizer", "motion": "smooth or stepped"}
# [popup]'s keys that are a whole number (least, most, and what a message asks for), and those that are a word
POPUP_NUMBERS = {"border": (0, 6, "0 to 6 px"), "radius": (0, 40, "0 to 40 px, or pill"), "pad": (0, 24, "0 to 24 px"),
                 "font": (8, 40, "a size from 8 to 40 px")}
POPUP_WORDS = {"face": (("main", "extra"), "main or extra"), "place": (("bottom", "middle", "top"), "top, middle or bottom")}


def whole(v, lo, hi):
    """A whole number from lo to hi, written as one in 4 digits at most (theme.c's whole); None if it isn't."""
    return int(v) if re.fullmatch("[0-9]{1,4}", v) and lo <= int(v) <= hi else None


def parse_theme(text):
    """(theme, errors): theme is a dict of what the file sets, with the player's defaults filled in."""
    t = {"name": "", "dark": True, "radius": 10, "font": "atkinson", "font_file": "", "font_file_title": "", "font_file_extra": "",
         "font_px": {}, "icons": {}, "color": {}, "unknown_keys": 0, "preview": "", "selection_bar": False, "corner": "round",
         "popup": {"border": 2, "radius": None, "pad": 14, "font": 0, "face": "main", "place": "bottom"}}
    errors = []
    section = ""
    if text.startswith("\xef\xbb\xbf"):
        text = text[3:]
    text = text.split("\0", 1)[0]                # (theme.c reads it as a C string: to its first NUL)
    lines = text.split("\n")
    if lines and lines[-1] == "":
        lines.pop()
    for lineno, line in enumerate(lines, 1):
        line = line.split(";", 1)[0].strip(SPACE)
        if not line:
            continue
        if line[0] == "[":
            end = line.find("]")
            if end < 0 or end != len(line) - 1:       # (nothing after the "]" but a comment, as theme.c)
                errors.append("line %d: bad section" % lineno)
                continue
            section = line[1:end][:31]
            continue
        if "=" not in line:
            errors.append("line %d: expected key = value" % lineno)
            continue
        k, v = (p.strip(SPACE) for p in line.split("=", 1))
        say = lambda msg: errors.append("line %d: %s" % (lineno, msg))   # noqa: E731 (a mistake on this line)
        INI_SECTIONS.get(section, ini_other)(t, section, k, v, say)
    theme_defaults(t, errors)
    return t, errors


# theme.ini's sections, each a function of (the theme so far, the section's name, a key, its value, and say(): a
# mistake on its line)
def ini_theme(t, section, k, v, say):
    if k == "name":
        t["name"] = v[:47]
    elif k in ("author", "licence", "license"):
        pass
    elif k == "preview":                      # (a picture of the theme for the theme list: inside its folder)
        if not v:
            say("[theme] preview = : a PNG file in the theme's folder (preview.png)")
        elif path_check(v):
            say("[theme] preview = %s: %s" % (v, "the preview must be inside the theme's folder" if path_check(v) == OUTSIDE else SEPARATOR_SAY))
        else:
            t["preview"] = v[:95]
    elif k == "format":                       # (a newer format's keys may mean other things: not read as this one's)
        f = whole(v, 0, 9999)
        if f is not None and f > THEME_FORMAT:
            say("[theme] format = %s: written for a newer Fathom (theme format %d; this one reads %d)" % (v, f, THEME_FORMAT))
        elif f != THEME_FORMAT:
            say("[theme] format = %s: %d" % (v, THEME_FORMAT))
    elif k == "base":
        if v in ("dark", "light"):
            t["dark"] = v == "dark"
        else:
            say("[theme] base = %s: dark or light" % v)
    else:
        t["unknown_keys"] += 1


def ini_color(t, section, k, v, say):
    if k not in COLORS[:16]:                  # (art, art_dim and art_text are the cover's, for layouts: not a theme's)
        t["unknown_keys"] += 1
    elif parse_hex(v) is None:
        say("%s: colour must look like #RRGGBB" % k)
    else:
        t["color"][k] = parse_hex(v)


FONT_FILES = {"file": "font_file", "file_title": "font_file_title", "extra": "font_file_extra"}   # ([font]'s keys)


def ini_font(t, section, k, v, say):
    if k == "family":
        if v in VETTED_FONTS:
            t["font"] = v
        else:
            say("[font] family = %s: atkinson, arkpixel, galmuri or vt323" % v)
    elif k in FONT_FILES:
        t[FONT_FILES[k]] = v[:95]
        where = path_check(v)            # (said of its own line alone, as theme.c does)
        if not v:
            say("[font] %s = : a font file in the theme's folder (fonts/MyFont.ttf)" % k)
        elif where:
            say("[font] %s = %s: %s" % (k, v, "font files must be inside the theme's folder" if where == OUTSIDE else SEPARATOR_SAY))
    elif k == "small":                        # text under 15 px, chosen: not warned of
        if v in ("yes", "no"):
            t["small_text"] = v == "yes"
        else:
            say("[font] small = %s: yes or no" % v)
    elif k in ROLES:
        px = whole(v, 6, 64)
        if px is None:
            say("[font] %s = %s: a size from 6 to 64 px" % (k, v))
        else:
            t["font_px"][k] = px
    else:
        t["unknown_keys"] += 1


def ini_icons(t, section, k, v, say):
    if k not in ICON_KEYS:
        t["unknown_keys"] += 1
    elif not v:
        say("[icons] %s = : an icon file in the theme's folder (icons/play.png)" % k)
    elif path_check(v):
        say("[icons] %s = %s: %s" % (k, v, "icon files must be inside the theme's folder" if path_check(v) == OUTSIDE else SEPARATOR_SAY))
    else:
        t["icons"][k] = v[:95]


OUTSIDE, SEPARATOR = 1, 2
SEPARATOR_SAY = "use / between folders (no \\ or :)"


def path_check(name):
    """A file a theme names (a font, an icon, a layout's picture), as theme.c's theme_path_check: 0 if it may be one,
    OUTSIDE if it isn't inside the theme's folder (from the top, or a ".." in it), SEPARATOR if it has a "\\" or ":"
    ("img\\wood.png", "C:a.png": "/" between folders)."""
    if name.startswith("/") or ".." in name:
        return OUTSIDE
    if "\\" in name or ":" in name:
        return SEPARATOR
    return 0


def ini_shape(t, section, k, v, say):
    ok, allowed = True, SHAPES_SAY.get(k)
    if k == "radius":
        r = whole(v, 0, 20)
        ok = r is not None
        if ok:
            t["radius"] = r
    elif k in SHAPES:
        ok = v in SHAPES[k]
        if k == "selection":
            t["selection_bar"] = v == "bar"
        elif k == "corner" and ok:
            t["corner"] = v
        t[k] = v
    else:
        t["unknown_keys"] += 1
    if not ok:
        say("[%s] %s = %s: %s" % (section, k, v, allowed))


def ini_popup(t, section, k, v, say):
    pp = t["popup"]
    if k in ("bg", "color", "border_color", "bar_color", "bar_bg"):
        if v in COLORS[:16]:
            pp[k] = v
        elif parse_hex(v) is not None:
            pp[k] = parse_hex(v)
        else:
            say("[popup] %s = %s: #RRGGBB or a colour of [color]" % (k, v))
    elif k == "radius" and v == "pill":
        pp["radius"] = "pill"
    elif k in POPUP_NUMBERS:
        lo, hi, ask = POPUP_NUMBERS[k]
        n = whole(v, lo, hi)
        if n is None:
            say("[popup] %s = %s: %s" % (k, v, ask))
        else:
            pp[k] = n
    elif k in POPUP_WORDS:
        words, ask = POPUP_WORDS[k]
        if v not in words:
            say("[popup] %s = %s: %s" % (k, v, ask))
        else:
            pp[k] = v
    else:
        t["unknown_keys"] += 1


def ini_other(t, section, k, v, say):
    """[decor] icons; [art] style and [decor] header_pattern (once planned, never drawn: older themes have them);
    anything else is a newer format's, ignored."""
    if (section == "art" and k == "style") or (section == "decor" and k == "header_pattern"):
        pass
    elif section == "decor" and k == "icons":
        if v not in ("line", "pixel"):
            say("[%s] %s = %s: line or pixel" % (section, k, v))
        else:
            t["icons_pixel"] = v == "pixel"
    else:
        t["unknown_keys"] += 1


INI_SECTIONS = {"theme": ini_theme, "color": ini_color, "font": ini_font, "icons": ini_icons, "shape": ini_shape,
                "popup": ini_popup}


def theme_defaults(t, errors):
    """What theme.ini must say, and the player's defaults for what it doesn't."""
    t.setdefault("icons_pixel", not t["font_file"] and t["font"] in PIXEL_FAMILIES)   # (Home's icons on the pixel grid)
    for k in REQUIRED:
        if k not in t["color"]:
            errors.append("missing colour: %s" % k)
    if not t["name"]:
        errors.append("missing [theme] name")
    c = t["color"]
    stepped = t["corner"] == "stepped"
    for k, d in (("info", c.get("signal", 0)), ("mode", c.get("signal", 0)), ("battery", c.get("text_muted", 0)),
                 ("warning", 0xFFC845 if t["dark"] else 0x8A5A00), ("danger", 0xFF6B6B if t["dark"] else 0xB3261E),
                 ("artist", c.get("text_muted", 0)), ("album", c.get("text_muted", 0))):
        c.setdefault(k, d)
    c.setdefault("chip_bg", c["info"] if stepped else c.get("surface", 0))
    c.setdefault("chip_fg", c.get("select_fg", 0) if stepped else c.get("text", 0))
    for k in COLORS:
        c.setdefault(k, 0)


def popup_ink(c, v, own):
    """A [popup] colour as drawn: one of [color]'s by its name, an #RRGGBB, or (not said) the colour own of [color]."""
    return c[v] if isinstance(v, str) else v if v is not None else c[own]


def validate_theme(t):
    """The legibility rules: the warnings, a line each."""
    c = t["color"]
    out = []
    for fg, bg, least in (("text", "bg", 7.0), ("text_muted", "bg", 4.5), ("select_fg", "select_bg", 7.0),
                          ("text", "surface", 7.0), ("signal", "bg", 4.5), ("info", "bg", 4.5), ("mode", "bg", 4.5),
                          ("battery", "bg", 4.5), ("warning", "bg", 4.5), ("danger", "bg", 4.5), ("artist", "bg", 4.5),
                          ("album", "bg", 4.5), ("chip_fg", "chip_bg", 4.5)):
        r = contrast(c[fg], c[bg])
        if r < least:
            out.append("%s on %s: %.1f < %.1f" % (fg, bg, r, least))
    if not t["font_file"] and t["font"] not in VETTED_FONTS:
        out.append("font %s is not a built-in family" % t["font"])
    pp = t["popup"]
    if "bg" in pp or "color" in pp:              # [popup]'s words on its ground
        r = contrast(popup_ink(c, pp.get("color"), "text"), popup_ink(c, pp.get("bg"), "surface"))
        if r < 4.5:
            out.append("[popup] color on its bg: %.1f < 4.5" % r)
    if pp["face"] == "extra" and (not t["font_file_extra"] or not pp["font"]):
        out.append("[popup] face = extra needs [font] extra and [popup] font (px)")
    for role in ROLES:
        px = t["font_px"].get(role, 0)
        if px and px < MIN_PX and not t.get("small_text"):
            out.append("%s text is %d px, under %d px" % (role, px, MIN_PX))
    return out


# ---------------------------------------------------------------- pictures

def font_readable(d):
    """Whether the player takes a font file (app/ui/fontcov.c, font_cov_new): one font (not a collection), a table
    of tables with a cmap, and in it a Unicode subtable of format 4 or 12 that gives at least one character a
    glyph; and the rest of the file as stb_truetype reads it (outlines_ok, stb_reads_ok)."""
    # one font, as stb_truetype knows one by its first 4 bytes (anything else, a collection too, it reads from
    # offset -1 or from another font's tables)
    if d[:4] not in (b"\0\1\0\0", b"true", b"OTTO", b"1\0\0\0", b"typ1"):
        return False
    return cmap_readable(d) and outlines_ok(d) and stb_reads_ok(d)


def stb_reads_ok(d):
    """fontcov.c's stb_tables_ok and gpos_ok: what stb_truetype reads of any font, inside the file. head's units
    per em from 16 to 16384; the cmap stb takes (the last Unicode encoding record) read as stb reads it, format 4's
    binary search as its header sends it, and the width in hmtx of the largest glyph number it gives; the old kern
    table's pairs; and GPOS's pair-adjustment lookups (coverage, classes, pair sets, class records)."""
    n_ = len(d)
    be16 = lambda at: struct.unpack(">H", d[at:at + 2])[0]   # noqa: E731
    be32 = lambda at: struct.unpack(">I", d[at:at + 4])[0]   # noqa: E731

    def span(at, n):
        return 0 <= at <= n_ and n <= n_ - at

    def u16(at):
        return be16(at) if span(at, 2) else None
    t = {}
    for i in range(be16(4)):
        e = 12 + 16 * i
        t.setdefault(d[e:e + 4], (be32(e + 8), be32(e + 12)))   # (the first of a tag, as stb finds one)
    if all(k in t for k in (b"cmap", b"head", b"hhea", b"hmtx")) and not stb_tables_ok(d, t, be16, be32, span, u16):
        return False
    return gpos_ok(d, t, be16, span, u16)


def stb_tables_ok(d, t, be16, be32, span, u16):
    (head, head_l), (hhea, hhea_l), hmtx, cmap = t[b"head"], t[b"hhea"], t[b"hmtx"][0], t[b"cmap"][0]
    if head_l < 54 or hhea_l < 36:
        return False
    if not 16 <= be16(head + 18) <= 16384:       # (stb's scale is the size over it: 0 is infinite)
        return False
    if b"maxp" in t and t[b"maxp"][1] < 6:
        return False
    if b"kern" in t and t[b"kern"][0]:          # (stb reads one anywhere but at 0)
        k, kl = t[b"kern"]
        if kl < 4:                               # (stb reads its count whatever its length)
            return False
        if be16(k + 2) >= 1:
            if kl < 18 or (be16(k + 8) == 1 and kl < 18 + 6 * be16(k + 10)):
                return False
    n = u16(cmap + 2)
    if n is None or not span(cmap + 4, 8 * n):
        return False
    im = 0
    for i in range(n):
        e = cmap + 4 + 8 * i
        plat, enc = be16(e), be16(e + 2)
        if (plat == 3 and enc in (1, 10)) or plat == 0:
            im = cmap + be32(e + 4)
    if not im:
        return True                              # (stb refuses the font itself: nothing read)
    fmt = u16(im)
    if fmt is None:
        return False
    gmax = 0
    if fmt == 0:
        nb = u16(im + 2)
        if nb is None:
            return False
        if nb > 6:
            if not span(im + 6, nb - 6):
                return False
            gmax = max(d[im + 6:im + nb])
    elif fmt == 6:
        count = u16(im + 8)
        if count is None or not span(im + 10, 2 * count):
            return False
        gmax = max((be16(im + 10 + 2 * k) for k in range(count)), default=0)
    elif fmt == 4:
        gmax = stb_fmt4(d, im, be16, span)
        if gmax is None:
            return False
    elif fmt in (12, 13):
        if not span(im, 16):
            return False
        groups = be32(im + 12)
        if not span(im + 16, 12 * groups):
            return False
        for k in range(groups):
            lo, hi, first = struct.unpack(">III", d[im + 16 + 12 * k:im + 28 + 12 * k])
            if hi >= lo:
                gmax = max(gmax, first + (hi - lo) if fmt == 12 else first)
        gmax = min(gmax, 0xFFFFFFFF)
    # stbtt_GetGlyphHMetrics: a glyph past the long metrics takes the last one's width and its own side bearing
    # from the array after them
    nlong = be16(hhea + 34)
    if not nlong:
        return False
    end = hmtx + 4 * gmax + 4 if gmax < nlong else hmtx + 4 * nlong + 2 * (gmax - nlong) + 2
    return max(end, hmtx + 4 * nlong) <= len(d)


def stb_fmt4(d, im, be16, span):
    """Format 4 as stbtt_FindGlyphIndex searches it: the largest glyph number it gives, or None (read past the
    file, or a table made to take time: over 2^20 entries looked at)."""
    if not span(im, 14):
        return None
    seg, sr, es, rs = be16(im + 6) >> 1, be16(im + 8) >> 1, be16(im + 10), be16(im + 12) >> 1
    endc = im + 14
    reach, h = rs, sr                            # rangeShift's jump, then searchRange halved at each step
    for _ in range(es):
        if not h:
            break
        h >>= 1
        reach += h
    if not span(endc - 2, 2 * reach + 4):
        return None
    items = min(reach, 0xFFFF)                   # (stb takes the segment's number as 16 bits)
    if not span(endc, 6 * seg + 2 + 2 * items + 2):
        return None
    gmax = looks = 0
    for i in range(items + 1):
        last, start = be16(endc + 2 * i), be16(endc + seg * 2 + 2 + 2 * i)
        off, delta = be16(endc + seg * 6 + 2 + 2 * i), be16(endc + seg * 4 + 2 + 2 * i)
        if last < start:
            continue
        if not off:
            gmax = max(gmax, min(((start + delta) & 0xFFFF) + (last - start), 0xFFFF))
            continue
        at = endc + seg * 6 + 2 + 2 * i + off
        if not span(at, 2 * (last - start) + 2):
            return None
        looks += last - start + 1
        if looks > 1 << 20:
            return None
        gmax = max(gmax, max(struct.unpack(">%dH" % (last - start + 1), d[at:at + 2 * (last - start + 1)])))
    return gmax


def gpos_ok(d, t, be16, span, u16):
    """fontcov.c's gpos_ok: GPOS 1.0's pair-adjustment lookups as stb_truetype reads them."""
    if b"GPOS" not in t:
        return True
    g = t[b"GPOS"][0]
    major, minor = u16(g), u16(g + 2)
    if major is None or minor is None:
        return False
    if (major, minor) != (1, 0):
        return True                              # (stb reads no further)

    def coverage_ok(cov, limit):
        fmt, n = u16(cov), u16(cov + 2)
        if fmt is None:
            return False
        if fmt not in (1, 2):
            return True                          # (stb: -1, nothing read)
        if n is None or not span(cov + 4, n * (2 if fmt == 1 else 6)):
            return False
        if limit < 0:
            return True
        if fmt == 1:
            return n <= limit
        for i in range(n):
            lo, hi, first = be16(cov + 4 + 6 * i), be16(cov + 6 + 6 * i), be16(cov + 8 + 6 * i)
            if hi >= lo and first + (hi - lo) >= limit:
                return False
        return True

    def classdef_ok(cd):
        fmt = u16(cd)
        if fmt is None:
            return False
        if fmt == 1:
            n = u16(cd + 4)
            return n is not None and span(cd + 6, 2 * n)
        if fmt == 2:
            n = u16(cd + 2)
            return n is not None and span(cd + 4, 6 * n)
        return True

    def pairs_ok(st):
        fmt, cov = u16(st), u16(st + 2)
        if fmt is None or cov is None:
            return False
        if fmt not in (1, 2):
            return coverage_ok(st + cov, -1)
        vf1, vf2 = u16(st + 4), u16(st + 6)
        if vf1 is None or vf2 is None:
            return False
        if (vf1, vf2) != (4, 0):
            return coverage_ok(st + cov, -1)
        if fmt == 1:
            sets = u16(st + 8)
            if sets is None or not span(st + 10, 2 * sets) or not coverage_ok(st + cov, sets):
                return False
            for k in range(sets):
                pv = st + be16(st + 10 + 2 * k)
                n = u16(pv)
                if n is None or not span(pv + 2, 4 * n):
                    return False
            return True
        f = [u16(st + o) for o in (8, 10, 12, 14)]
        if not coverage_ok(st + cov, -1) or None in f:
            return False
        cd1, cd2, c1, c2 = f
        return classdef_ok(st + cd1) and classdef_ok(st + cd2) and span(st + 16, 2 * c1 * c2)

    lo = u16(g + 8)
    if lo is None:
        return False
    lst = g + lo
    nlook = u16(lst)
    if nlook is None:
        return False
    for i in range(nlook):
        off = u16(lst + 2 + 2 * i)
        if off is None:
            return False
        lk = lst + off
        typ, nsub = u16(lk), u16(lk + 4)
        if typ is None or nsub is None:
            return False
        if typ != 2:
            continue
        for k in range(nsub):
            so = u16(lk + 6 + 2 * k)
            if so is None or not pairs_ok(lk + so):
                return False
    return True


def outlines_ok(d):
    """fontcov.c's outlines_ok: every table inside the file; with TrueType outlines (glyf), head, maxp, hhea, hmtx
    and loca whole, each glyph inside glyf and its own bytes, components that are real glyphs and don't come back
    round to themselves (8 deep at most), and the old kern table's pairs inside it."""
    be16 = lambda at: struct.unpack(">H", d[at:at + 2])[0]   # noqa: E731
    be32 = lambda at: struct.unpack(">I", d[at:at + 4])[0]   # noqa: E731
    ntab = be16(4)
    t = {}
    for i in range(ntab):
        e = 12 + 16 * i
        off, ln = be32(e + 8), be32(e + 12)
        if off > len(d) or ln > len(d) - off:
            return False
        t.setdefault(d[e:e + 4], (off, ln))      # (the first of a tag, as the player looks one up)
    if b"glyf" not in t:
        return True
    need = {b"head": 54, b"maxp": 6, b"hhea": 36, b"hmtx": 0, b"loca": 0}
    if any(k not in t or t[k][1] < n for k, n in need.items()):
        return False
    fmt = struct.unpack(">h", d[t[b"head"][0] + 50:t[b"head"][0] + 52])[0]
    ng, nlong = be16(t[b"maxp"][0] + 4), be16(t[b"hhea"][0] + 34)
    if fmt not in (0, 1) or ng < 1 or nlong < 1 or nlong > ng:
        return False
    if t[b"loca"][1] < (ng + 1) * (4 if fmt else 2) or t[b"hmtx"][1] < 4 * nlong + 2 * (ng - nlong):
        return False
    if b"kern" in t and t[b"kern"][0]:          # (stb reads one anywhere but at 0)
        k, kl = t[b"kern"]
        if kl < 4:                               # (stb reads its count whatever its length)
            return False
        if be16(k + 2) >= 1:
            if kl < 18 or (be16(k + 8) == 1 and kl < 18 + 6 * be16(k + 10)):
                return False
    glyf, glyf_l = t[b"glyf"]
    loca = t[b"loca"][0]
    state = bytearray(ng)                        # 0 not looked at, 1 being looked at, 2 good
    verts = [0] * ng                             # ...and, good, the points stb makes of it (fontcov.c's GLYPH_VERTS_MAX)

    def span(g):
        if fmt:
            return be32(loca + 4 * g), be32(loca + 4 * g + 4)
        return be16(loca + 2 * g) * 2, be16(loca + 2 * g + 2) * 2

    def ok(g, depth):
        if state[g] == 2:
            return True
        if state[g] == 1 or depth > 8:
            return False
        a, b = span(g)
        if a > b or b > glyf_l:
            return False
        if a == b:
            state[g] = 2
            return True
        p, n = glyf + a, b - a
        if n < 10:
            return False
        contours = struct.unpack(">h", d[p:p + 2])[0]
        if contours >= 0:
            at = 10 + 2 * contours
            if at + 2 > n:
                return False
            points = be16(p + at - 2) + 1 if contours else 0
            at += 2 + be16(p + at)
            xs = ys = k = 0
            while k < points:
                if at >= n:
                    return False
                fl = d[p + at]
                at += 1
                rep = 1
                if fl & 8:
                    if at >= n:
                        return False
                    rep += d[p + at]
                    at += 1
                xs += rep * (1 if fl & 2 else 0 if fl & 16 else 2)
                ys += rep * (1 if fl & 4 else 0 if fl & 32 else 2)
                k += rep
            if at + xs + ys > n:
                return False
            verts[g] = points + 2 * contours
            state[g] = 2
            return True
        state[g] = 1
        at = 10
        total = 0
        while True:
            if at + 4 > n:
                return False
            fl, c = be16(p + at), be16(p + at + 2)
            # as stb reads a component: its offsets only when they are x and y (flag 2)
            at += 4 + ((4 if fl & 1 else 2) if fl & 2 else 0)
            at += 2 if fl & 8 else 4 if fl & 0x40 else 8 if fl & 0x80 else 0
            if at > n or c >= ng or not ok(c, depth + 1):
                return False
            total += verts[c]
            if total > 65536:
                return False
            if not fl & 0x20:
                break
        verts[g] = total
        state[g] = 2
        return True
    return all(ok(g, 0) and verts[g] <= 65536 for g in range(ng))


def cmap_readable(d):
    """A table of tables with a cmap, and in it a Unicode subtable of format 4 or 12 that gives at least one
    character a glyph."""
    be16 = lambda at: struct.unpack(">H", d[at:at + 2])[0]   # noqa: E731
    be32 = lambda at: struct.unpack(">I", d[at:at + 4])[0]   # noqa: E731
    if len(d) < 12:
        return False
    ntab = be16(4)
    if 12 + ntab * 16 > len(d):
        return False
    cmap = None
    for i in range(ntab):
        e = 12 + 16 * i
        if d[e:e + 4] != b"cmap":
            continue
        off, ln = be32(e + 8), be32(e + 12)
        if off > len(d) or ln > len(d) - off:
            return False
        cmap = (off, ln)                         # (the last cmap, as the player takes it)
    if cmap is None or cmap[1] < 4:
        return False
    c, clen = cmap
    best = None
    for i in range(be16(c + 2)):
        if 4 + 8 * i + 8 > clen:
            break
        e = c + 4 + 8 * i
        plat, enc, off = be16(e), be16(e + 2), be32(e + 4)
        if off > clen - 2:
            continue
        fmt = be16(c + off)
        if not (plat == 0 or (plat == 3 and enc in (1, 10))) or fmt not in (4, 12):
            continue
        if best is None or fmt > best[0]:
            best = (fmt, c + off, clen - off)
    if best is None:
        return False
    fmt, t, avail = best
    ranges = []                                  # (lo, hi), merged as the player adds them

    def add(lo, hi):
        if ranges and ranges[-1][1] + 1 >= lo and ranges[-1][0] <= lo:
            ranges[-1] = (ranges[-1][0], max(hi, ranges[-1][1]))
            return True
        if len(ranges) >= 65536:                 # (COV_MAX: a table made to take memory)
            return False
        ranges.append((lo, hi))
        return True
    if fmt == 12:
        if avail < 16:
            return False
        n = be32(t + 12)
        if n > (avail - 16) // 12:
            return False
        for i in range(n):
            lo, hi, glyph = struct.unpack(">III", d[t + 16 + 12 * i:t + 28 + 12 * i])
            if lo > hi or hi > 0x10FFFF:
                continue
            if glyph == 0:
                if lo == hi:
                    continue
                lo += 1
            if not add(lo, hi):
                return False
        return bool(ranges)
    if avail < 14:
        return False
    ln = min(be16(t + 2), avail)
    segx2 = be16(t + 6) & ~1
    ends, starts = 14, 14 + segx2 + 2
    deltas = starts + segx2
    offs = deltas + segx2
    if offs + segx2 > ln:
        return False
    nxt = 0
    for s in range(0, segx2, 2):
        end, start, delta, ro = be16(t + ends + s), be16(t + starts + s), be16(t + deltas + s), be16(t + offs + s)
        if start > end or end < nxt:
            continue
        run = None
        cp = max(start, nxt)
        while cp <= end and cp != 0xFFFF:
            if not ro:
                g = (cp + delta) & 0xFFFF
            else:
                at = offs + s + ro + 2 * (cp - start)
                g = 0 if at + 2 > ln else be16(t + at)
                if g:
                    g = (g + delta) & 0xFFFF
            if g and run is None:
                run = cp
            if not g and run is not None:
                add(run, cp - 1)
                run = None
            cp += 1
        if run is not None:
            add(run, 0xFFFE if end == 0xFFFF else end)
        nxt = end + 1
    return bool(ranges)


def font_problem(path, name):
    """Why the player can't use a theme's font file (theme.c: theme_font_file), or None."""
    if not os.path.isfile(path):
        return "font file %s not found" % name
    size = os.path.getsize(path)
    if size == 0:
        return "font file %s is empty" % name
    if size > FONT_FILE_MAX:
        return "font file %s is %d KB, over 2 MB" % (name, (size + 1023) // 1024)
    try:
        with open(path, "rb") as f:
            d = f.read()
    except OSError:
        return "font file %s can't be read" % name
    if not font_readable(d):
        return "font file %s isn't a font the player can read (TrueType or OpenType)" % name
    return None


def icon_problem(path, name):
    """(why the player can't use a theme's icon file (theme.c: theme_icon_file), or None; its (w, h, alpha))."""
    if not os.path.isfile(path):
        return "icon %s not found" % name, None
    size = os.path.getsize(path)
    if size == 0:
        return "icon %s is empty" % name, None
    if size > ICON_FILE_MAX:
        return "icon %s is %d KB, over 64 KB" % (name, (size + 1023) // 1024), None
    info = png_info(path)
    return ("icon %s isn't a PNG" % name if info is None else None), info


def preview_problem(path, name):
    """Why the theme list can't show a theme's [theme] preview (theme.c: theme_preview_file), or None."""
    if not os.path.isfile(path):
        return "preview %s not found" % name
    size = os.path.getsize(path)
    if size == 0:
        return "preview %s is empty" % name
    if size > PREVIEW_FILE_MAX:
        return "preview %s is %d KB, over %d KB" % (name, (size + 1023) // 1024, PREVIEW_FILE_MAX // 1024)   # (rounded up, as theme.c)
    info = png_info(path)
    if info is None:
        return "preview %s isn't a PNG" % name
    if info[0] > PREVIEW_W or info[1] > PREVIEW_H:
        return "preview %s is %dx%d, over %dx%d (not shown)" % (name, info[0], info[1], PREVIEW_W, PREVIEW_H)
    return None


def png_info(path):
    """(w, h, alpha) from the start of a PNG file; None if it isn't one that can be read."""
    try:
        with open(path, "rb") as f:
            head = f.read(33)
            if len(head) < 33 or head[:8] != b"\x89PNG\r\n\x1a\n" or head[12:16] != b"IHDR":
                return None
            w, h = struct.unpack(">II", head[16:24])
            if not (0 < w < 100000 and 0 < h < 100000):
                return None
            alpha = head[25] in (4, 6)
            for _ in range(64):
                if alpha:
                    break
                c = f.read(8)
                if len(c) < 8 or c[4:] in (b"IDAT", b"IEND"):
                    break
                if c[4:] == b"tRNS":
                    alpha = True
                f.seek(struct.unpack(">I", c[:4])[0] + 4, 1)
            return w, h, alpha
    except OSError:
        return None


# ---------------------------------------------------------------- a layout (app/ui/layout.c)

class Element:
    def __init__(self, kind, name, line):
        self.kind, self.id, self.line = kind, name, line
        self.x = self.y = self.w = self.h = self.right = self.bottom = None
        self.when = []
        self.opacity = 100
        self.color = self.bg = self.border_color = self.marker_color = None      # a role's name, or an int
        self.radius = 0
        self.border = 0
        self.text = None
        self.font = "body"                                                     # a role's name, or px as an int
        self.align, self.valign, self.overflow, self.wrap = "left", "top", "dots", False
        self.pad = 0
        self.letter_space = self.line_space = 0   # px added between a text's letters, and between its lines
        self.lines = 0
        self.h_font = None
        self.between = None                    # the two elements, once every element is read
        self.ref_between = None                # ...their names until then
        self.gives_way = None
        self.ref_gives = None
        self.below, self.ref_below, self.below_gap = None, None, 0      # placed under a text (before it in the file)
        self.right_of, self.ref_right, self.right_of_gap = None, None, 6   # a picture after a text, centred on it
        self.level_with, self.ref_level = None, None                   # a picture level with a text's first line
        self.face = "main"                                             # or "extra": the theme's [font] extra
        self.frames, self.fps, self.columns = 0, 0, 0                  # an image that is a strip of frames (a grid), played at fps
        self.steps = 0                     # ...turning and following at once: frames across, steps down (0: not)
        self.follow = None                                             # ...or its frame chosen by a value ("source = position")
        self.upper = False                                             # a text in capitals ("case = upper")
        self.ends_before = self.ref_ends = None
        self.left_of = self.ref_left = None
        self.space = 8
        self.file = None
        self.shadow, self.pause = "theme", True
        self.hide = set()                                              # an [icons] row's "hide = play, wifi": left out
        self.source, self.style, self.segments, self.gap, self.marker = "position", "theme", 24, 2, True
        self.states = []                       # (prop, flag, negated, value)
        self.said = False                      # its text or picture was given, and refused: not also "missing"
        self.said_font = False                 # its font or face was given (a bar's: only in characters)
        self.chars = None                      # a bar in characters (style = text): its two characters ("#." if None)
        self.bg_to = self.color_to = None      # a fill that runs from bg to bg_to (a bar's done part: color to color_to)
        self.gradient = "vertical"             # ...top to bottom, or "horizontal": left to right
        self.said_bg = self.said_grad = False  # its bg was given (bg_to runs from it), and gradient
        self.bar_image = self.bar_bg = None    # a bar of pictures: its part done (cut where it has got to), its track
        self.direction = "right"               # the way a bar fills: towards its right end, left, up or down
        self.blur, self.dim = 5, 30            # a backdrop: the cover blurred (1 to 10) and darkened (0 to 90 %)
        self.peak = False                      # a meter's, or a level bar's: a cell held at the top a moment
        if kind == "text":
            self.color = "text"
        elif kind == "cover":
            self.w = self.h = 136
            self.bg, self.color = "surface", "text_muted"   # (the square and its icon with no picture)
            self.radius = "theme"
            self.shadow_color, self.shadow_offset = 0x0B0918, 4   # (its hard shadow)
        elif kind == "progress":
            self.color, self.bg, self.marker_color = "signal", "surface", "text"
            self.radius = 3
        elif kind == "icons":
            self.w, self.h, self.gap, self.space = ICONS_W, 20, 6, 6
            self.color, self.marker_color = "text", "mode"   # (the others' ink, and what plays')
        elif kind == "dial":                   # a dot of the text's colour, a knob's travel: 7 o'clock to 5
            self.color = "text"
            self.frm, self.to, self.hand, self.dot, self.inner = -135, 135, "dot", 5, 0
        elif kind == "meter":                  # ten solid bars of the text's colour, 2 px apart
            self.color, self.marker_color = "text", "signal"
            self.bars, self.gap, self.segments, self.peak = 10, 2, 0, False

    def has_font(self):                       # a text, or a bar written in characters
        return self.kind == "text" or (self.kind == "progress" and self.style == "text")

    def what(self):
        return "[%s %s]" % (self.kind, self.id)


class Layout:
    def __init__(self, file):
        self.file = file
        self.screen, self.W, self.H = SCREENS[file]
        if file not in ("header.layout", "footer.layout"):
            self.H = area_h()                  # (what the header in use leaves of the screen)
        self.format = 0
        self.bg = None if file == "header.layout" else "bg"      # (the header: none of its own)
        self.footer_h = FOOTER_H if file == "footer.layout" else 0   # [screen] height (the footer's)
        self.header = Header()                # [screen] height, place and show (the header's)
        self.is_list = file in LISTS
        # a list's: its rows, and what its own parts and the selection look like
        self.rows, self.gap, self.margin, self.margin_r, self.top = 5, 4, 6, 6, 0   # (margin: the left one)
        self.bottom = 0                       # [list] bottom: px left under the last row (the footer's room)
        self.font, self.value_font = "body", "value"
        self.face = "main"                    # [list] face: the sizes in px in the theme's font, or its [font] extra
        self.color, self.value_color, self.icon_color, self.mark_color = "text", "text_muted", "text_muted", "signal"
        # the artist after an album's or a song's name: the theme's artist unless said, or value_color when that is said
        self.artist_color, self.value_said, self.artist_said = "artist", False, False
        self.selected_color = "select_fg"
        self.sel_style, self.sel_bg, self.sel_radius, self.sel_image = "theme", "select_bg", "theme", None
        self.sel_slice, self.sel_line, self.sel_edge, self.sel_edge_w, self.sel_edge_color = 0, 2, "none", 3, "signal"
        self.sel_bold, self.sel_indent, self.sel_size = False, 0, 0
        self.mark_image = self.mark_paused = None
        self.mark_edge, self.mark_edge_w = "none", 3
        self.text_left = None                # [list] text_left: px from a row's left edge to its words (None: 10, or 24 with the cursor)
        self.plain_left = None               # [list] plain_left: ...in a row with nothing before its words (None: as text_left)
        self.text_right, self.tile_icon, self.tile_top = 0, None, 0   # px kept free at a row's right; Home's tiles' largest icon, their top
        self.tile_pad, self.tile_wrap, self.tile_line_space = TILE_PAD, False, 0   # ...their words' side room, on two lines, between lines
        # [scrollbar]: the bar at the right of a list longer than the screen
        self.sb_color, self.sb_opacity, self.sb_w, self.sb_right, self.sb_radius, self.sb_hide = "text_muted", 60, 3, 1, 2, False
        # ...or across the list's area (direction = horizontal): its track's left, top, length; its thumb's length (0: as
        # much of the list as shows); the keys said (right; x, y, length or thumb)
        self.sb_across, self.sb_x, self.sb_y, self.sb_len, self.sb_thumb = False, 6, 0, None, 0
        self.sb_said_right, self.sb_said_across = False, False
        self.image = None
        self.bg_to, self.gradient = None, "vertical"           # [screen] bg_to: it runs from bg to this; which way
        self.sel_bg_to, self.sel_gradient = None, "vertical"   # [selection]'s
        self.el = []
        self.list_states = []                 # [list] key.state lines: (key, state, negated, colour)
        self.detail = "right"                 # [list] detail: what follows a row's name, after it or under it
        self.no_header = False                # [screen] header = hide (Now Playing's): its area is the whole screen
        self.own_volume = False               # [screen] volume = layout (Now Playing's): no volume pop-up over it
        self.tiles = 0                        # [list] tiles: Home's alone, a grid this many across (0: rows)
        self.cover = None                     # [list] cover: px of the covers in rows (None: not said, COVER)
        self.no_covers = False                # [list] cover = no: none in rows
        self.cover_radius = None              # [list] cover_radius: their corners, px (pill: a disc); None: the theme's
        self.no_icons = False                 # [list] icons = no: no icons before the names
        self.no_mark = False                  # [list] mark = no: no dot or bars on what is playing
        self.number = False                   # [list] number = yes: each row's number before it
        self.icon_images = {}                 # [icon_images]: an icon's name -> a picture of the theme's in its place
        self.icon_tint = False                # ...tint = yes: coloured as the icons are
        self.icon_unknown = []                # ...names that aren't icons (warned of)
        self.pane = None                      # [pane] (Home's): a Pane, its picture beside the rows
        self.grid_no_name = False             # [list] tile_name = no (albums.layout's grid): the covers alone

    def cell(self):
        """The area its elements are placed in: the screen's, or for a list one row's cell (a tiled Home's: a tile)."""
        if self.tiles:
            return self.tile()
        return (self.W, (self.H - self.top - self.bottom) // self.rows) if self.is_list else (self.W, self.H)

    def tile(self):
        """A tiled Home's tile: as wide as the room between the margins and gaps allows its columns, as high as a
        tile row's pitch less the gap."""
        cols, rows = self.tiles or 1, self.rows or 1
        return ((SCREEN_W - self.margin - self.margin_r - (cols - 1) * self.gap) // cols,
                (self.H - self.top - self.bottom) // rows - self.gap)   # (a list's H: the area beside the header)

    def pictures(self):
        """Every picture it names, in the file's order (one may be there twice)."""
        out = [self.image] if self.image else []
        if self.sel_image:
            out.append(self.sel_image)
        for name in (self.mark_image, self.mark_paused):
            if name:
                out.append(name)
        out += [self.icon_images[k] for k in ICON_IMAGES if k in self.icon_images]
        for e in self.el:
            out += [name for name in (e.file, e.bar_image, e.bar_bg) if name]
            out += [v for prop, _, _, v in e.states if prop == "file"]
        return out

    def pane_font(self):
        """[pane]'s name's size, when it has one in px (else None)."""
        p = self.pane
        return p.font if p and p.name and isinstance(p.font, int) else None

    def font_sizes(self):
        out = []
        # (a list's selected name too: [selection] size takes a font of its own; and [pane]'s name)
        for f in [self.pane_font(), self.sel_size or None, self.font, self.value_font] + [e.font for e in self.el if e.has_font()]:
            if isinstance(f, int) and f not in out:
                out.append(f)
        return out

    def font_keys(self, theme):
        """The fonts the player makes for its own sizes (layout.c: layout_font_keys): (face, px) each once, a face the
        theme has no file for being its main font (face = extra without [font] extra; bold in a font of one weight)."""
        def made(face):
            if face == "extra" and not theme["font_file_extra"]:
                return "main"
            if face == "bold" and (not theme["font_file_title"] if theme["font_file"] else theme["font"] in ("vt323",) + PIXEL_FAMILIES):
                return "main"
            return face
        sel = self.sel_size or (self.font if self.sel_bold and isinstance(self.font, int) else None)
        out = []
        for face, f in ([(self.face, self.pane_font()), ("bold" if self.sel_bold else self.face, sel), (self.face, self.font),
                         (self.face, self.value_font)] +
                        [(e.face, e.font) for e in self.el if e.has_font()]):
            if isinstance(f, int) and f and (made(face), f) not in out:
                out.append((made(face), f))
        return out


class Pane:
    """[pane] (home.layout's): a picture beside Home's rows, in a box of its own (layout.h: layout_t's pane)."""
    def __init__(self, line):
        self.line = line                      # [pane]'s line (its place not said: the mistake is said there)
        self.x = self.y = self.w = self.h = None
        self.show = "playing"                 # the cover of what plays, else the selected item's icon; or "selected"
        self.size = None                      # the picture's px (None: as large as it holds)
        self.border, self.radius = 0, 0
        self.bg, self.border_color = None, "surface"
        self.name, self.font, self.color = False, "body", "text"

    def size_px(self, name_h=0):
        """Its picture, px: size, or as large as it holds less name_h (layout.c: layout_pane_size)."""
        inset = PANE_INSET + self.border
        s = min(self.w - 2 * inset, self.h - 2 * inset - name_h, PANE_SIZE_MAX)
        return self.size if self.size and self.size < s else s


def pane_bar_span(l, x, w):
    """A bar selection beside Home's pane, not under it: (x, w) of the screen's width (ui_pane.c)."""
    p = l.pane
    if not p:
        return x, w
    if p.x >= SCREEN_W - l.margin_r:
        return x, p.x - x
    if p.x + p.w <= l.margin:
        return p.x + p.w, w - (p.x + p.w - x)
    return x, w


def uncommented(line):
    """A layout's line without its comment: from a ";" at its start or after a space (so "a;b" in a text stays)."""
    for i, ch in enumerate(line):
        if ch == ";" and (i == 0 or line[i - 1] in SPACE):
            return line[:i]
    return line


def key_value(t):
    """A layout's "key = value" line, stripped, as (key, value): a value in quotes, "  so  ", keeps its spaces."""
    k, v = (p.strip(SPACE) for p in t.split("=", 1))
    if len(v) >= 2 and v[0] == '"' and v[-1] == '"':
        v = v[1:-1]
    return k, v


class _Reader:
    def __init__(self, layout):
        self.l = layout
        self.errors = []
        self.line = 0
        self.pool = 1
        self.where = WHERE[layout.file]
        self.rows_line = 0                     # [list] rows: its line (0: not said), checked with tiles at the end
        self.face_line = 0                     # [list] face = extra: its line, checked with the fonts at the end
        self.screen_bg = False                 # [screen] bg was said (bg = none: not)
        self.screen_to_line = self.screen_grad = 0   # ...bg_to's line and gradient's (0: not said)
        self.sel_bg, self.sel_to_line, self.sel_grad = False, 0, 0   # ...[selection]'s
        self.hdr_h_line = self.hdr_place_line = 0   # the header's [screen] height and place: their lines (mistakes with show = no)

    def fail(self, msg):
        self.errors.append(("line %d: " % self.line if self.line else "") + msg)

    def pool_add(self, s):
        """A text kept: None (and a reason) once the layout's texts are too long together."""
        n = len(s) + 1
        if self.pool + n > POOL:
            self.fail("the layout's texts are too long together")
            return None
        self.pool += n
        return s

    def number(self, what, v, lo, hi):
        n = c_int(v)
        if n is None or n < lo or n > hi:
            self.fail("%s = %s: a whole number from %d to %d" % (what, v, lo, hi))
            return None
        return n

    def color(self, what, v):
        if v in ART and self.l.file not in ("nowplaying.layout", "header.layout"):
            self.fail("%s = %s: the cover's colours are for Now Playing and the header" % (what, v))
            return None
        if v in COLORS:
            return v
        rgb = parse_hex(v)
        if rgb is None:
            self.fail("%s = %s: one of the theme's colours (%s) or #RRGGBB" % (what, v, ", ".join(COLORS)))
        return rgb

    def font(self, what, v):
        """A text size: one of the theme's (its name), or px of its font (an int). None, and a reason, if neither."""
        if v in FONTS:
            return v
        px = c_int(v)
        if px is None or px < 8 or px > 120:
            self.fail("%s = %s: one of the theme's text sizes (%s) or a size in px from 8 to 120" % (what, v, ", ".join(FONTS)))
            return None
        return px

    def yes_no(self, what, v):
        if v not in ("no", "yes"):
            self.fail("%s = %s: yes or no" % (what, v))
            return None
        return v == "yes"

    def edge(self, what, v, obj, attr):
        """left, right or none: a line at a row's edge"""
        if v in ("none", "left", "right"):
            setattr(obj, attr, v)
        else:
            self.fail("%s = %s: left, right or none" % (what, v))

    def cond(self, v):
        v = v.strip(SPACE)
        neg = v.startswith("!")
        if neg:
            v = v[1:].strip(SPACE)
        where = FLAG_WHERE.get(v)
        if where is None:
            self.fail('"%s" is not a state (the states: %s)' % (v, ", ".join(n for n, _ in FLAGS)))
            return None
        if where not in self.where:
            self.fail('the state "%s" isn\'t known on this screen (%s)' % (v, self.l.screen))
            return None
        return v, neg

    def text_ok(self, what, v):
        i = 0
        while i < len(v):
            if v[i] != "{":
                i += 1
                continue
            if v[i + 1:i + 2] == "{":
                i += 2
                continue
            end = v.find("}", i)
            if end < 0 or end - i - 1 >= 32 or end == i + 1:
                self.fail('%s = %s: a "{" opens a call, as {title} (write {{ for a brace itself)' % (what, v))
                return False
            name = v[i + 1:end]
            where = CALL_WHERE.get(name)
            if where is None:
                self.fail("{%s} is not a call (the calls: %s)" % (name, ", ".join(n for n, _ in CALLS)))
                return False
            if where not in self.where:
                self.fail("{%s} isn't known on this screen (%s)" % (name, self.l.screen))
                return False
            i = end + 1
        return True

    def picture_ok(self, what, v):
        where = path_check(v) if v else OUTSIDE
        if where == OUTSIDE:
            self.fail("%s = %s: a file inside the theme's folder" % (what, v))
            return False
        if where == SEPARATOR:                     # ("img\wood.png", "C:a.png": the same nowhere else)
            self.fail("%s = %s: %s" % (what, v, SEPARATOR_SAY))
            return False
        if len(v) < 5 or v[-4:].lower() != ".png":
            self.fail("%s = %s: a PNG picture (.png)" % (what, v))
            return False
        if len(v) > PICTURE_NAME_MAX:              # (the file is read as latin-1: a character a byte)
            self.fail("%s: a picture's name of %d characters at most" % (what, PICTURE_NAME_MAX))
            return False
        return True

    def pick(self, what, v, options):
        if v not in options:
            self.fail("%s = %s: %s" % (what, v, ", ".join(options)))
            return None
        return v

    def elem_key(self, e, key, what, v):
        if key == "bg":
            e.said_bg = True
        elif key == "gradient":
            e.said_grad = True
        if key in ELEM_NUMBERS:
            attr, lo, hi = ELEM_NUMBERS[key]
            n = self.number(what, v, lo, hi)
            if n is not None:
                setattr(e, attr, n)
        elif key in ELEM_COLOURS:
            c = self.color(what, v)
            if c is not None:
                setattr(e, ELEM_COLOURS[key], c)
        elif key == "marker" and v == "square":    # (a progress bar's seek marker: a square as thick as the bar)
            e.marker = "square"
        elif key in ELEM_YES_NO:
            b = self.yes_no(what, v) if key != "marker" or v in ("yes", "no") else self.fail("%s = %s: yes, no or square" % (what, v))
            if b is not None:
                setattr(e, key, b)
        elif key in ELEM_CHOICES:
            setattr(e, key, self.pick(what, v, ELEM_CHOICES[key]) or getattr(e, key))
        elif key == "h":
            if e.kind == "text" and v in FONTS:
                e.h_font, e.h = v, None
            else:
                n = self.number(what, v, 1, SCREEN_H)
                if n is not None:
                    e.h, e.h_font = n, None
        elif key == "size":
            n = self.number(what, v, 8 if e.kind == "dial" else 34, SCREEN_H)
            if n is not None:
                e.w = e.h = n
        elif key == "when":
            e.when = []
            for tok in (t for t in v.split(",") if t):
                if len(e.when) == MAX_WHEN:
                    self.fail("%s: at most %d states" % (what, MAX_WHEN))
                    break
                c = self.cond(tok)
                if c:
                    e.when.append(c)
        elif key == "radius":
            if v in ("theme", "pill"):
                e.radius = v
            else:
                n = self.number(what, v, 0, 120)
                if n is not None:
                    e.radius = n
        elif key == "text":
            if self.text_ok(what, v):
                e.text = self.pool_add(v)
            else:
                e.said = True
        elif key == "font":
            e.said_font = True
            f = self.font(what, v)
            if f is not None:
                e.font = f
        elif key == "face":
            e.said_font = True
            if v in ("main", "extra"):
                e.face = v
            else:
                self.fail("%s = %s: main or extra" % (what, v))
        elif key == "between":
            if "," not in v:
                self.fail("%s = %s: two texts' names, as: between = album, next" % (what, v))
            else:
                a, b = v.split(",", 1)
                a, b = self.pool_add(a.strip(SPACE)), self.pool_add(b.strip(SPACE))
                e.ref_between = (a, b) if a is not None else None
        elif key == "below":                          # "below = title" or "below = title, 4"
            name, gap = (v.split(",", 1) + [None])[:2]
            if gap is not None:
                n = self.number(what, gap.strip(SPACE), 0, 40)
                if n is None:
                    return
                e.below_gap = n
            e.ref_below = self.pool_add(name.strip(SPACE))
        elif key == "right_of":                       # "right_of = format" or "right_of = format, 10"
            name, gap = (v.split(",", 1) + [None])[:2]
            if gap is not None:
                n = self.number(what, gap.strip(SPACE), 0, 40)
                if n is None:
                    return
                e.right_of_gap = n
            e.ref_right = self.pool_add(name.strip(SPACE))
        elif key in ELEM_NAMES:                       # another element's name, found once all are read (finish)
            setattr(e, ELEM_NAMES[key], self.pool_add(v))
        elif key in ("file", "knob"):
            if self.picture_ok(what, v):
                e.file = self.pool_add(v)
            else:
                e.said = True
        elif key in ("image", "bg_image"):             # a bar of pictures
            if self.picture_ok(what, v):
                setattr(e, "bar_image" if key == "image" else "bar_bg", self.pool_add(v))
        elif key == "pause_image":                     # (a cover's file: its pause sign)
            if self.picture_ok(what, v):
                e.file = self.pool_add(v)
        elif key == "hide":                            # the icons the row leaves out
            for t in (t for t in v.split(",") if t):   # (as strtok: nothing between two commas is no name)
                t = t.strip(SPACE)
                if t not in ICONS_HIDE:
                    self.fail("%s = %s: %s" % (what, t, ", ".join(ICONS_HIDE)))
                    break
                e.hide.add(t)
        elif key == "source":
            if e.kind == "image":
                e.follow = self.pick(what, v, SOURCES) or e.follow
            else:
                e.source = self.pick(what, v, SOURCES) or e.source
        elif key == "case":
            c = self.pick(what, v, ["normal", "upper"])
            if c:
                e.upper = c == "upper"
        elif key == "chars":                   # two characters: the part done and the rest
            if code_points(v) != 2 or "{" in v or "}" in v:
                self.fail("%s = %s: two characters, the part done and the rest, as #." % (what, v))
            else:
                e.chars = self.pool_add(v)

    def elem_state(self, e, key, flag, what, v):
        if key not in STATE_KEYS:
            self.fail("%s: a state can change color, bg, border_color, opacity, text, file, x, y, right and bottom, not %s" % (what, key))
            return
        if e.kind == "cover" and key in ("color", "bg"):
            self.fail("%s: a state can change the cover's opacity, border_color and place, not its %s" % (what, key))
            return
        if len(e.states) == MAX_STATES:
            self.fail("%s: at most %d lines like this for an element" % (what, MAX_STATES))
            return
        bad = len(self.errors)
        c = self.cond(flag)
        value = None
        if key in ("color", "bg", "border_color"):
            value = self.color(what, v)
        elif key == "text":
            value = self.pool_add(v) if self.text_ok(what, v) else None
        elif key == "file":
            value = self.pool_add(v) if self.picture_ok(what, v) else None
        else:                                          # (x, y, right, bottom and opacity: as the element's own)
            value = self.number(what, v, *ELEM_NUMBERS[key][1:])
        if bad == len(self.errors):
            e.states.append((key, c[0], c[1], value))

    def find(self, name):
        for e in self.l.el:
            if e.id == name:
                return e
        return None

    def finish(self):
        """What only shows once every element is read: the elements each names, and what each needs."""
        for i, e in enumerate(self.l.el):
            what = e.what()
            self.line = e.line
            for key, flag, neg, value in e.states:      # a place in a state: moved from its own
                if key in ("x", "y", "right", "bottom") and getattr(e, key) is None:
                    self.fail("%s: %s.%s%s moves it from its own %s: give it %s" % (what, key, "!" if neg else "", flag, key, key))
            self.names(e, i, what)
            if e.kind == "backdrop":           # the whole area unless it says less: x (or 0) to right (or the edge) ...
                if e.x is None and e.right is None:
                    e.x = 0
                if e.w is None and (e.x is None or e.right is None):
                    if e.x is None:
                        e.x = 0
                    else:
                        e.right = 0
                if e.y is None and e.bottom is None:
                    e.y = 0
                if e.h is None and (e.y is None or e.bottom is None):
                    if e.y is None:
                        e.y = 0
                    else:
                        e.bottom = 0
            self.place_said(e, what)
            if e.bg_to is not None and not e.said_bg:
                self.fail("%s: bg_to is where its bg runs to: give it bg too" % what)
            if e.said_grad and e.bg_to is None and e.color_to is None:
                self.fail("%s: gradient is for a fill that runs from one colour to another (bg_to%s)" %
                          (what, ", color_to" if e.kind == "progress" else ""))
            # the music's level: measured for Now Playing alone (while it shows one)
            src = e.follow if e.kind == "image" else e.source if e.kind in ("progress", "dial") else None
            if src in SOURCES[3:] and self.l.file != "nowplaying.layout":
                self.fail("%s: source = %s is Now Playing's alone (the music's level is measured there)" % (what, src))
            has_w = e.w is not None or (e.x is not None and e.right is not None) or e.ends_before is not None
            has_h = e.h is not None or (e.y is not None and e.bottom is not None)
            getattr(self, "finish_" + e.kind)(e, i, what, has_w, has_h)
        self.line = 0

    def names(self, e, i, what):
        """The elements e (the i-th) names: between, below, gives_way_to, ends_before, left_of."""
        if e.ref_between is not None:
            a, b = self.find(e.ref_between[0]), self.find(e.ref_between[1] or "")
            if not a or not b or a is e or b is e or a.kind != "text" or b.kind != "text":
                self.fail("%s between: the names of two other texts of this layout" % what)
            elif e.y is not None or e.bottom is not None:
                self.fail("%s: between places it; leave y and bottom out" % what)
            elif e.h is None:
                self.fail("%s: between needs its height (h, in px)" % what)
            elif (a.ref_between is not None or b.ref_between is not None or a.ref_below is not None
                  or b.ref_below is not None):        # (one below this one: the player went round for ever)
                self.fail("%s between: two texts that have a place of their own (y or bottom), not between or below others" % what)
            else:
                e.between = (a, b)
        if e.ref_below is not None:
            a = self.find(e.ref_below)
            if not a or self.l.el.index(a) >= i or a.kind not in ("text", "box", "image"):
                self.fail("%s below: the name of a text, box or picture before it in this layout" % what)
            elif e.y is not None or e.bottom is not None or e.ref_between is not None:
                self.fail("%s: below places it; leave y, bottom and between out" % what)
            else:
                e.below = a
        if e.ref_right is not None:
            a = self.find(e.ref_right)
            if not a or self.l.el.index(a) >= i or a.kind != "text":
                self.fail("%s right_of: the name of a text before it in this layout" % what)
            elif e.x is not None or e.right is not None or e.y is not None or e.bottom is not None or e.ref_below is not None:
                self.fail("%s: right_of places it, across and down; leave x, right, y, bottom and below out" % what)
            else:
                e.right_of = a
        if e.ref_level is not None:
            a = self.find(e.ref_level)
            if not a or self.l.el.index(a) >= i or a.kind != "text":
                self.fail("%s level_with: the name of a text before it in this layout" % what)
            elif e.y is not None or e.bottom is not None or e.ref_below is not None or e.ref_right is not None:
                self.fail("%s: level_with places it down the screen; leave y, bottom, below and right_of out" % what)
            else:
                e.level_with = a
        if e.ref_gives is not None:
            a = self.find(e.ref_gives)
            if not a or a is e or a.kind != "text":
                self.fail("%s gives_way_to: the name of another text of this layout" % what)
            else:
                e.gives_way = a
        if e.ref_ends is not None:
            a = self.find(e.ref_ends)
            if not a or a is e or a.kind not in ("text", "icons"):
                self.fail("%s ends_before: the name of another text of this layout, or of its icons" % what)
            elif e.x is None or e.w is not None or e.right is not None:
                self.fail("%s: ends_before gives its width, from x; leave w and right out" % what)
            else:
                e.ends_before = a
        if e.ref_left is not None:
            a = self.find(e.ref_left)
            if not a or a.kind != "text":
                self.fail("%s left_of: the name of a text of this layout" % what)
            elif e.x is not None or e.right is not None:
                self.fail("%s: left_of places it; leave x and right out" % what)
            else:
                e.left_of = a

    def place_said(self, e, what):
        """Where e is, said: across and down the screen, and with both its ends given, room between them."""
        W, H = self.l.cell()
        if e.x is not None and e.right is not None and e.w is None and W - e.x - e.right < 1:
            self.fail("%s: x %d and right %d leave it no width (the area is %d px wide)" % (what, e.x, e.right, W))
        if e.y is not None and e.bottom is not None and e.h is None and H - e.y - e.bottom < 1:
            self.fail("%s: y %d and bottom %d leave it no height (the area is %d px high)" % (what, e.y, e.bottom, H))
        if e.x is None and e.right is None and e.ref_left is None and e.ref_right is None:
            self.fail("%s: where it is across the screen (x, or right)" % what)
        if e.y is None and e.bottom is None and e.ref_between is None and e.ref_below is None and e.ref_right is None \
                and e.ref_level is None:
            self.fail("%s: where it is down the screen (y, or bottom)" % what)
        if e.border and e.border_color is None:
            e.border_color = "text_muted"

    # What each kind of element needs (e is the layout's i-th; has_w, has_h: whether its width and height are known)
    def finish_box(self, e, i, what, has_w, has_h):
        if not has_w or not has_h:
            self.fail("%s: a box needs its size (w and h)" % what)
        if e.bg is None and not e.border:
            self.fail("%s: a box needs a colour (bg) or a border" % what)

    def finish_text(self, e, i, what, has_w, has_h):
        if e.text is None and not e.said:
            self.fail("%s: what it says (text = ...)" % what)
        if e.face == "extra" and not isinstance(e.font, int):
            self.fail("%s: face = extra needs its size in px (font = 40)" % what)
        if e.lines and (e.h is not None or e.h_font or e.between or (e.y is not None and e.bottom is not None)):
            self.fail("%s: lines works out its height, from y down (or from bottom up); leave h and between out, "
                      "and give y or bottom, not both" % what)
        elif e.lines and not has_w:
            self.fail("%s: a text of several lines needs its width (w)" % what)
        elif e.lines:
            e.wrap = True
        if e.wrap and not has_h and not e.lines:
            self.fail("%s: a wrapped text needs how tall it is (lines, or h in px)" % what)
        if e.wrap and not e.lines and not has_w:
            self.fail("%s: a wrapped text needs its width (w)" % what)
        if e.wrap and e.h_font:
            self.fail("%s: h as a text size is for one line; a wrapped text needs h in px" % what)
        if e.overflow == "scroll" and not has_w:
            self.fail("%s: a scrolling text needs its width (w)" % what)
        if e.overflow == "scroll" and e.wrap:
            self.fail("%s: a text scrolls or wraps, not both" % what)

    def finish_image(self, e, i, what, has_w, has_h):
        if not e.file and not e.said:
            self.fail("%s: its picture (file = name.png)" % what)
        if e.fps and not e.frames:
            self.fail("%s: fps is for a strip of frames (frames = 2 to 32)" % what)
        if e.follow and not e.frames:
            self.fail("%s: source is for a strip of frames (frames = 2 to 32)" % what)
        elif e.follow and e.fps and not e.steps:
            self.fail("%s: a strip moves by fps or follows its source; both at once take steps (its rows, down)" % what)
        if e.steps and not (e.frames and e.fps and e.follow):
            self.fail("%s: steps is for a strip that turns and follows a value at once: frames, fps and source with it" % what)
        elif e.steps and e.columns:
            self.fail("%s: a strip with steps has its frames across and its steps down: leave columns out" % what)
        if e.frames and not e.fps and not e.follow:
            e.fps = 4
        if e.columns and not e.frames:
            self.fail("%s: columns is for a strip of frames (frames = 2 to 32)" % what)
        elif e.columns > e.frames:
            self.fail("%s: columns %d, more than its %d frames" % (what, e.columns, e.frames))
        if e.frames and not e.columns:
            e.columns = e.frames

    def finish_cover(self, e, i, what, has_w, has_h):
        for other in self.l.el[:i]:
            if other.kind == "cover":
                self.fail("%s: a layout has one cover ([cover %s] is it)" % (what, other.id))
                break

    def finish_backdrop(self, e, i, what, has_w, has_h):
        for other in self.l.el[:i]:
            if other.kind == "backdrop":
                self.fail("%s: a layout has one backdrop ([backdrop %s] is it)" % (what, other.id))
                break

    def finish_progress(self, e, i, what, has_w, has_h):
        if e.style == "text":                  # written in characters: as wide as w, a line of its font high
            if not has_w:
                self.fail("%s: a bar in characters needs its width (w)" % what)
            if e.face == "extra" and not isinstance(e.font, int):
                self.fail("%s: face = extra needs its size in px (font = 40)" % what)
            if e.bg_to is not None or e.color_to is not None or e.said_grad:
                self.fail("%s: a bar in characters is in its two colours: color_to, bg_to and gradient are a drawn bar's" % what)
            if e.direction != "right":
                self.fail("%s: a bar in characters fills towards the right (direction = right)" % what)
        else:
            # (a bar of pictures: the pictures' size, checked with them, unless w and h say it)
            if (not has_w or not has_h) and not e.bar_image and not e.bar_bg:
                self.fail("%s: a progress bar needs its size (w and h)" % what)
            if e.chars is not None or e.said_font:
                self.fail("%s: chars, font and face are for a bar in characters (style = text)" % what)
        if (e.bar_image or e.bar_bg) and e.style in ("segments", "text"):
            self.fail("%s: a bar of pictures (image, bg_image) is cut where it has got to: style = %s has none" % (what, e.style))
        if e.bar_image and e.color_to is not None:
            self.fail("%s: color_to is for a part done in colours: image draws it" % what)
        if e.bar_bg and e.bg_to is not None:
            self.fail("%s: bg_to is for a track in colours: bg_image draws it" % what)
        if e.peak and e.source not in ("level", "level_left", "level_right"):
            self.fail("%s: peak is for a bar of the music's level (source = level, level_left or level_right)" % what)
        elif e.peak and e.style == "text":
            self.fail("%s: peak is for a drawn bar: a bar in characters has none" % what)
        elif e.peak and (e.bar_image or e.bar_bg):
            self.fail("%s: peak is for a bar in colours: a bar of pictures has none" % what)
        if self.l.file == "header.layout" and e.source == "position":
            self.fail("%s: in the header a bar shows the battery or the volume (source = battery or volume)" % what)
        if sum(o.kind == "progress" for o in self.l.el[:i + 1]) == MAX_BARS + 1:
            self.fail("%s: at most %d progress bars in a layout" % (what, MAX_BARS))

    def finish_dial(self, e, i, what, has_w, has_h):
        if e.w is None:
            self.fail("%s: a dial needs its size (size)" % what)
        elif e.dot * 2 > e.w:
            self.fail("%s: a dot of %d px in a dial of %d" % (what, e.dot, e.w))
        elif e.hand == "needle" and e.inner * 2 >= e.w:
            self.fail("%s: a needle from %d px out, in a dial of %d" % (what, e.inner, e.w))
        if e.frm == e.to:
            self.fail("%s: from and to are the same angle" % what)
        elif abs(e.to - e.frm) > 360:
            self.fail("%s: from %d to %d is more than a turn" % (what, e.frm, e.to))
        if self.l.file == "header.layout" and e.source == "position":
            self.fail("%s: in the header a dial shows the battery or the volume (source = battery or volume)" % what)

    def finish_meter(self, e, i, what, has_w, has_h):
        # (its size: w and h, or what x and right, y and bottom leave between them)
        cw, ch = self.l.cell()
        mw = e.w if e.w is not None else cw - (e.x or 0) - (e.right or 0)
        mh = e.h if e.h is not None else ch - (e.y or 0) - (e.bottom or 0)
        if not has_w or not has_h:
            self.fail("%s: a meter needs its size (w and h)" % what)
        elif e.bars + (e.bars - 1) * e.gap > mw:
            self.fail("%s: %d bars %d px apart need %d px across; it is %d" % (what, e.bars, e.gap, e.bars + (e.bars - 1) * e.gap, mw))
        elif e.segments and e.segments * 2 - 1 > mh:
            self.fail("%s: %d segments need %d px down; it is %d" % (what, e.segments, e.segments * 2 - 1, mh))
        if sum(o.kind == "meter" for o in self.l.el[:i + 1]) == MAX_METERS + 1:
            self.fail("%s: at most %d meters in a layout" % (what, MAX_METERS))

    def finish_icons(self, e, i, what, has_w, has_h):
        if self.l.file == "nowplaying.layout" and not self.l.no_header:
            self.fail("%s: the status icons are the header's; on Now Playing they need [screen] header = hide" % what)
        for other in self.l.el[:i]:
            if other.kind == "icons":
                self.fail("%s: a header has one row of icons ([icons %s] is it)" % (what, other.id))
                break

    def fills(self):
        """The screen's and the selection's fills that run from one colour to another: from a bg said, and a selection's
        only where it fills (each said at its line)."""
        l = self.l
        self.line = self.screen_to_line
        if self.line and l.bg_to is not None and not self.screen_bg:
            self.fail("[screen] bg_to is where its bg runs to: give it bg too")
        self.line = self.screen_grad
        if self.line and l.bg_to is None:
            self.fail("[screen] gradient is for a bg that runs to bg_to")
        self.line = self.sel_to_line
        if self.line and l.sel_bg_to is not None:
            if not self.sel_bg:
                self.fail("[selection] bg_to is where its bg runs to: give it bg too")
            elif l.sel_style in ("outline", "underline", "lines", "none"):
                self.fail("[selection] bg_to: style = %s has no fill (a gradient is for theme, pill and bar)" % l.sel_style)
        self.line = self.sel_grad
        if self.line and l.sel_bg_to is None:
            self.fail("[selection] gradient is for a bg that runs to bg_to")
        self.line = 0

    def tile_rows_too(self):
        """What rows may be on Home and the albums' grid, said where a list's may not."""
        return " (%d to %d with tiles)" % (TILE_ROWS_MIN, TILE_ROWS_MAX) if self.l.file in ("home.layout", "albums.layout") else ""

    def list_rows(self):
        """A list's rows a screen, now that it is known whether they are rows of tiles; and the tiles' size."""
        l, line = self.l, self.line
        self.line = self.rows_line
        if l.tiles and not self.rows_line:
            l.rows = TILE_ROWS
        elif l.tiles and l.rows > TILE_ROWS_MAX:
            self.fail("[list] rows = %d with tiles: a whole number from %d to %d" % (l.rows, TILE_ROWS_MIN, TILE_ROWS_MAX))
            l.rows = TILE_ROWS
        elif not l.tiles and self.rows_line and l.rows < ROWS_MIN:
            self.fail("[list] rows = %d: a whole number from %d to %d%s" % (l.rows, ROWS_MIN, ROWS_MAX, self.tile_rows_too()))
            l.rows = 5
        self.line = self.face_line
        if l.face == "extra" and not isinstance(l.font, int) and not isinstance(l.value_font, int):
            self.fail("[list] face = extra needs font or value_font in px (font = 20)")
        self.line = line
        w, h = l.tile()
        if l.tiles and (w < TILE_MIN_W or h < TILE_MIN_H):
            self.fail("[list] tiles = %d and rows = %d leave tiles of %d x %d px: at least %d x %d (fewer tiles across or rows, "
                      "or a smaller margin, gap or top)" % (l.tiles, l.rows, w, h, TILE_MIN_W, TILE_MIN_H))

    def read(self, text):
        """The layout's text (a str: its bytes one for one) read into self.l, its mistakes into self.errors."""
        self.sec, self.cur, self.newer = "none", None, False
        if text.startswith("\xef\xbb\xbf"):
            text = text[3:]
        text = text.split("\0", 1)[0]
        lines = text.split("\n")
        if len(lines) > 1 and lines[-1] == "":
            lines.pop()                        # (the last line's end starts no line of its own)
        for line in lines:
            if self.newer or len(self.errors) >= MAX_MISTAKES:
                break
            self.line += 1
            t = uncommented(line).strip(SPACE)
            if not t:
                continue
            if t[0] == "[":
                self.section(t)
                continue
            if "=" not in t:
                self.fail("expected key = value (a comment starts with ;)")
                continue
            k, v = key_value(t)
            if self.sec == "skip":
                continue                       # (a section already refused: its lines say nothing more)
            if self.sec == "none":
                self.fail("%s: before any section; a layout starts with [layout]" % k)
                continue
            getattr(self, self.sec + "_line")(k, v)
        if not self.newer:
            self.whole()

    def section(self, t):
        """A section's line: [layout], [screen], a list's [list], [selection] and [scrollbar], or an element's."""
        l = self.l
        end = t.find("]")
        if end < 0 or end != len(t) - 1:
            self.fail("a section is written [kind name], alone on its line")
            self.sec = "skip"
            return
        name = t[1:end].strip(SPACE)
        if name in ("layout", "screen") or (l.is_list and name in ("list", "selection", "scrollbar", "icon_images")):
            self.sec = name
            return
        if l.is_list and name == "pane":
            if l.file != "home.layout":
                self.fail("[pane]: Home's alone (home.layout)")
                self.sec = "skip"
                return
            l.pane = l.pane or Pane(self.line)
            self.sec = "pane"
            return
        self.sec = "skip"
        m = re.match(r"([^ \t\n\r\x0b\x0c]*)(.*)", name, re.S)
        kind, ident = m.group(1), m.group(2).strip(SPACE)
        if kind not in KINDS:
            self.fail("[%s]: not a kind of element (%s)" % (kind, ", ".join(KINDS)))
            return
        if kind in KIND_WHERE and not set(KIND_WHERE[kind]) & set(self.where):
            self.fail("[%s %s]: %s" % (kind, ident,
                                       "a list's layout has boxes and pictures; its texts are Fathom's" if l.is_list
                                       else "the cover is Now Playing's" if kind == "cover"
                                       else "a meter is Now Playing's" if kind == "meter"
                                       else "a dial is Now Playing's or the header's" if kind == "dial"
                                       else "a backdrop is Now Playing's" if kind == "backdrop"
                                       else "the status icons are the header's"))
            return
        if not ident or len(ident) >= 24 or not re.fullmatch(r"[A-Za-z0-9_-]+", ident):
            self.fail("[%s %s]: an element needs a name of its own, of letters, digits, _ and -" % (kind, ident))
            return
        if self.find(ident):
            self.fail("[%s %s]: there is an element named %s already" % (kind, ident, ident))
            return
        if len(l.el) == MAX_ELEMS:
            self.fail("more than %d elements" % MAX_ELEMS)
            return
        if l.is_list and len(l.el) == MAX_DECOR:
            self.fail("more than %d boxes and pictures in a row" % MAX_DECOR)
            return
        self.cur = Element(kind, ident, self.line)
        l.el.append(self.cur)
        self.sec = "elem"

    def layout_line(self, k, v):
        if k != "format":
            self.fail("[layout] has no %s (it has: format)" % k)
            return
        f = self.number("[layout] format", v, 1, 9999)
        if f is None:
            return
        self.l.format = f
        if f > LAYOUT_FORMAT:
            self.fail("written for a newer Fathom (layout format %d; this one reads %d)" % (f, LAYOUT_FORMAT))
            self.newer = True                  # (nothing more of it is read: its keys may mean other things)

    def screen_line(self, k, v):
        l = self.l
        if k == "bg" and v == "none" and l.file in ("header.layout", "footer.layout"):
            l.bg, self.screen_bg = None, False   # (what is behind shows)
        elif k == "height" and l.file == "footer.layout":   # the footer's px, at the foot of the lists
            n = self.number("[screen] height", v, 12, 80)
            if n is not None:
                l.footer_h = l.H = n
        # the header's px on every screen, at the top or the foot, or none at all (every screen's area follows it)
        elif k == "height" and l.file == "header.layout":
            n = self.number("[screen] height", v, HEADER_H_MIN, HEADER_H_MAX)
            if n is not None:
                l.header.h = l.H = n
            self.hdr_h_line = self.line
        elif k == "place" and l.file == "header.layout":
            if v in ("top", "bottom"):
                l.header.bottom = v == "bottom"
            else:
                self.fail("[screen] place = %s: top or bottom" % v)
            self.hdr_place_line = self.line
        elif k == "show" and l.file == "header.layout":
            yn = self.yes_no("[screen] show", v)
            if yn is not None:
                l.header.off = not yn
        elif k == "bg":
            c = self.color("[screen] bg", v)
            self.screen_bg = True
            if c is not None:
                l.bg = c
        elif k == "bg_to":
            l.bg_to = self.color("[screen] bg_to", v)
            self.screen_to_line = self.line
        elif k == "gradient":
            l.gradient = self.pick("[screen] gradient", v, ["vertical", "horizontal"]) or l.gradient
            self.screen_grad = self.line
        elif k == "image":
            if self.picture_ok("[screen] image", v):
                l.image = self.pool_add(v)
        elif k == "header":                    # Now Playing on the whole screen, its header not drawn
            if l.file != "nowplaying.layout":
                self.fail("[screen] header = %s: only Now Playing's layout hides the header" % v)
            elif v not in ("show", "hide"):
                self.fail("[screen] header = %s: show or hide" % v)
            else:
                l.no_header = v == "hide"
                l.H = SCREEN_H if l.no_header else area_h()
        elif k == "volume":                    # Now Playing shows the volume itself: no pop-up over it
            if l.file != "nowplaying.layout":
                self.fail("[screen] volume = %s: only Now Playing's layout shows the volume itself" % v)
            elif v not in ("popup", "layout"):
                self.fail("[screen] volume = %s: popup or layout" % v)
            else:
                l.own_volume = v == "layout"
        else:
            self.fail("[screen] has no %s (it has: bg, bg_to, gradient, image%s)" % (k, ", header, volume" if l.file == "nowplaying.layout"
                                                                   else ", height" if l.file == "footer.layout"
                                                                   else ", height, place, show" if l.file == "header.layout" else ""))

    def header_keys(self):
        """The header's height and place said with show = no: there is no header for them (each said at its line)."""
        if not self.l.header.off:
            return
        self.line = self.hdr_h_line
        if self.line:
            self.fail("[screen] height: the header has show = no (none on any screen): leave height out")
        self.line = self.hdr_place_line
        if self.line:
            self.fail("[screen] place: the header has show = no (none on any screen): leave place out")
        self.line = 0

    def list_line(self, k, v):
        l = self.l
        what = "[list] " + k
        if "." in k:                           # "color.current = signal": a list's colour in a row's state
            self.list_state(k, v)
        elif k in LIST_TILE_KEYS and l.file != "home.layout" and (l.file != "albums.layout" or k == "tile_icon"):
            self.fail("[list] %s: Home's tiles alone (home.layout, with tiles)%s" %
                      (k, ": the albums' covers are as large as their tiles hold" if l.file == "albums.layout" else ""))
        elif k == "tile_name" and l.file != "albums.layout":
            self.fail("[list] tile_name: the albums' grid alone (albums.layout, with tiles)")
        elif k == "tile_name":
            b = self.yes_no(what, v)
            if b is not None:
                l.grid_no_name = not b
        elif k in LIST_NUMBERS:
            attr, lo, hi = LIST_NUMBERS[k]
            n = self.number(what, v, lo, hi)
            if n is not None:
                setattr(l, attr, n)
        elif k in LIST_YES_NO:                 # (icons = no, mark = no: none of them)
            attr, said_no = LIST_YES_NO[k]
            b = self.yes_no(what, v)
            if b is not None:
                setattr(l, attr, b != said_no)
        elif k in ("color", "value_color", "artist_color", "icon_color", "mark_color", "selected_color"):
            c = self.color(what, v)
            if c is not None:
                setattr(l, k, c)
                if k in ("value_color", "artist_color"):
                    setattr(l, k.split("_")[0] + "_said", True)
        elif k == "rows":
            # (2 to 4 with tiles, which may come after it: checked together at the end)
            n = c_int(v)
            if n is None or n < TILE_ROWS_MIN or n > ROWS_MAX:
                self.fail("[list] rows = %s: a whole number from %d to %d%s" % (v, ROWS_MIN, ROWS_MAX, self.tile_rows_too()))
            else:
                l.rows, self.rows_line = n, self.line
        elif k == "margin":
            n = self.number(what, v, 0, 40)
            if n is not None:
                l.margin = l.margin_r = n
        elif k == "detail":
            if v not in ("right", "below"):
                self.fail("[list] detail = %s: right or below" % v)
            else:
                l.detail = v
        elif k in ("font", "value_font"):
            f = self.font(what, v)
            if f is not None:
                setattr(l, k, f)
        elif k == "face":
            if v not in ("main", "extra"):
                self.fail("[list] face = %s: main or extra" % v)
            else:
                l.face, self.face_line = v, self.line
        elif k == "tiles" and l.file not in ("home.layout", "albums.layout"):
            self.fail("[list] tiles: Home's and the albums' alone (home.layout, albums.layout); the other lists are rows")
        elif k == "tiles" and l.file == "albums.layout":   # (4 across: the albums' covers alone)
            if v not in ("0", "2", "3", "4"):
                self.fail("[list] tiles = %s: 2, 3 or 4 (covers across), or 0 (rows)" % v)
            else:
                l.tiles = int(v)
        elif k == "tiles":
            if v not in ("0", "2", "3"):
                self.fail("[list] tiles = %s: 2 or 3 (tiles across), or 0 (rows)" % v)
            else:
                l.tiles = int(v)
        elif k == "cover" and v == "no":
            l.no_covers = True
        elif k == "cover" and c_int(v) is None:
            self.fail("[list] cover = %s: px from %d to %d, or no" % (v, COVER_MIN, COVER_MAX))
        elif k == "cover":
            n = self.number(what, v, COVER_MIN, COVER_MAX)
            l.cover = l.cover if n is None else n
        elif k == "cover_radius" and v == "pill":
            l.cover_radius = COVER_MAX // 2
        elif k == "cover_radius" and c_int(v) is None:
            self.fail("[list] cover_radius = %s: px from 0 to %d, or pill" % (v, COVER_MAX // 2))
        elif k == "cover_radius":
            n = self.number(what, v, 0, COVER_MAX // 2)
            l.cover_radius = l.cover_radius if n is None else n
        elif k in ("mark_image", "mark_paused"):
            if self.picture_ok(what, v):
                setattr(l, k, self.pool_add(v))
        elif k == "mark_edge":
            self.edge(what, v, l, "mark_edge")
        else:
            self.fail("[list] has no %s (it has: rows, gap, margin, margin_left, margin_right, top, bottom, detail, font, value_font, "
                      "face, color, value_color, artist_color, icon_color, mark_color, selected_color, cover, cover_radius, number, icons, mark, mark_image, "
                      "mark_paused, mark_edge, mark_edge_w, text_right, text_left, plain_left%s)" %
                      (k, ", tiles, tile_icon, tile_top, tile_pad, tile_wrap, tile_line_space" if l.file == "home.layout"
                       else ", tiles, tile_top, tile_pad, tile_wrap, tile_line_space, tile_name" if l.file == "albums.layout" else ""))

    def list_state(self, k, v):
        """[list] key.state = colour: one of the list's colours in a row's state."""
        l = self.l
        key, flag = k.split(".", 1)
        what = "[list] %s" % k
        if key not in ("color", "value_color", "icon_color", "mark_color"):
            self.fail("%s: a row's state can change color, value_color, icon_color and mark_color" % what)
        elif len(l.list_states) == MAX_STATES:
            self.fail("%s: at most %d lines like this in [list]" % (what, MAX_STATES))
        else:
            bad = len(self.errors)
            c = self.cond(flag)
            col = self.color(what, v)
            if bad == len(self.errors):
                l.list_states.append((key, c[0], c[1], col))

    def selection_line(self, k, v):
        l = self.l
        if k == "style":
            if v in ("theme", "pill", "bar", "outline", "underline", "lines", "none"):
                l.sel_style = v
            else:
                self.fail("[selection] style = %s: theme, pill, bar, outline, underline, lines, none" % v)
        elif k == "bold":
            if v in ("yes", "no"):
                l.sel_bold = v == "yes"
            else:
                self.fail("[selection] bold = %s: yes or no" % v)
        elif k == "indent":
            n = self.number("[selection] indent", v, 0, 40)
            if n is not None:
                l.sel_indent = n
        elif k == "size":
            n = self.number("[selection] size", v, 8, 120)
            if n is not None:
                l.sel_size = n
        elif k in ("line", "edge_w", "slice"):
            n = self.number("[selection] " + k, v, *{"line": (1, 6), "edge_w": (1, 8), "slice": (0, 40)}[k])
            if n is not None:
                setattr(l, "sel_" + k, n)
        elif k == "edge":
            self.edge("[selection] edge", v, l, "sel_edge")
        elif k in ("edge_color", "bg"):
            c = self.color("[selection] " + k, v)
            self.sel_bg = self.sel_bg or k == "bg"
            if c is not None:
                setattr(l, "sel_" + k, c)
        elif k == "bg_to":
            l.sel_bg_to = self.color("[selection] bg_to", v)
            self.sel_to_line = self.line
        elif k == "gradient":
            l.sel_gradient = self.pick("[selection] gradient", v, ["vertical", "horizontal"]) or l.sel_gradient
            self.sel_grad = self.line
        elif k == "radius":
            if v in ("theme", "pill"):
                l.sel_radius = v
            else:
                n = self.number("[selection] radius", v, 0, 120)
                l.sel_radius = l.sel_radius if n is None else n
        elif k == "image":
            if self.picture_ok("[selection] image", v):
                l.sel_image = self.pool_add(v)
        else:
            self.fail("[selection] has no %s (it has: style, bg, bg_to, gradient, radius, image, slice, line, edge, edge_w, edge_color, bold, "
                      "indent, size)" % k)

    def scrollbar_line(self, k, v):
        l = self.l
        if k == "color":
            c = self.color("[scrollbar] color", v)
            if c is not None:
                l.sb_color = c
        elif k in ("opacity", "w", "right"):
            n = self.number("[scrollbar] " + k, v, *{"opacity": (0, 100), "w": (1, 12), "right": (0, 40)}[k])
            if n is not None:
                setattr(l, "sb_" + k, n)
            if k == "right":
                l.sb_said_right = True
        elif k == "direction":
            if v in ("vertical", "horizontal"):
                l.sb_across = v == "horizontal"
            else:
                self.fail("[scrollbar] direction = %s: vertical or horizontal" % v)
        elif k in ("x", "y", "length", "thumb"):
            lo, hi = {"x": (0, SCREEN_W - 16), "y": (0, area_h() - 1), "length": (16, SCREEN_W), "thumb": (4, SCREEN_W)}[k]
            n = self.number("[scrollbar] " + k, v, lo, hi)
            if n is not None:
                setattr(l, "sb_len" if k == "length" else "sb_" + k, n)
            l.sb_said_across = True
        elif k == "radius":
            if v == "pill":
                l.sb_radius = "pill"
            else:
                n = self.number("[scrollbar] radius", v, 0, 6)
                l.sb_radius = l.sb_radius if n is None else n
        elif k == "show":
            on = self.yes_no("[scrollbar] show", v)
            if on is not None:
                l.sb_hide = not on
        else:
            self.fail("[scrollbar] has no %s (it has: color, opacity, w, right, radius, show, direction, x, y, length, thumb)" % k)

    def scrollbar_whole(self):
        """[scrollbar] direction = horizontal: x, y, length and thumb, its track in the screen's width and the area's
        height; right is a vertical bar's, and those a horizontal one's."""
        l = self.l
        self.line = 0
        if not l.sb_across:
            if l.sb_said_across:
                self.fail("[scrollbar]: x, y, length and thumb are for a bar across (direction = horizontal)")
            return
        if l.sb_said_right:
            self.fail("[scrollbar]: right is for a bar down the side (direction = vertical): across, x and length place it")
        if l.sb_len is None:
            l.sb_len = SCREEN_W - 2 * l.sb_x
        if l.sb_len < 16:
            self.fail("[scrollbar]: x = %d leaves a track of %d px: 16 at least" % (l.sb_x, l.sb_len))
        elif l.sb_x + l.sb_len > SCREEN_W:
            self.fail("[scrollbar]: x = %d and length = %d end past the screen's %d px" % (l.sb_x, l.sb_len, SCREEN_W))
        elif l.sb_thumb > l.sb_len:
            self.fail("[scrollbar]: a thumb of %d px on a track of %d" % (l.sb_thumb, l.sb_len))
        if l.sb_y + l.sb_w > area_h():
            self.fail("[scrollbar]: y = %d and w = %d end below the area's %d px" % (l.sb_y, l.sb_w, area_h()))

    def pane_line(self, k, v):
        """[pane]: its place and size in Home's area (320 x 212 under the standard header), what it shows, its box, and
        a line under its picture."""
        p = self.l.pane
        most = {"x": SCREEN_W - 1, "y": area_h() - 1, "w": SCREEN_W, "h": area_h()}
        if k in most:
            n = self.number("[pane] " + k, v, 0 if k in "xy" else 1, most[k])
            if n is not None:
                setattr(p, k, n)
        elif k == "show":
            if v in ("playing", "selected"):
                p.show = v
            else:
                self.fail("[pane] show = %s: playing or selected" % v)
        elif k in ("size", "border"):
            n = self.number("[pane] " + k, v, *((PANE_SIZE_MIN, PANE_SIZE_MAX) if k == "size" else (0, 8)))
            if n is not None:
                setattr(p, k, n)
        elif k == "radius":
            if v in ("theme", "pill"):
                p.radius = v
            else:
                n = self.number("[pane] radius", v, 0, 120)
                if n is not None:
                    p.radius = n
        elif k in ("bg", "border_color", "color"):
            c = self.color("[pane] " + k, v)
            if c is not None:
                setattr(p, k, c)
        elif k == "name":
            yn = self.yes_no("[pane] name", v)
            if yn is not None:
                p.name = yn
        elif k == "font":
            f = self.font("[pane] font", v)
            if f is not None:
                p.font = f
        else:
            self.fail("[pane] has no %s (it has: %s)" % (k, PANE_KEYS))

    def pane_whole(self):
        """The rows between the margins; a pane placed, beside rows, with room for a picture (said at [pane]'s line)."""
        l, line = self.l, self.line
        rows_w = SCREEN_W - l.margin - l.margin_r
        if rows_w < ROWS_W_MIN:
            self.fail("[list] margin_left = %d and margin_right = %d leave %d px between them: at least %d" %
                      (l.margin, l.margin_r, rows_w, ROWS_W_MIN))
        p = l.pane
        if not p:
            return
        self.line = p.line
        if None in (p.x, p.y, p.w, p.h):
            self.fail("[pane]: its place in Home's %d x %d (x, y, w and h, in px)" % (SCREEN_W, l.H))
        elif l.tiles:
            self.fail("[pane]: beside Home's rows, not its tiles (tiles = 0, or no pane)")
        elif p.size_px() < PANE_SIZE_MIN:
            self.fail("[pane] w = %d and h = %d (border = %d) hold a picture of %d px: at least %d" %
                      (p.w, p.h, p.border, p.size_px(), PANE_SIZE_MIN))
        self.line = line

    def icon_images_line(self, k, v):
        """[icon_images]: "albums = disc.png", a picture of the theme's for one of Fathom's icons, and tint. A name
        that isn't an icon is warned of, not refused."""
        l = self.l
        if k == "tint":
            yn = self.yes_no("[icon_images] tint", v)
            if yn is not None:
                l.icon_tint = yn
            return
        if k not in ICON_IMAGES:
            if len(l.icon_unknown) < ICON_UNKNOWN_MAX:   # (the first few kept, as the player keeps them)
                self.pool_add(k)
            l.icon_unknown.append(k)
            return
        if self.picture_ok("[icon_images] %s" % k, v):
            l.icon_images[k] = v
            self.pool_add(v)

    def elem_line(self, k, v):
        """An element's "key = value", or its "key.state = value"."""
        e = self.cur
        what = e.what()
        key, dot, flag = k.partition(".")
        full = "%s %s%s%s" % (what, key, dot, flag)
        if e.kind not in KEY_KINDS.get(key, ()):
            has = ", ".join(name for name, kinds in KEYS if e.kind in kinds)
            self.fail("%s: %s has no %s (it has: %s)" % (what, A_KIND[e.kind], key, has))
        elif dot:
            self.elem_state(e, key, flag, full, v)
        else:
            self.elem_key(e, key, full, v)

    def whole(self):
        """What is checked once the whole file is read."""
        l = self.l
        self.line = 0
        if not l.format:
            self.fail("no [layout] format: the file starts with [layout] and format = %d" % LAYOUT_FORMAT)
        self.fills()
        self.header_keys()
        if l.is_list:
            self.list_rows()
            self.scrollbar_whole()
            self.pane_whole()
        self.finish()
        if len(l.font_sizes()) > PX_SIZES_MAX:
            self.fail("more than %d text sizes of its own (font = a number)" % PX_SIZES_MAX)
        row_h = l.cell()[1] - l.gap
        if l.is_list and not l.tiles and row_h < ROW_H_MIN:
            self.fail("[list] rows = %d and gap = %d leave rows of %d px: at least %d (fewer rows, or a smaller gap or top)" %
                      (l.rows, l.gap, row_h, ROW_H_MIN))


def parse_layout(text, file="nowplaying.layout"):
    """(layout, errors) from a layout's text (a str: its bytes one for one). No errors: it can be used."""
    r = _Reader(Layout(file))
    r.read(text)
    return r.l, r.errors


def place(e, W, H, cw=0, ch=0):
    """An element's box in an area W x H: (x, y, w, h). cw, ch: its content's size, used where w or h is left out."""
    w = e.w if e.w is not None else (W - e.x - e.right if e.x is not None and e.right is not None else cw)
    x = e.x if e.x is not None else (W - e.right - w if e.right is not None else 0)
    h = e.h if e.h is not None else (H - e.y - e.bottom if e.y is not None and e.bottom is not None else ch)
    y = e.y if e.y is not None else (H - e.bottom - h if e.bottom is not None else 0)
    return x, y, w, h


def _rgb(c, theme):
    """A colour as drawn (the cover's: as with no cover, from the theme's signal: the mock-up's cover is made up)."""
    if not isinstance(c, str):
        return c & 0xFFFFFF
    if c in ART:
        s = theme["color"]["signal"]
        if c == "art":
            return s
        if c == "art_dim":
            return ((s >> 16 & 255) * 30 // 100) << 16 | ((s >> 8 & 255) * 30 // 100) << 8 | (s & 255) * 30 // 100
        return 0xFFFFFF if contrast(0xFFFFFF, s) >= contrast(0x111111, s) else 0x111111
    return theme["color"][c]


def contrast_on(fg, bg, to, theme):
    """A colour's contrast on a ground that may run from one colour to another (to: None, one colour): the worse end."""
    a = contrast(fg, _rgb(bg, theme))
    return a if to is None else min(a, contrast(fg, _rgb(to, theme)))


def list_warnings(l, theme, H):
    """validate_layout's warnings of a list's own: its texts' sizes and colours, its covers, numbers and selection
    (H: a row's cell's height, or a tile's)."""
    out = []
    # a list's own texts: their size, in rows that hold them, on what is behind them
    row_h = H if l.tiles else H - l.gap    # (a tile's cell is the tile)
    if l.sel_size and not l.tiles:          # (the selected row's own size: a line a fifth taller than it)
        if l.sel_size < MIN_PX and not theme.get("small_text"):
            out.append("[selection] size is %d px, under %d px" % (l.sel_size, MIN_PX))
        if l.sel_size * 6 // 5 > row_h:
            out.append("[selection] size is %d px, in rows of %d px (its line is cut)" % (l.sel_size, row_h))
    if l.face == "extra" and not theme["font_file_extra"]:
        out.append("[list] face = extra: the theme has no [font] extra (its own font is used)")
    for key in ("font", "value_font"):
        px = getattr(l, key)
        if not isinstance(px, int):
            continue
        if px < MIN_PX and not theme.get("small_text"):
            out.append("[list] %s is %d px, under %d px" % (key, px, MIN_PX))
        if px > row_h:
            out.append(("[list] %s is %d px, in tiles %d px high" if l.tiles else "[list] %s is %d px, in rows of %d px") %
                       (key, px, row_h))
        # a tile: its name's line (about 5/4 of its size), and an icon over it (the albums': a cover; no name, none)
        elif l.tiles and key == "font" and not l.grid_no_name and row_h - 2 * TILE_PAD - TILE_SPACE - px * 5 // 4 < TILE_ICON_MIN:
            out.append("[list] font is %d px: tiles %d px high have no room for %s over the name (it shows alone)" %
                       (px, row_h, "a cover" if l.file == "albums.layout" else "an icon"))
    # covers and numbers: Home has neither, Settings neither, artists no covers, Radio and Podcasts no
    # numbers; covers in rows too low for any
    if l.file not in HAS_COVERS and l.cover is not None:
        out.append("[list] cover: %s have no covers" % WHOSE[l.file])
    if l.file not in HAS_NUMBERS and l.number:
        out.append("[list] number: %s are not numbered" % WHOSE[l.file])
    if l.tiles and l.file == "albums.layout" and l.cover is not None:   # (the albums' grid: its covers are its tiles')
        out.append("[list] cover = %d: the grid's covers are as large as its tiles hold (cover is the rows')" % l.cover)
    elif l.file in HAS_COVERS and l.cover is not None and not cover_px(l.cover, row_h):
        out.append("[list] cover = %d: rows of %d px are too low for covers (%d px at least)" %
                   (l.cover, row_h, min(l.cover, COVER_MIN + 2)))
    if not l.image:
        # (the artist after a name: its own colour when that is what's drawn, said or the theme's artist)
        for key in ("color", "value_color", "icon_color", "mark_color") + (("artist_color",) if l.artist_said or not l.value_said else ()):
            r = contrast_on(_rgb(getattr(l, key), theme), l.bg, l.bg_to, theme)
            if r < 4.5:
                out.append("[list] %s on the list's background: %.1f < 4.5" % (key, r))
        # ...and in a row's states (a selected row's text is selected_color: measured below)
        for key, flag, neg, col in l.list_states:
            if flag == "selected" and not neg:
                continue
            r = contrast_on(_rgb(col, theme), l.bg, l.bg_to, theme)
            if r < 4.5:
                out.append("[list] %s.%s%s on the list's background: %.1f < 4.5" % (key, "!" if neg else "", flag, r))
    # [icon_images]: a name that isn't one of Fathom's icons (a newer Fathom's, or a slip)
    for k in l.icon_unknown[:ICON_UNKNOWN_MAX]:
        out.append("[icon_images] %s: not an icon (the icons: %s)" % (k, ", ".join(ICON_IMAGES)))
    if len(l.icon_unknown) > ICON_UNKNOWN_MAX:
        out.append("[icon_images]: %d more names that aren't icons" % (min(len(l.icon_unknown), 255) - ICON_UNKNOWN_MAX))
    # rows too narrow to read (margins that leave a pane its room)
    rows_w = SCREEN_W - l.margin - l.margin_r
    if rows_w < ROWS_W_READ:
        out.append("[list] margin_left and margin_right leave %d px between them (%d at least, to read the rows)" % (rows_w, ROWS_W_READ))
    # [pane]: on the screen, beside the rows (not over them, nor the footer's room), its picture's size, its name
    p = l.pane
    if p:
        H2 = l.H
        if p.x + p.w > SCREEN_W or p.y + p.h > H2:
            out.append("[pane] reaches outside Home's %d x %d" % (SCREEN_W, H2))
        if p.x < SCREEN_W - l.margin_r and p.x + p.w > l.margin:
            out.append("[pane] is over the rows (from %d to %d px across): give it margin_left or margin_right" %
                       (l.margin, SCREEN_W - l.margin_r))
        if l.bottom and p.y + p.h > H2 - l.bottom:
            out.append("[pane] reaches into [list] bottom's room (the footer's lines)")
        if p.size and p.size_px() < p.size:
            out.append("[pane] size = %d: it holds a picture of %d px (drawn so)" % (p.size, p.size_px()))
        if p.name and isinstance(p.font, int) and p.font < MIN_PX and not theme.get("small_text"):
            out.append("[pane] font is %d px, under %d px" % (p.font, MIN_PX))
        if p.name and (p.bg is not None or not l.image):
            r = contrast(_rgb(p.color, theme), _rgb(p.bg if p.bg is not None else l.bg, theme))
            if r < 4.5:
                out.append("[pane] color on %s: %.1f < 4.5" % ("its bg" if p.bg is not None else "the list's background", r))
    # a row's state "selected" for a list's colour: the selected row's words are selected_color (it was accepted
    # and never drawn)
    for key, flag, neg, col in l.list_states:
        if flag == "selected" and not neg:
            out.append("[list] %s.selected: the selected row is drawn in selected_color: give that instead" % key)
    # (a selection that is a line, an outline, an underline, lines or nothing: its text is on the list's background)
    line = l.sel_style in ("outline", "underline", "lines", "none")
    # bold needs a heavier cut of the font: a theme's own font without [font] file_title, or a family with
    # one weight (VT323, Ark Pixel, Galmuri), draws it as it is
    if l.sel_bold and (not theme["font_file_title"] if theme["font_file"] else theme["font"] in ("vt323",) + PIXEL_FAMILIES):
        out.append("[selection] bold: the theme's font has no heavier weight ([font] file_title): drawn as it is")
    if not l.sel_image and not (line and l.image):
        r = contrast_on(_rgb(l.selected_color, theme), l.bg if line else l.sel_bg, l.bg_to if line else l.sel_bg_to, theme)
        if r < 7.0:
            out.append(("[list] selected_color on the list's background (the selection is a line): %.1f < 7.0" if line
                        else "[list] selected_color on the selection: %.1f < 7.0") % r)
    return out


def validate_layout(l, theme):
    """What a usable layout is still warned about, with the theme it is for: a line each."""
    W, H = l.cell()
    out = list_warnings(l, theme, H) if l.is_list else []
    for e in l.el:
        what = e.what()
        x, y, w, h = place(e, W, H)
        if x < 0 or y < 0 or x + w > W or y + h > H:
            out.append("%s reaches outside the %s %d x %d" % (what, "tile's" if l.tiles else "row's" if l.is_list else "screen's", W, H))
        if not e.has_font():
            continue
        if isinstance(e.font, int) and e.font < MIN_PX and not theme.get("small_text"):   # ([font] small = yes: chosen)
            out.append("%s text is %d px, under %d px" % (what, e.font, MIN_PX))
        if e.face == "extra" and not theme["font_file_extra"]:
            out.append("%s face = extra: the theme has no [font] extra (its own font is used)" % what)
        if e.kind != "text":
            continue                           # (a bar in characters: its colours are a bar's)
        if e.bg is None and (l.image or any(o.kind == "backdrop" for o in l.el)):
            continue                           # (a picture behind it, or the cover blurred: not measured)
        under = e.bg if e.bg is not None else l.bg if l.bg is not None else "bg"
        to = e.bg_to if e.bg is not None else l.bg_to if l.bg is not None else None   # (running to it: the worse end)
        if under in ART or to in ART:          # (the cover's colours change with it: not measured)
            continue
        c = contrast_on(_rgb(e.color, theme), under, to, theme)
        if c < 4.5 and e.color not in ART:
            out.append("%s text on what is behind it: %.1f < 4.5" % (what, c))
        for prop, flag, neg, value in e.states:
            if prop != "color" or value in ART:
                continue
            c = contrast_on(_rgb(value, theme), under, to, theme)
            if c < 4.5:
                out.append("%s text while %s%s: %.1f < 4.5" % (what, "not " if neg else "", flag, c))
    # what the header (or the pop-up) showed: something on a Now Playing without it should
    if l.no_header and not layout_shows(l, "{battery}", "battery"):
        out.append("[screen] header = hide: nothing on Now Playing shows the battery ({battery}, or a bar or dial with source = battery)")
    if l.own_volume and not layout_shows(l, "{volume}", "volume") and not layout_shows(l, "{volume_db}", "volume"):
        out.append("[screen] volume = layout: nothing on Now Playing shows the volume ({volume}, {volume_db}, or a picture, bar or dial with source = volume)")
    return out


def layout_shows(l, call, src):
    """Something in the layout shows this value: a text with its call (or a state's text), a bar, a dial or a picture
    that follows it."""
    return any((e.kind == "text" and call in (e.text or "")) or
               any(prop == "text" and call in (value or "") for prop, _, _, value in e.states) or
               (e.kind in ("progress", "dial") and e.source == src) or (e.kind == "image" and e.follow == src)
               for e in l.el)


def grid_cover(l, name_h):
    """The albums' grid's cover, px (layout.c: layout_grid_cover; 0: none): the tile less TILE_PAD round it, tile_top,
    and name_h (its name's lines; 0 with tile_name = no) and TILE_SPACE over them, at most GRID_COVER_MAX."""
    w, h = l.tile()
    s = min(w - 2 * TILE_PAD, h - l.tile_top - 2 * TILE_PAD - (TILE_SPACE + name_h if name_h else 0), GRID_COVER_MAX)
    return 0 if s < TILE_ICON_MIN else s


def tile_icon_room(l):
    """A tile's icon at most, px (layout.c: layout_tile_icon_room): TILE_ICON_MAX, tile_icon, the tile less its padding
    across, and less tile_top, its padding and the space above the name down."""
    w, h = l.tile()
    return min(TILE_ICON_MAX, l.tile_icon or TILE_ICON_MAX, w - 2 * TILE_PAD, h - l.tile_top - 2 * TILE_PAD - TILE_SPACE)


def icon_images_room(folder, l):
    """[icon_images]' pictures larger than their place (left out where they don't fit: Fathom's icon shows)."""
    out = []
    W, H = l.cell()
    rw, rh = (tile_icon_room(l),) * 2 if l.tiles else (ICON_IMAGE_W_MAX, H - l.gap)
    for k in ICON_IMAGES:
        pic = l.icon_images.get(k)
        info = png_info(os.path.join(folder, *as_path(pic).split("/"))) if pic else None
        if not info or (info[0] <= rw and info[1] <= rh):
            continue
        if l.tiles:
            out.append("[icon_images] %s = %s is %d x %d: a tile's icon has %d px at most, less its name's line "
                       "(it is left out: Fathom's icon shows)" % (k, pic, info[0], info[1], rw))
        else:
            out.append("[icon_images] %s = %s is %d x %d: a row's icon has %d x %d px at most (it is left out: Fathom's "
                       "icon shows)" % (k, pic, info[0], info[1], rw, rh))
    return out


def picture_problem(folder, pic):
    """(why the player can't use a layout's picture, or None; and its (w, h, alpha) if it can be read)."""
    path = os.path.join(folder, *as_path(pic).split("/"))
    info = png_info(path) if os.path.isfile(path) else None
    if info is None:
        return "picture %s can't be read (a PNG in the theme's folder)" % pic, None
    if info[0] > SCREEN_W or info[1] > SCREEN_H:
        return "picture %s is %d x %d, larger than the screen's %d x %d" % (pic, info[0], info[1], SCREEN_W, SCREEN_H), info
    size = os.path.getsize(path)
    if size > PICTURE_FILE_MAX:
        return "picture %s is a file of %d KB, over %d KB" % (pic, (size + 1023) // 1024, PICTURE_FILE_MAX // 1024), info
    return None, info


def bar_sizes(folder, l):
    """A layout's bars of pictures, their size as their pictures': without w (or h) a bar takes its image's size (or its
    bg_image's), and with them its pictures must be that size. None, or why not (the pictures can be read)."""
    for e in l.el:
        if e.kind != "progress" or not (e.bar_image or e.bar_bg):
            continue
        size = {}
        for name in (e.bar_image, e.bar_bg):
            if name:
                info = png_info(os.path.join(folder, *as_path(name).split("/")))
                size[name] = info[:2] if info else (0, 0)
        pw, ph = size[e.bar_image or e.bar_bg]
        if e.w is None and not (e.x is not None and e.right is not None):
            e.w = pw
        if e.h is None and not (e.y is not None and e.bottom is not None):
            e.h = ph
        _, _, w, h = place(e, *l.cell(), cw=pw, ch=ph)
        for key, name in (("image", e.bar_image), ("bg_image", e.bar_bg)):
            if name and size[name] != (w, h):
                return ("line %d: [progress %s] %s %s is %d x %d, not the bar's %d x %d (without w and h, a bar is its pictures' "
                        "size)" % (e.line, e.id, key, as_text(name), size[name][0], size[name][1], w, h))
    return None


HEART = "heart.png"                         # the heart Fathom's own Now Playing shows for a favourite, from the theme's folder


def theme_header(folder):
    """The header a theme's screens have: its header.layout's height, place and show, if that layout can be used (read,
    and its pictures there and of the right size); else the standard one (Fathom's own header)."""
    path = os.path.join(folder, "header.layout")
    try:
        if not os.path.isfile(path) or os.path.getsize(path) > FILE_MAX:
            return STANDARD_HEADER
        with open(path, "rb") as f:
            l, errors = parse_layout(f.read(FILE_MAX + 1).decode("latin-1"), "header.layout")
    except OSError:
        return STANDARD_HEADER
    if errors or any(picture_problem(folder, pic)[0] for pic in l.pictures()) or bar_sizes(folder, l):
        return STANDARD_HEADER
    return l.header


def check_layouts(folder, theme, parsed=None):
    """A theme folder's layouts, each read and checked with its pictures.

    ({file: (status, notes)}, picture_bytes): status "ok", "warn" or "refused"; a file that isn't there is left out.
    parsed, a dict, is given the layouts read without a mistake ({file: Layout}): the mock-up draws them.
    The header first: the other screens' areas are what it leaves (their rows, tiles, what reaches outside).
    """
    was = _header[0]
    _header[0] = theme_header(folder)
    try:
        return _check_layouts(folder, theme, parsed)
    finally:
        _header[0] = was


def _check_layouts(folder, theme, parsed):
    report = {}
    seen = []
    sizes = []                                   # its own text sizes, all its layouts'
    total = 0
    foot_h = 0                                   # the footer's height (it comes before the lists)
    battery = False                              # the footer or a list shows the battery (for a theme with no header)
    for file in SCREENS:
        path = os.path.join(folder, file)
        if not os.path.exists(path):
            continue
        if not os.path.isfile(path):             # (a folder of that name: the player refuses it too)
            report[file] = ("refused", ["can't be read: it isn't a file"])
            continue
        try:
            size = os.path.getsize(path)
            with open(path, "rb") as f:
                data = f.read(FILE_MAX + 1)
        except OSError:
            report[file] = ("refused", ["can't be read"])
            continue
        if size > FILE_MAX:
            report[file] = ("refused", ["larger than %d KB" % (FILE_MAX // 1024)])
            continue
        l, errors = parse_layout(data.decode("latin-1"), file)
        if errors:
            report[file] = ("refused", errors)
            continue
        if parsed is not None:
            parsed[file] = l
        msg, cost = None, []
        for pic in l.pictures():
            msg, info = picture_problem(folder, pic)
            if msg:
                break
            cost.append((pic, info[0] * info[1] * (3 if info[2] else 2)))   # (with transparency: 3 bytes a pixel, as the player holds it)
        msg = msg or bar_sizes(folder, l)
        if msg:
            report[file] = ("refused", [msg])      # (its pictures not counted: it isn't used)
            continue
        for pic, c in cost:
            if pic not in seen and len(seen) <= PICTURES_MAX:
                seen.append(pic)
                total += c
        sizes += [k for k in l.font_keys(theme) if k not in sizes]
        warnings = validate_layout(l, theme)
        if l.is_list:
            warnings += icon_images_room(folder, l)
        if file == "footer.layout":
            foot_h = l.footer_h
        if file == "footer.layout" or l.is_list:
            battery = battery or layout_shows(l, "{battery}", "battery")
        # a list under the footer: its rows leave it room ([list] bottom), or its lines go over the last row
        if l.is_list and foot_h and l.bottom < foot_h and not (file == "home.layout" and l.tiles):
            warnings.append("[list] bottom = %d: the footer is %d px high, over the last rows (bottom = %d)" % (l.bottom, foot_h, foot_h))
        report[file] = ("warn", warnings) if warnings else ("ok", [])
    # Now Playing Fathom's own (none of the theme's, or one refused): its heart is the theme's heart.png, if it has one the
    # player can use, from the same memory as the layouts' pictures (once: a layout may name it)
    heart = False
    if report.get("nowplaying.layout", ("none",))[0] in ("none", "refused") and HEART not in seen:
        msg, info = picture_problem(folder, HEART)
        if not msg and len(seen) <= PICTURES_MAX:
            seen.append(HEART)
            total += info[0] * info[1] * (3 if info[2] else 2)
            heart = True
    if foot_h and "list.layout" not in report and report.get("footer.layout", ("ok",))[0] != "refused":
        report["footer.layout"] = ("warn", report["footer.layout"][1] +
                                   ["no list.layout: Fathom's own rows go under the footer (a list.layout with [list] bottom leaves it room)"])
    if total > PICTURE_BUDGET or len(seen) > PICTURES_MAX or len(sizes) > THEME_PX_SIZES_MAX:
        among = " (heart.png, Fathom's Now Playing's, among them)" if heart else ""
        if len(sizes) > THEME_PX_SIZES_MAX:
            msg = ("the theme's layouts use more than %d text sizes of their own (font = a number), all together "
                   "(a size in two faces is two)" % THEME_PX_SIZES_MAX)
        elif len(seen) > PICTURES_MAX:
            msg = "the theme names more than %d pictures%s" % (PICTURES_MAX, among)
        else:
            msg = "the theme's pictures take %d KB of memory, over %d KB%s" % ((total + 1023) // 1024, PICTURE_BUDGET // 1024, among)
        for file, (status, notes) in list(report.items()):
            if status != "refused":
                report[file] = ("refused", [msg])
    # no header: what it showed of the battery, something on the lists should (the footer, or a list's own pictures)
    if report.get("header.layout", ("none",))[0] in ("ok", "warn") and header_in_use().off and not battery:
        report["header.layout"] = ("warn", report["header.layout"][1] +
                                   ["[screen] show = no: nothing on the lists shows the battery ({battery} in the footer, or a "
                                    "picture, bar or dial with source = battery)"])
    return report, total


# ---------------------------------------------------------------- a mock-up of a theme (SVG)
#
# A picture of what a theme would look like, made from its files alone: for
# showing a theme before it is on a player. It is a sketch. Places, sizes,
# colours and pictures are the theme's, worked out as the player works them
# out; text is measured with the fonts' real widths (Fathom's own are written
# in below) but drawn by whatever opens the SVG, in the real font only if that
# font is there (--fonts DIR embeds Fathom's; a theme's own font is embedded).
# The player's simulator (fathom-sim --theme-shots) draws the real thing.

# Fathom's own layouts, for the parts a theme doesn't lay out (assets/layouts, without their comments)
DEFAULT_LAYOUTS = {
    "nowplaying.layout": """[layout]
format = 1
[screen]
bg = bg
[cover art]
x = 12
y = 6
size = 136
radius = theme
shadow = theme
[text title]
x = 160
y = 8
w = 150
h = 64
wrap = yes
text = {title}
font = title
color = text
[text artist]
x = 160
y = 74
w = 150
h = sub
valign = bottom
text = {artist}
font = body
color = artist
overflow = scroll
[text album]
x = 160
y = 98
w = 150
text = {album}
font = meta
color = album
overflow = scroll
[text format]
x = 160
between = album, next
h = 22
pad = 8
valign = caps
text = {format}
font = meta
color = chip_fg
bg = chip_bg
radius = pill
overflow = clip
[image favourite]
right_of = format, 10
file = heart.png
color = select_bg
when = favourite
[text next]
x = 12
y = 148
w = 296
text = {next}
font = meta
color = text_muted
[progress bar]
x = 12
y = 174
w = 296
h = 6
radius = 3
[text position]
x = 12
y = 186
text = {position}
font = meta
color = text_muted
color.scrubbing = signal
[text remaining]
right = 12
y = 186
text = {remaining}
font = meta
color = text_muted
when = !radio
[text state]
right = 12
y = 186
text = {state}
font = meta
color = text_muted
color.live = signal
when = radio
[text output]
x = 70
y = 186
w = 180
align = center
text = {output}
font = meta
color = info
color.bitperfect = signal
gives_way_to = state
""",
    "header.layout": """[layout]
format = 1
[screen]
bg = none
[text title]
x = 12
y = 0
h = 28
valign = middle
text = {screen}
font = head
color = text
overflow = scroll
ends_before = status
[text battery]
right = 12
y = 0
h = 28
valign = middle
text = {battery}
font = meta
color = battery
[icons status]
y = 4
h = 20
left_of = battery
""",
    "list.layout": """[layout]
format = 1
[screen]
bg = bg
[list]
rows = 5
gap = 4
margin = 6
font = body
value_font = value
color = text
value_color = text_muted
artist_color = artist
icon_color = text_muted
mark_color = signal
selected_color = select_fg
[selection]
style = theme
bg = select_bg
radius = theme
""",    # Now Playing under a header taller than Fathom's (fathoms_layout picks it)
    "nowplaying-short.layout": """[layout]
format = 1
[screen]
bg = bg
[cover art]
x = 12
y = 6
size = 128
radius = theme
shadow = theme
[text title]
x = 160
y = 8
w = 150
h = 64
wrap = yes
text = {title}
font = title
color = text
[text artist]
x = 160
y = 74
w = 150
h = sub
valign = bottom
text = {artist}
font = body
color = artist
overflow = scroll
[text album]
x = 160
y = 98
w = 150
text = {album}
font = meta
color = album
overflow = scroll
[text format]
x = 160
between = album, next
h = 22
pad = 8
valign = caps
text = {format}
font = meta
color = chip_fg
bg = chip_bg
radius = pill
overflow = clip
[image favourite]
right_of = format, 10
file = heart.png
color = select_bg
when = favourite
[text next]
x = 12
y = 140
w = 296
text = {next}
font = meta
color = text_muted
[progress bar]
x = 12
y = 164
w = 296
h = 6
radius = 3
[text position]
x = 12
y = 176
text = {position}
font = meta
color = text_muted
color.scrubbing = signal
[text remaining]
right = 12
y = 176
text = {remaining}
font = meta
color = text_muted
when = !radio
[text state]
right = 12
y = 176
text = {state}
font = meta
color = text_muted
color.live = signal
when = radio
[text output]
x = 70
y = 176
w = 180
align = center
text = {output}
font = meta
color = info
color.bitperfect = signal
gives_way_to = state
""",
}

# Fathom's fonts: units per em, ascent, descent, line gap, capital height; the widths of the characters from the
# space to "~", for the text cut and for the titles' heavier cut; a width for every other character; the five text
# sizes (meta, body, sub, title, head) and how much bigger than meta a row's value is; the files' names
_ATKINSON = [280, 286, 301, 651, 592, 919, 731, 160, 299, 299, 485, 606, 210, 362, 210, 387, 648, 407, 548, 576,
             614, 588, 598, 510, 615, 595, 210, 210, 553, 628, 553, 480, 778, 626, 613, 645, 669, 569, 552, 694,
             694, 392, 512, 631, 541, 824, 693, 714, 592, 724, 614, 592, 558, 690, 593, 856, 623, 575, 607, 317,
             387, 344, 552, 372, 243, 525, 566, 485, 564, 538, 314, 558, 550, 252, 245, 492, 262, 845, 550, 548,
             566, 574, 349, 471, 326, 540, 461, 684, 481, 449, 460, 344, 237, 344, 555]
_ATKINSON_MEDIUM = [293, 293, 337, 697, 599, 939, 729, 180, 313, 313, 485, 601, 235, 366, 235, 408, 653, 420, 560, 586,
                    618, 596, 609, 521, 619, 585, 235, 235, 560, 621, 560, 507, 779, 647, 625, 650, 677, 580, 558, 704,
                    697, 405, 532, 644, 545, 838, 703, 727, 607, 737, 628, 599, 578, 688, 614, 868, 648, 605, 612, 326,
                    408, 344, 564, 383, 261, 536, 578, 495, 577, 548, 335, 572, 559, 271, 251, 518, 285, 860, 559, 559,
                    578, 584, 360, 486, 346, 551, 489, 707, 505, 478, 478, 359, 244, 359, 548]
_ARKPIXEL = [500, 400, 600, 600, 600, 800, 700, 400, 600, 600, 600, 600, 400, 600, 400, 500, 500, 500, 500, 500,
             500, 500, 500, 500, 500, 500, 400, 400, 400, 600, 400, 600, 600, 600, 600, 600, 600, 600, 600, 600,
             600, 400, 500, 600, 500, 800, 600, 600, 600, 600, 600, 600, 600, 600, 600, 800, 600, 600, 600, 600,
             500, 600, 400, 500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 400, 400, 500, 400, 600, 500, 500,
             500, 500, 400, 500, 500, 500, 600, 600, 600, 600, 500, 700, 400, 700, 600]
_GALMURI = [300, 200, 400, 600, 600, 600, 600, 200, 300, 300, 600, 600, 300, 400, 200, 400, 500, 400, 500, 500,
            500, 500, 500, 500, 500, 500, 400, 400, 400, 500, 400, 500, 700, 500, 500, 500, 500, 400, 400, 500,
            500, 200, 400, 500, 400, 600, 500, 500, 500, 500, 500, 500, 600, 500, 600, 600, 600, 600, 500, 300,
            400, 300, 400, 500, 300, 500, 500, 500, 500, 500, 400, 500, 500, 200, 400, 500, 300, 600, 500, 500,
            500, 500, 400, 500, 400, 500, 600, 600, 600, 500, 500, 400, 200, 400, 700]
# (the built-in pixel families: one weight, Home's icons on the pixel grid by default)
PIXEL_FAMILIES = ("arkpixel", "galmuri")
FAMILIES = {
    "atkinson": {"css": "'Atkinson Hyperlegible Next', 'Atkinson Hyperlegible', Arial, Helvetica, sans-serif",
                 "m": (1000, 984, -316, 0, 668), "adv": (_ATKINSON, _ATKINSON_MEDIUM), "other": 543, "weight": (400, 500),
                 "px": (15, 20, 18, 22, 16), "value_add": 1,
                 "files": ("AtkinsonHyperlegibleNext-Regular.ttf", "AtkinsonHyperlegibleNext-Medium.ttf")},
    "arkpixel": {"css": "'Ark Pixel 10px Proportional', 'Ark Pixel', 'Courier New', monospace",
                 "m": (1000, 1100, -300, 0, 700), "adv": (_ARKPIXEL, _ARKPIXEL), "other": 569, "weight": (400, 400),
                 "px": (20, 20, 20, 30, 20), "value_add": 0,
                 "files": ("ArkPixel-10px-Proportional.ttf", "ArkPixel-10px-Proportional.ttf")},
    "galmuri": {"css": "Galmuri7, 'Ark Pixel', 'Courier New', monospace",
                "m": (800, 950, -150, 0, 700), "adv": (_GALMURI, _GALMURI), "other": 538, "weight": (400, 400),
                "px": (16, 16, 16, 24, 16), "value_add": 0, "files": ("Galmuri7.ttf", "Galmuri7.ttf")},
    "vt323": {"css": "VT323, 'Courier New', monospace",
              "m": (1000, 800, -200, 0, 560), "adv": ([400] * 95, [400] * 95), "other": 400, "weight": (400, 400),
              "px": (20, 26, 24, 30, 22), "value_add": 0, "files": ("VT323-Regular.ttf", "VT323-Regular.ttf")},
}


def upper(s):
    """A text in capitals as the player writes it ("case = upper"): Latin (Latin-1, Extended-A), Greek and Cyrillic
    letters; the rest (ß, digits, signs) as they are, so it is never longer."""
    out = []
    for ch in s:
        u = ord(ch)
        if 0x61 <= u <= 0x7A or (0xE0 <= u <= 0xFE and u != 0xF7) or (0x3B1 <= u <= 0x3CB and u != 0x3C2) or 0x430 <= u <= 0x44F:
            u -= 0x20
        elif u == 0x3C2:
            u = 0x3A3
        elif 0x450 <= u <= 0x45F:
            u -= 0x50
        elif (0x100 <= u <= 0x137 or 0x14A <= u <= 0x177) and u & 1:
            u -= 1
        elif (0x139 <= u <= 0x148 or 0x179 <= u <= 0x17E) and not u & 1:
            u -= 1
        out.append(chr(u))
    return "".join(out)


def follow_frame(frames, at, most):
    """The frame of a strip that follows a value (an image's source): 0 to frames - 1 as at goes from 0 to most."""
    if frames < 1 or most <= 0 or at <= 0:
        return 0
    return frames - 1 if at >= most else at * frames // most


def ttf_metrics(d):
    """What a mock-up needs of a TrueType file: (units per em, ascent, descent, line gap, capital height,
    {code point: advance}). Raises on a file that isn't one."""
    n = struct.unpack(">H", d[4:6])[0]
    t = {}
    for i in range(n):
        tag, _, off, ln = struct.unpack(">4sIII", d[12 + 16 * i:28 + 16 * i])
        t[tag] = (off, ln)
    upm = struct.unpack(">H", d[t[b"head"][0] + 18:t[b"head"][0] + 20])[0]
    if not upm:
        raise ValueError("no units per em")
    h = t[b"hhea"][0]
    asc, desc, gap = struct.unpack(">hhh", d[h + 4:h + 10])
    nhm = struct.unpack(">H", d[h + 34:h + 36])[0]
    cap = 0
    if b"OS/2" in t:
        o = t[b"OS/2"][0]
        if struct.unpack(">H", d[o:o + 2])[0] >= 2 and t[b"OS/2"][1] >= 90:
            cap = struct.unpack(">h", d[o + 88:o + 90])[0]
    if cap <= 0:
        cap = int(asc * 0.7)
    hm = t[b"hmtx"][0]

    def adv(g):
        g = min(g, nhm - 1)
        return struct.unpack(">H", d[hm + 4 * g:hm + 4 * g + 2])[0]
    c = t[b"cmap"][0]
    best = None
    for i in range(struct.unpack(">H", d[c + 2:c + 4])[0]):
        pid, eid, off = struct.unpack(">HHI", d[c + 4 + 8 * i:c + 12 + 8 * i])
        fmt = struct.unpack(">H", d[c + off:c + off + 2])[0]
        rank = 3 if fmt == 12 else 2 if fmt == 4 else 0
        if rank and (best is None or rank > best[0]):
            best = (rank, c + off, fmt)
    glyph = {}
    if best and best[2] == 12:
        o = best[1]
        for i in range(min(struct.unpack(">I", d[o + 12:o + 16])[0], 20000)):
            a, b, g = struct.unpack(">III", d[o + 16 + 12 * i:o + 28 + 12 * i])
            for cp in range(a, min(b, a + 4096) + 1):
                if cp < 0x3000:
                    glyph[cp] = g + cp - a
    elif best:
        o = best[1]
        segx2 = struct.unpack(">H", d[o + 6:o + 8])[0]
        ends = o + 14
        starts = ends + segx2 + 2
        deltas = starts + segx2
        ranges = deltas + segx2
        for i in range(segx2 // 2):
            b = struct.unpack(">H", d[ends + 2 * i:ends + 2 * i + 2])[0]
            a = struct.unpack(">H", d[starts + 2 * i:starts + 2 * i + 2])[0]
            dl = struct.unpack(">h", d[deltas + 2 * i:deltas + 2 * i + 2])[0]
            ro = struct.unpack(">H", d[ranges + 2 * i:ranges + 2 * i + 2])[0]
            for cp in range(a, b + 1):
                if cp == 0xFFFF or cp >= 0x3000:
                    continue
                if ro == 0:
                    g = (cp + dl) & 0xFFFF
                else:
                    q = ranges + 2 * i + ro + 2 * (cp - a)
                    g = struct.unpack(">H", d[q:q + 2])[0]
                    if g:
                        g = (g + dl) & 0xFFFF
                if g:
                    glyph[cp] = g
    return upm, asc, desc, gap, cap, {cp: adv(g) for cp, g in glyph.items()}


class Face:
    """One cut of a font: its measures as the player's text drawing has them (LVGL's tiny_ttf)."""

    def __init__(self, css, weight, m, adv, other, embed=None):
        self.css, self.weight, self.embed = css, weight, embed          # embed: (family name, base64 of the file)
        self.upm, self.asc, self.desc, self.gap, self.cap = m
        self.adv, self.other = adv, other                              # 95 widths from the space on, or {code point: width}
        # (a width for each code point it has, looked up once a letter; and each text's measured once a size)
        self._adv = adv if isinstance(adv, dict) else dict(zip(range(32, 127), adv))
        self._widths = {}

    def lh(self, px):                       # a line's height
        return int(px * (self.asc - self.desc + self.gap) / self.upm)

    def base(self, px):                     # the baseline, from the line's foot
        return int(px * (self.gap - self.desc) / self.upm)

    def cap_h(self, px):
        return max(1, int(round(px * self.cap / self.upm)))

    def cap_top(self, px):                  # where capitals start below the line's top
        return self.lh(px) - self.base(px) - self.cap_h(px)

    def width(self, text, px):
        w = self._widths.get((text, px))
        if w is None:
            get, other = self._adv.get, self.other
            w = self._widths[text, px] = int(-(-sum([get(cp, other) for cp in map(ord, text)]) * px // self.upm))
        return w


class Spaced:
    """A face with letter_space px between letters (as LVGL: after each but the last) and line_space px
    between lines: what a text with those keys measures."""

    def __init__(self, face, letter, line):
        self.face, self.ls, self.lsp = face, letter, line

    def __getattr__(self, k):
        return getattr(self.face, k)

    def width(self, text, px):
        w = self.face.width(text, px)
        return w + self.ls * (len(text) - 1) if len(text) > 1 else w


def pitch(face, px):
    """From one line's top to the next's: a line, and the text's line_space."""
    return face.lh(px) + getattr(face, "lsp", 0)


def lines_h(face, px, n):
    return n * face.lh(px) + (n - 1) * getattr(face, "lsp", 0)


def lines_in(face, px, h):
    """How many lines a box h px high holds (at least one)."""
    p = pitch(face, px)
    return max(1, (h + getattr(face, "lsp", 0)) // p) if p > 0 else 1


def embedded_face(path, family, css):
    """A Face measured from the TrueType file at path, to be embedded in the sheet as the font family (css: what
    a viewer draws in without it); None if there is no such file, or it can't be read."""
    if not path or not os.path.isfile(path):
        return None
    try:
        with open(path, "rb") as f:
            data = f.read()
        m = ttf_metrics(data)
    except (OSError, KeyError, struct.error, IndexError, ValueError):
        return None
    xs = sorted(m[5].values())
    return Face("'%s', %s" % (family, css), 400, m[:5], m[5], xs[len(xs) // 2] if xs else 500,
                (family, base64.b64encode(data).decode("ascii")))


class ThemeFonts:
    """A theme's text sizes: (face, px) for a role's name ("meta", "body", "sub", "title", "head", "value") or a px."""

    def __init__(self, theme, folder, fonts_dir):
        fam = FAMILIES.get(theme["font"], FAMILIES["atkinson"])
        self.px = dict(zip(ROLES, FAMILIES["atkinson"]["px"] if theme["font_file"] else fam["px"]))
        self.px.update(theme["font_px"])
        self.value_add = 0 if theme["font_file"] else fam["value_add"]
        self.faces = []
        own = (theme["font_file"], theme["font_file_title"] or theme["font_file"]) if theme["font_file"] else None
        for i in range(2):
            path = os.path.join(folder, as_path(own[i])) if own and folder else \
                os.path.join(fonts_dir, fam["files"][i]) if fonts_dir and not own else None
            self.faces.append(embedded_face(path, "fathom-mock-%d" % i, fam["css"]) or
                              Face(fam["css"], fam["weight"][i], fam["m"], fam["adv"][i], fam["other"]))
        if self.faces[0].embed and self.faces[1].embed and self.faces[0].embed[1] == self.faces[1].embed[1]:
            self.faces[1] = self.faces[0]
        # the theme's [font] extra, for texts with face = extra
        extra = theme.get("font_file_extra")
        self.extra = embedded_face(os.path.join(folder, as_path(extra)) if extra and folder else None, "fathom-mock-x", fam["css"])

    def get(self, font, face="main"):
        if isinstance(font, int):
            return (self.extra if face == "extra" and self.extra else self.faces[0]), font
        if font == "value":
            return self.faces[0], self.px["meta"] + self.value_add
        return self.faces[1 if font in ("title", "head") else 0], self.px[font]


# What the calls say in the mock-up's pictures of Now Playing, and the states that hold
# (every artist, album, song and station here is made up: the sheets are shared)
_SONG = {"title": "Lantern Weather", "artist": "Mina Okafor", "album": "Afterglow", "position": "1:27",
         "remaining": "-2:12", "length": "3:39", "format": "FLAC 16/44.1", "codec": "FLAC", "bits": "16", "rate": "44.1",
         "output": "Headphones", "next": "Next: Copper Sky · Mina Okafor", "next_title": "Copper Sky · Mina Okafor",
         "queue": "3/12", "index": "3", "count": "12", "track": "4", "disc": "1", "year": "2001", "state": "Playing",
         "clock": "14:05", "battery": "86%", "screen": "Playing · 3/12", "sleep": "", "volume": "60", "volume_db": "-20",
         "album_artist": "Mina Okafor", "genre": "Dream Pop", "composer": "Mina Okafor", "bitrate": "912",
         "file": "04 Lantern Weather.flac", "folder": "Afterglow", "date": "3 Dec", "weekday": "Thursday",
         "next_artist": "Mina Okafor", "next_album": "Afterglow", "percent": "39", "clock24": "14:05", "clock12": "2:05 PM",
         "lyric": "the lamps come on along the quay", "lyric_next": "and every window keeps a little light"}
# (the states a song with every tag has: what {artist}, {year} ... say)
_TAGS = {"artist", "album", "track", "disc", "year", "album_artist", "genre", "composer", "bitrate", "bits"}
# ...and Now Playing's that hold for the song as the header tells it over the lists (playing or paused: those are
# every screen's)
_PLAYS = {"active", "cover", "next", "queue", "lossless", "lyric"} | _TAGS
# (each shows some of the indicators lit and some not: shuffle, repeat, Hi-Res, a favourite, a key held)
_HIRES = dict(_SONG, format="FLAC 24/96", bits="24", rate="96", bitrate="2650")
SCENES = [
    ("Now Playing", _SONG, {"active", "playing", "cover", "next", "queue", "shuffle", "wifi", "lossless", "headphones",
                            "lyric"} | _TAGS,
     (87, 219, None)),
    ("Now Playing, paused", dict(_HIRES, state="Paused"), {"active", "paused", "cover", "next", "queue", "repeat", "wifi", "lossless",
                                                        "hires", "headphones", "favourite", "lyric"} | _TAGS, (87, 219, None)),
    ("Now Playing, seeking", dict(_HIRES, state="Paused", position="2:10", remaining="-1:29", percent="59"),
     {"active", "paused", "cover", "next", "queue", "repeat", "wifi", "scrubbing", "lossless", "hires", "headphones",
      "favourite", "lyric"} | _TAGS, (87, 219, 130)),
    ("Now Playing, Next held, a long one", dict(_SONG, position="62:45", remaining="-12:17", length="75:02", percent="83",
                                                 title="Driftwood Radio Hour (Live, the Second Night)", lyric="", lyric_next=""),
     {"active", "playing", "cover", "next", "queue", "shuffle", "repeat_one", "wifi", "next_key", "headphones", "eq"} | _TAGS,
     (3765, 4502, None)),
    ("Now Playing, radio", dict(_SONG, title="Harbour Radio", artist="A song on the radio", album="Some Artist", position="0:42",
                                remaining="", length="", state="Live", next="Next: Night Signal FM",
                                next_title="Night Signal FM", queue="1/4", index="1", count="4", track="", disc="",
                                year="", format="AAC 44.1", codec="AAC", bits="", screen="Radio", album_artist="", genre="",
                                composer="", bitrate="128", file="", folder="", next_artist="", next_album="", percent="",
                                lyric="", lyric_next=""),
     {"active", "playing", "radio", "live", "next", "queue", "wifi", "headphones", "artist", "album", "bitrate"}, (0, 0, None)),
    ("Now Playing, nothing playing", dict({k: "" for k in _SONG}, title="Nothing playing", state="Stopped",
                                          artist="Choose an album, or Shuffle all songs", clock="14:05", battery="86%",
                                          screen="Playing", date="3 Dec", weekday="Thursday", clock24="14:05",
                                          clock12="2:05 PM"),
     {"stopped", "wifi", "headphones"}, (0, 0, None)),
]
# ...and the lists: (the picture's name, the header's title, Home's layout or the lists', the row selected, the row
# that is playing, rows of (name, what follows it on its line, value at the right, has an icon))
# ([icon_images]: the icon each of Home's items has, by its name)
MOCK_ICON_KEYS = {"Now playing": "now_playing", "Shuffle all songs": "shuffle", "Search": "search", "Albums": "albums",
                  "Artists": "artists", "Album artists": "album_artists", "Songs": "songs", "Playlists": "playlists",
                  "Favourites": "favourites", "Recently added": "recent", "History": "history", "Radio": "radio",
                  "Genres": "genres", "Folders": "folders", "Podcasts": "podcasts", "Settings": "settings"}
MOCK_LISTS = [
    ("Home", "Fathom", "home.layout", 3, None,
     [("Now playing", "Lantern Weather", "", True), ("Shuffle all songs", "", "", True), ("Search", "", "", True),
      ("Albums", "", "", True), ("Artists", "", "", True), ("Album artists", "", "", True), ("Songs", "", "", True),
      ("Playlists", "", "", True), ("Favourites", "", "", True), ("Recently added", "", "", True),
      ("History", "", "", True), ("Radio", "", "", True), ("Genres", "", "", True), ("Folders", "", "", True),
      ("Podcasts", "", "", True), ("Settings", "", "", True)]),
    ("Albums", "‹ Albums", "albums.layout", 2, 1,
     [("Achromatic", "Lumen Twelve", "", False), ("Afterglow", "Mina Okafor", "", False),
      ("All the Small Hours", "The Paper Moths", "", False), ("Ash and Cedar", "Ruth & the Vessels", "", False),
      ("At the Edge of the Map, and a Little Beyond It", "Odile Brun", "", False),
      ("Aurora Loop", "Kestrel Vale", "", False), ("Brass Weather", "The Quiet Engines", "", False),
      ("Bright Static", "Glass Harbour", "", False), ("Cartographies", "Odile Brun", "", False),
      ("Chalk Lines", "Northbound Choir", "", False), ("Copper Rain", "Lumen Twelve", "", False),
      ("Driftwood Radio Hour (Live, the Second Night)", "Harbour Street Players", "", False),
      ("Dusk Market", "Mina Okafor", "", False), ("Equinox Tapes", "Kestrel Vale", "", False),
      ("Ferry Lights", "Ruth & the Vessels", "", False), ("Field Notes", "The Paper Moths", "", False)]),
    ("An album's songs", "‹ Afterglow", "songs.layout", 1, 0,    # (the song playing, not selected: how a theme marks it shows)
     [("Lantern Weather", "", "4:01", False), ("Copper Sky", "", "4:55", False), ("Rain on Tin", "", "3:38", False),
      ("Hold the Light", "", "3:59", False), ("Small Hours", "", "3:45", False),
      ("Monsoon", "", "4:12", False), ("Paper Boats", "", "4:30", False), ("Night Kitchen", "", "3:21", False),
      ("Tidewater", "", "4:08", False), ("Long Way Round", "", "3:50", False), ("Marigold", "", "4:17", False),
      ("Window Seat", "", "3:33", False), ("Undertow", "", "2:58", False), ("Saltwater Letters", "", "4:44", False),
      ("Last Ferry Home", "", "3:27", False), ("Slow Weather", "", "5:02", False)]),
    ("Settings, a page", "‹ Interface", "settings.layout", 0, None,
     [("Theme", "", "This theme ›", False), ("Home screen items", "", "›", False),
      ("Covers in lists", "", "Albums", False), ("Cover flow", "", "Off", False),
      ("Artist names in Albums", "", "On", False), ("Language", "", "English", False),
      ("Language packs", "", "›", False)]),
]
# ...and two more, drawn only for a theme with its own artists.layout or stations.layout
MOCK_KIND_LISTS = [
    ("Artists", "‹ Artists", "artists.layout", 2, None,
     [("Glass Harbour", "", "", False), ("Harbour Street Players", "", "", False), ("Kestrel Vale", "", "", False),
      ("Lumen Twelve", "", "", False), ("Mina Okafor", "", "", False), ("Northbound Choir", "", "", False),
      ("Odile Brun", "", "", False), ("Ruth & the Vessels", "", "", False), ("The Paper Moths", "", "", False),
      ("The Quiet Engines", "", "", False), ("Tomasz Wilde and the Long Afternoons", "", "", False),
      ("Vera Lind", "", "", False), ("Wren Atlas", "", "", False), ("Yellow Kite", "", "", False),
      ("Zinnia", "", "", False), ("Zoltan & the Snow", "", "", False)]),
    ("Radio", "‹ Radio", "stations.layout", 1, 0,
     [("Harbour Radio", "", "", False), ("Night Signal FM", "", "", False), ("Coastline Jazz", "", "", False),
      ("Static & Bloom", "", "", False), ("Morning Tide", "", "", False), ("Lowland Folk", "", "", False),
      ("Deep Current", "", "", False), ("Paper Lantern FM", "", "", False), ("Slow Orbit", "", "", False),
      ("Tin Roof Sessions", "", "", False), ("Weathervane", "", "", False), ("Kite String Radio", "", "", False)]),
]
MOCK_NUMBERED = ("Albums", "An album's songs", "Artists")   # the lists a layout's "number = yes" numbers (not Home, Settings, Radio)
MOCK_COVERS = ("Albums", "Radio")    # ...and where the player shows covers or pictures (Albums, as it does unless told otherwise; stations)


def mock_opens(label, row):
    """Whether a mock-up's row opens more (as the player's: Home's lists, an album's songs, a Settings page)."""
    name, _, value, _ = row
    if label == "Home":
        return name not in ("Now playing", "Shuffle all songs")
    if label == "Settings, a page":
        return value.endswith("\u203a")
    return label in ("Albums", "Artists")


def row_flags(i, sel, current, opens=False):
    """The states of a list's row (or Home's tile) i: selected, what plays, every other one, one that opens more."""
    flags = set()
    if opens:
        flags.add("opens_more")
    if i == sel:
        flags.add("selected")
    if i == current:
        flags.add("current")
    if i & 1:
        flags.add("odd")
    return flags


def _esc(text):
    return text.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace('"', "&quot;")


# The values the mock-up's bars, dials and strips show of a source other than the song's place: a volume, a battery,
# and a moment of music's level (both channels, the left, the right)
SAMPLES = {"volume": 60, "battery": 86, "level": 72, "level_left": 76, "level_right": 66}


def sample(src, bar, flags=()):
    """(at, of how much) a source is at in the mock-up: the song's place is the scene's (bar)."""
    if src.startswith("level") and "playing" not in flags:
        return 0, 100                        # (the music's level: 0 unless it plays)
    return (bar[0], bar[1]) if src == "position" else (SAMPLES[src], 100)


def _hex(rgb):
    return "#%06X" % (rgb & 0xFFFFFF)


class _Mock:
    """One theme's sheet, as SVG text."""

    def __init__(self, theme, folder, fonts_dir, layouts):
        self.t, self.folder, self.layouts = theme, folder, layouts
        self.own = set()                    # the list layouts the theme has itself (Artists and Radio are drawn for those)
        self.header = STANDARD_HEADER       # the header its screens have (its header.layout's, if that is used)
        self.f = ThemeFonts(theme, folder, fonts_dir)
        self.pics = {}                      # a picture's name -> (its id in the sheet, w, h)
        self.defs = []
        self.grads = {}                      # (from, to, which way) -> a gradient's id in the sheet
        self.clip = 0
        self.flow = {}                       # (view(): where what is placed below a text ends up)

    # --- small things
    def rgb(self, c):
        return _hex(_rgb(c, self.t))

    def paint(self, c, to=None, gradient="vertical"):
        """A fill: one colour, or one that runs from c to `to` (top to bottom, or left to right); None: none."""
        if c is None:
            return None
        if to is None:
            return self.rgb(c)
        key = (self.rgb(c), self.rgb(to), gradient)
        if key not in self.grads:
            self.grads[key] = "grad%d" % len(self.grads)
            x2, y2 = (1, 0) if gradient == "horizontal" else (0, 1)
            self.defs.append('<linearGradient id="%s" x1="0" y1="0" x2="%d" y2="%d"><stop offset="0" stop-color="%s"/>'
                             '<stop offset="1" stop-color="%s"/></linearGradient>' % (self.grads[key], x2, y2, key[0], key[1]))
        return "url(#%s)" % self.grads[key]

    def radius(self, r):                    # as the player: square unless the theme's corners are round
        if self.t["corner"] != "round":
            return 0
        if r == "theme":
            return 0 if self.t["selection_bar"] else self.t["radius"]
        return 999 if r == "pill" else r

    def rect(self, x, y, w, h, fill, r=0, opacity=100, stroke=None, sw=0):
        if w <= 0 or h <= 0:
            return ""
        r = min(r, w / 2.0, h / 2.0)
        out = '<rect x="%g" y="%g" width="%g" height="%g"' % (x + sw / 2.0, y + sw / 2.0, w - sw, h - sw)
        out += ' fill="%s"' % (fill if fill else "none")
        if r:
            out += ' rx="%g"' % r
        if stroke:
            out += ' stroke="%s" stroke-width="%d"' % (stroke, sw)
        if opacity < 100:
            out += ' opacity="%.2f"' % (opacity / 100.0)
        return out + "/>"

    def sliced(self, name, x, y, w, h, k):
        """A picture stretched to w x h, k px at each side kept ([selection] slice): nine pieces."""
        self.picture(name, 0, 0)
        p = self.pics.get(name)
        if not p:
            return ""
        pid, sw, sh = p
        kx, ky = min(k, (sw - 1) // 2, (w - 1) // 2), min(k, (sh - 1) // 2, (h - 1) // 2)
        out = []
        for (dx, dw, ox, ow) in ((0, kx, 0, kx), (kx, w - 2 * kx, kx, sw - 2 * kx), (w - kx, kx, sw - kx, kx)):
            for (dy, dh, oy, oh) in ((0, ky, 0, ky), (ky, h - 2 * ky, ky, sh - 2 * ky), (h - ky, ky, sh - ky, ky)):
                if dw > 0 and dh > 0 and ow > 0 and oh > 0:
                    out.append('<svg x="%d" y="%d" width="%d" height="%d" viewBox="%d %d %d %d" preserveAspectRatio="none">'
                               '<use href="#%s"/></svg>' % (x + dx, y + dy, dw, dh, ox, oy, ow, oh, pid))
        return "".join(out)

    def selection(self, l, x, y, w, h, r, notched=False):
        """The selection behind a row or a tile: its picture (stretched with slice), its colour, or a line round it or under
        it; and a line at its edge."""
        out = []
        if l.sel_image and self.pic_size(l.sel_image)[0]:
            if l.sel_slice:
                out.append(self.sliced(l.sel_image, x, y, w, h, l.sel_slice))
            else:
                self.clip += 1
                out.append('<clipPath id="clip%d"><rect x="%d" y="%d" width="%d" height="%d"/></clipPath><g clip-path="url(#clip%d)">%s</g>' %
                           (self.clip, x, y, w, h, self.clip, self.picture(l.sel_image, x, y)[0]))
        elif l.sel_style == "outline":
            out.append(self.rect(x, y, w, h, None, r, 100, self.rgb(l.sel_bg), l.sel_line))
        elif l.sel_style == "underline":
            out.append(self.rect(x, y + h - l.sel_line, w, l.sel_line, self.rgb(l.sel_bg)))
        elif l.sel_style == "none":        # nothing behind it: only its words' colour, weight and place
            pass
        elif l.sel_style == "lines":       # a line above and a line below
            out.append(self.rect(x, y, w, l.sel_line, self.rgb(l.sel_bg)))
            out.append(self.rect(x, y + h - l.sel_line, w, l.sel_line, self.rgb(l.sel_bg)))
        else:
            out.append(self.rect(x, y, w, h, self.paint(l.sel_bg, l.sel_bg_to, l.sel_gradient), r))
            if notched:                      # the stepped corners: a notch at each (not a bar's)
                for nx, ny in ((x, y), (x + w - 4, y), (x, y + h - 4), (x + w - 4, y + h - 4)):
                    out.append(self.rect(nx, ny, 4, 4, self.rgb(l.bg)))
        if l.sel_edge != "none":
            ew = l.sel_edge_w
            out.append(self.rect(x if l.sel_edge == "left" else x + w - ew, y, ew, h, self.rgb(l.sel_edge_color)))
        return "".join(out)

    def picture(self, name, x, y, opacity=100):
        """A picture of the theme's, at its own size; nothing if it can't be read (the checker says so)."""
        if not name or not self.folder:
            return "", 0, 0
        if name not in self.pics:
            path = os.path.join(self.folder, *as_path(name).split("/"))
            info = png_info(path) if os.path.isfile(path) else None
            if info is None or info[0] > SCREEN_W or info[1] > SCREEN_H:
                self.pics[name] = None
            else:
                pid = "pic%d" % len(self.pics)
                data = base64.b64encode(open(path, "rb").read()).decode("ascii")
                self.defs.append('<image id="%s" width="%d" height="%d" href="data:image/png;base64,%s"/>' %
                                 (pid, info[0], info[1], data))
                self.pics[name] = (pid, info[0], info[1])
        p = self.pics[name]
        if p is None:
            return "", 0, 0
        o = ' opacity="%.2f"' % (opacity / 100.0) if opacity < 100 else ""
        return '<use href="#%s" x="%g" y="%g"%s/>' % (p[0], x, y, o), p[1], p[2]

    def icon_picture(self, l, name, x, y, room_w, room_h, ink):
        """[icon_images]: the layout's own picture for a mock-up row's icon (its name: Home's items), centred in a
        place of room_w x room_h at x, y, tinted in ink with tint = yes; "" where it has none or it doesn't fit."""
        key = MOCK_ICON_KEYS.get(name)
        pic = l.icon_images.get(key) if key else None
        pw, ph = self.pic_size(pic) if pic else (0, 0)
        if not pw or pw > room_w or ph > room_h:
            return ""
        use = self.picture(pic, x + (room_w - pw) // 2, y + (room_h - ph) // 2)[0]
        if not l.icon_tint:
            return use
        tints = self.__dict__.setdefault("tints", {})
        if ink not in tints:                 # (one colour over the picture's own shape: its transparency kept)
            tints[ink] = "tint%d" % len(tints)
            self.defs.append('<filter id="%s"><feFlood flood-color="%s"/><feComposite in2="SourceGraphic" operator="in"/></filter>'
                             % (tints[ink], ink))
        return '<g filter="url(#%s)">%s</g>' % (tints[ink], use)

    def icon_col(self, l, row_h):
        """A list's icons' column: 22 px, or its widest [icon_images] picture that fits a row (ui.c's icon_col)."""
        w = 22
        for pic in l.icon_images.values():
            pw, ph = self.pic_size(pic)
            if pw <= ICON_IMAGE_W_MAX and ph <= row_h:
                w = max(w, pw)
        return w

    def pic_size(self, name):
        self.picture(name, 0, 0)
        p = self.pics.get(name)
        return (p[1], p[2]) if p else (0, 0)

    def fit(self, text, face, px, room):
        """A text cut with "..." to the room it has, as a label does."""
        if room <= 0 or face.width(text, px) <= room:
            return text
        while text and face.width(text + "...", px) > room:
            text = text[:-1]
        return text.rstrip() + "..."

    def text(self, string, face, px, x, baseline, fill, anchor="start", opacity=100):
        w = face.width(string, px)
        out = '<text x="%g" y="%g" font-family="%s" font-size="%d" fill="%s"' % (x, baseline, _esc(face.css), px, fill)
        if face.weight != 400:
            out += ' font-weight="%d"' % face.weight
        if anchor != "start":
            out += ' text-anchor="%s"' % anchor
        if not face.embed and len(string) > 1 and w > 0:
            # (drawn in whatever font is there: made as wide as the real one would be, so the layout holds)
            out += ' textLength="%d" lengthAdjust="spacingAndGlyphs"' % w
        elif getattr(face, "ls", 0) and len(string) > 1:
            out += ' letter-spacing="%d"' % face.ls
        if opacity < 100:
            out += ' opacity="%.2f"' % (opacity / 100.0)
        return out + ' xml:space="preserve">%s</text>' % _esc(string)

    # --- a layout of elements (Now Playing, the header)
    def face_of(self, e):
        """A text's face and px, with its letter_space and line_space."""
        face, px = self.f.get(e.font, e.face)
        return (Spaced(face, e.letter_space, e.line_space), px) if e.letter_space or e.line_space else (face, px)

    def shown(self, e, flags):
        return all((flag in flags) != neg for flag, neg in e.when)

    def state(self, e, prop, flags, base):
        for p, flag, neg, value in e.states:
            if p == prop and (flag in flags) != neg:
                base = value
        return base

    def shift(self, e, flags):
        """How far its states move it (x.playing = 40: from its own x to 40), px right and down."""
        x, r, y, b = (self.state(e, k, flags, None) for k in ("x", "right", "y", "bottom"))
        dx = x - e.x if x is not None else e.right - r if r is not None else 0
        dy = y - e.y if y is not None else e.bottom - b if b is not None else 0
        return dx, dy

    def moved(self, e, flags, svg):
        dx, dy = self.shift(e, flags)
        return '<g transform="translate(%d,%d)">%s</g>' % (dx, dy, svg) if (dx or dy) and svg else svg

    def expand(self, tmpl, vals):
        out, i = "", 0
        while i < len(tmpl):
            if tmpl[i] != "{":
                out += tmpl[i]
                i += 1
            elif tmpl[i + 1:i + 2] == "{":
                out += "{"
                i += 2
            else:
                end = tmpl.find("}", i)
                if end < 0:
                    break
                out += vals.get(tmpl[i + 1:end], "")
                i = end + 1
        return out

    def text_top(self, l, e):
        face, px = self.f.get(e.font, e.face)
        lh = face.lh(px)
        x, y, w, h = place(e, l.W, l.H, -1, -1)
        if e.y is None and e.bottom is not None and h < 0:   # from the bottom: one line, or the most it may take
            y = l.H - e.bottom - (lines_h(face, px, e.lines) if e.lines else lh)
        if e.below:                          # under the most the text above can take (view() moves it up)
            y = self.top_of(l, e.below) + self.full_h(l, e.below) + e.below_gap
        if e.between:
            a, b = e.between
            fa, pa = self.f.get(a.font, a.face)
            fb, pb = self.f.get(b.font, b.face)
            base = self.text_top(l, a) + fa.lh(pa) - fa.base(pa)
            y = (base + self.text_top(l, b) + fb.cap_top(pb)) // 2 - h // 2 + 1
        if e.h_font:
            fr, pr = self.f.get(e.h_font)
            room = fr.lh(pr)
            y += room - lh if e.valign == "bottom" else (room - lh) // 2 if e.valign == "middle" else 0
        return y

    def top_of(self, l, e):
        """Where an element starts down the screen, before anything moves it: a text's line, a box's or picture's top."""
        if e.kind == "text":
            return self.text_top(l, e)
        if e.below:
            return self.top_of(l, e.below) + self.full_h(l, e.below) + e.below_gap
        pw, ph = self.pic_size(e.file) if e.kind == "image" else (0, 0)
        return place(e, l.W, l.H, pw, ph)[1]

    def full_h(self, l, e):
        """How tall an element is at most: a text's lines, the h it was given, or a line; a box's or picture's h."""
        if e.kind != "text":
            pw, ph = self.pic_size(e.file) if e.kind == "image" else (0, 0)
            return max(0, place(e, l.W, l.H, pw, ph)[3])
        face, px = self.face_of(e)
        if e.lines:
            return lines_h(face, px, e.lines)
        x, y, w, h = place(e, l.W, l.H, -1, -1)
        return h if h > 0 and not e.h_font else face.lh(px)

    def wrap(self, string, face, px, room, most):
        """A wrapped text's lines, as many as fit (the last cut with dots)."""
        lines, cur = [], ""
        for word in string.split(" "):
            trial = (cur + " " + word).strip()
            if cur and face.width(trial, px) > room:
                lines.append(cur)
                cur = word
            else:
                cur = trial
        lines.append(cur)
        if len(lines) > most:
            lines = lines[:most - 1] + [self.fit(" ".join(lines[most - 1:]), face, px, room)]
        return [self.fit(ln, face, px, room) for ln in lines]

    def view(self, l, vals, flags, bar):
        """A layout's elements as the player would draw them: SVG, in the layout's own coordinates. Each text
        drawn is noted in self.drawn, for fit_notes."""
        self.drawn = []
        out = []
        if l.bg is not None:
            out.append(self.rect(0, 0, l.W, l.H, self.paint(l.bg, l.bg_to, l.gradient)))
        out.append(self.picture(l.image, 0, 0)[0])
        # the texts first: what each says and how wide, for the elements placed by them
        info = self.texts_said(l, vals, flags)
        icon_x = self.placed_by_texts(l, info)
        hidden = self.given_way(l, info)
        self.flow_below(l, info, hidden, flags)
        for e in sorted(l.el, key=lambda e: e.kind != "backdrop"):   # (a backdrop under everything else)
            svg = self.view_one(l, e, flags, bar, info, hidden, icon_x) if self.shown(e, flags) else ""
            if svg:
                out.append(self.moved(e, flags, svg))
        return "".join(out)

    def texts_said(self, l, vals, flags):
        """{a text's name: what it says (s), its face and px, its box (x, w, h) and its letters' width (tw)} for the
        texts that show in the states flags and say something."""
        info = {}
        for e in l.el:
            if e.kind != "text" or not self.shown(e, flags):
                continue
            string = self.expand(as_text(self.state(e, "text", flags, e.text) or ""), vals)
            if e.upper:
                string = upper(string)
            if not string:
                continue
            face, px = self.face_of(e)
            x, y, w, h = place(e, l.W, l.H, -1, -1)
            info[e.id] = {"s": string, "face": face, "px": px, "x": x, "w": w, "h": h, "tw": face.width(string, px)}
        return info

    def span(self, l, info, e):
        """Where a text's letters are across the screen: (from, to)."""
        i = info.get(e.id)
        if i is None:                        # (nothing to say: where it would start)
            x = place(e, l.W, l.H, 0, 0)[0]
            return (l.W - e.right, l.W - e.right) if e.x is None else (x, x)
        tw = i["tw"]
        if i["w"] > 0:
            room = i["w"] - 2 * e.pad
            tw = min(tw, room)
            a = i["x"] + e.pad + ((room - tw) // 2 if e.align == "center" else room - tw if e.align == "right" else 0)
        elif e.x is not None:
            a = i["x"] + e.pad
        else:
            a = l.W - e.right - e.pad - tw
        return a, a + tw

    def placed_by_texts(self, l, info):
        """The icons' row placed left of its text (left_of), and the texts' widths that end before another text or
        the icons (ends_before, into info); {the icons' name: where they start across}."""
        icons_w, icon_x = 3 * 14 + 2 * 6, {}
        for e in l.el:
            if e.kind == "icons":
                x, y, w, h = place(e, l.W, l.H, 0, 0)
                if e.left_of is not None:
                    x = self.span(l, info, e.left_of)[0] - (e.space if e.left_of.id in info else 0) - w
                icon_x[e.id] = x
                icons_w = 3 * 14 + 2 * e.gap
        for e in l.el:
            if e.kind == "text" and e.ends_before is not None and e.id in info:
                o = e.ends_before
                a = icon_x[o.id] + ICONS_W - icons_w if o.kind == "icons" else self.span(l, info, o)[0]
                info[e.id]["w"] = max(1, a - e.space - info[e.id]["x"])
        return icon_x

    def given_way(self, l, info):
        """The texts that give way to another (gives_way_to) that they would touch: not drawn."""
        hidden = set()
        for e in l.el:
            if e.kind == "text" and e.gives_way is not None and e.id in info and e.gives_way.id in info:
                a0, a1 = self.span(l, info, e)
                b0, b1 = self.span(l, info, e.gives_way)
                if a1 + 6 > b0 and b1 + 6 > a0:
                    hidden.add(e.id)
        return hidden

    def flow_below(self, l, info, hidden, flags):
        """Where what is placed below a text (or a box or picture) starts down the screen, into self.flow: under the
        lines the text takes, or in its place when it shows nothing."""
        self.flow = {}
        for e in l.el:
            if e.kind == "text" and e.lines and e.y is None and e.bottom is not None and not e.below:
                if e.id in info and e.id not in hidden:   # (its last line stays; the first as high as it takes)
                    self.flow[e.id] = l.H - e.bottom - self.used_h(info[e.id], e)
                continue
            if not e.below:
                continue
            t = e.below
            ty = self.flow.get(t.id, self.top_of(l, t))
            if t.kind != "text":
                if self.shown(t, flags):
                    ty += self.full_h(l, t) + e.below_gap
            elif t.id in info and t.id not in hidden:
                ty += self.used_h(info[t.id], t) + e.below_gap
            self.flow[e.id] = ty

    def used_h(self, i, t):
        """How tall a text's letters are now: the lines it takes (a title on one line or two), or its box, or a line."""
        lh = i["face"].lh(i["px"])
        if t.wrap or t.lines:
            h = lines_h(i["face"], i["px"], t.lines) if t.lines else i["h"]
            used = lines_h(i["face"], i["px"], len(self.wrap(i["s"], i["face"], i["px"], i["w"] - 2 * t.pad,
                                                             t.lines or lines_in(i["face"], i["px"], h))))
            return min(used, h) if h > 0 else used
        return i["h"] if i["h"] > 0 and not t.h_font else lh

    def view_one(self, l, e, flags, bar, info, hidden, icon_x):
        """One element of view(), as SVG."""
        opacity = self.state(e, "opacity", flags, e.opacity)
        if e.kind == "box":
            x, y, w, h = place(e, l.W, l.H, 0, 0)
            y = self.flow.get(e.id, y)
            bg = self.state(e, "bg", flags, e.bg)
            return self.rect(x, y, w, h, self.paint(bg, e.bg_to, e.gradient), self.radius(e.radius), opacity,
                             self.border_ink(e, flags), e.border)
        if e.kind == "image":
            name = self.state(e, "file", flags, e.file)
            pw, ph = self.pic_size(name)
            if e.frames:                     # a strip: a frame (the first, or the one its source is at), in a window a frame big
                pw //= e.columns
                ph //= e.steps or (e.frames + e.columns - 1) // e.columns
            x, y, w, h = place(e, l.W, l.H, pw, ph)
            y = self.flow.get(e.id, y)
            if e.right_of is not None:       # after a text's box (a chip's padding too), centred on it
                t = e.right_of
                x = self.span(l, info, t)[1] + t.pad + e.right_of_gap
                th = t.h if t.h and not t.h_font else (info[t.id]["face"].lh(info[t.id]["px"]) if t.id in info else ph)
                y = self.top_of(l, t) + (th - ph) // 2
            if e.level_with is not None:     # level with a text's first line: centred on its capitals
                t = e.level_with
                tf, tp = self.face_of(t)
                y = self.flow.get(t.id, self.top_of(l, t)) + tf.cap_top(tp) + tf.cap_h(tp) // 2 - ph // 2
            if not e.frames:
                pic = self.still(e, name, flags, x, y, pw, ph, opacity)
                if e.color is not None:      # all in one of the theme's colours, its transparency kept
                    self.clip += 1
                    pic = ('<filter id="tint%d"><feFlood flood-color="%s"/><feComposite in2="SourceAlpha" operator="in"/>'
                           '</filter><g filter="url(#tint%d)">%s</g>' % (self.clip, self.rgb(self.state(e, "color", flags, e.color)),
                                                                        self.clip, pic))
                return pic
            at, most = sample(e.follow, bar, flags) if e.follow else (0, 0)
            if e.steps:                      # its first turning frame, in the row its source is at
                cx, cy = 0, follow_frame(e.steps, at, most)
            else:
                k = follow_frame(e.frames, at, most)
                cx, cy = k % e.columns, k // e.columns
            return ('<svg x="%d" y="%d" width="%d" height="%d" overflow="hidden">%s</svg>' %
                    (x, y, max(1, pw), max(1, ph), self.picture(name, -cx * pw, -cy * ph, opacity)[0]) +
                    self.edge(e, flags, x, y, pw, ph, 0, opacity))
        if e.kind == "text":
            return self.draw_text(l, e, info[e.id], flags, opacity) if e.id in info and e.id not in hidden else ""
        if e.kind == "icons":
            return self.draw_icons(e, icon_x[e.id], place(e, l.W, l.H, 0, 0)[1], flags)
        if e.kind in ("progress", "dial"):
            return getattr(self, "draw_" + e.kind)(l, e, flags, bar, opacity)
        return getattr(self, "draw_" + e.kind)(l, e, flags, opacity)   # (the cover, a meter)

    def draw_text(self, l, e, i, flags, opacity):
        face, px, string = i["face"], i["px"], i["s"]
        lh, base = face.lh(px), face.base(px)
        x, w, h = i["x"], i["w"], i["h"]
        y = self.flow.get(e.id, self.text_top(l, e))
        if e.h_font:
            h = -1
        if e.lines:
            h = lines_h(face, px, e.lines)
        color = self.rgb(self.state(e, "color", flags, e.color))
        bg = self.state(e, "bg", flags, e.bg)
        out = []
        if e.wrap:
            lines = self.wrap(string, face, px, w - 2 * e.pad, e.lines or lines_in(face, px, h))
            step = pitch(face, px)
            self.drawn.append({"e": e, "s": string, "full": string, "x0": x + e.pad, "x1": x + w - e.pad,
                               "y0": y + face.cap_top(px), "y1": y + (len(lines) - 1) * step + lh - base, "hang": 0,
                               "box": None, "room": None, "need": 0})
            if bg is not None:
                out.append(self.rect(x, y, w, h, self.paint(bg, e.bg_to, e.gradient), self.radius(e.radius), opacity))
            for k, ln in enumerate(lines):
                ax = x + e.pad if e.align == "left" else x + w // 2 if e.align == "center" else x + w - e.pad
                out.append(self.text(ln, face, px, ax, y + k * step + lh - base, color,
                                     {"left": "start", "center": "middle", "right": "end"}[e.align], opacity))
            out.append(self.edge(e, flags, x, y, w, h, self.radius(e.radius), opacity))
            return "".join(out)
        need = face.width(string, px)              # (its letters, all of them)
        if w > 0:
            string = self.fit(string, face, px, w - 2 * e.pad)
            bw = w
        else:
            bw = face.width(string, px) + 2 * e.pad
            if e.x is None:
                x = l.W - e.right - bw
        top = 0
        if h > 0:
            top = (h - face.cap_h(px) + 1) // 2 - face.cap_top(px) if e.valign == "caps" else \
                h // 2 - lh // 2 if e.valign == "middle" else h - lh if e.valign == "bottom" else 0
        if bg is not None:
            out.append(self.rect(x, y, bw, h if h > 0 else lh, self.paint(bg, e.bg_to, e.gradient), self.radius(e.radius), opacity))
        ax = x + e.pad if e.align == "left" or w <= 0 else x + bw // 2 if e.align == "center" else x + bw - e.pad
        anchor = "start" if e.align == "left" or w <= 0 else "middle" if e.align == "center" else "end"
        tw = face.width(string, px)
        x0 = ax if anchor == "start" else ax - tw // 2 if anchor == "middle" else ax - tw
        # (its capitals' top to its baseline, and below it what hangs: where letters would touch another text's,
        # or leave their box)
        hang = int(-face.desc * px / face.upm) if re.search(r"[gjpqy,;()\[\]{}|/]", string) else 0
        self.drawn.append({"e": e, "s": string, "full": self.expand(as_text(self.state(e, "text", set(), e.text) or ""), {}),
                           "x0": x0, "x1": x0 + tw, "y0": y + top + face.cap_top(px), "y1": y + top + lh - base,
                           "hang": hang, "box": (y, h) if h > 0 and not e.h_font else None,
                           "room": w - 2 * e.pad if w > 0 else None, "need": need})
        out.append(self.text(string, face, px, ax, y + top + lh - base, color, anchor, opacity))
        out.append(self.edge(e, flags, x, y, bw, h if h > 0 else lh, self.radius(e.radius), opacity))
        return "".join(out)

    def draw_cover(self, l, e, flags, opacity):
        size = e.w
        x, y, w, h = place(e, l.W, l.H, size, size)
        r = min(self.radius(e.radius), size / 2.0)
        self.clip += 1
        cid = "clip%d" % self.clip
        out = ['<g opacity="%.2f">' % (opacity / 100.0)]
        hard = e.shadow == "hard" or (e.shadow == "theme" and self.t.get("shadow") == "hard")
        if hard:
            out.append(self.rect(x + e.shadow_offset, y + e.shadow_offset, size, size, self.rgb(e.shadow_color)))
        out.append('<clipPath id="%s"><rect x="%g" y="%g" width="%d" height="%d" rx="%g"/></clipPath>' % (cid, x, y, size, size, r))
        out.append('<g clip-path="url(#%s)">' % cid)
        out.append(self.rect(x, y, size, size, self.rgb(e.bg)))
        if "cover" in flags:                 # a made-up album cover: four plain shapes
            s = size / 136.0
            for pts, fill in (("0,0 136,0 136,136 0,136", "#3A2A7A"), ("0,0 78,0 0,96", "#C8443A"),
                              ("136,136 40,136 136,52", "#E2B04A"), ("68,34 106,72 68,110 30,72", "#F2EDE4")):
                out.append('<polygon points="%s" fill="%s"/>' % (
                    " ".join("%g,%g" % (x + float(px_) * s, y + float(py_) * s) for px_, py_ in
                             (pt.split(",") for pt in pts.split(" "))), fill))
        else:                                # none: a sign in the icon's colour (the radio's, on the player)
            c = self.rgb(e.color)
            out.append('<circle cx="%g" cy="%g" r="%g" fill="none" stroke="%s" stroke-width="%g"/>' %
                       (x + size / 2.0, y + size / 2.0, size * 0.2, c, max(2, size / 34.0)))
            out.append('<circle cx="%g" cy="%g" r="%g" fill="%s"/>' % (x + size / 2.0, y + size / 2.0, size * 0.06, c))
        pw, ph = self.pic_size(e.file) if e.file else (0, 0)
        if "paused" in flags and e.pause and pw:       # the theme's own sign, in the cover's middle
            out.append(self.picture(e.file, x + (size - pw) // 2, y + (size - ph) // 2)[0])
        elif "paused" in flags and e.pause:
            out.append(self.rect(x, y, size, size, "#000000", 0, 50))
            ink = self.rgb(e.marker_color) if e.marker_color is not None else "#FFFFFF"
            for k in range(2):
                out.append(self.rect(x + (50 + k * 24) * size // 136, y + 44 * size // 136, 12 * size // 136,
                                     48 * size // 136, ink, 0, 90))
        out.append("</g>")
        out.append(self.edge(e, flags, x, y, size, size, r))
        out.append("</g>")
        return "".join(out)

    def draw_backdrop(self, l, e, flags, opacity):
        """The cover blurred and darkened to fill its box (the made-up cover), or its bg with none. The player blurs
        on a grid of 4 px squares, a box blur of `blur` squares twice: about a Gaussian of this many px."""
        x, y, w, h = place(e, l.W, l.H, 0, 0)
        r = min(self.radius(e.radius), min(w, h) / 2.0)
        out = ['<g opacity="%.2f">' % (opacity / 100.0)]
        bg = self.state(e, "bg", flags, e.bg)
        if bg is not None:
            out.append(self.rect(x, y, w, h, self.rgb(bg), r))
        if "cover" in flags:
            sigma = math.sqrt(16 * (2 * e.blur * e.blur + 2 * e.blur) / 3.0 + 4)
            self.clip += 1
            cid, fid = "clip%d" % self.clip, "blur%d" % self.clip
            s = max(w, h) / 136.0                # (the cover's longer side fills the box, centred)
            cx, cy = x + (w - 136 * s) / 2.0, y + (h - 136 * s) / 2.0
            m = 3 * sigma                        # (its edges carried on past the box: the player's repeat there)
            shapes = ['<rect x="%g" y="%g" width="%g" height="%g" fill="#3A2A7A"/>' % (x - m, y - m, w + 2 * m, h + 2 * m)]
            for pts, fill in (("0,0 78,0 0,96", "#C8443A"), ("136,136 40,136 136,52", "#E2B04A"),
                              ("68,34 106,72 68,110 30,72", "#F2EDE4")):
                shapes.append('<polygon points="%s" fill="%s"/>' % (
                    " ".join("%g,%g" % (cx + float(px_) * s, cy + float(py_) * s) for px_, py_ in
                             (pt.split(",") for pt in pts.split(" "))), fill))
            out.append('<clipPath id="%s"><rect x="%g" y="%g" width="%d" height="%d" rx="%g"/></clipPath>' % (cid, x, y, w, h, r))
            out.append('<filter id="%s" filterUnits="userSpaceOnUse" x="%g" y="%g" width="%g" height="%g">'
                       '<feGaussianBlur stdDeviation="%.1f"/></filter>' % (fid, x - m, y - m, w + 2 * m, h + 2 * m, sigma))
            out.append('<g clip-path="url(#%s)"><g filter="url(#%s)">%s</g>' % (cid, fid, "".join(shapes)))
            if e.dim:
                out.append(self.rect(x, y, w, h, "#000000", 0, e.dim))
            out.append("</g>")
        out.append("</g>")
        return "".join(out)

    def draw_dial(self, l, e, flags, bar, opacity):
        x, y, w, h = place(e, l.W, l.H, e.w, e.h)
        at, most = sample(e.source, bar, flags)
        ang = math.radians(e.frm + (e.to - e.frm) * (at / most if most > 0 else 0))
        cx, cy, sx, sy = x + w / 2.0, y + w / 2.0, math.sin(ang), -math.cos(ang)
        st = [v for p, f, n, v in e.states if p == "color" and ((f in flags) != n)]
        ink = self.rgb(st[-1] if st else e.color)
        if e.hand == "needle":
            r0, r1 = e.inner, w / 2.0 - e.dot / 2.0
            return '<line x1="%g" y1="%g" x2="%g" y2="%g" stroke="%s" stroke-width="%d" stroke-linecap="round" opacity="%g"/>' % (
                cx + sx * r0, cy + sy * r0, cx + sx * r1, cy + sy * r1, ink, e.dot, opacity / 100.0)
        r = w / 2.0 - e.dot / 2.0
        return '<circle cx="%g" cy="%g" r="%g" fill="%s" opacity="%g"/>' % (cx + sx * r, cy + sy * r, e.dot / 2.0, ink, opacity / 100.0)

    # The mock-up's meter: music-like bars (fuller in the bass), while it plays; paused, nothing lit
    METER_SHAPE = [0.62, 0.8, 0.72, 0.58, 0.66, 0.5, 0.44, 0.38, 0.3, 0.2]

    def draw_meter(self, l, e, flags, opacity):
        x, y, w, h = place(e, l.W, l.H, 0, 0)
        on, off, pk = self.rgb(e.color), self.rgb(e.bg) if e.bg is not None else None, self.rgb(e.marker_color)
        n, gap = e.bars, e.gap
        rr = self.radius(e.radius)               # (square unless it says, and the theme's corners are round)
        bw = (w - (n - 1) * gap) // n
        x0 = x + (w - (bw * n + gap * (n - 1))) // 2
        playing = "playing" in flags
        out = ['<g opacity="%g">' % (opacity / 100.0)]
        for b in range(n):
            lv = self.METER_SHAPE[b * len(self.METER_SHAPE) // n] if playing else 0.0
            bx = x0 + b * (bw + gap)
            if e.segments:
                segs = e.segments
                sh = (h - (segs - 1)) // segs
                lit = int(lv * segs + 0.5)
                top = min(segs, lit + 2) if e.peak and playing else 0
                for s in range(segs):
                    sy = y + h - 1 - s * (sh + 1) - sh + 1
                    c = on if s < lit else pk if s == top - 1 else off
                    if c is not None:
                        out.append(self.rect(bx, sy, bw, sh, c, rr))
            else:
                lit = int(lv * h + 0.5)
                if off is not None and lit < h:
                    out.append(self.rect(bx, y, bw, h if rr else h - lit, off, rr))
                if lit:
                    out.append(self.rect(bx, y + h - lit, bw, lit, on, rr))
                if e.peak and playing and lit + 6 < h:
                    out.append(self.rect(bx, y + h - lit - 6, bw, 2, pk))
        out.append("</g>")
        return "".join(out)

    def draw_progress(self, l, e, flags, bar, opacity):
        at, most, marker = bar if e.source == "position" else sample(e.source, bar, flags) + (None,)
        at = max(0, min(at, most))
        ink_c, rest_c = self.state(e, "color", flags, e.color), self.state(e, "bg", flags, e.bg)
        ink, rest = self.rgb(ink_c), self.rgb(rest_c)
        if e.style == "text":                # in characters: cells of its font's wider one, the part done in color
            face, px = self.f.get(e.font, e.face)
            lh = face.lh(px)
            x, y, w, h = place(e, l.W, l.H, 0, lh)
            c = as_text(e.chars) if e.chars else "#."
            cw = max(1, max(face.width(c[0], px), face.width(c[1], px)))
            cells = w // cw
            mark = e.marker and e.source == "position" and marker is not None and most > 0
            lit = min(cells, cells * (marker if mark else at) // most if most > 0 else 0)
            if mark:
                ink = self.rgb(e.marker_color)
            base = y + (h - lh) // 2 + lh - face.base(px)
            out = ['<g opacity="%.2f">' % (opacity / 100.0)]
            for k in range(cells):           # each in its cell, as the player's labels of one font
                out.append(self.text(c[0] if k < lit else c[1], face, px, x + k * cw, base, ink if k < lit else rest))
            out.append("</g>")
            return "".join(out)
        x, y, w, h = place(e, l.W, l.H, 0, 0)
        r = e.radius if self.t["corner"] == "round" and isinstance(e.radius, int) else 0
        out = ['<g opacity="%.2f">' % (opacity / 100.0)]
        up = e.direction in ("up", "down")
        length = h if up else w

        def point(d):                        # the point on the bar's middle line d px from the end it fills from
            return (x + (w - d if e.direction == "left" else d if e.direction == "right" else w // 2),
                    y + (h - d if e.direction == "up" else d if e.direction == "down" else h // 2))
        pictures = e.bar_image or e.bar_bg
        # (a level bar's peak, peak = yes: the moment of music the mock-up shows, its peak a little above it)
        pk = min(most, at + 12) if e.peak and e.source.startswith("level") and at > 0 else 0
        if not pictures and (e.style == "segments" or (e.style == "theme" and self.t.get("progress") == "segments")):
            n = e.segments
            sw = max(1, (length - (n - 1) * e.gap) // n)
            lit = n * at // most if most > 0 else 0
            top = min(n, n * pk // most) if most > 0 else 0
            for k in range(n):               # (a gradient: across, each in the colour at its place; down, each runs)
                c, to = (ink_c, e.color_to) if k < lit else (rest_c, e.bg_to)
                if to is not None and e.gradient == "horizontal":
                    a, b = _rgb(c, self.t), _rgb(to, self.t)
                    paint = _hex(sum(int(((a >> sh & 255) + ((b >> sh & 255) - (a >> sh & 255)) * k / max(1, n - 1)))
                                     << sh for sh in (0, 8, 16)))
                else:
                    paint = self.paint(c, to)
                if top > lit and k == top - 1:
                    paint = self.rgb(e.marker_color)
                j = n - 1 - k if e.direction in ("left", "up") else k   # (its place, from the left or the top)
                if up:
                    out.append(self.rect(x - 1, y + j * (sw + e.gap), w + 2, sw, paint))
                else:
                    out.append(self.rect(x + j * (sw + e.gap), y - 1, sw, h + 2, paint))
        else:                                # (a gradient runs across the track, and across the part done)
            d = length * at // most if most > 0 else 0
            dx, dy = (w - d if e.direction == "left" else 0), (h - d if e.direction == "up" else 0)
            dw, dh = (w, d) if up else (d, h)
            track = self.picture(e.bar_bg, x, y)[0] if e.bar_bg else ""
            out.append(track or self.rect(x, y, w, h, self.paint(rest_c, e.bg_to, e.gradient), r))
            done = self.picture(e.bar_image, x, y)[0] if e.bar_image else ""
            if done:                         # the picture cut where the bar has got to
                self.clip += 1
                out.append('<clipPath id="clip%d"><rect x="%d" y="%d" width="%d" height="%d"/></clipPath><g clip-path="url(#clip%d)">%s</g>'
                           % (self.clip, x + dx, y + dy, dw, dh, self.clip, done))
            else:                            # (its far end in color_to: turned round on a bar filling left or up along it)
                back = e.color_to is not None and e.direction == ("left" if e.gradient == "horizontal" else "up")
                out.append(self.rect(x + dx, y + dy, dw, dh, self.paint(e.color_to, ink_c, e.gradient) if back
                                     else self.paint(ink_c, e.color_to, e.gradient), r))
            out.append(self.edge(e, flags, x, y, w, h, r))
            side, pd = (w if up else h), (length * pk // most if most > 0 else 0)
            if pk and pd > d + side // 2 and pd >= side:   # (its square, ending at the peak)
                px, py = point(pd)
                sx = x if up else (px if e.direction == "left" else px - side)
                sy = (py if e.direction == "up" else py - side) if up else y
                out.append(self.rect(sx, sy, side, side, self.rgb(e.marker_color), r))
        if e.file:
            kw, kh = self.pic_size(e.file)
            kx, ky = point(length * at // most if most > 0 else 0)
            out.append(self.picture(e.file, kx - kw // 2, ky - kh // 2)[0])
        if e.marker and e.source == "position" and marker is not None and most > 0:
            mx, my = point(length * marker // most)
            if e.marker == "square":
                out.append(self.rect(x, my - w // 2, w, w, self.rgb(e.marker_color)) if up else
                           self.rect(mx - h // 2, y, h, h, self.rgb(e.marker_color)))
            else:
                out.append(self.rect(x - 5, my - 1, w + 10, 3, self.rgb(e.marker_color)) if up else
                           self.rect(mx - 1, y - 5, 3, h + 10, self.rgb(e.marker_color)))
        out.append("</g>")
        return "".join(out)

    def border_ink(self, e, flags):
        """The colour of an element's border in the states that hold (None: it has none)."""
        return self.rgb(self.state(e, "border_color", flags, e.border_color)) if e.border else None

    def still(self, e, name, flags, x, y, w, h, opacity):
        """A still picture, its corners cut by its radius, and its border."""
        r = min(self.radius(e.radius), w / 2.0, h / 2.0)
        pic = self.picture(name, x, y, opacity)[0]
        if r and pic:
            self.clip += 1
            pic = '<clipPath id="clip%d"><rect x="%d" y="%d" width="%d" height="%d" rx="%g"/></clipPath>' \
                  '<g clip-path="url(#clip%d)">%s</g>' % (self.clip, x, y, w, h, r, self.clip, pic)
        return pic + self.edge(e, flags, x, y, w, h, r, opacity)

    def edge(self, e, flags, x, y, w, h, r, opacity=100):
        """A border drawn over an element's edge, inside its box (as the player's: what is in it stays put)."""
        return self.rect(x, y, w, h, None, r, opacity, self.border_ink(e, flags), e.border) if e.border else ""

    def own_icon(self, key, cx, cy):
        """The theme's own icon (its [icons] key), 16 x 16 centred in a 14 px place; "" if it has none."""
        f = self.t["icons"].get(key)
        return self.picture(f, cx - 1, cy - 8)[0] if f else ""

    def draw_icons(self, e, x, y, flags):
        """Three of the status icons, from the row's right end: what plays, Wi-Fi, charging (the theme's own, or
        Fathom's symbols in play_color and color: mode and text unless the row says)."""
        mode, ink = self.rgb(e.marker_color), self.rgb(self.state(e, "color", flags, e.color))
        cy = y + e.h / 2.0
        cx = x + ICONS_W - (3 * 14 + 2 * e.gap)
        out = []
        own = self.own_icon("play" if "playing" in flags else "stop" if "stopped" in flags else "pause", cx, cy)
        if "play" in e.hide:
            pass                                   # ("hide = play": what plays is left out)
        elif own:
            out.append(own)
        elif "stopped" in flags:
            out.append(self.rect(cx + 1, cy - 6, 12, 12, mode))
        elif "playing" in flags:
            out.append('<polygon points="%g,%g %g,%g %g,%g" fill="%s"/>' % (cx + 1, cy - 7, cx + 13, cy, cx + 1, cy + 7, mode))
        else:
            out.append(self.rect(cx + 1, cy - 7, 5, 14, mode) + self.rect(cx + 8, cy - 7, 5, 14, mode))
        cx += 14 + e.gap
        own = self.own_icon("wifi", cx, cy)
        if "wifi" in e.hide:
            pass
        elif own:
            out.append(own)
        else:
            for rr in (9, 5.5):
                out.append('<path d="M%g,%g A%g,%g 0 0 1 %g,%g" fill="none" stroke="%s" stroke-width="2" stroke-linecap="round"/>' %
                           (cx + 7 - rr * 0.75, cy + 4 - rr * 0.66, rr, rr, cx + 7 + rr * 0.75, cy + 4 - rr * 0.66, ink))
            out.append('<circle cx="%g" cy="%g" r="1.6" fill="%s"/>' % (cx + 7, cy + 4.5, ink))
        cx += 14 + e.gap
        if "charging" in e.hide:
            return "".join(out)
        out.append(self.own_icon("charging", cx, cy) or
                   '<polygon points="%g,%g %g,%g %g,%g %g,%g %g,%g %g,%g" fill="%s"/>' %
                   (cx + 9, cy - 8, cx + 3, cy + 1, cx + 7, cy + 1, cx + 5, cy + 8, cx + 11, cy - 1, cx + 7, cy - 1, ink))
        return "".join(out)

    # --- a list (its layout says the rows' measures and look; what is in a row is placed as the player places it)
    def sel_shape(self, l):
        """A list's selection: whether it is a bar across the screen, and its corners' radius."""
        t = self.t
        bar = l.sel_style == "bar" or (l.sel_style == "theme" and t["selection_bar"])
        r = (t["radius"] if t["corner"] == "round" and not bar else 0) if l.sel_radius == "theme" else self.radius(l.sel_radius)
        return bar, r

    def decor(self, l, flags, x, y, w, h):
        """A list's layout's boxes and pictures, in a row's cell or a tile (w x h px at x, y) in the states flags."""
        out = []
        for e in l.el:
            if not self.shown(e, flags):
                continue
            opacity = self.state(e, "opacity", flags, e.opacity)
            if e.kind == "image":
                name = self.state(e, "file", flags, e.file)
                iw, ih = self.pic_size(name)
                ex, ey, ew, eh = place(e, w, h, iw, ih)
                out.append(self.moved(e, flags, self.still(e, name, flags, x + ex, y + ey, iw, ih, opacity)))
            else:
                ex, ey, ew, eh = place(e, w, h, 0, 0)
                bg = self.state(e, "bg", flags, e.bg)
                out.append(self.moved(e, flags, self.rect(x + ex, y + ey, ew, eh, self.paint(bg, e.bg_to, e.gradient),
                                                          self.radius(e.radius), opacity, self.border_ink(e, flags), e.border)))
        return "".join(out)

    def row_ink(self, l, key, flags):
        """A list's colour (color, value_color, icon_color or mark_color) in a row in the states flags: the selected
        row's is selected_color, another's the last of its key.state lines that holds."""
        if "selected" in flags:
            return self.rgb(l.selected_color)
        if key == "artist_color":            # (no states of its own: value_color's when it follows that)
            return self.rgb(l.artist_color) if l.artist_said or not l.value_said else self.row_ink(l, "value_color", flags)
        c = getattr(l, key)
        for k, flag, neg, col in l.list_states:
            if k == key and (flag in flags) != neg:
                c = col
        return self.rgb(c)

    def list_view(self, l, sel, current, rows, first=0, total=None, numbered=False, covers=False, opens=()):
        """A list's screen; numbered: each row's number (first: the first row's place, total: how many in all),
        covers: a plain square in the theme's surface colour where the player shows an album's cover."""
        t = self.t
        W, H = l.W, l.H
        row_pitch = (H - l.top - l.bottom) // l.rows       # (a row and the gap under it)
        row_h = row_pitch - l.gap
        bar, r = self.sel_shape(l)
        pw = W - l.margin - l.margin_r
        out = [self.rect(0, 0, W, H, self.paint(l.bg, l.bg_to, l.gradient)), self.picture(l.image, 0, 0)[0]]
        name_f, name_px = self.f.get(l.font, l.face)
        val_f, val_px = self.f.get(l.value_font, l.face)
        # the selection, behind the rows (a bar beside Home's pane, not under it)
        sy = l.top + sel * row_pitch
        bx, bw = pane_bar_span(l, 0, W) if bar else (l.margin, pw)
        out.append(self.selection(l, bx, sy, bw, row_h, r, t["corner"] == "stepped" and not bar))
        x0 = l.text_left if l.text_left is not None else 24 if t.get("cursor") == "arrow" else 10
        cs = cover_px(l.cover, row_h) if covers and not l.no_covers else 0
        num_w = len(str(total or len(rows))) * max(val_f.width(d, val_px) for d in "0123456789") if numbered else 0
        for j in range(l.rows):
            if j >= len(rows):
                break
            name, after, value, icon = rows[j]
            ry = l.top + j * row_pitch
            flags = row_flags(j, sel, current, j < len(opens) and opens[j])
            out.append(self.decor(l, flags, 0, ry, W, row_pitch))
            ink, val, ico, mark = (self.row_ink(l, key, flags) for key in ("color", "value_color", "icon_color", "mark_color"))
            # (what follows a name: an album's or a song's artist, but Home's song after Now playing)
            art = val if l.file == "home.layout" else self.row_ink(l, "artist_color", flags)
            # ([selection] bold and indent: the selected row's name in the heavier cut, its words moved right)
            rf = self.f.faces[1] if "selected" in flags and l.sel_bold else name_f
            rpx = l.sel_size if "selected" in flags and l.sel_size else name_px
            x = l.margin + x0
            cy = ry + row_h / 2.0
            playing = j == current
            vlh = val_f.lh(val_px)
            if num_w:                        # its number first, right-aligned in a column of its own
                out.append(self.text(str(first + j + 1), val_f, val_px, x + num_w, ry + row_h // 2 - vlh // 2 + vlh - val_f.base(val_px),
                                     val, "end"))
                x += num_w + 8
            if cs:                           # the cover's place: a plain square
                cr = max(2, 5 * cs // 34) if t["corner"] == "round" else 0
                if l.cover_radius is not None:   # ([list] cover_radius: the layout's own, a disc at most)
                    cr = min(max(2, l.cover_radius), cs // 2) if l.cover_radius else 0
                out.append(self.rect(x, ry + (row_h - cs) // 2, cs, cs, self.rgb("surface"), cr))
                x += cs + 10
            has_icon = icon and not l.no_icons and row_h >= rf.lh(self.f.px["body"]) - 4
            if j == current and l.mark_edge != "none":   # a line at the playing row's edge
                mw = l.mark_edge_w
                out.append(self.rect(l.margin if l.mark_edge == "left" else l.margin + pw - mw, ry, mw, row_h, mark))
            playing = playing and not l.no_mark
            colw = self.icon_col(l, row_h) if has_icon else 22
            own = self.icon_picture(l, name, x, ry, colw, row_h, ico) if has_icon and not playing else ""
            if own:                          # the layout's own picture for it ([icon_images])
                out.append(own)
            elif has_icon and not playing:   # an icon's place: a ring (the player draws Home's own icons)
                out.append('<circle cx="%g" cy="%g" r="6.5" fill="none" stroke="%s" stroke-width="1.6"/>' % (x + colw / 2.0, cy, ico))
            mw, mh = self.pic_size(l.mark_image) if l.mark_image else (0, 0)
            if playing and mw:               # the layout's own picture for it (the mock-up's lists: playing)
                out.append(self.picture(l.mark_image, x + (colw // 2 - mw // 2 if has_icon else 0), ry + (row_h - mh) // 2)[0])
            elif playing:
                out.append('<circle cx="%g" cy="%g" r="4" fill="%s"/>' % (x + (colw // 2 if has_icon else 4), cy, mark))
            x += colw + 10 if has_icon else (mw + 6 if mw else 14) if playing else 0
            if "selected" in flags:
                x += l.sel_indent
            lh, base = rf.lh(rpx), rf.base(rpx)
            ty = ry + row_h // 2 - lh // 2
            baseline = ty + lh - base
            right = l.margin + pw - 10 - l.text_right
            vw = val_f.width(value, val_px) if value else 0
            if value:                        # at the row's right, in the value's size
                out.append(self.text(value, val_f, val_px, right, ry + row_h // 2 - vlh // 2 + vlh - val_f.base(val_px), val, "end"))
            room = right - x - (vw + 8 if value else 0)
            if after and l.detail == "below" and row_h >= lh + vlh:   # on a line of its own under the name
                ty = ry + (row_h - lh - vlh) // 2
                out.append(self.text(self.fit(name, rf, rpx, room), rf, rpx, x, ty + lh - base, ink))
                out.append(self.text(self.fit(after, val_f, val_px, room), val_f, val_px, x, ty + lh + vlh - val_f.base(val_px),
                                     art))
            elif after:                      # what follows the name on its line, smaller, on its baseline
                nw = rf.width(name, rpx)
                if nw + 8 + val_f.lh(val_px) * 2 > room:
                    out.append(self.text(self.fit(name, rf, rpx, room), rf, rpx, x, baseline, ink))
                else:
                    out.append(self.text(name, rf, rpx, x, baseline, ink))
                    out.append(self.text(self.fit(after, val_f, val_px, room - nw - 8), val_f, val_px, x + nw + 8, baseline, art))
            else:
                out.append(self.text(self.fit(name, rf, rpx, room), rf, rpx, x, baseline, ink))
        if l.pane:                           # Home's pane: over the rows' boxes
            name, _, _, _ = rows[sel] if sel < len(rows) else ("", "", "", False)
            out.append(self.pane_view(l, name, _SONG["title"]))   # (the mock-up's song, cued)
        if len(rows) > l.rows:               # where the selection is in a list longer than the screen
            out.append(self.scrollbar(l, sel, len(rows), l.rows))
        return "".join(out)

    def pane_view(self, l, item, song):
        """Home's [pane] (ui_pane.c): its box, the cover of what plays (song: its title; a made-up cover) with
        show = playing, else the selected item's icon (the layout's own picture, or a ring), and the name under it."""
        p = l.pane
        out = []
        r = min(self.radius(p.radius), p.w / 2.0, p.h / 2.0)
        if p.bg is not None:
            out.append(self.rect(p.x, p.y, p.w, p.h, self.rgb(p.bg), r))
        if p.border:
            out.append('<rect x="%g" y="%g" width="%g" height="%g" rx="%g" fill="none" stroke="%s" stroke-width="%d"/>' %
                       (p.x + p.border / 2.0, p.y + p.border / 2.0, p.w - p.border, p.h - p.border, max(0, r - p.border / 2.0),
                        self.rgb(p.border_color), p.border))
        nf, npx = self.f.get(p.font, l.face)
        name_h = nf.lh(npx) + 4 if p.name else 0
        s = max(1, p.size_px(name_h))
        x, y = p.x + (p.w - s) // 2, p.y + (p.h - s - name_h) // 2
        cover = p.show == "playing" and song
        if cover:                            # a made-up album cover: four plain shapes, the corners as the pane's
            self.clip += 1
            cid = "clip%d" % self.clip
            out.append('<clipPath id="%s"><rect x="%g" y="%g" width="%d" height="%d" rx="%g"/></clipPath><g clip-path="url(#%s)">' %
                       (cid, x, y, s, s, min(r, s / 2.0), cid))
            k = s / 136.0
            for pts, fill in (("0,0 136,0 136,136 0,136", "#3A2A7A"), ("0,0 78,0 0,96", "#C8443A"),
                              ("136,136 40,136 136,52", "#E2B04A"), ("68,34 106,72 68,110 30,72", "#F2EDE4")):
                out.append('<polygon points="%s" fill="%s"/>' % (" ".join(
                    "%g,%g" % (x + float(a) * k, y + float(b) * k) for a, b in (pt.split(",") for pt in pts.split(" "))), fill))
            out.append("</g>")
        else:
            ico = self.rgb(l.icon_color)
            key = MOCK_ICON_KEYS.get(item)
            pw, ph = self.pic_size(l.icon_images[key]) if key in l.icon_images else (0, 0)
            own = ""
            if pw and pw <= s and ph <= s:   # (the layout's own picture: a whole number of times, up to 2/3 of the room)
                k = max(1, s * 2 // 3 // max(pw, ph))
                own = '<g transform="translate(%d,%d) scale(%d)">%s</g>' % (
                    x + s // 2 - pw * k // 2, y + s // 2 - ph * k // 2, k, self.icon_picture(l, item, 0, 0, pw, ph, ico))
            out.append(own or '<circle cx="%g" cy="%g" r="%g" fill="none" stroke="%s" stroke-width="%g"/>' %
                       (x + s / 2.0, y + s / 2.0, s * 0.25, ico, max(2, s / 24.0)))
        if p.name:
            inset = PANE_INSET + p.border
            out.append(self.text(self.fit(song if cover else item, nf, npx, p.w - 2 * inset), nf, npx, p.x + p.w / 2.0,
                                 y + s + 4 + nf.lh(npx) - nf.base(npx), self.rgb(p.color), "middle"))
        return "".join(out)

    # --- Home as tiles ([list] tiles): the player's grid, each item's icon over its name (tiles_build in ui.c)
    def tiles_view(self, l, sel, current, items, opens=()):
        t = self.t
        W, H = l.W, l.H
        cols, rows = l.tiles, l.rows
        w, h = l.tile()
        pitch_x, pitch_y = w + l.gap, (H - l.top - l.bottom) // rows
        first = max(0, sel // cols - rows + 1) * cols          # the screen moves a row of tiles at a time
        out = [self.rect(0, 0, W, H, self.paint(l.bg, l.bg_to, l.gradient)), self.picture(l.image, 0, 0)[0]]
        name_f, name_px = self.f.get(l.font, l.face)
        val_f, val_px = self.f.get(l.value_font, l.face)
        lh, vlh = name_f.lh(name_px), val_f.lh(val_px)
        # the icon as large as the room the name leaves (and the song, where the icons keep enough with it)
        ls = l.tile_line_space
        name_h = 2 * lh + ls if l.tile_wrap else lh
        room = h - l.tile_top - 2 * TILE_PAD - TILE_SPACE - name_h
        detail_on = room - vlh - ls >= TILE_DETAIL_ICON
        s = min(room - vlh - ls if detail_on else room, w - 2 * TILE_PAD, TILE_ICON_MAX, l.tile_icon or TILE_ICON_MAX)
        s = 0 if s < TILE_ICON_MIN else s
        if t["icons_pixel"]:
            s = s // 10 * 10
        top = l.tile_top + (h - l.tile_top - ((s + TILE_SPACE if s else 0) + name_h + (ls + vlh if detail_on else 0))) // 2
        name_y = top + (s + TILE_SPACE if s else 0)   # (name_h, ls: the name's lines and the space between them)

        def at(k):
            return l.margin + k % cols * pitch_x, l.top + k // cols * pitch_y
        sx, sy = at(sel - first)
        bar, r = self.sel_shape(l)
        out.append(self.selection(l, sx, sy, w, h, r, t["corner"] == "stepped" and not bar))
        for k in range(cols * rows):
            i = first + k
            if i >= len(items):
                break
            name, after, value, icon = items[i]
            x, y = at(k)
            flags = row_flags(i, sel, current, i < len(opens) and opens[i])
            out.append(self.decor(l, flags, x, y, w, h))
            ink, val, ico = (self.row_ink(l, key, flags) for key in ("color", "value_color", "icon_color"))
            room_x = w - 2 * l.tile_pad
            lines = self.wrap(name, name_f, name_px, room_x, 2) if l.tile_wrap else [self.fit(name, name_f, name_px, room_x)]
            up = lh + ls if l.tile_wrap and len(lines) < 2 else 0   # (one line of two: the song right under it, the rest in line)
            own = self.icon_picture(l, name, x + (w - s) // 2, y + top, s, s, ico) if s else ""
            if own:                          # the layout's own picture for it ([icon_images])
                out.append(own)
            elif s:                          # an icon's place: a ring (the player draws Home's own icons)
                out.append('<circle cx="%g" cy="%g" r="%g" fill="none" stroke="%s" stroke-width="%g"/>' %
                           (x + w / 2.0, y + top + s / 2.0, s * 0.38, ico, max(1.6, s / 14.0)))
            if i == current:                 # what is playing: a dot in its tile's corner
                out.append('<circle cx="%g" cy="%g" r="4" fill="%s"/>' %
                           (x + w - TILE_PAD - 4, y + TILE_PAD + 4, self.row_ink(l, "mark_color", flags)))
            for n, line in enumerate(lines):
                out.append(self.text(line, name_f, name_px, x + w / 2.0,
                                     y + name_y + n * (lh + ls) + lh - name_f.base(name_px), ink, "middle"))
            if detail_on and (after or value):   # under the name: Now playing's song
                out.append(self.text(self.fit(after or value, val_f, val_px, room_x), val_f, val_px, x + w / 2.0,
                                     y - up + name_y + name_h + ls + vlh - val_f.base(val_px), val, "middle"))
        all_rows = (len(items) + cols - 1) // cols
        if all_rows > rows:                  # where the selection is, in more rows of tiles than a screen shows
            out.append(self.scrollbar(l, sel // cols, all_rows, rows))
        return "".join(out)

    # --- the albums as a grid (albums.layout's [list] tiles): the player's grid, each album's cover over its name
    # (ui_grid.c), the covers made-up samples
    SAMPLE_COVERS = [("#C8443A", "#F2C14E"), ("#2E6F95", "#9AD1D4"), ("#3D7A4B", "#E9D8A6"), ("#6B3FA0", "#F4A6C8"),
                     ("#D9822B", "#2B2D42"), ("#1F2937", "#F59E0B"), ("#A23B72", "#F18F01"), ("#4E5D6C", "#E0E1DD")]

    def sample_cover(self, k, x, y, s, r):
        """A made-up cover, s px at x, y: a square in one colour, a disc in another (sample k of eight)."""
        a, b = self.SAMPLE_COVERS[k % len(self.SAMPLE_COVERS)]
        return (self.rect(x, y, s, s, a, r) + '<circle cx="%g" cy="%g" r="%g" fill="%s"/>' % (x + s / 2.0, y + s / 2.0, s * 0.3, b) +
                '<circle cx="%g" cy="%g" r="%g" fill="%s"/>' % (x + s / 2.0, y + s / 2.0, max(1.0, s * 0.06), a))

    def grid_view(self, l, sel, current, items, opens=()):
        t = self.t
        W, H = l.W, l.H
        cols, rows = l.tiles, l.rows
        w, h = l.tile()
        pitch_x, pitch_y = w + l.gap, (H - l.top - l.bottom) // rows
        first = max(0, sel // cols - rows + 1) * cols          # the screen moves a row of tiles at a time
        out = [self.rect(0, 0, W, H, self.paint(l.bg, l.bg_to, l.gradient)), self.picture(l.image, 0, 0)[0]]   # ([screen] bg_to)
        name_f, name_px = self.f.get(l.font, l.face)
        lh, ls = name_f.lh(name_px), l.tile_line_space
        name_h = 0 if l.grid_no_name else 2 * lh + ls if l.tile_wrap else lh
        s = grid_cover(l, name_h)          # the cover as large as the tile holds, less its name's line
        top = l.tile_top + (h - l.tile_top - (s + (TILE_SPACE if s and name_h else 0) + name_h)) // 2
        name_y = top + (s + TILE_SPACE if s else 0)
        cr = max(2, 5 * s // 34) if t["corner"] == "round" else 0   # (a cover's corners: as the rows' covers)

        def at(k):
            return l.margin + k % cols * pitch_x, l.top + k // cols * pitch_y
        sx, sy = at(sel - first)
        bar, r = self.sel_shape(l)
        out.append(self.selection(l, sx, sy, w, h, r, t["corner"] == "stepped" and not bar))
        for k in range(cols * rows):
            i = first + k
            if i >= len(items):
                break
            name = items[i][0]
            x, y = at(k)
            flags = row_flags(i, sel, current, i < len(opens) and opens[i])
            out.append(self.decor(l, flags, x, y, w, h))
            if s:
                out.append(self.sample_cover(i, x + (w - s) // 2, y + top, s, cr))
            if i == current:                 # what is playing: a dot in its tile's corner
                out.append('<circle cx="%g" cy="%g" r="4" fill="%s"/>' %
                           (x + w - TILE_PAD - 4, y + TILE_PAD + 4, self.row_ink(l, "mark_color", flags)))
            if name_h:
                room_x = w - 2 * l.tile_pad
                lines = self.wrap(name, name_f, name_px, room_x, 2) if l.tile_wrap else [self.fit(name, name_f, name_px, room_x)]
                for n, line in enumerate(lines):
                    out.append(self.text(line, name_f, name_px, x + w / 2.0, y + name_y + n * (lh + ls) + lh - name_f.base(name_px),
                                         self.row_ink(l, "color", flags), "middle"))
        all_rows = (len(items) + cols - 1) // cols
        if all_rows > rows:
            out.append(self.scrollbar(l, sel // cols, all_rows, rows))
        return "".join(out)

    def scrollbar(self, l, at, n, shown):
        """The bar in the right margin: as long as the part that shows, as far down as the selection (at of n)."""
        if l.sb_hide:
            return ""
        if l.sb_across:                    # (across the area: its thumb along the track, as far as the selection)
            w = l.sb_thumb or l.sb_len * shown // n
            if w < 16 and w < l.sb_len:
                w = min(16, l.sb_len)
            return self.rect(l.sb_x + (l.sb_len - w) * at // (n - 1), l.sb_y, w, l.sb_w, self.rgb(l.sb_color),
                             self.radius(l.sb_radius), l.sb_opacity)
        track = l.H - l.bottom - 8
        bh = max(16, track * shown // n)
        right = l.pane.x if l.pane and l.pane.x >= l.W - l.margin_r else l.W    # (left of Home's pane at the right)
        return self.rect(right - l.sb_w - l.sb_right, 4 + (track - bh) * at // (n - 1), l.sb_w, bh, self.rgb(l.sb_color),
                         self.radius(l.sb_radius), l.sb_opacity)

    # --- the sheet
    def toast(self, text):
        """A toast as the player draws it: [popup]'s colours, border, corners, padding, font and place."""
        t, pp, c = self.t, self.t["popup"], self.t["color"]
        face, px = self.f.get(pp["font"], pp["face"]) if pp["font"] else self.f.get("body", "main")
        pad = pp["pad"]
        w = face.width(text, px) + 2 * pad
        h = face.lh(px) + 2 * (pad * 4 // 7)
        x = (SCREEN_W - w) // 2
        # (in the area beside the header, the lists': ui_overlays.c, popup_place)
        ay, ah = self.header.area_y(), self.header.area_h()
        y = ay + 8 if pp["place"] == "top" else (SCREEN_H - h) // 2 + ay + ah // 2 - SCREEN_H // 2 if pp["place"] == "middle" \
            else ay + ah - 16 - h
        r = 999 if pp["radius"] == "pill" else pp["radius"] if pp["radius"] is not None else t["radius"]
        out = self.rect(x, y, w, h, _hex(popup_ink(c, pp.get("bg"), "surface")), min(r, h / 2.0), 100,
                        _hex(popup_ink(c, pp.get("border_color"), "signal")) if pp["border"] else None, pp["border"])
        return out + self.text(text, face, px, x + pad, y + pad * 4 // 7 + face.lh(px) - face.base(px),
                               _hex(popup_ink(c, pp.get("color"), "text")))

    def screen(self, title, body, body_layout, vals, flags, footer=False):
        """One 320 x 240 picture: the header beside a body (over it, or under it at the screen's foot; a Now Playing
        without the header, or a theme with none: the body alone); a list's with the theme's footer at its foot, saying
        what plays (as the first scene) and the screen's name."""
        hd = self.header
        if footer and "footer.layout" in self.own:
            ft = self.layouts["footer.layout"]
            _, fvals, fflags, fbar = SCENES[0]
            fvals = dict(fvals, screen=title, place=title[2:] if title.startswith("‹ ") else title)
            self.clip += 1
            body += ('<clipPath id="clip%d"><rect y="%d" width="320" height="%d"/></clipPath><g clip-path="url(#clip%d)">'
                     '<g transform="translate(0,%d)">%s%s</g></g>') % (
                self.clip, body_layout.H - ft.footer_h, ft.footer_h, self.clip, body_layout.H - ft.footer_h,
                self.rect(0, 0, 320, ft.footer_h, self.rgb(ft.bg)) if ft.bg is not None else "",
                self.view(ft, fvals, fflags, fbar))
        if body_layout.no_header or hd.off:
            self.clip += 1
            return ('<rect width="320" height="240" fill="%s"/><clipPath id="clip%d"><rect width="320" height="240"/></clipPath>'
                    '<g clip-path="url(#clip%d)">%s</g>') % (self.rgb("bg"), self.clip, self.clip, body)
        hdr = self.layouts["header.layout"]
        self.clip += 2
        a, b = self.clip - 1, self.clip
        hy = SCREEN_H - hd.h if hd.bottom else 0
        return ('<rect width="320" height="240" fill="%s"/>'
                '<clipPath id="clip%d"><rect width="320" height="%d"/></clipPath>'
                '<clipPath id="clip%d"><rect width="320" height="%d"/></clipPath>'
                '<g transform="translate(0,%d)" clip-path="url(#clip%d)">%s</g>'
                '<g%s clip-path="url(#clip%d)">%s</g>') % (
            self.rgb("bg"), a, hd.h, b, body_layout.H, hd.area_y(), b, body,
            ' transform="translate(0,%d)"' % hy if hy else "", a,
            self.view(hdr, dict(vals, screen=title), flags, (0, 0, None)))

    def sheet(self, name, notes):
        pictures = []
        common = {"paused", "shuffle", "wifi"}
        hdr = common | _PLAYS                 # (the header over a list: what plays, paused)
        lists = MOCK_LISTS + [m for m in MOCK_KIND_LISTS if m[2] in self.own]
        for label, title, file, sel, current, rows in lists:
            l = self.layouts[file]
            opens = [mock_opens(label, r) for r in rows]
            if l.tiles and file == "albums.layout":   # (the albums as a grid)
                pictures.append((label, self.screen(title, self.grid_view(l, sel, current, rows, opens), l, _SONG, hdr, True)))
                continue
            if l.tiles:                       # (Home as tiles)
                pictures.append((label, self.screen(title, self.tiles_view(l, sel, current, rows, opens), l, _SONG, hdr, True)))
                continue
            first = 0 if sel < l.rows else sel - l.rows + 1
            total, rows = len(rows), rows[first:]
            view = self.list_view(l, min(sel, l.rows - 1), current, rows, first, total, l.number and label in MOCK_NUMBERED,
                                  not l.no_covers and label in MOCK_COVERS, opens[first:])
            shot = self.screen(title, view, l, _SONG, hdr, True)
            if label == "Settings, a page":   # a toast over it, in the theme's [popup] (or Fathom's own look)
                shot += self.toast("Added to queue")
            pictures.append((label, shot))
        np = self.layouts["nowplaying.layout"]
        for label, vals, flags, bar in SCENES:
            pictures.append((label, self.screen(vals["screen"], self.view(np, vals, flags, bar), np, vals, flags)))
        cols, scale, gap, top = 3, 2, 24, 64
        cw, ch = SCREEN_W * scale, SCREEN_H * scale
        rows_n = (len(pictures) + cols - 1) // cols
        width = cols * cw + (cols + 1) * gap
        height = top + rows_n * (ch + 34 + gap) + 20 + 18 * len(notes)
        out = ['<?xml version="1.0" encoding="UTF-8"?>\n<svg xmlns="http://www.w3.org/2000/svg" width="%d" height="%d" viewBox="0 0 %d %d">' %
               (width, height, width, height)]
        fonts = []
        for face in self.f.faces + ([self.f.extra] if self.f.extra else []):
            if face.embed and face.embed[0] not in [f[0] for f in fonts]:
                fonts.append(face.embed)
        if fonts:
            out.append("<style>%s</style>" % "".join(
                "@font-face{font-family:'%s';src:url(data:font/ttf;base64,%s) format('truetype');}" % f for f in fonts))
        body = []
        for i, (label, svg) in enumerate(pictures):
            x = gap + (i % cols) * (cw + gap)
            y = top + (i // cols) * (ch + 34 + gap)
            body.append('<svg x="%d" y="%d" width="%d" height="%d" viewBox="0 0 %d %d">%s</svg>' % (x, y, cw, ch, SCREEN_W, SCREEN_H, svg))
            body.append('<text x="%d" y="%d" font-family="Helvetica, Arial, sans-serif" font-size="18" fill="#C8CCD4">%s</text>' %
                        (x, y + ch + 24, _esc(label)))
        out.append("<defs>%s</defs>" % "".join(self.defs))
        out.append('<rect width="%d" height="%d" fill="#1E2026"/>' % (width, height))
        out.append('<text x="%d" y="40" font-family="Helvetica, Arial, sans-serif" font-size="26" fill="#FFFFFF">%s</text>' %
                   (gap, _esc("%s: a mock-up (a sketch, not the player's own drawing)" % name)))
        out += body
        for k, note in enumerate(notes):
            out.append('<text x="%d" y="%d" font-family="Helvetica, Arial, sans-serif" font-size="14" fill="#9AA0AA">%s</text>' %
                       (gap, top + rows_n * (ch + 34 + gap) + 12 + 18 * k, _esc(note)))
        out.append("</svg>\n")
        return "\n".join(out)


def mockup(path, fonts_dir=None, known=None):
    """(the SVG, notes) for a theme's folder or NAME.theme file; (None, [why]) if the theme itself can't be read.

    The parts the theme lays out are drawn from its files; the others, and those its layouts are refused for, from
    Fathom's own. known: what check_theme read of it (its read["known"]), not to read it again."""
    m, notes = _prepare(path, fonts_dir, known)
    if m is None:
        return None, notes
    theme, layouts = m.t, m.layouts
    embedded = any(f.embed for f in m.f.faces)
    notes.append("Text is drawn in the theme's real font." if embedded else
                 "Text is drawn in whatever font this viewer has, made as wide as the player's would be: its letters "
                 "differ, its places and sizes do not.")
    notes.append("The cover, Home's icons and the songs' names are made up (the header's icons are the theme's own where it has them). "
                 "Places, sizes, colours and pictures are the theme's.")
    notes.append("Albums' covers in the grid are made-up samples, at its tiles' size." if layouts["albums.layout"].tiles else
                 "Albums' covers are plain squares in the theme's surface colour, at its layout's size."
                 if not layouts["albums.layout"].no_covers else "Albums has no covers (cover = no).")
    return m.sheet(as_text(theme["name"]), notes), notes


def _prepare(path, fonts_dir=None, known=None):
    """(a _Mock of the theme with its layouts, notes), or (None, [why]) if the theme itself can't be read. known:
    (theme, report, layouts) as check_theme read them."""
    folder, ini = theme_files(path)
    if known:
        theme, report, parsed = known
    else:
        try:
            with open(ini, "rb") as f:                 # (as checked: its name drawn as_text, its files found as_path)
                theme, errors = parse_theme(f.read().decode("latin-1"))
        except OSError:
            return None, ["cannot open %s" % ini]
        if errors:
            return None, [as_text(e) for e in errors]
        parsed = {}                                    # (as checked: their texts drawn as_text)
        report = check_layouts(folder, theme, parsed)[0] if folder else {}
    layouts, notes, owned = {}, [], set()
    # the header its screens have: its header.layout's, if that is used (Fathom's own layouts are read for it too)
    header = parsed["header.layout"].header if folder and report.get("header.layout", ("none",))[0] in ("ok", "warn") \
        else STANDARD_HEADER
    for file in SCREENS:
        if folder and report.get(file, ("none", []))[0] in ("ok", "warn"):
            layouts[file] = parsed[file]
            owned.add(file)
        elif file != "home.layout" and file not in KIND_LISTS:
            layouts[file] = fathoms_layout(file, header)
        if file in report and report[file][0] == "refused":
            notes.append("%s is not used (%s): this part is drawn as Fathom's own." % (file, as_text(report[file][1][0])))
    for file in ("home.layout",) + KIND_LISTS:         # (a list the theme doesn't lay out: as list.layout says)
        layouts.setdefault(file, layouts["list.layout"])
    m = _Mock(theme, folder, fonts_dir, layouts)
    m.own = owned
    m.header = header
    return m, notes


_FATHOMS = {}


def fathoms_layout(file, header=STANDARD_HEADER):
    """Fathom's own layout of a screen (the footer: none, an empty one) under a header, read once: drawing doesn't change
    it."""
    key = (file, header.h, header.bottom, header.off)
    if key not in _FATHOMS:
        was = _header[0]
        _header[0] = header
        try:
            # (Now Playing under a header taller than Fathom's: drawn closer, nowplaying-short.layout)
            own = "nowplaying-short.layout" if file == "nowplaying.layout" and header.area_h() < SCREEN_H - HEADER_H else file
            _FATHOMS[key] = parse_layout("[layout]\nformat = 1\n" if file == "footer.layout" else DEFAULT_LAYOUTS[own], file)[0]
        finally:
            _header[0] = was
    return _FATHOMS[key]


SHADOW_PX = 3                               # how far a text drawn again may be from it, across and down, as its shadow


def shadow_of(a, b):
    """Two texts drawn (fit_notes' m.drawn) that are one text drawn twice: a shadow, an outline, a raised edge. The
    same words and calls (and the same in each state), their letters' edges each no more than SHADOW_PX px from the
    other's, across and down. Not "on each other": the theme meant it."""
    ea, eb = a["e"], b["e"]
    if ea.text != eb.text or [s for s in ea.states if s[0] == "text"] != [s for s in eb.states if s[0] == "text"]:
        return False
    return all(abs(a[k] - b[k]) <= SHADOW_PX for k in ("x0", "x1", "y0", "y1"))


def fit_notes(m):
    """Where the theme's own texts don't fit its design, in the mock-up's scenes (Now Playing's four and the radio,
    the header over a list and over Now Playing, the footer): a text whose words are fixed cut short by its
    box, letters taller than the box they were given, a text running off the screen, two texts on each other (not one
    text drawn again a few px away: shadow_of). The player draws them as they are; these are for the theme's author to
    fix."""
    out, seen = [], set()

    def say(key, msg):                       # (each fault once, in the first scene it shows in)
        if key not in seen:
            seen.add(key)
            out.append(msg)
    hdr_titles = ["\u2039 Album artists", "Playing \u00b7 3/12"]
    jobs = []
    if "nowplaying.layout" in m.own:
        jobs += [("nowplaying.layout", label, vals, flags, bar) for label, vals, flags, bar in SCENES]
    if "header.layout" in m.own:
        for t in hdr_titles:
            vals = dict(_SONG, screen=t, place=t.split(" ", 1)[1] if t.startswith("\u2039") else t)
            jobs.append(("header.layout", "", vals, {"paused", "shuffle", "repeat", "wifi"} | _PLAYS, (87, 219, None)))
    if "footer.layout" in m.own:
        jobs += [("footer.layout", label, vals, flags, bar) for label, vals, flags, bar in SCENES]
    for file, label, vals, flags, bar in jobs:
        l = m.layouts[file]
        m.view(l, vals, flags, bar)
        where = file + (" (%s)" % label if label else "")
        for d in m.drawn:
            e, what = d["e"], d["e"].what()
            fixed = "{" not in (e.text or "") and not any(prop == "text" and "{" in (v or "") for prop, _, _, v in e.states)
            # (a pixel's leeway: the player's widths and the checker's round apart)
            if fixed and d["room"] is not None and d["need"] > d["room"] + 1:
                say((file, e.id, "cut"), "%s: %s says \"%s\", %d px wide, in %d px: it is cut short (a smaller font, a wider box, or fewer words)"
                    % (file, what, d["full"], d["need"], d["room"]))
            if d["box"] and (d["y0"] < d["box"][0] - 1 or d["y1"] + d["hang"] > d["box"][0] + d["box"][1] + 1):
                say((file, e.id, "box"), "%s: %s: its letters reach out of its box (h = %d): a smaller font, a taller box, or valign"
                    % (file, what, d["box"][1]))
            if d["x0"] < -1 or d["x1"] > l.W + 1:
                say((file, e.id, "x"), "%s: %s: \"%s\" runs off the screen (from x = %d to %d of %d): give it a width (w) or a smaller font"
                    % (where, what, d["s"], d["x0"], d["x1"], l.W))
            if d["y0"] < -1 or d["y1"] + d["hang"] > l.H + 1:
                say((file, e.id, "y"), "%s: %s: its letters run off the %s (from y = %d to %d of %d)"
                    % (where, what, "header" if file == "header.layout" else "footer" if file == "footer.layout" else "screen",
                       d["y0"], d["y1"], l.H))
        for i, a in enumerate(m.drawn):
            for b in m.drawn[i + 1:]:
                if shadow_of(a, b):
                    continue
                if min(a["x1"], b["x1"]) - max(a["x0"], b["x0"]) > 2 and min(a["y1"], b["y1"]) - max(a["y0"], b["y0"]) > 2:
                    say((file, a["e"].id, b["e"].id), "%s: %s (\"%s\") and %s (\"%s\") are on each other: move one, make it smaller, or give one "
                        "gives_way_to the other" % (where, a["e"].what(), a["s"], b["e"].what(), b["s"]))
    return out



# ---------------------------------------------------------------- a theme, whole

def theme_files(path):
    """(its folder, its theme.ini) for a theme's folder or its NAME.theme file, whose folder is None (a folder's
    theme.ini named itself: that folder, with the layouts in it)."""
    if os.path.isdir(path):
        return path, os.path.join(path, "theme.ini")
    return (os.path.dirname(path) or ".") if os.path.basename(path) == "theme.ini" else None, path


def check_theme(path, read=None):
    """(errors, warnings, summary) for a theme's folder or its NAME.theme file. What its files say is in them as
    the characters their bytes are in UTF-8 (as_text), as the player's own tool prints it. read, a dict, is given
    what was read ("known": the theme, the layouts' report and the layouts) for mockup()."""
    errors, warnings = [], []
    folder, ini = theme_files(path)
    if folder and len(os.path.basename(os.path.abspath(folder)).encode("utf-8", "surrogateescape")) > FOLDER_NAME_MAX:
        return ["%s: its folder's name is too long (%d characters at most)" % (path, FOLDER_NAME_MAX)], [], ""
    # (and a NAME.theme's: cut to fit, the editor saved a second file beside it, and its delete found nothing)
    if not folder and len(os.path.basename(os.path.abspath(path)).encode("utf-8", "surrogateescape")) > FILE_NAME_MAX:
        return ["%s: its file name is too long (%d characters at most)" % (path, FILE_NAME_MAX)], [], ""
    try:
        if os.path.getsize(ini) > 64 * 1024:
            return ["%s: too large" % ini], [], ""
        with open(ini, "rb") as f:
            text = f.read().decode("latin-1")
    except OSError:
        return ["cannot open %s" % ini], [], ""
    theme, perr = parse_theme(text)
    if perr:
        return [as_text(m) for m in perr], [], ""
    if read is not None:
        read["known"] = (theme, {}, {})
    base = folder if folder else (os.path.dirname(path) or ".")
    for f in (theme["font_file"], theme["font_file_title"], theme["font_file_extra"]):
        why = font_problem(os.path.join(base, as_path(f)), as_text(f)) if f else None
        if why:
            errors.append(why)
    for f in theme["icons"].values():
        why, info = icon_problem(os.path.join(base, as_path(f)), as_text(f))
        if why:
            errors.append(why)
        elif info[:2] != (16, 16):
            warnings.append("icon %s is %dx%d, not 16x16" % (as_text(f), info[0], info[1]))
    if theme["preview"]:                      # (the theme list's picture of it: shown only if it can be)
        why = preview_problem(os.path.join(base, as_path(theme["preview"])), as_text(theme["preview"]))
        if why:
            warnings.append(why)
    warnings += [as_text(w) for w in validate_theme(theme)]
    c = theme["color"]
    summary = "%s: text %.1f, muted %.1f, selection %.1f, signal %.1f%s" % (
        as_text(theme["name"]), contrast(c["text"], c["bg"]), contrast(c["text_muted"], c["bg"]),
        contrast(c["select_fg"], c["select_bg"]), contrast(c["signal"], c["bg"]),
        " (some settings ignored: newer format?)" if theme["unknown_keys"] else "")
    if folder:
        parsed = {}
        report, total = check_layouts(folder, theme, parsed)
        if read is not None:
            read["known"] = (theme, report, parsed)
        for file, (status, notes) in report.items():
            if status == "refused":
                errors += ["%s: %s" % (file, as_text(n)) for n in notes]
            elif status == "warn":
                warnings += ["%s: %s" % (file, as_text(n)) for n in notes]
        if not errors and any(s in ("ok", "warn") for s, _ in report.values()):
            m = _prepare(path, None, (theme, report, parsed))[0]   # (the texts measured as the mock-up lays them out)
            if m is not None:
                warnings += ["fit: " + n for n in fit_notes(m)]
        if report:
            summary += "; layouts: %s; pictures %d KB of %d KB" % (
                ", ".join("%s %s" % (f, s) for f, (s, _) in report.items()), (total + 1023) // 1024, PICTURE_BUDGET // 1024)
        own_np = report.get("nowplaying.layout", ("none",))[0] in ("none", "refused")
        idle = unused_pictures(folder, theme, own_np)
        if idle:
            summary += "; not used: %s" % ", ".join(idle[:6]) + (" and %d more" % (len(idle) - 6) if len(idle) > 6 else "")
    return errors, warnings, summary


def unused_pictures(folder, theme, own_np=False):
    """The PNGs in a theme's folder that neither theme.ini nor any of its layouts names (left from a draft: they
    cost the card's room, not the player's memory); heart.png is Fathom's own Now Playing's (own_np: it is shown)."""
    used = {os.path.normpath(as_path(f)) for f in theme["icons"].values()}
    if theme["preview"]:
        used.add(os.path.normpath(as_path(theme["preview"])))   # (the theme list's picture of it)
    if own_np:
        used.add(HEART)
    for file in sorted(os.listdir(folder)):
        if not file.endswith(".layout"):
            continue
        try:
            with open(os.path.join(folder, file), "rb") as f:
                text = f.read().decode("latin-1")
        except OSError:
            continue
        for line in text.split("\n"):                # (each line as the layout reader has it)
            t = uncommented(line).strip(SPACE)
            if "=" in t and t[0] != "[" and key_value(t)[1].lower().endswith(".png"):
                used.add(os.path.normpath(as_path(key_value(t)[1])))
    idle = []
    for root, dirs, files in os.walk(folder):
        dirs[:] = [d for d in dirs if not d.startswith(".")]
        for name in sorted(files):
            # (not hidden ones: the "._play.png" macOS's Finder leaves beside each file on a card, which the
            # player passes over too)
            if name.lower().endswith(".png") and not name.startswith("."):
                rel = os.path.normpath(os.path.relpath(os.path.join(root, name), folder))
                if rel not in used:
                    idle.append(rel)
    return sorted(idle)


def fathoms_fonts():
    """The folder of Fathom's fonts beside this file: the theme kit's fonts/, or the source's assets/fonts."""
    here = os.path.dirname(os.path.abspath(__file__))
    for d in (os.path.join(here, "fonts"), os.path.join(here, "..", "..", "assets", "fonts")):
        if all(os.path.isfile(os.path.join(d, f)) for fam in FAMILIES.values() for f in fam["files"]):
            return os.path.normpath(d)
    return None


def main(argv):
    strict = "--strict" in argv
    mock_dir = fonts_dir = None
    no_fonts = False
    themes = []
    it = iter(argv)
    for a in it:
        if a == "--strict":
            continue
        if a == "--mockup":
            mock_dir = next(it, None)
        elif a == "--fonts":
            fonts_dir = next(it, None)
        elif a == "--no-fonts":
            no_fonts = True
        else:
            themes.append(a)
    if not fonts_dir and not no_fonts:
        fonts_dir = fathoms_fonts()
    if any(a in ("-h", "--help") for a in themes):
        print(__doc__.strip())
        return 0
    if not themes or ("--mockup" in argv and not mock_dir):
        print(__doc__.strip())
        return 2
    bad = 0
    for path in themes:
        read = {}
        errors, warnings, summary = check_theme(path, read)
        word = "ERROR" if errors else "WARN " if warnings else "ok   "
        print("%s %s%s" % (word, path, " (%s)" % summary if summary else ""))
        for e in errors:
            print("      error: %s" % e)
        for w in warnings:
            print("      warning: %s" % w)
        if errors or (strict and warnings):
            bad = 1
        if mock_dir:
            svg, notes = mockup(path, fonts_dir, read.get("known"))
            if svg is None:
                print("      no mock-up: %s" % notes[0])
                continue
            os.makedirs(mock_dir, exist_ok=True)
            name = os.path.basename(os.path.abspath(path))
            name = os.path.splitext(name)[0] if name.endswith(".theme") else name
            out = os.path.join(mock_dir, name + ".svg")
            with open(out, "w", encoding="utf-8") as f:
                f.write(svg)
            print("      mock-up: %s" % out)
    return bad


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
