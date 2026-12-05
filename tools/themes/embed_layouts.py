#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""Fathom's own layouts (assets/layouts/*.layout), as the C text the player is
built with (app/ui/layout_builtin.inc).

    tools/themes/embed_layouts.py            write the file
    tools/themes/embed_layouts.py --check    say whether it is up to date (the tests)

Run it after changing a file in assets/layouts.
"""
import os
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SCREENS = ["nowplaying", "header", "list", "nowplaying-short"]
OUT = os.path.join(ROOT, "app", "ui", "layout_builtin.inc")


def c_string(text):
    lines = []
    for line in text.split("\n"):
        esc = line.replace("\\", "\\\\").replace('"', '\\"')
        lines.append('    "%s\\n"' % esc)
    return "\n".join(lines)


def make():
    out = ["/* SPDX-License-Identifier: GPL-3.0-or-later */",
           "/* Additional terms under GPLv3 section 7: see LICENSE. */",
           "/* Made by tools/themes/embed_layouts.py from assets/layouts: change those files, not this one. */"]
    for name in SCREENS:
        with open(os.path.join(ROOT, "assets", "layouts", name + ".layout"), encoding="utf-8") as f:
            text = f.read().rstrip("\n")
        out.append("static const char LAYOUT_BUILTIN_%s[] =\n%s;" % (name.upper().replace("-", "_"), c_string(text)))
    return "\n".join(out) + "\n"


def main():
    want = make()
    if "--check" in sys.argv[1:]:
        try:
            with open(OUT, encoding="utf-8") as f:
                have = f.read()
        except OSError:
            have = ""
        if have != want:
            print("FAIL app/ui/layout_builtin.inc is not what assets/layouts gives: run tools/themes/embed_layouts.py")
            return 1
        return 0
    with open(OUT, "w", encoding="utf-8") as f:
        f.write(want)
    return 0


if __name__ == "__main__":
    sys.exit(main())
