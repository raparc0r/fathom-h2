#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# Builds tools/fuzz/fuzz against the libraries compiled with coverage hooks and
# ASan/UBSan (macOS: Apple's clang, no libFuzzer). Usage: tools/fuzz/build.sh [BUILD_DIR]
set -e
cd "$(dirname "$0")/../.."
B=${1:-build-fuzz}
SAN="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
cmake -S . -B "$B" -DCMAKE_BUILD_TYPE=Debug -DFATHOM_BUILD_SIM=OFF \
  -DCMAKE_C_FLAGS="$SAN -fsanitize-coverage=trace-pc-guard" >/dev/null
make -C "$B" -j8 fathom_player fathom_core >/dev/null
DEPS=$(pkg-config --cflags --libs sqlite3 flac libmpg123 zlib libjpeg vorbisfile)
# (the vendor-update reader is in no library: compiled here, with the same hooks)
cc $SAN -fsanitize-coverage=trace-pc-guard -g -O1 -Iapp -c app/sys/hibyupt.c -o "$B/fuzz-hibyupt.o"
cc $SAN -fsanitize-coverage=trace-pc-guard -g -O1 -Iapp -c app/sys/md5.c -o "$B/fuzz-md5.o"
# (the "font" target: LVGL's own stb_truetype, patched as the player's: a sim build's copy, or LVGL_SRC)
L=${LVGL_SRC:-build/_deps/lvgl-src}
[ -f "$L/src/libs/tiny_ttf/stb_truetype_htcw.h" ] || { echo "no LVGL at $L (LVGL_SRC=...): build the simulator once" >&2; exit 1; }
# (-fno-sanitize=shift: stb reads 32-bit values as byte << 24 in an int, which the H2 does as meant;
#  float-cast-overflow: a composite's scaled point past a short is a wrong point, no read or write)
cc $SAN -fno-sanitize=shift,float-cast-overflow -fsanitize-coverage=trace-pc-guard -g -O1 -Iapp -I"$L/src/libs/tiny_ttf" -c tools/fuzz/fuzz_font.c -o "$B/fuzz-font.o"
cc $SAN -g -O1 -Iapp -Ithird_party tools/fuzz/fuzz.c "$B/fuzz-hibyupt.o" "$B/fuzz-md5.o" "$B/fuzz-font.o" "$B/libfathom_player.a" "$B/libfathom_core.a" $DEPS -lm -o "$B/fuzz"
echo "$B/fuzz"
