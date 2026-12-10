#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
"""The player's code laid out by use (device/text-order.ld).

The H2 runs the player from the card, a 4 KB page at a time, and keeps in
memory only the pages it uses. Its functions are in the order of their
files, so the ones a session runs are scattered over far more pages than
they fill: 1.6 MB of pages for ~0.9 MB of code run (2026-12-07). Listed in
the link's order (ld --section-ordering-file), they share fewer pages.

Making the list (each step's files in one folder; NM is the toolchain's nm):

 1. Pages:  a normal build's (unstripped) symbols, `NM -S --defined-only
    fathom-player > syms.txt`; the build run on the H2 for a while with
    the card's read-ahead off (echo 0 > /sys/block/mmcblk0/queue/
    read_ahead_kb: each code page is then read when it's run and no other),
    and `resident` (tools/layout/resident.c) on its file at the start and
    the end of a session's use: start.txt, end.txt.
        layout.py spread syms.txt start.txt end.txt > spread.ld
    lists every function on a page used, each given a page of its own.
 2. Functions:  the player linked with spread.ld as its order
    (FATHOM_TEXT_ORDER=.../spread.ld in the environment when the build is
    configured, not a -D: ~20 MB, nearly all of it gaps),
    its symbols (spread-syms.txt), and run and measured the same way:
        layout.py order spread-syms.txt spread.ld start.txt end.txt > text-order.ld
    lists the functions that ran: those used at the end first (a session's
    steady work), then those used only at the start.

A name the list has and the build doesn't (renamed, gone) is just not
placed; a new function goes after the listed ones, as before. So the list
can be stale, only less useful.
"""
import re
import sys

BASE, PAGE = 0x400000, 4096


def functions(path):
    """name -> [(address, size)]: a static function's name can be several's"""
    out = {}
    for line in open(path):
        p = line.split()
        if len(p) == 4 and p[2] in 'tTwW':
            out.setdefault(p[3], []).append((int(p[0], 16), int(p[1], 16)))
    return out


def bitmaps(paths):
    return [open(p).read().strip() for p in paths]


def used(bms, first, last):
    return any(b[i] == '1' for b in bms for i in range(first, last + 1) if i < len(b))


def pages(a, size):
    return (a - BASE) // PAGE, (a + max(size, 1) - 1 - BASE) // PAGE


def spread(syms, bms):
    names = sorted(n for n, copies in syms.items() if any(s and used(bms, *pages(a, s)) for a, s in copies))
    yield '/* tools/layout/layout.py spread: every function on a page used, a page each */\n.text : {\n'
    for n in names:
        yield '  . = ALIGN(4096);\n  *(.text.%s)\n' % n
    yield '}\n'


def order(syms, spread_ld, start, end):
    listed = re.findall(r'\*\(\.text\.(\S+)\)', open(spread_ld).read())
    steady, once = [], []
    for n in listed:
        if n not in syms:
            continue
        firsts = [(a - BASE) // PAGE for a, s in syms[n]]   # (each its own page: touched means it ran)
        if any(used([end], f, f) for f in firsts):
            steady.append(n)
        elif any(used([start], f, f) for f in firsts):
            once.append(n)
    kb = lambda ns: sum(s for n in ns for a, s in syms[n]) // 1024
    yield ('/* The player\'s functions in the order a session uses them (tools/layout/layout.py:\n'
           ' * how it is made): %d used all along (%d KB), then %d only at the start (%d KB) */\n'
           % (len(steady), kb(steady), len(once), kb(once)))
    yield '.text : {\n'
    seen = set()
    for n in steady + once:
        # (the numbers the compiler gives its copies can change from build to build)
        pat = re.sub(r'\.(lto_priv|constprop|isra|part)\.[0-9]+', r'.\1.*', n)
        if pat not in seen:
            seen.add(pat)
            yield '  *(.text.%s)\n' % pat
    yield '}\n'


def main():
    if len(sys.argv) == 5 and sys.argv[1] == 'spread':
        out = spread(functions(sys.argv[2]), bitmaps(sys.argv[3:]))
    elif len(sys.argv) == 6 and sys.argv[1] == 'order':
        s, e = bitmaps(sys.argv[4:])
        out = order(functions(sys.argv[2]), sys.argv[3], s, e)
    else:
        sys.exit(__doc__)
    sys.stdout.write(''.join(out))


if __name__ == '__main__':
    main()
