/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Fathom shuffle engine: builds one shuffle "cycle" (a permutation of the
 * eligible tracks in a context) that spreads artists and albums, favours
 * long-unheard songs, keeps musical units together, and avoids replaying the
 * end of the previous cycle.
 *
 * Pure C, no allocation outside shuf_build(), no global state between calls;
 * shuf_build can run on two threads at once.
 */
#ifndef FATHOM_SHUFFLE_H
#define FATHOM_SHUFFLE_H

#include <stddef.h>
#include <stdint.h>

#define SHUF_F_NEVER  0x01u  /* user flag: never include in shuffle */
#define SHUF_F_SPOKEN 0x02u  /* audiobook / podcast (by genre or folder) */

typedef struct {           /* 32 bytes (50,000 songs: 1.6 MB; was 40 with a 64-bit date) */
    uint32_t id;           /* stable track id */
    uint32_t artist;       /* normalized artist key (album artist, "feat." stripped) */
    uint32_t album;        /* album key, unique per album */
    uint32_t unit;         /* 0 = standalone; tracks sharing a non-zero value form a unit */
    uint32_t duration_ms;
    uint32_t last_played;  /* unix seconds, 0 = never played (32 bits: until 2106) */
    uint16_t track;
    uint16_t play_count;
    uint16_t skip_count;   /* skipped within the first 30 s */
    uint8_t  disc;         /* (255 at most: higher numbers are 255) */
    uint8_t  flags;        /* SHUF_F_* */
} shuf_track_t;
_Static_assert(sizeof(shuf_track_t) == 32, "shuf_track_t: 32 bytes (a big library's Shuffle all holds one a song)");

typedef enum {
    SHUF_MODE_SONGS = 0,   /* unit = track (or kept-together unit), spread by artist then album */
    SHUF_MODE_ALBUMS = 1,  /* unit = whole album in track order, spread by artist */
} shuf_mode_t;

typedef struct {
    shuf_mode_t mode;
    int      freshness;       /* favour long-unheard songs (default on) */
    double   w_fresh;         /* weight of freshness in the within-artist ordering (each weight: 0..8) */
    double   w_skip;          /* weight of the early-skip rate */
    double   w_recent;        /* how far (in cycles) a song heard today is pushed back */
    int      skip_interludes; /* drop tracks shorter than interlude_ms (default on) */
    uint32_t interlude_ms;
    int      keep_units;      /* honour shuf_track_t.unit (default off) */
    int      exclude_spoken;  /* drop SHUF_F_SPOKEN tracks (default off) */
    int64_t  now;             /* unix seconds, for freshness */
    uint32_t seam;            /* first `seam` units avoid the previous cycle's tail (a third
                                 of the units at most, 1 where 2+) */
    uint32_t max_artist_gap;  /* cap on required units between same-artist units */
    uint32_t max_album_gap;   /* cap on required units between same-album units */
    uint32_t repair_window;   /* how far ahead the repair pass looks for a swap */
    int64_t  first;           /* index of a track that must play first, or -1 */
} shuf_opts_t;

void shuf_default_opts(shuf_opts_t *o, int64_t now);

/*
 * Build a cycle over tracks[0..n). Writes indices into `tracks` to `out`
 * (capacity n) in play order and returns how many were written (tracks that
 * are excluded do not appear). prev_tail lists the track ids that ended the
 * previous cycle, in the order they played, the last one last (may be NULL):
 * its latest units stay out of the new cycle's first places, and its last
 * ones count as the places before the first for the artist and album gaps.
 * Returns -1 on allocation failure.
 * The same inputs and seed always give the same result.
 */
long shuf_build(const shuf_track_t *tracks, size_t n, const shuf_opts_t *o,
                uint64_t seed, const uint32_t *prev_tail, size_t prev_tail_n,
                uint32_t *out);

#endif
