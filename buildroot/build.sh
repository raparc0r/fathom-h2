#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Additional terms under GPLv3 section 7: see LICENSE.
#
# Build the H2 system with Buildroot, inside the Docker image:
#   docker/run.sh buildroot/build.sh [make target...]
#
# The build tree lives in the Docker cache volume (case-sensitive ext4, fast);
# the files for the SD card are copied to build/images/ in the repo.
set -eu
out=${FATHOM_BR_OUT:-/cache/br-h2}
defconfig=${FATHOM_DEFCONFIG:-fathom_h2_defconfig}
# Two builds of one commit make the same kernel image (uImage): the times the
# build would write into it are the last commit's (SOURCE_DATE_EPOCH, what
# reproducible builds go by; docker/run.sh passes it, else git here). mkimage
# takes the header's time from it, post-image.sh the image's name, external.mk
# the initramfs's file times; the kernel's version line (uname -v: "#1 ...
# date") gets its date, and no build count, user or host of the container.
# (Not BR2_REPRODUCIBLE: it changes how every package is built, the toolchain
# included, so all of it would be built again; these are what change between
# two builds of the same tree.)
: "${SOURCE_DATE_EPOCH:=$(git -C /work log -1 --format=%ct 2>/dev/null || :)}"
if [ -n "$SOURCE_DATE_EPOCH" ]; then
    KBUILD_BUILD_TIMESTAMP=$(LC_ALL=C TZ=UTC date -d "@$SOURCE_DATE_EPOCH")
    export SOURCE_DATE_EPOCH KBUILD_BUILD_TIMESTAMP KBUILD_BUILD_VERSION=1 \
        KBUILD_BUILD_USER=fathom KBUILD_BUILD_HOST=fathom
else
    unset SOURCE_DATE_EPOCH
    echo "build.sh: no commit date (git can't read /work): the kernel image carries this build's time" >&2
fi
make -C /work/buildroot/buildroot BR2_EXTERNAL=/work/buildroot/external O="$out" "$defconfig" >/dev/null
make -C "$out" "$@"
mkdir -p /work/build/images
rm -rf /work/build/images/sd                      # no leftovers from earlier builds
cp -r "$out/images/sd" /work/build/images/
echo "SD card files: build/images/sd/"
