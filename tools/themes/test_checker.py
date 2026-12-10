#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""The stand-alone checker (fathom_theme_check.py) against the player's own reader.

    python3 tools/themes/test_checker.py [path/to/theme-check]

Run in the repository's folder. Its names are those of app/ui/layout_names.def;
it makes of every case in tests/data/layouts-cases.txt what the case says (the
player's reader is run on the same file by tests/test_layout.c); and, given the
C tool, the two say the same of a set of themes, good and bad.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import fathom_theme_check as ck  # noqa: E402
import png  # noqa: E402

fails = 0


def check(ok, what):
    global fails
    if not ok:
        fails += 1
        print("FAIL test_checker.py: %s" % what)


def names():
    """Its lists are the player's, name for name and in order."""
    text = open("app/ui/layout_names.def", encoding="utf-8").read()
    calls = re.findall(r'^LAYOUT_CALL\((\w+),\s*(\w+),', text, re.M)
    flags = re.findall(r'^LAYOUT_FLAG\((\w+),\s*(\w+),', text, re.M)
    check(calls == ck.CALLS, "the calls are not layout_names.def's: %s" % (set(calls) ^ set(ck.CALLS)))
    check(flags == ck.FLAGS, "the states are not layout_names.def's: %s" % (set(flags) ^ set(ck.FLAGS)))
    icons = re.findall(r'^LAYOUT_ICON_IMAGE\((\w+),', text, re.M)
    check(icons == ck.ICON_IMAGES, "the icons are not layout_names.def's: %s" % (set(icons) ^ set(ck.ICON_IMAGES)))
    src = open("app/ui/layout.c", encoding="utf-8").read()
    for name, mine in (("LAYOUT_KINDS", ck.KINDS), ("LAYOUT_COLORS", ck.COLORS), ("LAYOUT_FONTS", ck.FONTS),
                       ("LAYOUT_SOURCES", ck.SOURCES)):
        m = re.search(name + r"\[\w+\] = \{([^}]*)\}", src)
        check(m and re.findall(r'"(\w+)"', m.group(1)) == mine, "%s differs from layout.c's" % name)
    keys = re.findall(r'\[K_\w+\] = \{"(\w+)",', src)
    check(keys == [k for k, _ in ck.KEYS], "the keys differ from layout.c's: %s" % keys)
    hdr = open("app/ui/layout.h", encoding="utf-8").read()
    for name, mine in (("LAYOUT_FORMAT", ck.LAYOUT_FORMAT), ("LAYOUT_MAX_ELEMS", ck.MAX_ELEMS), ("LAYOUT_MAX_WHEN", ck.MAX_WHEN),
                       ("LAYOUT_MAX_STATES", ck.MAX_STATES), ("LAYOUT_POOL", ck.POOL)):
        m = re.search(r"#define %s\s+(\d+)" % name, hdr)
        check(m and int(m.group(1)) == mine, "%s differs from layout.h's" % name)
    check("#define LAYOUT_PICTURE_BUDGET   (600 * 1024)" in hdr and ck.PICTURE_BUDGET == 600 * 1024, "the pictures' budget")
    check("#define LAYOUT_PICTURE_FILE_MAX (512 * 1024)" in hdr and ck.PICTURE_FILE_MAX == 512 * 1024, "a picture file's most")
    check("#define LAYOUT_FILE_MAX   (16 * 1024)" in hdr and ck.FILE_MAX == 16 * 1024, "a layout file's most")
    for name, mine in (("LAYOUT_ROWS_MIN", ck.ROWS_MIN), ("LAYOUT_ROWS_MAX", ck.ROWS_MAX), ("LAYOUT_ROW_H_MIN", ck.ROW_H_MIN),
                       ("LAYOUT_MAX_DECOR", ck.MAX_DECOR), ("LAYOUT_ICONS_W", ck.ICONS_W),
                       ("LAYOUT_TILE_ROWS_MIN", ck.TILE_ROWS_MIN), ("LAYOUT_TILE_ROWS_MAX", ck.TILE_ROWS_MAX),
                       ("LAYOUT_TILE_ROWS", ck.TILE_ROWS), ("LAYOUT_TILE_MIN_W", ck.TILE_MIN_W), ("LAYOUT_TILE_MIN_H", ck.TILE_MIN_H),
                       ("LAYOUT_TILE_PAD", ck.TILE_PAD), ("LAYOUT_TILE_SPACE", ck.TILE_SPACE),
                       ("LAYOUT_TILE_ICON_MIN", ck.TILE_ICON_MIN), ("LAYOUT_TILE_ICON_MAX", ck.TILE_ICON_MAX),
                       ("LAYOUT_TILE_DETAIL_ICON", ck.TILE_DETAIL_ICON), ("LAYOUT_ICON_IMAGE_W_MAX", ck.ICON_IMAGE_W_MAX),
                       ("LAYOUT_ICON_UNKNOWN_MAX", ck.ICON_UNKNOWN_MAX)):
        m = re.search(r"#define %s\s+(\d+)" % name, hdr)
        check(m and int(m.group(1)) == mine, "%s differs from layout.h's" % name)
    files = re.search(r'LAYOUT_FILES\[LAYOUT_N\] = \{([^}]*)\}', src)
    check(files and re.findall(r'"([\w.]+)"', files.group(1)) == list(ck.SCREENS), "the layouts' files differ from layout.c's")


def cases():
    mint, errs = ck.parse_theme(open("assets/themes/studio-mint.theme", "rb").read().decode("latin-1"))
    check(not errs, "Studio Mint: %s" % errs)
    text = open("tests/data/layouts-cases.txt", "rb").read().decode("latin-1")
    parts = re.split(r"(?m)^=== (.*)\n", text)[1:]
    check(len(parts) // 2 >= 60, "%d cases read" % (len(parts) // 2))
    for head, body in zip(parts[0::2], parts[1::2]):
        bits = [b.strip() for b in head.split("|", 2)]
        name, expect, words = bits[0], bits[1], bits[2] if len(bits) > 2 else ""
        # ("name @header": a header's layout; "@list", "@home", "@albums" ...: that list's)
        file = "nowplaying.layout"
        for f in ck.SCREENS:
            if name.endswith("@" + f[:-len(".layout")]):
                file = f
        # ("^40", "^20bottom", "^none" in its name: read and checked under that header, a theme's header.layout's)
        hat = re.search(r"\^(none|(\d+)(bottom)?)", name)
        ck._header[0] = ck.STANDARD_HEADER if not hat else ck.Header(off=True) if hat.group(1) == "none" \
            else ck.Header(int(hat.group(2)), bool(hat.group(3)))
        layout, errors = ck.parse_layout(body, file)
        said = "\n".join(errors)
        warned = "\n".join(ck.validate_layout(layout, mint)) if not errors else ""
        ck._header[0] = ck.STANDARD_HEADER
        if expect == "refused":
            check(errors and words in said, 'case %s: refused with "%s"? %s' % (name, words, said or "it was read"))
            check(not name.startswith("one-reason") or len(errors) == 1, "case %s: one reason? %s" % (name, said))
        elif expect == "warn":
            check(not errors and words in warned, 'case %s: warned with "%s"? %s%s' % (name, words, said, warned))
        else:
            check(expect == "ok" and not errors and not warned, "case %s: read without a word? %s%s" % (name, said, warned))
    # Fathom's own layouts and the test theme's: nothing to say
    for path in ("assets/layouts/nowplaying.layout", "assets/layouts/header.layout", "assets/layouts/list.layout",
                 "tests/data/themes/Layout Test/nowplaying.layout", "tests/data/themes/Layout Test/header.layout",
                 "tests/data/themes/Layout Test/list.layout", "tests/data/themes/Layout Test/home.layout"):
        layout, errors = ck.parse_layout(open(path, "rb").read().decode("latin-1"), os.path.basename(path))
        check(not errors and not ck.validate_layout(layout, mint), "%s: %s" % (path, errors))


INI = """[theme]
name = %s
[color]
bg = #000000
surface = #101010
text = #FFFFFF
text_muted = #CCCCCC
select_bg = #FFFFFF
select_fg = #000000
signal = #FFFFFF
%s"""
LAY = "[layout]\nformat = 1\n"


def made_themes(root):
    """Themes with something wrong (or not) in their layouts and pictures: their folders."""
    def theme(name, layout, extra="", pics=()):
        d = os.path.join(root, name)
        os.mkdir(d)
        open(os.path.join(d, "theme.ini"), "w").write(INI % (name, extra))
        if layout is not None:
            open(os.path.join(d, "nowplaying.layout"), "w").write(layout)
        for file, w, h, alpha in pics:
            png.write(os.path.join(d, file), w, h, [(1, 2, 3, 4) if alpha else (1, 2, 3)] * (w * h))
        return d
    image = LAY + "[image a]\nx = 0\ny = 0\nfile = a.png\n"
    three = image + "[image b]\nx = 0\ny = 0\nfile = b.png\n[image c]\nx = 0\ny = 0\nfile = c.png\n"
    out = [
        theme("Plain", None),
        theme("Laid", image, pics=[("a.png", 32, 32, True)]),
        theme("Typo", LAY + "[text t]\nx = 1\ny = 1\ntext = {titel}\n"),
        theme("NoPic", image),
        theme("BigPic", image, pics=[("a.png", 400, 300, False)]),
        theme("NotPng", image),
        theme("Heavy", three, pics=[("a.png", 320, 240, True), ("b.png", 320, 240, True), ("c.png", 320, 240, True)]),
        theme("Light", three, pics=[("a.png", 320, 212, False), ("b.png", 320, 212, False), ("c.png", 320, 212, False)]),
        theme("Faint", LAY + "[text t]\nx = 1\ny = 1\ntext = {title}\ncolor = surface\n"),
        theme("Murky", None, extra="info = #101010\n"),
        theme("Newer", "[layout]\nformat = 7\n[hologram x]\nz = 1\n"),
        theme("Twice", image + "[image b]\nx = 9\ny = 9\nfile = a.png\nfile.paused = a.png\n", pics=[("a.png", 200, 200, True)]),
        # Now Playing on the whole screen, with a top line of its own
        theme("Whole", LAY + "[screen]\nheader = hide\n[text b]\nright = 8\ny = 4\ntext = {battery}\n[icons i]\ny = 2\nleft_of = b\n"
                             "[box foot]\nx = 0\ny = 236\nw = 320\nh = 4\nbg = signal\n"),
        # text under 15 px: warned of, unless the theme chose it ([font] small = yes)
        theme("Tiny", LAY + "[text t]\nx = 1\ny = 1\ntext = {title}\nfont = 10\n", extra="[font]\nmeta = 12\n"),
        theme("TinyChosen", LAY + "[text t]\nx = 1\ny = 1\ntext = {title}\nfont = 10\n", extra="[font]\nmeta = 12\nsmall = yes\n"),
        theme("TinyMaybe", None, extra="[font]\nsmall = maybe\n"),
        # pop-ups of the theme's own: colours by name or #RRGGBB, shape, place; faint, wrong, an extra face without its font
        theme("Popup", None, extra="[popup]\nbg = signal\ncolor = #04251A\nborder = 0\nradius = pill\npad = 10\nplace = top\nbar_color = text\nbar_bg = #101010\n"),
        theme("PopupFaint", None, extra="[popup]\nbg = surface\ncolor = surface\n"),
        theme("PopupWrong", None, extra="[popup]\nborder = 9\nplace = left\nbg = red\n"),
        theme("PopupFace", None, extra="[popup]\nface = extra\n"),
        # 50 pictures, two to an element: more than the player keeps (48), however small
        theme("Many", LAY + "".join("[image i%d]\nx = 0\ny = 0\nfile = p%d.png\nfile.paused = q%d.png\n" % (i, i, i)
                                    for i in range(25)),
              pics=[("%s%d.png" % (c, i), 1, 1, False) for i in range(25) for c in "pq"]),
        # gradients: the screen down, a box across, a bar's part done across
        theme("Ramp", LAY + "[screen]\nbg = #2B1E4F\nbg_to = #07080F\n[box b]\nx = 0\ny = 100\nw = 320\nh = 40\nbg = #3A3470\n"
                            "bg_to = #10142A\ngradient = horizontal\n[progress p]\nx = 10\ny = 180\nw = 300\nh = 8\n"
                            "color = #FF3D7F\ncolor_to = #FFC24B\ngradient = horizontal\n"),
        # bars of pictures: their size without w and h; a w that isn't the picture's; two pictures of two sizes
        theme("BarPics", LAY + "[progress p]\nx = 100\ny = 180\nimage = done.png\nbg_image = track.png\nknob = k.png\n"
                               "[progress q]\nx = 10\ny = 20\nimage = up.png\ndirection = up\n",
              pics=[("done.png", 120, 10, True), ("track.png", 120, 10, False), ("k.png", 12, 12, True), ("up.png", 8, 100, True)]),
        # the music's level: a bar of each, 100 px (the mock-up's sample: 72, 76, 66)
        theme("Levels", LAY + "".join("[progress %s]\nx = 10\ny = %d\nw = 100\nh = 4\nsource = %s\ncolor = #10%d0F0\n" % (s, 150 + 8 * k, s, k)
                                      for k, s in enumerate(("level", "level_left", "level_right")))),
        theme("BarWrong",LAY + "[progress p]\nx = 100\ny = 180\nw = 100\nh = 10\nimage = done.png\n", pics=[("done.png", 120, 10, True)]),
        theme("BarTwo", LAY + "[progress p]\nx = 100\ny = 180\nimage = done.png\nbg_image = track.png\n",
              pics=[("done.png", 120, 10, True), ("track.png", 100, 10, True)]),
        # a backdrop, after the text in the file: drawn under it, and the dark text on it not measured
        theme("Blurred", LAY + "[text t]\nx = 30\ny = 40\ntext = Over it\ncolor = #101010\n"
                               "[backdrop b]\nx = 20\ny = 30\nw = 200\nh = 100\nblur = 2\ndim = 40\nbg = #203040\n"),
    ]
    open(os.path.join(root, "NotPng", "a.png"), "w").write("not a picture\n")
    # [icon_images]: a tiled Home's and the lists' own icons, one too large for a row, one for a tile, a name not an icon
    icons = theme("IconPics", None, pics=[("i24.png", 24, 24, True), ("i60.png", 60, 60, True), ("i80.png", 80, 80, True)])
    open(os.path.join(icons, "home.layout"), "w").write(LAY + "[list]\ntiles = 3\n[icon_images]\ntint = yes\n"
                                                        "albums = i24.png\nsongs = i80.png\n")
    open(os.path.join(icons, "list.layout"), "w").write(LAY + "[icon_images]\nsearch = i24.png\nradio = i60.png\nvinyl = i24.png\n")
    out.append(icons)
    # the albums' grid: four across, the covers alone, and a cover size it doesn't use (warned of)
    grid = theme("Grid", None)
    open(os.path.join(grid, "albums.layout"), "w").write(LAY + "[list]\ntiles = 4\nrows = 3\ntile_name = no\ncover = 40\n")
    out.append(grid)
    # the header's height, place and show: at the foot, 20 px (Now Playing's box past the 220 px it leaves); 40 px at
    # the top (16 rows too low under it: refused); none, with the screen's name in the footer and nothing of the battery
    rows16 = LAY + "[list]\nrows = 16\ngap = 4\n"
    footed = theme("Footed", LAY + "[box b]\nx = 0\ny = 215\nw = 320\nh = 10\nbg = surface\n")
    open(os.path.join(footed, "header.layout"), "w").write(LAY + "[screen]\nheight = 20\nplace = bottom\n[text t]\nx = 8\ny = 0\n"
                                                           "h = 20\nvalign = middle\ntext = {screen}\nfont = meta\n")
    open(os.path.join(footed, "list.layout"), "w").write(rows16)
    tall = theme("Tall", None)
    open(os.path.join(tall, "header.layout"), "w").write(LAY + "[screen]\nheight = 40\n[text t]\nx = 8\ny = 0\nh = 40\n"
                                                         "valign = middle\ntext = {screen}\nfont = head\n")
    open(os.path.join(tall, "list.layout"), "w").write(rows16)
    headless = theme("Headless", None)
    open(os.path.join(headless, "header.layout"), "w").write(LAY + "[screen]\nshow = no\n")
    open(os.path.join(headless, "list.layout"), "w").write(LAY + "[list]\nbottom = 24\n")
    open(os.path.join(headless, "footer.layout"), "w").write(LAY + "[screen]\nheight = 24\n[text where]\nx = 8\ny = 4\ntext = {place}\n")
    out += [footed, tall, headless]
    bad = os.path.join(root, "Broken.theme")
    open(bad, "w").write("[theme]\nname = Broken\n\n[color]\nbg = red\n")
    return out + [bad]


def same_as_c(tool, path):
    """The C tool and this one on a theme: the same word, numbers and reasons (in the characters of UTF-8 both)."""
    c = subprocess.run([tool, path], capture_output=True).stdout.decode("utf-8", "replace")
    errors, warnings, summary = ck.check_theme(path)
    word = "ERROR" if errors else "WARN" if warnings else "ok"
    check(c.split(None, 1)[0] == word, "%s: the C tool says %s, the checker %s\n%s" % (path, c.split(None, 1)[0], word, c))
    for msg in errors + warnings:
        core = msg.split(": ", 1)[1] if msg.startswith("nowplaying.layout: ") else msg
        if "not found" in msg or "can't be used" in msg or msg.startswith("fit: "):
            continue                    # (fit: the checker's alone, measured in its mock-up's scenes)
        check(core in c, "%s: \"%s\" is not in what the C tool says:\n%s" % (path, msg, c))
    # every line the C tool gives after its first is one of this checker's too
    for line in c.splitlines()[1:]:
        check(any(line in m or m in line or line.split(": ", 1)[-1] in m for m in errors + warnings),
              "%s: the C tool also says \"%s\"" % (path, line))
    # ...and what each says of a layout, in the same order
    for file in ck.SCREENS:
        mine = [m for m in errors + warnings if m.startswith(file + ": ")]
        its = [line for line in c.splitlines()[1:] if line.startswith(file + ": ")]
        check(sorted(mine) != sorted(its) or mine == its, "%s: %s in another order: %s, the C tool %s" % (path, file, mine, its))
    nums = re.search(r"text [\d.]+, muted [\d.]+, selection [\d.]+, signal [\d.]+", c)
    check(not nums or nums.group(0) in summary, "%s: contrasts %s, not in \"%s\"" % (path, nums and nums.group(0), summary))
    kb = re.search(r"pictures \d+ KB of 600 KB", c)
    check(not kb or kb.group(0) in summary, "%s: %s, not in \"%s\"" % (path, kb and kb.group(0), summary))
    newer = "(some settings ignored: newer format?)"    # (where the C tool says the contrasts: not when a file is missing)
    check(not nums or (newer in c.split("\n", 1)[0]) == (newer in summary), "%s: \"%s\" said by one alone:\n%s\n%s" % (path, newer, c, summary))


def against_c(tool):
    """The C tool and this one, on the same themes."""
    root = tempfile.mkdtemp(prefix="fathom-checker-")
    try:
        for path in made_themes(root) + ["assets/themes/studio-mint.theme", "assets/themes/pixel-pastel.theme",
                                         "tests/data/example-themes/night-owl.theme", "tests/data/themes/Layout Test"]:
            same_as_c(tool, path)
    finally:
        shutil.rmtree(root, ignore_errors=True)


# Layouts the checker once read otherwise than the player: (the theme's name, its nowplaying.layout's lines after
# [layout], what the checker says of it: a reason it is refused for, or None for none)
FIXED = [
    # an element's face: "main or extra", as layout.c says (not "main, extra")
    ("FaceWord", "[text t]\nx = 1\ny = 1\ntext = a\nface = 0\n", "[text t] face = 0: main or extra"),
    # the icons a row hides: nothing between two commas, or after the last, is no name (as strtok), not a wrong one
    ("HideCommas", "[screen]\nheader = hide\n[text b]\nright = 8\ny = 4\ntext = {battery}\n[icons i]\ny = 2\nleft_of = b\n"
                   "hide = play,,wifi,\n", None),
    ("HideSpace", "[screen]\nheader = hide\n[text b]\nright = 8\ny = 4\ntext = {battery}\n[icons i]\ny = 2\nleft_of = b\n"
                  "hide = play, ,wifi\n", "[icons i] hide = : play, shuffle"),
    # a text without its words and with face = extra and no px: the words said first (the order of layout.c's finish)
    ("TextFirst", "[text t]\nx = 1\ny = 1\nface = extra\n", "[text t]: what it says (text = ...)"),
]


# ...and themes: (the name, its theme.ini's bytes, a nowplaying.layout's lines after [layout] or None, what the
# checker says of it as FIXED, whether it has a mock-up or what its mock-up must show, and the files beside them: a
# name and the file it is a copy of, or None for a picture of 16 x 16)
FIXED_THEMES = [
    # a byte-order mark before theme.ini's first line (as Notepad saves "UTF-8"): read, and drawn
    ("Bom", b"\xef\xbb\xbf" + (INI % ("Bom", "")).encode(), None, None, True, ()),
    # the cover's colours are a layout's: in theme.ini's [color] they are keys of a newer format, whatever they say
    ("ArtColour", (INI % ("ArtColour", "art = #123456\nart_dim = red\n")).encode(), None, None, True, ()),
    # numbers in theme.ini are digits 0 to 9 after C's spaces, as theme.c reads them: not a "²" (which Python's
    # isdigit took, and int() then refused: the checker stopped), nor after a no-break space (Python's \s took it)
    ("Superscript", (INI % ("Superscript", "[popup]\nborder = \u00b2\n")).encode("latin-1"), None, "[popup] border = ", False, ()),
    ("NoBreak", (INI % ("NoBreak", "[font]\nmeta = \u00a020\n")).encode("latin-1"), None, "[font] meta = ", False, ()),
    # theme.ini is read to its first NUL byte, as the player reads it: what follows isn't the theme's
    ("Nul", (INI % ("Nul", "")).encode() + b"\0[color]\nbg = red\n", None, None, True, ()),
    # what the files say, said in their letters: the theme's name, a layout's words
    ("Accents", (INI % ("Caf\u00e9 \u2665", "")).encode(), "[text t]\nx = 1\ny = 1\ntext = {titel} \u00e9\n",
     "{titel} is not a call", True, ()),
    # pictures named in quotes, or with a ";" that is no comment: used, as the layout reader reads them
    ("Quoted", (INI % ("Quoted", "")).encode(), '[image a]\nx = 0\ny = 0\nfile = "a b.png"\n[image b]\nx = 0\ny = 0\nfile = c;d.png\n',
     None, True, (("a b.png", None), ("c;d.png", None))),
    # files named in UTF-8's letters: a layout's picture, an icon, a font, each found (and none "not used")
    ("Names", (INI % ("Names", "[icons]\nplay = \u25b6-caf\u00e9.png\n[font]\nfile = f\u00f6nt.ttf\n")).encode(),
     "[image a]\nx = 0\ny = 0\nfile = caf\u00e9.png\n", None, "@font-face",
     (("caf\u00e9.png", None), ("\u25b6-caf\u00e9.png", None), ("f\u00f6nt.ttf", "assets/fonts/VT323-Regular.ttf"))),
    # a bar in characters of UTF-8's: two characters of three bytes each, as the player counts them, and drawn so
    ("CharsUtf8", (INI % ("CharsUtf8", "")).encode(), "[progress p]\nx = 0\ny = 0\nw = 100\nstyle = text\nchars = █░\n",
     None, ">█</text>", ()),
    ("CharsThree", (INI % ("CharsThree", "")).encode(), "[progress p]\nx = 0\ny = 0\nw = 100\nstyle = text\nchars = █-░\n",
     "chars = \u2588-\u2591: two characters", True, ()),
    # the two characters are kept with the layout's texts, and count towards their most (3072 bytes)
    ("CharsPool", (INI % ("CharsPool", "")).encode(), "[text t]\nx = 1\ny = 1\nw = 300\ntext = %s\n[progress p]\nx = 0\ny = 0\nw = 100\n"
     "style = text\nchars = #.\n" % ("a" * 3068), "the layout's texts are too long together", True, ()),
    # theme.ini read strictly, as theme.c: a value as the docs write it, or the theme refused with its line and what
    # the key takes (they were guessed at: "15px" read 15, "big" 0, "Light" dark, format 2 as 1)
    ("BodyPx", (INI % ("BodyPx", "[font]\nbody = 15px\n")).encode(), None, "line 12: [font] body = 15px: a size from 6 to 64 px",
     False, ()),
    ("RadiusWord", (INI % ("RadiusWord", "[shape]\nradius = big\n")).encode(), None, "line 12: [shape] radius = big: 0 to 20 px",
     False, ()),
    ("BaseCase", (INI % ("BaseCase", "[theme]\nbase = Light\n")).encode(), None, "line 12: [theme] base = Light: dark or light",
     False, ()),
    ("FamilyCase", (INI % ("FamilyCase", "[font]\nfamily = Atkinson\n")).encode(), None,
     "line 12: [font] family = Atkinson: atkinson, arkpixel, galmuri or vt323", False, ()),
    ("FormatNewer", (INI % ("FormatNewer", "[theme]\nformat = 2\n")).encode(), None,
     "line 12: [theme] format = 2: written for a newer Fathom (theme format 2; this one reads 1)", False, ()),
    ("FormatWord", (INI % ("FormatWord", "[theme]\nformat = one\n")).encode(), None, "line 12: [theme] format = one: 1", False, ()),
    ("CornerCase", (INI % ("CornerCase", "[shape]\ncorner = Round\n")).encode(), None,
     "line 12: [shape] corner = Round: round, stepped or square", False, ()),
    ("DecorCase", (INI % ("DecorCase", "[decor]\nicons = Pixel\n")).encode(), None, "line 12: [decor] icons = Pixel: line or pixel",
     False, ()),
    ("NoIcon", (INI % ("NoIcon", "[icons]\nplay =\n")).encode(), None,
     "line 12: [icons] play = : an icon file in the theme's folder (icons/play.png)", False, ()),
    ("SectionAndKey", (INI % ("SectionAndKey", "[font] body = 20\n")).encode(), None, "line 11: bad section", False, ()),
    ("AsWritten", (INI % ("AsWritten", "[theme]\nformat = 1\nbase = dark\n[font]\nfamily = vt323\nbody = 26\n[shape]  ; ok\n"
                                       "radius = 0\n")).encode(), None, None, True, ()),
]


def fixed(tool):
    """The layouts of FIXED and the themes of FIXED_THEMES, each a theme of its own: as the checker says, and (given
    the C tool) as it."""
    with tempfile.TemporaryDirectory() as root:
        cases = [(name, (INI % (name, "")).encode(), layout, says, True, ()) for name, layout, says in FIXED] + FIXED_THEMES
        for name, ini, layout, says, drawn, files in cases:
            d = os.path.join(root, name)
            os.mkdir(d)
            with open(os.path.join(d, "theme.ini"), "wb") as f:
                f.write(ini)
            if layout is not None:
                with open(os.path.join(d, "nowplaying.layout"), "w", encoding="utf-8") as f:
                    f.write(LAY + layout)
            for file, source in files:
                if source:
                    shutil.copy(source, os.path.join(d, file))
                else:
                    png.write(os.path.join(d, file), 16, 16, [(200, 100, 50, 255)] * 256)
            errors, warnings, summary = ck.check_theme(d)
            check(any(says in e for e in errors) if says else not errors, "%s: %s? %s" % (name, says or "no error", errors))
            called = re.search(rb"(?m)^name = (.*)$", ini).group(1).decode("utf-8", "replace")
            check(not summary or summary.startswith(called + ":"), "%s: the summary names it %s" % (name, summary))
            check("not used" not in summary, "%s: %s" % (name, summary))
            svg, notes = ck.mockup(d)
            check((svg is not None) == bool(drawn), "%s: a mock-up? %s" % (name, notes[:1]))
            check(not isinstance(drawn, str) or drawn in (svg or ""), "%s: its mock-up doesn't show %s" % (name, drawn))
            if tool:
                same_as_c(tool, d)


def theme_files_checked(tool):
    """A theme's files as the player checks them (theme.c: theme_font_file, theme_icon_file; layout.c): each refused for
    what the player refuses it for, with the same words from the C tool."""
    font = "assets/fonts/VT323-Regular.ttf"
    with tempfile.TemporaryDirectory() as root:
        def theme(name, extra="", files=(), folders=()):
            d = os.path.join(root, name)
            os.mkdir(d)
            with open(os.path.join(d, "theme.ini"), "w", encoding="utf-8") as f:
                f.write(INI % (name, extra))
            for file, data in files:
                os.makedirs(os.path.dirname(os.path.join(d, file)), exist_ok=True)
                with open(os.path.join(d, file), "wb") as f:
                    f.write(data)
            for folder in folders:
                os.makedirs(os.path.join(d, folder))
            return d
        vt = open(font, "rb").read()
        # a glyph of VT323's (16 bytes or more) made a composite of itself: stb_truetype would follow it for ever
        tabs = {vt[12 + 16 * i:16 + 16 * i]: struct.unpack(">II", vt[20 + 16 * i:28 + 16 * i])
                for i in range(struct.unpack(">H", vt[4:6])[0])}
        lng, ng = vt[tabs[b"head"][0] + 51], struct.unpack(">H", vt[tabs[b"maxp"][0] + 4:tabs[b"maxp"][0] + 6])[0]
        loca, glyf = tabs[b"loca"][0], tabs[b"glyf"][0]
        span = ((lambda i: struct.unpack(">II", vt[loca + 4 * i:loca + 4 * i + 8])) if lng else
                (lambda i: tuple(2 * x for x in struct.unpack(">HH", vt[loca + 2 * i:loca + 2 * i + 4]))))
        k = next(i for i in range(1, ng) if span(i)[1] >= span(i)[0] + 16)
        loop = bytearray(vt)
        q = glyf + span(k)[0]
        loop[q:q + 2] = b"\xff\xff"
        loop[q + 10:q + 14] = struct.pack(">HH", 0, k)
        # read as stb_truetype reads it (fontcov.c: stb_tables_ok): 0 units per em (an infinite scale), and the
        # cmap's binary search sent past the file by its range shift
        em0 = bytearray(vt)
        em0[tabs[b"head"][0] + 18:tabs[b"head"][0] + 20] = b"\0\0"
        cm = tabs[b"cmap"][0]
        recs = [struct.unpack(">HHI", vt[cm + 4 + 8 * i:cm + 12 + 8 * i])
                for i in range(struct.unpack(">H", vt[cm + 2:cm + 4])[0])]
        im = cm + [off for plat, enc, off in recs if plat == 0 or (plat == 3 and enc in (1, 10))][-1]
        check(vt[im:im + 2] == b"\0\4", "VT323's cmap for stb is format 4")
        shift = bytearray(vt)
        shift[im + 12:im + 14] = b"\xff\xfe"
        icon = os.path.join(root, "icon.png")
        png.write(icon, 16, 16, [(200, 100, 50, 255)] * 256)
        icon = open(icon, "rb").read()
        cases = [
            # [font] extra: checked as the others (the player once let it pass, and drew face = extra in the main font)
            (theme("ExtraGone", "[font]\nextra = fonts/Nope.ttf\n"), "font file fonts/Nope.ttf not found"),
            (theme("ExtraHere", "[font]\nextra = fonts/vt.ttf\n", [("fonts/vt.ttf", vt)]), None),
            (theme("FontEmpty", "[font]\nfile = a.ttf\n", [("a.ttf", b"")]), "font file a.ttf is empty"),
            (theme("FontText", "[font]\nfile = a.ttf\n", [("a.ttf", b"not a font, only text\n" * 4)]),
             "font file a.ttf isn't a font the player can read"),
            (theme("FontPng", "[font]\nfile_title = a.ttf\n", [("a.ttf", icon)]), "font file a.ttf isn't a font"),
            # damaged past its table of characters: stb_truetype reads it with no bounds, so the player refuses it
            (theme("FontCut", "[font]\nfile = a.ttf\n", [("a.ttf", vt[:len(vt) * 2 // 3])]),
             "font file a.ttf isn't a font the player can read"),
            (theme("FontLoop", "[font]\nfile = a.ttf\n", [("a.ttf", bytes(loop))]),
             "font file a.ttf isn't a font the player can read"),
            (theme("FontEm0", "[font]\nfile = a.ttf\n", [("a.ttf", bytes(em0))]),
             "font file a.ttf isn't a font the player can read"),
            (theme("FontTag", "[font]\nfile = a.ttf\n", [("a.ttf", b"\0\1\0\x9b" + vt[4:])]),
             "font file a.ttf isn't a font the player can read"),
            (theme("FontTrue", "[font]\nfile = a.ttf\n", [("a.ttf", b"true" + vt[4:])]), None),
            (theme("FontShift", "[font]\nfile = a.ttf\n", [("a.ttf", bytes(shift))]),
             "font file a.ttf isn't a font the player can read"),
            # made to get past the check, each a crash or a blow-up in stb_truetype once taken (tests/fixtures/fonts):
            # a component read as stb reads it (itself), 12.8 M points in one glyph, a kern table of 0 or 2 bytes at the end
            *[(theme("Crafted" + n.split(".")[0].title().replace("_", ""), "[font]\nfile = a.ttf\n",
                     [("a.ttf", open("tests/fixtures/fonts/" + n, "rb").read())]),
               "font file a.ttf isn't a font the player can read")
              for n in ("comp_self.ttf", "bomb.ttf", "kern_eof.ttf", "kern_eof2.ttf")],
            # 2 MB at most: the font, then nothing the player reads
            (theme("FontEdge", "[font]\nfile = a.ttf\n", [("a.ttf", vt + b"\0" * (ck.FONT_FILE_MAX - len(vt)))]), None),
            (theme("FontOver", "[font]\nfile = a.ttf\n", [("a.ttf", vt + b"\0" * (ck.FONT_FILE_MAX + 1 - len(vt)))]),
             "font file a.ttf is 2049 KB, over 2 MB"),   # (KB rounded up: a byte over is over)
            (theme("FontDir", "[font]\nfile = a.ttf\n", folders=["a.ttf"]), "font file a.ttf not found"),
            # icons: a PNG of 64 KB at most, a file
            (theme("IconEdge", "[icons]\nplay = p.png\n", [("p.png", icon + b"\0" * (ck.ICON_FILE_MAX - len(icon)))]), None),
            (theme("IconOver", "[icons]\nplay = p.png\n", [("p.png", icon + b"\0" * (ck.ICON_FILE_MAX + 1 - len(icon)))]),
             "icon p.png is 65 KB, over 64 KB"),
            (theme("IconJpeg", "[icons]\nplay = p.jpg\n", [("p.jpg", b"\xff\xd8\xff\xe0" + b"\0" * 60)]), "icon p.jpg isn't a PNG"),
            (theme("IconDir", "[icons]\nplay = p.png\n", folders=["p.png"]), "icon p.png not found"),
            (theme("IconEmpty", "[icons]\nplay = p.png\n", [("p.png", b"")]), "icon p.png is empty"),
            # "/" between folders, and a font outside said once
            (theme("FontSlash", "[font]\nfile = fonts\\a.ttf\n"), "line 12: [font] file = fonts\\a.ttf: use / between folders (no \\ or :)"),
            (theme("IconDrive", "[icons]\nplay = C:p.png\n"), "line 12: [icons] play = C:p.png: use / between folders"),
            (theme("FontOut", "[font]\nfile = ../a.ttf\nmeta = 16\nbody = 20\n"),
             "line 12: [font] file = ../a.ttf: font files must be inside the theme's folder"),
            # a folder named as a layout: refused (the player can't read it), not passed over
            (theme("LayoutDir", folders=["nowplaying.layout"]), "nowplaying.layout: can't be read: it isn't a file"),
            (theme("PictureDir", "", [("nowplaying.layout", (LAY + "[image a]\nx = 0\ny = 0\nfile = a.png\n").encode())],
                   folders=["a.png"]), "picture a.png can't be read"),
        ]
        for d, says in cases:
            errors, warnings, _ = ck.check_theme(d)
            check(any(says in e for e in errors) if says else not errors, "%s: %s? %s" % (os.path.basename(d), says or "no error", errors))
            if says and "must be inside" in says:
                check(sum("must be inside" in e for e in errors) == 1, "%s: said once? %s" % (os.path.basename(d), errors))
            if tool:
                c = subprocess.run([tool, d], capture_output=True).stdout.decode("utf-8", "replace")
                check((c.split(None, 1)[0] == "ERROR") == bool(says) and (not says or says in c), "%s: the C tool says\n%s" % (d, c))
                same_as_c(tool, d)
        # a theme's folder named with a "/" after it, or its theme.ini: the same theme (the C tool took "Dir/" for a file)
        d = os.path.join(root, "LayoutDir")
        for path in (d + "/", os.path.join(d, "theme.ini")):
            errors = ck.check_theme(path)[0]
            check(any("nowplaying.layout" in e for e in errors), "%s: its layouts checked? %s" % (path, errors))
            if tool:
                c = subprocess.run([tool, path], capture_output=True).stdout.decode("utf-8", "replace")
                check(c.startswith("ERROR") and "nowplaying.layout: can't be read" in c, "%s: the C tool says\n%s" % (path, c))
        # a NAME.theme whose name is longer than the player keeps (127 bytes)
        for n, bad in ((121, False), (122, True)):
            path = os.path.join(root, "x" * n + ".theme")
            with open(path, "w") as f:
                f.write(INI % ("Long", ""))
            errors = ck.check_theme(path)[0]
            check(any("its file name is too long (127 characters at most)" in e for e in errors) == bad, "%d: %s" % (n + 6, errors))
            if tool:
                c = subprocess.run([tool, path], capture_output=True).stdout.decode("utf-8", "replace")
                check(("its file name is too long" in c) == bad and c.startswith("ERROR") == bad, "%d: the C tool says\n%s" % (n + 6, c))


def budget(tool):
    """What a theme's pictures take, as the player counts it: a refused layout's pictures not at all (it isn't used), and
    with Now Playing Fathom's own, the heart it shows (heart.png); a size in two faces is two fonts. With the C tool's
    words (same_as_c: its count of KB too)."""
    with tempfile.TemporaryDirectory() as root:
        def theme(name, layouts, pics=(), extra=""):
            d = os.path.join(root, name)
            os.mkdir(d)
            with open(os.path.join(d, "theme.ini"), "w", encoding="utf-8") as f:
                f.write(INI % (name, extra))
            for file, text in layouts.items():
                with open(os.path.join(d, file), "w", encoding="utf-8") as f:
                    f.write(LAY + text)
            for file, w, h, alpha in pics:
                png.write(os.path.join(d, file), w, h, [(1, 2, 3, 4) if alpha else (1, 2, 3)] * (w * h))
            return d

        def image(*files):
            return "".join("[image i%d]\nx = 0\ny = 0\nfile = %s\n" % (i, f) for i, f in enumerate(files))
        big = 320, 240, True                       # (225 KB each in the player's memory)
        cases = [
            # Fathom's Now Playing shows the theme's heart: counted, and not "not used"
            ("HeartShown", {"header.layout": image("s.png")}, [("s.png", 16, 16, False), ("heart.png", 16, 16, True)], None,
             "pictures 2 KB of 600 KB", ""),
            # ...not with a Now Playing of the theme's own that doesn't name it
            ("HeartIdle", {"nowplaying.layout": image("s.png")}, [("s.png", 16, 16, False), ("heart.png", 16, 16, True)], None,
             "pictures 1 KB of 600 KB", "not used: heart.png"),
            # ...and the heart can be what takes the theme over the budget: the reason says so
            ("HeartOver", {"header.layout": image("a.png", "b.png")}, [("a.png",) + big, ("b.png",) + big, ("heart.png",) + big],
             "pictures take 675 KB of memory, over 600 KB (heart.png, Fathom's Now Playing's, among them)", None, ""),
            # a refused layout's pictures take nothing: the others' 450 KB are within the budget
            ("RefusedPics", {"nowplaying.layout": image("a.png", "gone.png"), "header.layout": image("c.png"), "list.layout": image("d.png")},
             [("a.png",) + big, ("c.png",) + big, ("d.png",) + big], "nowplaying.layout: picture gone.png can't be read",
             "pictures 450 KB of 600 KB", ""),
        ]
        for name, layouts, pics, says, summary_has, idle in cases:
            d = theme(name, layouts, pics)
            errors, warnings, summary = ck.check_theme(d)
            check(any(says in e for e in errors) if says else not errors, "%s: %s? %s" % (name, says or "no error", errors))
            check(not says or len(errors) == (1 if name == "RefusedPics" else len(layouts)), "%s: %s" % (name, errors))
            check(not summary_has or summary_has in summary, "%s: %s? %s" % (name, summary_has, summary))
            check((idle in summary) if idle else "not used" not in summary, "%s: %s" % (name, summary))
            if tool:
                same_as_c(tool, d)
        # a size in two faces is two fonts: 12 sizes in the main font and the extra one make 24 (all used), one more 25
        vt = os.path.join(root, "vt.ttf")
        shutil.copy("assets/fonts/VT323-Regular.ttf", vt)

        def texts(sizes, face, x):                 # (a column of them, none on another: the mock-up's fit notes stay quiet)
            return "".join("[text %s%d]\nx = %d\ny = %d\nw = 150\ntext = a\nfont = %d\nface = %s\n" % (face, px, x, 34 * i, px, face)
                           for i, px in enumerate(sizes))

        def rows(face, px):
            return "[list]\nface = %s\nfont = %d\nvalue_font = %d\n" % (face, px, px + 1)
        for name, extra, more, refused in (("Faces", "[font]\nextra = vt.ttf\n", False, False),
                                           ("FacesOver", "[font]\nextra = vt.ttf\n", True, True),
                                           ("NoExtraFace", "", True, False)):      # (without [font] extra: one font)
            # Now Playing 6 sizes in each face; the lists 21 to 26, in each face
            layouts = {"nowplaying.layout": texts(range(15, 21), "main", 0) + texts(range(15, 21), "extra", 160),
                       "list.layout": rows("main", 21), "albums.layout": rows("extra", 21), "songs.layout": rows("main", 23),
                       "settings.layout": rows("extra", 23), "artists.layout": rows("main", 25), "stations.layout": rows("extra", 25)}
            if more:
                layouts["home.layout"] = "[list]\nfont = 40\n"
            d = theme(name, layouts, extra=extra)
            if extra:
                shutil.copy(vt, d)
            errors = ck.check_theme(d)[0]
            check(any("more than 24 text sizes" in e and "a size in two faces is two" in e for e in errors) == refused,
                  "%s: refused for its sizes? %s" % (name, errors))
            if tool:
                same_as_c(tool, d)


def theme_sizes():
    """A theme's own text sizes, all its layouts' together: 24 at most. As test_layout.c: Now Playing 6, the header 6,
    the seven lists' 2 each make 26 (all refused); one list fewer, 24 (all used)."""
    with open("tests/data/themes/Layout Test/theme.ini", encoding="utf-8") as f:
        theme = ck.parse_theme(f.read())[0]
    with tempfile.TemporaryDirectory() as d:
        px = 15
        for file in ck.SCREENS:
            text = "[layout]\nformat = 1\n"
            if file == "footer.layout":
                pass                           # (a footer: no sizes of its own here)
            elif file in ck.LISTS:
                text += "[list]\nrows = 3\nfont = %d\nvalue_font = %d\n" % (px, px + 1)
                px += 2
            else:
                for i in range(6):
                    text += "[text t%d]\nx = 1\ny = 1\ntext = a\nfont = %d\n" % (i, px)
                    px += 1
            with open(os.path.join(d, file), "w") as f:
                f.write(text)
        report = ck.check_layouts(d, theme)[0]
        check(px == 15 + 26 and all(st == "refused" and "more than 24 text sizes" in notes[0] for st, notes in report.values())
              and len(report) == len(ck.SCREENS), "26 sizes: every layout refused")
        os.remove(os.path.join(d, "stations.layout"))
        report = ck.check_layouts(d, theme)[0]
        check(all(st != "refused" for st, _ in report.values()) and len(report) == len(ck.SCREENS) - 1, "24 sizes: all used")


def mockups():
    """The mock-up: Fathom's own layouts and fonts as it has them written in, and a sheet for every kind of theme."""
    # "case = upper" as the player writes it (the same strings are in tests/test_layout.c), and a strip that follows a value
    check(ck.upper("aàéü ßÿ ąčř ας жё z9!") == "AÀÉÜ ßÿ ĄČŘ ΑΣ ЖЁ Z9!", "capitals as the player's: %s" % ck.upper("aàéü ßÿ ąčř ας жё z9!"))
    check([ck.follow_frame(8, a, 100) for a in (0, 50, 99, 100, 140)] == [0, 4, 7, 7, 7] and ck.follow_frame(8, 40, 0) == 0,
          "a strip's frame for a value")
    import xml.dom.minidom
    for file, text in ck.DEFAULT_LAYOUTS.items():
        own = open(os.path.join("assets", "layouts", file), encoding="utf-8").read()
        want = "\n".join(ln for ln in own.split("\n") if ln.strip() and not ln.lstrip().startswith(";")) + "\n"
        check(text == want, "the checker's copy of %s is not assets/layouts' (without its comments)" % file)
    for family, f in ck.FAMILIES.items():
        for i in range(2):
            m = ck.ttf_metrics(open(os.path.join("assets", "fonts", f["files"][i]), "rb").read())
            check(m[:5] == f["m"], "%s: its measures are %s in the file" % (family, m[:5]))
            check([m[5].get(cp, 0) for cp in range(32, 127)] == f["adv"][i], "%s (%d): its letters' widths differ from the file's" % (family, i))
    # the player's own sizes: a line of Atkinson at 20 px is 26 px high, its baseline 6 px up (LVGL's tiny_ttf)
    face = ck.Face("x", 400, ck.FAMILIES["atkinson"]["m"], ck.FAMILIES["atkinson"]["adv"][0], 543)
    check((face.lh(20), face.base(20), face.lh(22), face.lh(15)) == (26, 6, 28, 19), "Atkinson's line heights")
    check(face.width("0:00", 15) == 33 and face.width("", 15) == 0, "a text's width: %d" % face.width("0:00", 15))
    root = tempfile.mkdtemp(prefix="fathom-mockup-")
    try:
        themes = made_themes(root) + ["assets/themes/studio-mint.theme", "assets/themes/pixel-pastel.theme",
                                      "tests/data/themes/Layout Test", "tests/data/example-themes/Pocket Light", "tests/data/example-themes/Night Grid",
                                      "tests/data/example-themes/Dial"]
        for path in themes:
            for fonts in (None, "assets/fonts"):
                svg, notes = ck.mockup(path, fonts)
                if path.endswith(("Broken.theme", "TinyMaybe", "PopupWrong")):
                    check(svg is None and notes, "%s: a theme that can't be read has no mock-up" % path)
                    continue
                check(svg is not None, "%s: no mock-up: %s" % (path, notes))
                if svg is None:
                    continue
                try:
                    doc = xml.dom.minidom.parseString(svg.encode("utf-8"))
                except Exception as e:      # (whatever the parser says: the sheet must be well-formed)
                    check(False, "%s: its mock-up is not well-formed: %s" % (path, e))
                    continue
                screens = [n for n in doc.documentElement.childNodes if n.nodeName == "svg"]
                check(len(screens) == 10, "%s: %d pictures in its sheet, not 10" % (path, len(screens)))
                check("Lantern Weather" in svg and "Shuffle a" in svg and "Interface" in svg and "Now Playing, nothing playing" in svg,
                      "%s: its sheet's texts" % path)
                check(("@font-face" in svg) == (fonts is not None), "%s: the fonts embedded only when their folder is given" % path)
                refused = [n for n in notes if "is not used" in n]
                name = os.path.basename(path)
                check(bool(refused) == (name in ("Typo", "NoPic", "BigPic", "NotPng", "Heavy", "Newer", "Many", "BarWrong", "BarTwo", "Tall")),
                      "%s: says a layout is not used? %s" % (path, refused))
        # pictures of the theme's are in the sheet once each; a layout's own measures show
        svg, _ = ck.mockup("tests/data/themes/Layout Test", None)
        check(svg.count("<image ") == 4 and svg.count('id="pic') == 4, "the test theme's four pictures, once each")
        check('font-size="34"' in svg and 'font-size="26"' in svg and 'font-size="17"' in svg, "the test theme's own text sizes")
        svg, _ = ck.mockup("tests/data/example-themes/Dial", None)
        check('y="4" width="308" height="31"' in svg, "Dial's selection: 31 px high, 4 px below the header")
        # gradients: one def for each, the way it runs, used where they are
        svg, _ = ck.mockup(os.path.join(root, "Ramp"), None)
        check('<stop offset="0" stop-color="#2B1E4F"/><stop offset="1" stop-color="#07080F"/>' in svg and
              'x2="1" y2="0"><stop offset="0" stop-color="#3A3470"/>' in svg and
              'x2="1" y2="0"><stop offset="0" stop-color="#FF3D7F"/><stop offset="1" stop-color="#FFC24B"/>' in svg and
              svg.count("<linearGradient ") == 3 and svg.count("url(#grad") >= 2 * 6 + 1,
              "Ramp: its three gradients in the mock-up")
        # bars of pictures: their size from them, or a mistake; the part done cut where the bar has got to (1:27 of 3:39:
        # 47 of 120 px across; 39 of 100 px up, from the foot)
        errors, _, _ = ck.check_theme(os.path.join(root, "BarWrong"))
        check(any("line 3: [progress p] image done.png is 120 x 10, not the bar's 100 x 10" in m for m in errors), "BarWrong: %s" % errors)
        errors, _, _ = ck.check_theme(os.path.join(root, "BarTwo"))
        check(any("bg_image track.png is 100 x 10, not the bar's 120 x 10" in m for m in errors), "BarTwo: %s" % errors)
        svg, _ = ck.mockup(os.path.join(root, "Levels"), None)
        check(all('width="%d" height="4" fill="#10%d0F0"' % (w, k) in svg for k, w in enumerate((72, 76, 66))),
              "Levels: the sample level in the mock-up")
        errors, warnings, _ = ck.check_theme(os.path.join(root, "Blurred"))
        check(not errors and not warnings, "Blurred: %s %s" % (errors, warnings))
        svg, _ = ck.mockup(os.path.join(root, "Blurred"), None)
        check('<feGaussianBlur stdDeviation="8.2"/>' in svg and
              '<rect x="20" y="30" width="200" height="100" fill="#000000" opacity="0.40"/>' in svg and
              '<rect x="20" y="30" width="200" height="100" fill="#203040"/>' in svg and
              svg.index("feGaussianBlur") < svg.index(">Over it<"), "Blurred: the cover blurred and dimmed, under the text")
        svg, _ = ck.mockup(os.path.join(root, "BarPics"), None)
        check('<rect x="100" y="180" width="47" height="10"/></clipPath>' in svg and
              '<rect x="10" y="81" width="8" height="39"/></clipPath>' in svg, "BarPics: the parts done, cut")
        # Now Playing on the whole screen: no header over it (its title is the header's alone), its foot at 236
        svg, _ = ck.mockup(os.path.join(root, "Whole"), None)
        check("Playing · 3/12" not in svg and "‹ Albums" in svg and 'y="236" width="320" height="4"' in svg,
              "Whole: Now Playing drawn on the whole screen, the lists under the header")
        # the command writes NAME.svg beside the report
        out = os.path.join(root, "out")
        r = subprocess.run([sys.executable, os.path.join(HERE, "fathom_theme_check.py"), "--mockup", out, "tests/data/example-themes/Dial",
                            "assets/themes/studio-mint.theme"], capture_output=True)
        check(r.returncode == 0 and os.path.isfile(os.path.join(out, "Dial.svg")) and
              os.path.isfile(os.path.join(out, "studio-mint.svg")), "--mockup writes a sheet for each theme: %s" % r.stdout.decode()[-300:])
        # ...in Fathom's fonts, found by itself (assets/fonts here; fonts/ beside it in the theme kit), or none if asked
        check("@font-face" in open(os.path.join(out, "Dial.svg"), encoding="utf-8").read(), "the command finds Fathom's fonts by itself")
        check(ck.fathoms_fonts() == os.path.normpath(os.path.join(HERE, "..", "..", "assets", "fonts")), "Fathom's fonts: the source's")
        r = subprocess.run([sys.executable, os.path.join(HERE, "fathom_theme_check.py"), "--mockup", out, "--no-fonts",
                            "tests/data/example-themes/Dial"], capture_output=True)
        check(r.returncode == 0 and "@font-face" not in open(os.path.join(out, "Dial.svg"), encoding="utf-8").read(),
              "--no-fonts: none embedded")
    finally:
        shutil.rmtree(root, ignore_errors=True)


def fit():
    """Texts that don't fit their design: each fault said once; Fathom's own themes have none."""
    with tempfile.TemporaryDirectory() as d:
        t = os.path.join(d, "Bad Fit")
        os.makedirs(t)
        shutil.copy("assets/themes/Shell/theme.ini", t)
        with open(os.path.join(t, "nowplaying.layout"), "w") as f:
            f.write("[layout]\nformat = 1\n"
                    "[text lab]\nx = 10\ny = 150\nw = 40\ntext = RANDOM REPEAT\nfont = 30\n"
                    "[text squeezed]\nx = 10\ny = 100\nw = 200\nh = 12\ntext = {state}\nfont = 30\n"
                    "[text wide]\nx = 200\ny = 170\ntext = {title}\nfont = 40\n"
                    "[text title]\nx = 10\ny = 10\nw = 300\ntext = {title}\nfont = 30\n"
                    "[text artist]\nx = 10\ny = 20\nw = 300\ntext = {artist}\nfont = 24\n")
        notes = [w for w in ck.check_theme(t)[1] if w.startswith("fit: ")]
        want = ['[text lab] says "RANDOM REPEAT"', "[text squeezed]: its letters reach out of its box",
                "[text wide]: \"Lantern Weather\" runs off the screen", "[text title] (\"Lantern Weather\") and [text artist]"]
        for w in want:
            check(sum(w in n for n in notes) == 1, "fit: %s, once? %s" % (w, notes))
        check(len(notes) == len(want), "fit: %d notes: %s" % (len(notes), notes))
        # one text drawn again a pixel or three away (a shadow, an outline, a raised edge) is meant: not "on each other";
        # the same text 4 px away, or another text 1 px away, is
        t = os.path.join(d, "Shadows")
        os.makedirs(t)
        shutil.copy("assets/themes/Shell/theme.ini", t)
        with open(os.path.join(t, "nowplaying.layout"), "w") as f:
            f.write("[layout]\nformat = 1\n"
                    "[text tag-shadow]\nx = 12\ny = 12\nw = 300\ntext = {title}\nfont = 30\ncolor = surface\n"
                    "[text tag-deep]\nx = 11\ny = 11\nw = 300\ntext = {title}\nfont = 30\ncolor = surface\n"
                    "[text tag-edge]\nx = 9\ny = 9\nw = 300\ntext = {title}\nfont = 30\ncolor = text_muted\n"
                    "[text tag]\nx = 10\ny = 10\nw = 300\ntext = {title}\nfont = 30\n"
                    "[text time-shadow]\nx = 11\ny = 151\ntext = {length}\nfont = 24\ncolor = surface\n"
                    "[text time]\nx = 10\ny = 150\ntext = {length}\nfont = 24\n"
                    "[text near]\nx = 10\ny = 100\nw = 300\ntext = {artist}\nfont = 24\n"
                    "[text far]\nx = 14\ny = 100\nw = 300\ntext = {artist}\nfont = 24\n"
                    "[text art]\nx = 10\ny = 60\nw = 300\ntext = {artist}\nfont = 24\n"
                    "[text alb]\nx = 11\ny = 61\nw = 300\ntext = {album}\nfont = 24\n")
        notes = [w for w in ck.check_theme(t)[1] if w.startswith("fit: ")]
        want = ["[text near] (\"Mina Okafor\") and [text far]", "[text art] (\"Mina Okafor\") and [text alb]"]
        for w in want:
            check(sum(w in n for n in notes) == 1, "fit: %s, once? %s" % (w, notes))
        check(len(notes) == len(want), "fit: shadows are no fault: %s" % notes)
    for t in sorted(os.listdir("assets/themes")):
        if os.path.isdir(os.path.join("assets/themes", t)):
            notes = [w for w in ck.check_theme(os.path.join("assets/themes", t))[1] if w.startswith("fit: ")]
            check(not notes, "fit: Fathom's %s: %s" % (t, notes))


def icon_images():
    """[icon_images]: pictures larger than their place and names that aren't icons warned of, the rest not."""
    root = tempfile.mkdtemp(prefix="fathom-icons-")
    try:
        path = [p for p in made_themes(root) if p.endswith("IconPics")][0]
        errors, warnings, _ = ck.check_theme(path)
        said = "\n".join(warnings)
        check(not errors, "IconPics: %s" % errors)
        for want in ("home.layout: [icon_images] songs = i80.png is 80 x 80: a tile's icon has",
                     "list.layout: [icon_images] radio = i60.png is 60 x 60: a row's icon has 48 x 38 px at most",
                     "list.layout: [icon_images] vinyl: not an icon"):
            check(want in said, "IconPics: \"%s\" not said:\n%s" % (want, said))
        check("albums = i24.png" not in said and "search = i24.png" not in said, "IconPics: a picture that fits warned of:\n" + said)
        # the mock-up draws them: Home's tiles' tinted
        svg, _ = ck.mockup(path, None)
        check('filter="url(#tint' in svg and '<use href="#pic' in svg, "IconPics: its mock-up's icon pictures")
    finally:
        shutil.rmtree(root, ignore_errors=True)


def pane():
    """[pane]: drawn in the mock-up beside Home's rows (a made-up cover more than its sheet has without it), the bar
    selection and the scroll bar left of it; the checker and the C tool say the same of it."""
    root = tempfile.mkdtemp(prefix="fathom-pane-")
    try:
        plain = os.path.join(root, "Plain")
        os.mkdir(plain)
        open(os.path.join(plain, "theme.ini"), "w").write(INI % ("Plain", ""))
        laid = os.path.join(root, "Paned")
        os.mkdir(laid)
        open(os.path.join(laid, "theme.ini"), "w").write(INI % ("Paned", ""))
        open(os.path.join(laid, "home.layout"), "w").write(LAY + "[list]\nrows = 7\nmargin_left = 0\nmargin_right = 150\n"
                                                         "[selection]\nstyle = bar\n[pane]\nx = 170\ny = 0\nw = 150\nh = 212\n"
                                                         "bg = surface\nname = yes\n")
        a, _ = ck.mockup(plain, None)
        b, _ = ck.mockup(laid, None)
        check(b.count('fill="#C8443A"') == a.count('fill="#C8443A"') + 1, "Paned: the pane's cover in its mock-up")
        check('<rect x="0" y="' in b and 'width="170" height="26"' in b, "Paned: the bar selection beside the pane")
        errors, warnings, _ = ck.check_theme(laid)
        check(not errors and not warnings, "Paned: %s %s" % (errors, warnings))
    finally:
        shutil.rmtree(root, ignore_errors=True)


def grid():
    """The albums' grid: its sample covers in the mock-up, as many as a screen of it shows (none in a sheet without it),
    their names under them or not; a cover size it doesn't use warned of."""
    root = tempfile.mkdtemp(prefix="fathom-grid-")
    try:
        path = [p for p in made_themes(root) if p.endswith("Grid")][0]
        errors, warnings, _ = ck.check_theme(path)
        check(not errors and warnings == ["albums.layout: [list] cover = 40: the grid's covers are as large as its tiles hold "
                                          "(cover is the rows')"], "Grid: %s %s" % (errors, warnings))
        plain = os.path.join(root, "Plain Grid")
        os.mkdir(plain)
        open(os.path.join(plain, "theme.ini"), "w").write(INI % ("Plain Grid", ""))
        named = os.path.join(root, "Named")
        os.mkdir(named)
        open(os.path.join(named, "theme.ini"), "w").write(INI % ("Named", ""))
        open(os.path.join(named, "albums.layout"), "w").write(LAY + "[list]\ntiles = 3\nrows = 2\n")
        sample = 'fill="%s"' % ck._Mock.SAMPLE_COVERS[1][1]          # (a disc on a sample cover)
        a, _ = ck.mockup(plain, None)
        b, _ = ck.mockup(path, None)
        c, _ = ck.mockup(named, None)
        check(sample not in a and b.count(sample) == 2 and c.count(sample) == 1, "Grid: its mock-up's sample covers")
        check(">Achrom" in c and ">Achrom" not in b, "Grid: names under the covers, or none with tile_name = no")
    finally:
        shutil.rmtree(root, ignore_errors=True)


def header():
    """The header's height, place and show (as test_layout.c): a theme's other layouts checked for what it leaves of the
    screen, the header read first and the one in use put back after; no header, and nothing on the lists shows the
    battery: warned of; the mock-up draws the header where it is, or none, and the footer says the screen's name."""
    root = tempfile.mkdtemp(prefix="fathom-header-")
    try:
        themes = {os.path.basename(p): p for p in made_themes(root)}
        errors, warnings, _ = ck.check_theme(themes["Footed"])
        check(not errors and warnings == ["nowplaying.layout: [box b] reaches outside the screen's 320 x 220"],
              "Footed: %s %s" % (errors, warnings))
        check(ck.header_in_use() == ck.STANDARD_HEADER, "the standard header in use again after a theme is checked")
        errors, warnings, _ = ck.check_theme(themes["Tall"])
        check(any("list.layout" in e and "leave rows of 8 px" in e for e in errors), "Tall: %s" % errors)
        errors, warnings, _ = ck.check_theme(themes["Headless"])
        check(not errors and warnings == ["header.layout: [screen] show = no: nothing on the lists shows the battery ({battery} "
                                          "in the footer, or a picture, bar or dial with source = battery)"],
              "Headless: %s %s" % (errors, warnings))
        open(os.path.join(themes["Headless"], "footer.layout"), "a").write("[text b]\nright = 8\ny = 4\ntext = {battery}\n")
        errors, warnings, _ = ck.check_theme(themes["Headless"])
        check(not errors and not warnings, "Headless with the battery in its footer: %s %s" % (errors, warnings))
        # the mock-ups: the header at y = 220 and Fathom's own rows in the 220 px over it; no header at all, the footer
        # saying where the list is ("Albums", from "‹ Albums")
        svg, _ = ck.mockup(themes["Footed"], None)
        check(svg.count('<g transform="translate(0,220)" clip-path=') >= 8, "Footed: the header at the screen's foot")
        check('<clipPath id="clip2"><rect width="320" height="220"/>' in svg, "Footed: the body 220 px high")
        svg, _ = ck.mockup(themes["Headless"], None)
        check(">Albums</text>" in svg and "height=\"28\"/></clipPath>" not in svg, "Headless: no header, the footer's place")
        plain, _ = ck.mockup(themes["Plain"], None)
        check('<g clip-path="url(#clip1)">' in plain and "translate(0,220)" not in plain, "Plain: the header as it was drawn")
        # Fathom's own Now Playing under a header taller than its own: the short one (its times at y 176, not 186), as
        # the player's layout_builtin
        for h, times in ((ck.STANDARD_HEADER, 186), (ck.Header(29), 176), (ck.Header(40, True), 176), (ck.Header(16), 186),
                         (ck.Header(28, False, True), 186)):
            own = ck.fathoms_layout("nowplaying.layout", h)
            check([e.y for e in own.el if e.id == "position"] == [times], "Fathom's Now Playing under %d px" % h.h)
        check(ck.header_in_use() == ck.STANDARD_HEADER, "the standard header in use after Fathom's layouts are read")
    finally:
        shutil.rmtree(root, ignore_errors=True)


def preview(tool):
    """[theme] preview: the theme list's picture of a theme, a PNG of at most 160 x 120 in its folder; one that can't be
    shown a warning (not an error: the theme is used without it), outside its folder an error; not one of the pictures
    counted in the 600 KB, nor "not used". The checker and the C tool say the same of it."""
    with tempfile.TemporaryDirectory() as root:
        def theme(name, extra="", files=(), folders=()):
            d = os.path.join(root, name)
            os.mkdir(d)
            with open(os.path.join(d, "theme.ini"), "w", encoding="utf-8") as f:
                f.write(INI.replace("[color]", extra + "[color]", 1) % (name, ""))
            for file, data in files:
                with open(os.path.join(d, file), "wb") as f:
                    f.write(data)
            for folder in folders:
                os.makedirs(os.path.join(d, folder))
            return d
        def pic(w, h):
            p = os.path.join(root, "p.png")
            png.write(p, w, h, [(60, 90, 120, 255)] * (w * h))
            return open(p, "rb").read()
        small, edge, wide, tall = pic(40, 30), pic(160, 120), pic(161, 120), pic(160, 121)
        cases = [
            (theme("Shown", "preview = preview.png\n", [("preview.png", small)]), None, None),
            (theme("Edge", "preview = preview.png\n", [("preview.png", edge)]), None, None),
            (theme("Wide", "preview = p.png\n", [("p.png", wide)]), "preview p.png is 161x120, over 160x120 (not shown)", None),
            (theme("Tall", "preview = p.png\n", [("p.png", tall)]), "preview p.png is 160x121, over 160x120 (not shown)", None),
            (theme("Gone", "preview = p.png\n"), "preview p.png not found", None),
            (theme("Folder", "preview = p.png\n", folders=["p.png"]), "preview p.png not found", None),
            (theme("Empty", "preview = p.png\n", [("p.png", b"")]), "preview p.png is empty", None),
            (theme("Jpeg", "preview = p.jpg\n", [("p.jpg", b"\xff\xd8\xff\xe0" + b"\0" * 60)]), "preview p.jpg isn't a PNG", None),
            (theme("Heavy", "preview = p.png\n", [("p.png", small + b"\0" * (ck.PREVIEW_FILE_MAX + 1 - len(small)))]),
             "preview p.png is 129 KB, over 128 KB", None),
            (theme("Outside", "preview = ../p.png\n"), None, "line 3: [theme] preview = ../p.png: the preview must be inside the theme's folder"),
            (theme("Slash", "preview = a\\p.png\n"), None, "line 3: [theme] preview = a\\p.png: use / between folders (no \\ or :)"),
            (theme("Blank", "preview =\n"), None, "line 3: [theme] preview = : a PNG file in the theme's folder (preview.png)"),
        ]
        for d, warns, err in cases:
            errors, warnings, summary = ck.check_theme(d)
            name = os.path.basename(d)
            if err:
                check(any(err in e for e in errors), "%s: %s? %s" % (name, err, errors))
            else:
                check(not errors, "%s: no error? %s" % (name, errors))
                check(warnings == ([warns] if warns else []), "%s: %s? %s" % (name, warns, warnings))
            if not err and not warns:
                check("not used" not in " ".join(warnings) and "pictures" not in summary, "%s: not a picture counted: %s" % (name, summary))
            if tool:
                c = subprocess.run([tool, d], capture_output=True).stdout.decode("utf-8", "replace")
                check((warns or err or "") in c, "%s: the C tool says\n%s" % (name, c))
                same_as_c(tool, d)


def main():
    names()
    cases()
    icon_images()
    pane()
    grid()
    header()
    theme_sizes()
    mockups()
    fit()
    fixed(sys.argv[1] if len(sys.argv) > 1 else None)
    theme_files_checked(sys.argv[1] if len(sys.argv) > 1 else None)
    preview(sys.argv[1] if len(sys.argv) > 1 else None)
    budget(sys.argv[1] if len(sys.argv) > 1 else None)
    if len(sys.argv) > 1:
        against_c(sys.argv[1])
    print("checker: %s" % ("%d failed" % fails if fails else "ok"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
