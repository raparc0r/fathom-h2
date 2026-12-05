/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Property tests for the shuffle engine and grouping keys. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/core/rng.h"
#include "../app/library/keys.h"
#include "../app/shuffle/shuffle.h"
#include "../tools/shuffle-sim/simlib.h"

static int failures, checks;
#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static const int64_t NOW = 1794700000;

static int is_permutation_of_eligible(const simlib_t *L, const shuf_opts_t *o,
                                      const uint32_t *out, long c)
{
    sim_metrics_t m;
    sim_metrics(L, o, out, c, &m);
    return m.coverage_ok;
}

static void test_empty(void)
{
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t out[1];
    CHECK(shuf_build(NULL, 0, &o, 1, NULL, 0, out) == 0);
}

static void test_permutation_and_determinism(void)
{
    simlib_t L;
    CHECK(simlib_synthetic(&L, 3000, 42, NOW) == 0);
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t *a = malloc(L.n * sizeof *a), *b = malloc(L.n * sizeof *b);
    long ca = shuf_build(L.t, L.n, &o, 7, NULL, 0, a);
    long cb = shuf_build(L.t, L.n, &o, 7, NULL, 0, b);
    CHECK(ca > 0 && ca == cb);
    CHECK(memcmp(a, b, (size_t)ca * sizeof *a) == 0);           /* same seed, same order */
    CHECK(is_permutation_of_eligible(&L, &o, a, ca));
    long cc = shuf_build(L.t, L.n, &o, 8, NULL, 0, b);
    CHECK(cc == ca && memcmp(a, b, (size_t)ca * sizeof *a) != 0); /* different seed differs */

    /* interludes are excluded by default, included when the option is off */
    for (long i = 0; i < ca; i++) CHECK(L.t[a[i]].duration_ms >= o.interlude_ms);
    o.skip_interludes = 0;
    CHECK(shuf_build(L.t, L.n, &o, 7, NULL, 0, a) == (long)L.n);
    free(a); free(b);
    simlib_free(&L);
}

static void test_spread_beats_random(void)
{
    simlib_t L;
    CHECK(simlib_synthetic(&L, 8000, 5, NOW) == 0);
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t *a = malloc(L.n * sizeof *a);
    long c = shuf_build(L.t, L.n, &o, 11, NULL, 0, a);
    sim_metrics_t f, r;
    sim_metrics(&L, &o, a, c, &f);
    c = sim_naive(&L, &o, 11, a);
    sim_metrics(&L, &o, a, c, &r);
    CHECK(f.adj_artist <= f.forced_adj + r.adj_artist / 10);
    CHECK(f.album_within8 < r.album_within8 / 5);
    CHECK(f.first50_diversity >= 0.95);
    free(a);
    simlib_free(&L);
}

/* The biggest artist opens a shuffle as often as its share says: with the
 * jitter's positions below 0 left there, one artist in 13 with a single song
 * went ahead of every big artist's first, and a 20,000-song library's top
 * artist (a tenth of it) was in the first 20 0.2 times a cycle, not 2. */
static void test_head_not_biased(void)
{
    simlib_t L;
    CHECK(simlib_synthetic(&L, 20000, 9, NOW) == 0);
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    o.freshness = 0;
    uint32_t na = intern_count(L.artists) + 1;
    long *cnt = calloc(na, sizeof *cnt);
    for (size_t i = 0; i < L.n; i++) if (L.t[i].duration_ms >= o.interlude_ms) cnt[L.t[i].artist]++;
    uint32_t top = 1;
    for (uint32_t a = 1; a < na; a++) if (cnt[a] > cnt[top]) top = a;
    long elig = sim_eligible(&L, &o);
    uint32_t *out = malloc(L.n * sizeof *out);
    int trials = 120;
    double head = 0;
    for (int k = 0; k < trials; k++) {
        long c = shuf_build(L.t, L.n, &o, (uint64_t)k * 31 + 7, NULL, 0, out);
        for (long i = 0; i < 20 && i < c; i++) head += L.t[out[i]].artist == top;
    }
    double prop = 20.0 * (double)cnt[top] / (double)elig;
    if (head / trials < 0.6 * prop)
        fprintf(stderr, "  top artist in the first 20: %.2f a cycle, proportional %.2f\n", head / trials, prop);
    CHECK(head / trials >= 0.6 * prop);
    free(out); free(cnt);
    simlib_free(&L);
}

/* An artist with 40 % of a 100-song playlist (ten albums of four) is spread
 * with a song between each of its two: its gap was 0 from 34 % to 50 % (half
 * of an ideal 2, rounded down), and it played back-to-back ~10 times a cycle. */
static void test_big_share_gap(void)
{
    shuf_track_t t[100];
    memset(t, 0, sizeof t);
    for (int i = 0; i < 100; i++) {
        t[i].id = (uint32_t)i + 1;
        t[i].duration_ms = 200000;
        if (i < 40) { t[i].artist = 1; t[i].album = 1 + (uint32_t)(i % 10); }
        else { t[i].artist = 100 + (uint32_t)i; t[i].album = 100 + (uint32_t)i; }
    }
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t out[100];
    int trials = 500;
    double adj = 0;
    for (int k = 0; k < trials; k++) {
        long c = shuf_build(t, 100, &o, (uint64_t)k + 1, NULL, 0, out);
        CHECK(c == 100);
        for (long i = 1; i < c; i++) adj += t[out[i]].artist == 1 && t[out[i - 1]].artist == 1;
    }
    if (adj / trials >= 1) fprintf(stderr, "  40%% artist back-to-back: %.2f a cycle\n", adj / trials);
    CHECK(adj / trials < 1);
}

/* A compilation's songs (one album, each with its track artist's key) are
 * spread through the cycle: its gap was counted per (artist, album), one
 * song each, so 8, which the repair pass couldn't keep, and it piled them
 * at the end (62 % of 40 compilation songs in a 100-song playlist's last
 * quarter, 58 % of 20). */
static void compilation_run(int va, double *last_quarter, double *adj)
{
    shuf_track_t t[100];
    memset(t, 0, sizeof t);
    for (int i = 0; i < 100; i++) {
        t[i].id = (uint32_t)i + 1;
        t[i].duration_ms = 200000;
        if (i < va) { t[i].album = 1; t[i].artist = 100000 + (uint32_t)i; t[i].track = (uint16_t)(i + 1); }
        else { t[i].album = 2 + (uint32_t)i; t[i].artist = 2 + (uint32_t)i; t[i].track = 1; }
    }
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t out[100];
    int trials = 500;
    double q4 = 0, tot = 0;
    *adj = 0;
    for (int k = 0; k < trials; k++) {
        long c = shuf_build(t, 100, &o, (uint64_t)k + 1, NULL, 0, out);
        CHECK(c == 100);
        for (long i = 0; i < c; i++)
            if (t[out[i]].album == 1) { tot++; q4 += i >= c * 3 / 4; }
        for (long i = 1; i < c; i++) *adj += t[out[i]].album == 1 && t[out[i - 1]].album == 1;
    }
    *last_quarter = q4 / tot;
    *adj /= trials;
}

static void test_compilation_spread(void)
{
    double q, adj;
    compilation_run(40, &q, &adj);
    if (q > 0.35) fprintf(stderr, "  compilation 40/100: %.0f%% in the last quarter\n", 100 * q);
    CHECK(q <= 0.35);
    compilation_run(20, &q, &adj);
    if (q > 0.35 || adj >= 1)
        fprintf(stderr, "  compilation 20/100: %.0f%% in the last quarter, %.2f back-to-back\n", 100 * q, adj);
    CHECK(q <= 0.35);
    CHECK(adj < 1);
}

static void test_flags_and_first(void)
{
    shuf_track_t t[6];
    memset(t, 0, sizeof t);
    for (int i = 0; i < 6; i++) {
        t[i].id = (uint32_t)(100 + i);
        t[i].artist = (uint32_t)(1 + i % 3);
        t[i].album = (uint32_t)(10 + i);
        t[i].duration_ms = 200000;
    }
    t[1].flags = SHUF_F_NEVER;
    t[2].flags = SHUF_F_SPOKEN;
    t[3].duration_ms = 20000;  /* interlude */
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t out[8];   /* (the albums below: 8) */
    long c = shuf_build(t, 6, &o, 3, NULL, 0, out);
    CHECK(c == 4);  /* NEVER and interlude dropped, spoken kept by default */
    o.exclude_spoken = 1;
    CHECK(shuf_build(t, 6, &o, 3, NULL, 0, out) == 3);
    o.first = 3;    /* explicitly picked interlude plays first */
    c = shuf_build(t, 6, &o, 3, NULL, 0, out);
    CHECK(c == 4 && out[0] == 3);
    o.first = 5;
    for (uint64_t s = 0; s < 20; s++) {
        c = shuf_build(t, 6, &o, s, NULL, 0, out);
        CHECK(c == 3 && out[0] == 5);
    }
    o.first = 2;    /* a picked spoken track plays, spoken ones left out or not */
    c = shuf_build(t, 6, &o, 3, NULL, 0, out);
    CHECK(c == 4 && out[0] == 2);

    /* by albums: a song picked part way through its album plays first, then
     * the rest of that album in order */
    shuf_track_t b[8];
    memset(b, 0, sizeof b);
    for (int i = 0; i < 8; i++) {
        b[i].id = (uint32_t)(200 + i);
        b[i].artist = (uint32_t)(1 + i / 4);
        b[i].album = (uint32_t)(20 + i / 4);   /* two albums of four */
        b[i].track = (uint16_t)(1 + i % 4);
        b[i].duration_ms = 200000;
    }
    shuf_default_opts(&o, NOW);
    o.mode = SHUF_MODE_ALBUMS;
    o.first = 2;                               /* album 20's third song */
    for (uint64_t s = 0; s < 10; s++) {
        c = shuf_build(b, 8, &o, s, NULL, 0, out);
        CHECK(out[0] == 2 && out[1] == 3 && c == 6);   /* 3, 4, then the other album */
    }
    /* (its songs 1 and 2 are left out of this cycle, as when an album is
     * started part way: by design. Shuffle all albums starts at an album's
     * first song, and then nothing is left out.) */
    o.first = 4;                               /* album 21's first song */
    for (uint64_t s = 0; s < 10; s++) {
        c = shuf_build(b, 8, &o, s, NULL, 0, out);
        CHECK(c == 8 && out[0] == 4 && out[1] == 5 && out[2] == 6 && out[3] == 7);
        CHECK(out[4] == 0 && out[7] == 3);
    }
    /* An album without track numbers plays in the order its songs are given
     * (their index): the caller gives them in album order, or "the first
     * song" isn't the album's first and those given before it are left out. */
    for (int i = 0; i < 4; i++) b[i].track = 0;
    o.first = 0;
    c = shuf_build(b, 8, &o, 3, NULL, 0, out);
    CHECK(c == 8 && out[0] == 0 && out[1] == 1 && out[2] == 2 && out[3] == 3);
    o.first = 2;
    c = shuf_build(b, 8, &o, 3, NULL, 0, out);
    CHECK(c == 6 && out[0] == 2 && out[1] == 3);

    /* A work kept together (songs mode) started at its second part: the same,
     * parts 2 and 3 now, part 1 next cycle; the other songs all play. */
    shuf_default_opts(&o, NOW);
    o.keep_units = 1;
    for (int i = 0; i < 8; i++) { b[i].track = (uint16_t)(1 + i % 4); b[i].unit = i < 3 ? 99 : 0; }
    o.first = 1;
    c = shuf_build(b, 8, &o, 5, NULL, 0, out);
    CHECK(c == 7 && out[0] == 1 && out[1] == 2);
    for (long i = 2; i < c; i++) CHECK(out[i] != 0);
}

static void test_units_and_albums(void)
{
    simlib_t L;
    CHECK(simlib_synthetic(&L, 1500, 9, NOW) == 0);
    /* every album's tracks 2..4 form one segue unit */
    for (size_t i = 0; i < L.n; i++)
        if (L.t[i].track >= 2 && L.t[i].track <= 4) L.t[i].unit = L.t[i].album;
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    o.keep_units = 1;
    uint32_t *a = malloc(L.n * sizeof *a);
    long c = shuf_build(L.t, L.n, &o, 21, NULL, 0, a);
    CHECK(is_permutation_of_eligible(&L, &o, a, c));
    for (long i = 0; i < c; i++)
        if (L.t[a[i]].unit && L.t[a[i]].track == 2) {
            CHECK(i + 2 < c);
            if (i + 2 < c) {
                CHECK(L.t[a[i + 1]].unit == L.t[a[i]].unit && L.t[a[i + 1]].track == 3);
                CHECK(L.t[a[i + 2]].unit == L.t[a[i]].unit && L.t[a[i + 2]].track == 4);
            }
        }

    /* album mode: whole albums, in track order */
    o.keep_units = 0;
    o.mode = SHUF_MODE_ALBUMS;
    c = shuf_build(L.t, L.n, &o, 22, NULL, 0, a);
    CHECK(c == (long)L.n);
    for (long i = 1; i < c; i++)
        if (L.t[a[i]].album == L.t[a[i - 1]].album)
            CHECK(L.t[a[i]].track == L.t[a[i - 1]].track + 1);
        else
            CHECK(L.t[a[i]].track == 1);
    free(a);
    simlib_free(&L);
}

static void test_seam(void)
{
    simlib_t L;
    CHECK(simlib_synthetic(&L, 2000, 13, NOW) == 0);
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t *a = malloc(L.n * sizeof *a), tail[30];
    long c = shuf_build(L.t, L.n, &o, 1, NULL, 0, a);
    for (int i = 0; i < 30; i++) tail[i] = L.t[a[c - 30 + i]].id;
    c = shuf_build(L.t, L.n, &o, 2, tail, 30, a);
    for (long i = 0; i < 30 && i < c; i++)
        for (int j = 0; j < 30; j++) CHECK(L.t[a[i]].id != tail[j]);
    free(a);
    simlib_free(&L);
}

/* The seam in a small context (repeat all with shuffle): the song or album
 * that ended a cycle doesn't start the next. The player passes the last 30
 * ids; in a 10-song playlist they were every song, none could be swapped
 * out of the seam, and the last song came first again one time in 10 (2
 * albums shuffled: one time in 2). */
static void seam_small_run(int n, int nalb, int albums_mode)
{
    shuf_track_t t[40];
    memset(t, 0, sizeof t);
    for (int i = 0; i < n; i++) {
        t[i].id = (uint32_t)i + 1;
        t[i].artist = 1 + (uint32_t)(i % nalb);
        t[i].album = 1 + (uint32_t)(i % nalb);
        t[i].track = (uint16_t)(i / nalb + 1);
        t[i].duration_ms = 200000;
        t[i].last_played = (uint32_t)(NOW - 3600 * (i % 7));   /* all heard in the last few hours */
    }
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    if (albums_mode) o.mode = SHUF_MODE_ALBUMS;
    uint32_t a[40], b[40], tail[30];
    int again = 0;
    for (int k = 0; k < 200; k++) {
        long c = shuf_build(t, (size_t)n, &o, (uint64_t)k * 2 + 1, NULL, 0, a);
        long tn = 0;
        for (long i = c > 30 ? c - 30 : 0; i < c; i++) tail[tn++] = t[a[i]].id;
        long c2 = shuf_build(t, (size_t)n, &o, (uint64_t)k * 2 + 2, tail, (size_t)tn, b);
        CHECK(c2 == c);
        uint32_t last = a[c - 1];
        again += albums_mode ? t[b[0]].album == t[last].album : b[0] == last;
    }
    if (again) fprintf(stderr, "  %d songs, %d albums: the last %s first again %d times in 200\n",
                       n, nalb, albums_mode ? "album" : "song", again);
    CHECK(again == 0);
}

/* A new cycle doesn't open with the artist that just played, nor the album
 * within its album gap: the repair pass sees the previous cycle's last units
 * as the places before the first (0.15 % of seams opened with the artist,
 * 2.3 % had the album in the first 8). */
static void test_seam_lookback(void)
{
    simlib_t L;
    CHECK(simlib_synthetic(&L, 5000, 3, NOW) == 0);
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t *a = malloc(L.n * sizeof *a), *b = malloc(L.n * sizeof *b), tail[30];
    int same_artist = 0, same_album = 0;
    for (int k = 0; k < 300; k++) {
        long c = shuf_build(L.t, L.n, &o, (uint64_t)k * 2 + 1, NULL, 0, a);
        for (int i = 0; i < 30; i++) tail[i] = L.t[a[c - 30 + i]].id;
        shuf_build(L.t, L.n, &o, (uint64_t)k * 2 + 2, tail, 30, b);
        same_artist += L.t[b[0]].artist == L.t[a[c - 1]].artist;
        for (int d = 0; d < 8; d++) if (L.t[b[d]].album == L.t[a[c - 1]].album) { same_album++; break; }
    }
    if (same_artist || same_album)
        fprintf(stderr, "  seams: %d open with the last artist, %d with its album in the first 8\n", same_artist, same_album);
    CHECK(same_artist == 0 && same_album == 0);
    free(a); free(b);
    simlib_free(&L);
}

static void test_seam_small(void)
{
    seam_small_run(10, 1, 0);
    seam_small_run(2, 1, 0);
    seam_small_run(24, 2, 1);
    seam_small_run(36, 3, 1);
}

/* Options out of range: a repair window to the end however big (a huge one
 * went round past 2^32 and the pass did nothing); weights held to 0..8 (a
 * negative or huge one put positions or scores outside the sort's keys). */
static void test_odd_options(void)
{
    simlib_t L;
    CHECK(simlib_synthetic(&L, 4000, 17, NOW) == 0);
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t *a = malloc(L.n * sizeof *a), *b = malloc(L.n * sizeof *b);
    o.repair_window = UINT32_MAX;
    long c = shuf_build(L.t, L.n, &o, 4, NULL, 0, a);
    sim_metrics_t f, r;
    sim_metrics(&L, &o, a, c, &f);
    long cr = sim_naive(&L, &o, 4, b);
    sim_metrics(&L, &o, b, cr, &r);
    CHECK(f.coverage_ok);
    CHECK(f.adj_artist <= f.forced_adj + r.adj_artist / 10);

    shuf_default_opts(&o, NOW);
    double odd[][2] = {{-50, 0}, {1e12, 8}, {100, 8}};
    for (int k = 0; k < 3; k++) {
        o.w_recent = odd[k][0];
        long c1 = shuf_build(L.t, L.n, &o, 9, NULL, 0, a);
        o.w_recent = odd[k][1];
        long c2 = shuf_build(L.t, L.n, &o, 9, NULL, 0, b);
        CHECK(c1 == c2 && !memcmp(a, b, (size_t)c1 * sizeof *a));
        o.w_recent = 0.6;
        o.w_fresh = odd[k][0];
        c1 = shuf_build(L.t, L.n, &o, 9, NULL, 0, a);
        o.w_fresh = odd[k][1];
        c2 = shuf_build(L.t, L.n, &o, 9, NULL, 0, b);
        CHECK(c1 == c2 && !memcmp(a, b, (size_t)c1 * sizeof *a));
        o.w_fresh = 0.6;
    }
    free(a); free(b);
    simlib_free(&L);
}

static void test_single_artist(void)
{
    shuf_track_t t[40];
    memset(t, 0, sizeof t);
    for (int i = 0; i < 40; i++) {
        t[i].id = (uint32_t)i + 1;
        t[i].artist = 1;
        t[i].album = (uint32_t)(1 + i / 10);
        t[i].track = (uint16_t)(i % 10 + 1);
        t[i].duration_ms = 180000;
    }
    shuf_opts_t o;
    shuf_default_opts(&o, NOW);
    uint32_t out[40];
    long c = shuf_build(t, 40, &o, 5, NULL, 0, out);
    CHECK(c == 40);
    /* four albums of ten: no two songs from one album back-to-back */
    for (long i = 1; i < c; i++) CHECK(t[out[i]].album != t[out[i - 1]].album);
}

static void test_keys(void)
{
    char k[128];
    key_artist("The Beatles feat. Billy Preston", "", k, sizeof k);
    CHECK(!strcmp(k, "beatles"));
    key_artist("Daft Punk", "  DAFT   PUNK ", k, sizeof k);
    CHECK(!strcmp(k, "daft punk"));
    key_artist("Nina Simone", "Various Artists", k, sizeof k);
    CHECK(!strcmp(k, "nina simone"));
    key_artist("Björk ft. Thom Yorke", NULL, k, sizeof k);
    CHECK(!strcmp(k, "björk"));
    key_artist("The The", "", k, sizeof k);
    CHECK(!strcmp(k, "the"));
    key_album("Nina Simone", "Various Artists", "Jazz Classics", k, sizeof k);
    CHECK(!strcmp(k, "various artists\x1fjazz classics"));
    CHECK(key_is_various("VA") && !key_is_various("Vampire Weekend"));
    /* one album whatever its tracks' artists add: guests, "The", a VA spelling */
    char k2[128];
    key_album("Eminem", "", "Recovery", k, sizeof k);
    key_album("Eminem feat. Rihanna", "", "Recovery", k2, sizeof k2);
    CHECK(!strcmp(k, k2) && !strcmp(k, "eminem\x1frecovery"));
    key_album("The Beatles", "", "Abbey Road", k, sizeof k);
    key_album("x", "Beatles", "Abbey Road", k2, sizeof k2);
    CHECK(!strcmp(k, k2));
    key_album("a", "VA", "Hits", k, sizeof k);
    key_album("b", "Various Artists", "Hits", k2, sizeof k2);
    CHECK(!strcmp(k, k2));
    key_album("", "", "Untitled", k, sizeof k);
    CHECK(!strcmp(k, "unknown artist\x1funtitled"));
}

static int credits_are(const char *artist, const char *title, const char *const *want, int nwant)
{
    char names[KEY_CREDIT_MAX][KEY_CREDIT_LEN];
    int n = key_credits(artist, title, names);
    if (n != nwant) { fprintf(stderr, "  credits(%s | %s): %d names\n", artist, title, n); return 0; }
    for (int i = 0; i < n; i++)
        if (strcmp(names[i], want[i])) { fprintf(stderr, "  credits: '%s' != '%s'\n", names[i], want[i]); return 0; }
    return 1;
}

static void test_credits(void)
{
    static const char *const a[] = {"Raggasonic", "Supa John"};
    CHECK(credits_are("Raggasonic feat. Supa John", "Laisse le peuple", a, 2));
    static const char *const b[] = {"Simon & Garfunkel"};
    CHECK(credits_are("Simon & Garfunkel", "The Boxer", b, 1));
    static const char *const c[] = {"Ali Farka Touré", "Ry Cooder"};
    CHECK(credits_are("Ali Farka Touré with Ry Cooder", "Diaraby", c, 2));
    static const char *const d[] = {"Mystik", "Freeman", "Rocca"};
    CHECK(credits_are("Mystik; Freeman; Rocca", "11'30", d, 3));
    static const char *const e[] = {"Gorillaz", "De La Soul", "Gruff Rhys"};
    CHECK(credits_are("Gorillaz", "Superfast Jellyfish (feat. De La Soul & Gruff Rhys)", e, 3));
    static const char *const f[] = {"A", "B", "C", "D"};
    CHECK(credits_are("A ft. B, C and D", "x", f, 4));
    static const char *const g[] = {"Genius/GZA"};
    CHECK(credits_are("Genius/GZA", "Labels", g, 1));
    static const char *const h[] = {"Björk", "Thom Yorke"};
    CHECK(credits_are("Björk", "Song [feat. Thom Yorke] (Live)", h, 2));
    static const char *const i[] = {"X"};
    CHECK(credits_are("X feat. x", "y (feat. X)", i, 1));          /* no duplicates */
    CHECK(credits_are("", "", NULL, 0));
    /* a name as long as a tag's text is whole (cut at 127 bytes it was another
     * artist than the song's); a longer one is cut at a character's start */
    char lng[400];
    memset(lng, 'n', 250);
    snprintf(lng + 250, sizeof lng - 250, "\xC3\xA9z");            /* (253 bytes) */
    const char *const j[] = {lng};
    CHECK(credits_are(lng, "", j, 1));
    memset(lng, 'n', 254);
    snprintf(lng + 254, sizeof lng - 254, "\xC3\xA9z");            /* (its 255th byte a character's second) */
    char names[KEY_CREDIT_MAX][KEY_CREDIT_LEN];
    CHECK(key_credits(lng, "", names) == 1 && strlen(names[0]) == 254 && names[0][253] == 'n');
}

static void test_rng(void)
{
    rng_t r;
    rng_seed(&r, 123, 1);
    unsigned hist[7] = {0};
    for (int i = 0; i < 70000; i++) {
        uint32_t v = rng_below(&r, 7);
        CHECK(v < 7);
        if (v < 7) hist[v]++;
    }
    for (int i = 0; i < 7; i++) CHECK(hist[i] > 9500 && hist[i] < 10500);
    for (int i = 0; i < 1000; i++) { double d = rng_unit(&r); CHECK(d >= 0.0 && d < 1.0); }
}

int main(void)
{
    test_empty();
    test_permutation_and_determinism();
    test_spread_beats_random();
    test_head_not_biased();
    test_big_share_gap();
    test_compilation_spread();
    test_flags_and_first();
    test_units_and_albums();
    test_seam();
    test_seam_small();
    test_seam_lookback();
    test_single_artist();
    test_odd_options();
    test_keys();
    test_credits();
    test_rng();
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
