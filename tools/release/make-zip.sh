#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# The release's zip of a folder, the same file each time it's made from the
# same files (make-release.sh):
#
#   SOURCE_DATE_EPOCH=SECONDS tools/release/make-zip.sh PARENT NAME ZIP
#
# zips PARENT/NAME (its entries named NAME/...) into ZIP (a path from PARENT,
# or absolute). Every file and folder in it gets the time SECONDS (the release
# commit's; the copies in the folder have the time they were made), the
# entries go in one order (sorted by name in bytes, a folder before what's in
# it) and without the extra fields that hold owners and other times (-X); the
# times are read as UTC, so the zip made elsewhere is the same too. The
# folder's own files get that time as well.
set -eu

[ $# -eq 3 ] || { echo "usage: SOURCE_DATE_EPOCH=SECONDS $0 PARENT NAME ZIP" >&2; exit 2; }
[ -n "${SOURCE_DATE_EPOCH:-}" ] || { echo "make-zip: no SOURCE_DATE_EPOCH" >&2; exit 2; }
cd "$1"
name=$2
zip=$3
[ -d "$name" ] || { echo "make-zip: no folder $1/$name" >&2; exit 1; }
export TZ=UTC LC_ALL=C
# touch -t's [[CC]YY]MMDDhhmm.SS (GNU date, then the BSD date of macOS)
stamp=$(date -u -d "@$SOURCE_DATE_EPOCH" +%Y%m%d%H%M.%S 2>/dev/null || date -u -r "$SOURCE_DATE_EPOCH" +%Y%m%d%H%M.%S)
find "$name" -exec touch -h -t "$stamp" {} +
rm -f "$zip"
# (names a line each, from stdin: none of the release's has a line break)
find "$name" | sort | zip -q -X -@ "$zip"
