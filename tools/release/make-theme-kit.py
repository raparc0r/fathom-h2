#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""
The theme kit: the one zip a person gives an AI assistant to make a Fathom theme with
them, and nothing else.

    python3 tools/release/make-theme-kit.py OUT_DIR [VERSION]

Writes OUT_DIR/fathom-theme-kit-VERSION.zip (VERSION from `git describe` without the "v"
unless given: make-release.sh gives its own, and puts the kit beside the release's zip, the
release's third asset), one folder inside, fathom-theme-kit/:

    AGENTS_fathom_themes.md   the brief: how to work with the person, and the format
    fathom_theme_check.py     the checker (Python 3 alone), which also draws the mock-ups
    fonts/                    Fathom's fonts, so the mock-ups are drawn in them (the
                              checker finds them next to itself), each with its licence
    LICENSE                   the GPL and Fathom's section 7 terms: they must go with the
                              brief and the checker wherever they go

No themes (the owner's rule: the kit is for new themes, not versions of Fathom's own, and
the brief doesn't offer them as a base), not THEMES.md (the guide for people; the
brief has the format whole) and no pictures. Then it unpacks the zip into an empty folder
and checks Fathom's own themes with the checker from there, drawing mock-ups, so a kit
whose checker fails or can't find its fonts isn't written. Files are read from the
working tree: commit first when the zip is to be published.
"""
import importlib.util
import os
import subprocess
import sys
import tempfile
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOP = "fathom-theme-kit"

# the fonts and the licence's terms: make-assets.py's, so the two can't drift apart
_spec = importlib.util.spec_from_file_location("make_assets", os.path.join(ROOT, "tools", "release", "make-assets.py"))
assets = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(assets)

FILES = [
    ("export/AGENTS_fathom_themes.md", "AGENTS_fathom_themes.md"),
    ("tools/themes/fathom_theme_check.py", "fathom_theme_check.py"),
]
# checked with the unpacked kit: every one of Fathom's own (each of the checker's fonts in use)
CHECK = os.path.join(ROOT, "assets", "themes")

LICENSE_HEAD = """\
AGENTS_fathom_themes.md and fathom_theme_check.py are free software under the GNU General
Public License, version 3 or (at your option) any later version, with the additional terms
below. Each file that can hold a comment names its licence in an SPDX-License-Identifier
line.

The fonts in fonts/ are not Fathom's: each carries its own licence next to it (SIL Open
Font License 1.1), and these terms don't apply to them.

They are Copyright (C) 2026 m11n/raparc0r, and part of Fathom
(https://github.com/raparc0r/fathom-h2).

--------------------------------------------------------------------------------
Additional terms (GNU GPL version 3, section 7)
--------------------------------------------------------------------------------

These files come with these additional terms, as section 7 of the GPL version 3
allows.

"""


def die(msg):
    sys.exit("make-theme-kit: " + msg)


def entries():
    """(name in the zip, bytes), in order."""
    out = []
    for src, dst in FILES:
        with open(os.path.join(ROOT, src), "rb") as f:
            out.append((dst, f.read()))
    for f in assets.FONTS:
        with open(os.path.join(ROOT, "assets", "fonts", f), "rb") as fh:
            out.append(("fonts/" + f, fh.read()))
    lic = assets.licence()
    lic = LICENSE_HEAD + lic[len(assets.LICENSE_HEAD):]
    out.append(("LICENSE", lic.encode("utf-8")))
    return out


def write(path, files):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in files:
            info = zipfile.ZipInfo(TOP + "/" + name, date_time=(2026, 1, 1, 0, 0, 0))
            info.external_attr = (0o755 if name.endswith(".py") else 0o644) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, data)


def check(path):
    """The kit alone: unpacked into an empty folder, its checker passes Fathom's own themes
    strictly and draws their mock-ups in its fonts."""
    themes = sorted(os.path.join(CHECK, t) for t in os.listdir(CHECK)        # (folders and .theme files:
                    if not t.startswith(".") and (t.endswith(".theme") or os.path.isdir(os.path.join(CHECK, t))))
    # a built-in's pictures and layouts beside it aren't themes of their own)
    with tempfile.TemporaryDirectory() as tmp:
        with zipfile.ZipFile(path) as z:
            z.extractall(tmp)
        kit = os.path.join(tmp, TOP)
        shots = os.path.join(tmp, "mockups")
        r = subprocess.run([sys.executable, "-I", os.path.join(kit, "fathom_theme_check.py"), "--strict",
                            "--mockup", shots] + themes, cwd=tmp, capture_output=True, text=True)
        if r.returncode:
            die("a theme of Fathom's doesn't pass the kit's checker:\n" + r.stdout + r.stderr)
        sheets = [n for n in os.listdir(shots) if n.endswith(".svg")]
        bare = [n for n in sheets if "@font-face" not in open(os.path.join(shots, n), encoding="utf-8").read()]
        if len(sheets) != len(themes) or bare:
            die("the kit's checker drew %d sheets of %d, %s without Fathom's fonts"
                % (len(sheets), len(themes), bare or "none"))
    return len(themes)


def main():
    args = sys.argv[1:]
    if len(args) not in (1, 2):
        die("usage: make-theme-kit.py OUT_DIR [VERSION]")
    out = os.path.abspath(args[0])
    os.makedirs(out, exist_ok=True)
    version = args[1] if len(args) == 2 else \
        subprocess.run(["git", "describe", "--tags", "--dirty"], cwd=ROOT,
                       capture_output=True, text=True, check=True).stdout.strip()
    path = os.path.join(out, "%s-%s.zip" % (TOP, version.lstrip("v")))
    files = entries()
    tmp = path + ".tmp"
    write(tmp, files)
    try:
        n = check(tmp)
    except SystemExit:
        os.remove(tmp)
        raise
    os.replace(tmp, path)
    print("%s: %d files, %d KB; the kit's checker passes Fathom's %d themes, drawn in its fonts"
          % (path, len(files), os.path.getsize(path) // 1024, n))


if __name__ == "__main__":
    main()
