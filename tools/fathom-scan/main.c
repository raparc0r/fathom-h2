/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * fathom-scan: build or update the library database from a music folder (read-only).
 *
 *   fathom-scan MUSIC_DIR [DB_PATH] [ART_DIR]
 *
 * Defaults: build/sim-data/library.db and build/sim-data/art.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "library/library.h"

static void progress(int done, int total, const char *path, void *ctx)
{
    (void)ctx;
    if (path && (!strcmp(path, "looking") || !strcmp(path, "checking"))) fprintf(stderr, "\r%s %d  %-52s", path, done, "");
    else if (total > 0) fprintf(stderr, "\r%d/%d  %-60.60s", done, total, path);
    else fprintf(stderr, "\r%d  %-60.60s", done, path);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s MUSIC_DIR [DB_PATH] [ART_DIR]\n", argv[0]);
        return 2;
    }
    const char *db = argc > 2 ? argv[2] : "build/sim-data/library.db";
    const char *art = argc > 3 ? argv[3] : "build/sim-data/art";
    /* The library's folder made (one level, as build/sim-data always was), and only
     * that one: not build/sim-data under whatever folder this runs in when DB_PATH is
     * elsewhere. SQLite's temporary files go there too (on the H2 /tmp is RAM) */
    char dir[1024];
    snprintf(dir, sizeof dir, "%s", db);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        if (dir[0]) mkdir(dir, 0755);
    }
    setenv("SQLITE_TMPDIR", slash ? dir : ".", 0);

    /* FATHOM_LIST_KB: what the listing may hold before the songs are read in
     * rounds (the player: half the memory available, 512 KB to 4 MB; here,
     * with no /proc/meminfo, 4 MB); a large one, all at once */
    const char *list_kb = getenv("FATHOM_LIST_KB");
    if (list_kb) library_test_list_budget(atol(list_kb));
    library_t *lib = library_open(db, art);
    if (!lib) return 1;
    clock_t t0 = clock();
    int n = library_scan(lib, argv[1], progress, NULL);
    double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
    fprintf(stderr, "\n");

    lib_list_t albums, artists, songs;
    library_list(lib, LIB_ALBUMS, 0, &albums);
    library_list(lib, LIB_ARTISTS, 0, &artists);
    library_list(lib, LIB_SONGS, 0, &songs);
    printf("%d tracks, %d albums, %d artists (CPU %.1f s)\n", n, albums.n, artists.n, secs);
    /* (what the scan's lists of files held at their largest: the memory a
     * big first scan needs on top of the player's own) */
    printf("the listing held at most %ld KB (%d names held), %d rounds after the first\n", library_scan_peak(lib) / 1024,
           library_scan_held(lib), library_scan_rounds(lib));

    int with_art = 0;
    static uint16_t px[LIB_ART_LARGE * LIB_ART_LARGE];
    for (int i = 0; i < albums.n; i++) with_art += library_art(lib, albums.ids[i], LIB_ART_LARGE, px) == 0;
    printf("cover art cached for %d of %d albums\n", with_art, albums.n);

    char main_txt[256], meta[32];
    printf("\nFirst albums:\n");
    for (int i = 0; i < albums.n && i < 8; i++) {
        library_row(lib, LIB_ALBUMS, albums.ids[i], main_txt, sizeof main_txt, meta, sizeof meta);
        printf("  %-40.40s %s\n", main_txt, meta);
    }
    printf("\nFirst songs:\n");
    for (int i = 0; i < songs.n && i < 8; i++) {
        library_row(lib, LIB_SONGS, songs.ids[i], main_txt, sizeof main_txt, meta, sizeof meta);
        printf("  %-40.40s %s\n", main_txt, meta);
    }
    library_list_free(&albums);
    library_list_free(&artists);
    library_list_free(&songs);
    library_close(lib);
    return n < 0;
}
