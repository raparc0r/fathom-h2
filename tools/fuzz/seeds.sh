#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# Seeds the repo has no files for, written to FOLDER: update zips shaped like a
# release (a top folder, about/SHA256SUMS, sd/uImage, the player; deflated and
# stored) for the "zip" and "stage" targets, and update images for "upt".
# (The "fat" and "glyphpack" targets make their own seed: fuzz.c.)
# Usage: tools/fuzz/seeds.sh FOLDER, then pass FOLDER's files to build-fuzz/fuzz.
set -e
out=${1:?usage: tools/fuzz/seeds.sh FOLDER}
mkdir -p "$out"
cd "$(dirname "$0")/../.."
python3 - "$out" <<'PY'
import hashlib, os, sys, zipfile
out, top = sys.argv[1], "fathom-h2-0.0.0/"
files = {"sd/uImage": b"K" * 3000 + bytes(range(256)) * 4,
         "sd/fathom/bin/fathom-player": bytes((i * 7) & 255 for i in range(5000)),
         "sd/fathom/themes/a.theme": b"[theme]\nname=A\n"}
sums = "".join("%s  ./%s\n" % (hashlib.sha256(d).hexdigest(), p) for p, d in files.items())
for name, comp in (("deflate", zipfile.ZIP_DEFLATED), ("stored", zipfile.ZIP_STORED)):
    with zipfile.ZipFile(os.path.join(out, "update-%s.zip" % name), "w", comp) as z:
        z.writestr(top, b"")
        z.writestr(top + "sd/fathom/", b"")
        z.writestr(top + "about/SHA256SUMS", sums)
        for p, d in files.items():
            z.writestr(top + p, d)
PY
cc -O1 -w -Itests -Iapp tools/fuzz/upt_seeds.c app/sys/hibyupt.c app/sys/md5.c app/sys/uninstall.c -o "$out/upt_seeds"
"$out/upt_seeds" "$out"
rm -f "$out/upt_seeds"
ls "$out"
