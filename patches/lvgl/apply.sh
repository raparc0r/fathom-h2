#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
# Apply our LVGL fixes (this folder's *.patch) in LVGL's source tree, the
# current directory. Run by CMake's FetchContent after fetching; patches
# already in are skipped, so running it again is harmless.
# They go in in order, so the last one that is in says all before it are:
# an earlier one can't be asked on its own once a later one has changed the
# lines around it (0007 next to 0005's).
d=$(dirname "$0")
n=0 in=0
for p in "$d"/*.patch; do
    n=$((n + 1))
    git apply --reverse --check "$p" 2>/dev/null && in=$n
done
n=0
for p in "$d"/*.patch; do
    n=$((n + 1))
    [ "$n" -le "$in" ] && continue
    git apply "$p" || { echo "cannot apply $p" >&2; exit 1; }
done
