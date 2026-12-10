/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Seeds for the fuzzer's "upt" target: tests/test_hibyupt.c's images (HiBy's
 * layout, mkstockuboot's with a Joliet tree, Fathom's installer's) written to
 * a folder. Built and run by tools/fuzz/seeds.sh. Without them the target
 * stopped at the ISO's descriptors (14 edges in 11 M runs; with them, 193 in
 * 20 s).
 */
#define main test_main
#include "test_hibyupt.c"
#undef main

int main(int argc, char **argv)
{
    char p[1024];
    if (argc != 2) { fprintf(stderr, "usage: %s FOLDER\n", argv[0]); return 2; }
    make_images();
    make_manifest(1, 0);
    make_version("erosq_2024");
    snprintf(p, sizeof p, "%s/hiby.upt", argv[1]);
    make_hiby(p, 0, 1);
    snprintf(p, sizeof p, "%s/joliet.upt", argv[1]);
    make_hiby(p, 1, 1);
    snprintf(p, sizeof p, "%s/fathom.upt", argv[1]);
    make_fathom(p);
    return 0;
}
