#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# The release made twice from the same build is the same file: the zip
# (tools/release/make-zip.sh: its files' times the commit's, its entries in
# one order) and the installer in it (make-upt.sh: the version's date and
# every time in the ISO image the commit's, iso-times.py). The second time a
# second later, the copies made afresh: what make-release.sh does each time.
#   sh tests/test_release_same.sh
set -u
. "$(dirname "$0")/lib.sh"
SOURCE_DATE_EPOCH=1764700000                         # 2025-12-02 18:26:40 UTC
export SOURCE_DATE_EPOCH

# The release folder as make-release.sh makes it: copies, with the time they're made
release() {
    rm -rf "$T/dist/r"
    mkdir -p "$T/dist/r/sd/fathom/assets/themes/Side B" "$T/dist/r/about"
    printf 'card\n' > "$T/dist/r/sd/fathom/file"
    printf 'theme\n' > "$T/dist/r/sd/fathom/assets/themes/Side B/theme.txt"
    printf 'notes\n' > "$T/dist/r/about/RELEASE-NOTES.md"
    printf 'z\n' > "$T/dist/r/INSTALL.md"
    printf 'a\n' > "$T/dist/r/ADVANCED.md"
}
release
sh "$here/tools/release/make-zip.sh" "$T/dist" r one.zip
check "a zip made" '[ -s "$T/dist/one.zip" ]'
$SLEEP 1.1
release
touch "$T/dist/r/INSTALL.md"
sh "$here/tools/release/make-zip.sh" "$T/dist" r two.zip
check "the zip made again is the same" 'cmp -s "$T/dist/one.zip" "$T/dist/two.zip"'
# Its entries in name order, a folder before what's in it (as zip -r had them),
# each with the commit's time (unzip -Z -T: yyyymmdd.hhmmss)
unzip -Z1 "$T/dist/one.zip" > "$T/names"
LC_ALL=C sort "$T/names" > "$T/sorted"
check "the entries sorted" 'cmp -s "$T/names" "$T/sorted"'
check "folders in it too" 'grep -qx "r/sd/fathom/assets/themes/Side B/" "$T/names"'
check "every file in it" '[ "$(grep -cv "/\$" "$T/names")" -eq 5 ]'
unzip -Z -T "$T/dist/one.zip" | grep '^[-d]' | awk '{print $7}' | sort -u > "$T/times"
check "every entry at the commit's time" '[ "$(lines "$T/times")" = "20251202.182640" ]'
(cd "$T" && mkdir out && cd out && unzip -q ../dist/one.zip)
check "it unzips to the same files" 'diff -r "$T/out/r" "$T/dist/r" >/dev/null'

# The installer: a stand-in bootloader (what make-upt.sh takes out of it)
if command -v hdiutil >/dev/null || command -v genisoimage >/dev/null || command -v xorriso >/dev/null; then
    mkdir -p "$T/bl"
    head -c 1000 /dev/urandom > "$T/bl/spl.erosq"
    head -c 3000 /dev/urandom > "$T/bl/bootloader.ucl"
    echo fathom-vtest-rb > "$T/bl/bootloader-info.txt"
    (cd "$T/bl" && tar -cf ../bootloader.erosq spl.erosq bootloader.ucl bootloader-info.txt)
    sh "$here/tools/release/make-upt.sh" "$T/bootloader.erosq" "$T/one.upt" >/dev/null
    check "an installer made" '[ -s "$T/one.upt" ]'
    $SLEEP 1.1
    sh "$here/tools/release/make-upt.sh" "$T/bootloader.erosq" "$T/two.upt" >/dev/null
    check "the installer made again is the same" 'cmp -s "$T/one.upt" "$T/two.upt"'
    check "its version the commit's date" 'grep -aq "ver=2025-12-02T18:26:40+00:00" "$T/one.upt"'
    check "its volume's date the commit's" 'grep -aq "2025120218264000" "$T/one.upt"'
    # (without the commit's time, as before: the time it's made)
    $SLEEP 1.1
    env -u SOURCE_DATE_EPOCH sh "$here/tools/release/make-upt.sh" "$T/bootloader.erosq" "$T/now.upt" >/dev/null
    check "without it, the time it's made" '! grep -aq "ver=2025-12-02" "$T/now.upt"'
    # A file that isn't an ISO image: refused, left as it was
    printf 'not an image' > "$T/no.iso"
    head -c 40000 /dev/zero >> "$T/no.iso"
    cp "$T/no.iso" "$T/no.before"
    check "not an image: refused" '! python3 "$here/tools/release/iso-times.py" "$T/no.iso" 0 2>/dev/null'
    check "not an image: untouched" 'cmp -s "$T/no.iso" "$T/no.before"'
else
    echo "skip the installer: no hdiutil, genisoimage or xorriso"
fi

finish
