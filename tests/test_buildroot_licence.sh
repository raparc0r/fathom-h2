#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# The Buildroot tree's own files (external.desc, external.mk, Config.in and
# each package's .mk and Config.in) are GPL-2.0-or-later, as Buildroot's
# package files are, without the section 7 terms of Fathom's GPL-3.0 files:
# their first line says so. external.desc still gives Buildroot its name and
# description, read as Buildroot reads them (support/scripts/br2-external).
#   sh tests/test_buildroot_licence.sh
set -u
. "$(dirname "$0")/lib.sh"
ext=$here/buildroot/external
for f in "$ext/external.desc" "$ext/external.mk" "$ext/Config.in" "$ext"/package/*/*.mk "$ext"/package/*/Config.in; do
    rel=${f#"$here/"}
    check "$rel: GPL-2.0-or-later" '[ "$(head -1 "$f")" = "# SPDX-License-Identifier: GPL-2.0-or-later" ]'
    check "$rel: no section 7 line" '! grep -q "Additional terms under GPLv3" "$f"'
done
check "external.desc: its name" '[ "$(sed -E -e "/^name: +(.*)\$/!d; s//\\1/" "$ext/external.desc")" = FATHOM ]'
check "external.desc: its description" '[ -n "$(sed -E -e "/^desc: +(.*)\$/!d; s//\\1/" "$ext/external.desc")" ]'
finish
