/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Property test for shuf_build: random libraries (empty to a few thousand
 * songs, odd tags, repeated ids, every flag) and random options, each
 * checked against a model of its own: the same seed gives the same order;
 * every eligible song once (but those of the first song's album or work
 * sorted before it), nothing else; the picked song first; an album or work
 * whole and in order; and the seam. A few thousand
 * runs, about a second. Arguments: [runs] [seed]. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../app/core/rng.h"
#include "../app/shuffle/shuffle.h"

static rng_t R;
static uint32_t rb(uint32_t b) { return b ? rng_below(&R, b) : 0; }

static long fails, iter;
#define FAIL(...) do { fails++; fprintf(stderr, "run %ld: ", iter); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)

static int eligible(const shuf_track_t *x, const shuf_opts_t *o, long i)
{
    int grouped = (o->mode == SHUF_MODE_ALBUMS) || (o->keep_units && x->unit != 0);
    if (x->flags & SHUF_F_NEVER) return 0;
    if (o->exclude_spoken && (x->flags & SHUF_F_SPOKEN) && i != o->first) return 0;
    if (o->skip_interludes && !grouped && x->duration_ms > 0 && x->duration_ms < o->interlude_ms && i != o->first) return 0;
    return 1;
}

/* the song's group (album or work) key, or its own index when it's on its own */
static uint32_t gkey(const shuf_track_t *x, const shuf_opts_t *o, long i, int *grouped)
{
    *grouped = (o->mode == SHUF_MODE_ALBUMS) || (o->keep_units && x->unit != 0);
    return *grouped ? (o->mode == SHUF_MODE_ALBUMS ? x->album : x->unit) : (uint32_t)i;
}

static int same_group(const shuf_track_t *t, const shuf_opts_t *o, long a, long b)
{
    int ga, gb;
    uint32_t ka = gkey(&t[a], o, a, &ga), kb = gkey(&t[b], o, b, &gb);
    return ga ? (gb && ka == kb) : a == b;
}

static void random_library(shuf_track_t *t, size_t n, int unique_ids)
{
    uint32_t nart = 1 + rb(rb(3) == 0 ? 2 : 50), nalb = 1 + rb(rb(3) == 0 ? 2 : 200);
    int shape = (int)rb(6);
    for (size_t i = 0; i < n; i++) {
        shuf_track_t *x = &t[i];
        x->id = !unique_ids && rb(4) == 0 ? 1 + rb((uint32_t)n) : (uint32_t)i + 1;
        x->album = shape == 0 ? 7 : shape == 1 ? (uint32_t)i : 1 + rb(nalb);
        x->artist = shape == 2 ? 3 : rb(5) == 0 ? 1 + rb(nart) : 1 + x->album % nart;  /* mostly album -> artist */
        if (rb(50) == 0) x->album = rb(2) ? 0 : 0xFFFFFFFFu;
        x->unit = rb(3) == 0 ? (rb(2) ? x->album : 1 + rb(20)) : 0;
        if (shape == 3) x->unit = 5;
        x->disc = (uint8_t)rb(4);
        x->track = (uint16_t)(rb(8) == 0 ? rb(65536) : rb(30));
        uint32_t d = rb(6);
        x->duration_ms = d == 0 ? 0 : d == 1 ? rb(45000) : d == 2 ? 0xFFFFFFFFu : 60000 + rb(600000);
        if (shape == 4) x->duration_ms = 1000;
        uint32_t lp = rb(5);
        x->last_played = lp == 0 ? 0 : lp == 1 ? 0xFFFFFFFFu : lp == 2 ? rng_u32(&R) : 1794700000u - rb(100 * 86400);
        x->play_count = (uint16_t)(rb(3) == 0 ? 65535 : rb(30));
        x->skip_count = (uint16_t)(rb(3) == 0 ? 65535 : rb(30));
        x->flags = (uint8_t)(rb(10) == 0 ? rng_u32(&R) : rb(4) == 0 ? SHUF_F_SPOKEN : 0);
        if (shape == 5) x->flags = SHUF_F_SPOKEN;
    }
}

static void random_opts(shuf_opts_t *o, size_t n)
{
    uint32_t nowsel = rb(4);
    shuf_default_opts(o, nowsel == 0 ? 0 : nowsel == 1 ? -1000000000LL : nowsel == 2 ? INT64_MAX / 4 : 1794700000);
    o->mode = rb(2) ? SHUF_MODE_ALBUMS : SHUF_MODE_SONGS;
    o->freshness = rb(4) != 0;
    o->skip_interludes = rb(3) != 0;
    o->keep_units = (int)rb(2);
    o->exclude_spoken = (int)rb(2);
    if (rb(4) == 0) {
        o->seam = rb(100);
        o->max_artist_gap = rb(5) == 0 ? rng_u32(&R) : rb(9);
        o->max_album_gap = rb(5) == 0 ? rng_u32(&R) : rb(9);
        o->repair_window = rb(5) == 0 ? rng_u32(&R) : rb(130);
        o->w_fresh = rng_unit(&R); o->w_skip = rng_unit(&R); o->w_recent = rng_unit(&R);
    }
    uint32_t fs = rb(4);
    o->first = fs == 0 ? -1 : fs == 1 ? (int64_t)rb((uint32_t)n + 3) - 1 : (n ? (int64_t)rb((uint32_t)n) : -1);
}

/* The seam (ids unique): the first min(seam, units / 3) units (1 where
 * there are 2 or more) hold none of the tail's latest units, counted back
 * from its end, as many as there are units after the seam; a picked first
 * unit is never one of them. */
static void check_seam(const shuf_track_t *t, size_t n, const shuf_opts_t *o, const uint32_t *tail, size_t tn,
                       const uint32_t *out, long c, int first_ok)
{
    long nu = 0;
    long *ustart = malloc((size_t)(c + 1) * sizeof *ustart);
    for (long i = 0; i < c;) {
        long j = i + 1;
        while (j < c && same_group(t, o, out[i], out[j])) j++;
        ustart[nu++] = i;
        i = j;
    }
    ustart[nu] = c;
    long *unit_of = malloc((n ? n : 1) * sizeof *unit_of);   /* song -> its unit's place in out */
    for (size_t i = 0; i < n; i++) unit_of[i] = -1;
    for (long k = 0; k < nu; k++)
        for (long q = ustart[k]; q < ustart[k + 1]; q++) unit_of[out[q]] = k;
    for (size_t i = 0; i < n; i++)   /* (the first song's album or work: those left out before it) */
        if (unit_of[i] < 0 && eligible(&t[i], o, (long)i)) unit_of[i] = 0;
    long S = (long)o->seam < nu / 3 ? (long)o->seam : nu / 3;
    if (S == 0 && o->seam > 0 && nu >= 2) S = 1;
    uint8_t *marked = calloc((size_t)nu + 1, 1);
    long limit = nu - S, nmarked = 0;
    for (size_t p = tn; p-- > 0 && nmarked < limit;) {
        uint32_t id = tail[p];
        if (id == 0 || id > n) continue;                  /* (ids are index + 1) */
        long k = unit_of[id - 1];
        if (k < 0 || marked[k] || (k == 0 && first_ok)) continue;
        marked[k] = 1;
        nmarked++;
    }
    for (long k = 0; k < S && k < nu; k++)
        if (marked[k]) { FAIL("seam: unit %ld of the first %ld is from the tail (units %ld, tail %zu)", k, S, nu, tn); break; }
    free(marked); free(unit_of); free(ustart);
}

static void one_run(void)
{
    uint32_t sz = rb(10);
    size_t n = sz < 3 ? sz : sz < 8 ? 1 + rb(60) : 1 + rb(sz == 8 ? 600 : 3000);
    int unique_ids = rb(3) != 0;
    shuf_track_t *t = calloc(n ? n : 1, sizeof *t);
    random_library(t, n, unique_ids);
    shuf_opts_t o;
    random_opts(&o, n);
    size_t tn = rb(3) == 0 ? 0 : rb(60);
    uint32_t *tail = malloc((tn ? tn : 1) * sizeof *tail);
    for (size_t k = 0; k < tn; k++) tail[k] = n && rb(8) ? t[rb((uint32_t)n)].id : rng_u32(&R);
    uint64_t s = ((uint64_t)rng_u32(&R) << 32) | rng_u32(&R);
    int passed_tail = rb(10) != 0;

    uint32_t *out = malloc((n ? n : 1) * sizeof *out), *out2 = malloc((n ? n : 1) * sizeof *out2);
    uint8_t *want = calloc(n ? n : 1, 1), *seen = calloc(n ? n : 1, 1);
    long c = shuf_build(t, n, &o, s, passed_tail ? tail : NULL, tn, out);
    long c2 = shuf_build(t, n, &o, s, passed_tail ? tail : NULL, tn, out2);
    if (c2 != c || (c > 0 && memcmp(out, out2, (size_t)c * sizeof *out))) FAIL("not deterministic");
    if (c < 0) { FAIL("returned %ld", c); goto done; }
    if ((size_t)c > n) { FAIL("count %ld > n %zu", c, n); goto done; }

    /* eligible songs, less those of the first song's album or work sorted before it */
    long nwant = 0;
    for (size_t i = 0; i < n; i++) if (eligible(&t[i], &o, (long)i)) { want[i] = 1; nwant++; }
    int first_ok = o.first >= 0 && (size_t)o.first < n && want[o.first];
    if (first_ok) {
        int g;
        gkey(&t[o.first], &o, o.first, &g);
        if (g) for (size_t i = 0; i < n; i++) {
            if (!want[i] || i == (size_t)o.first || !same_group(t, &o, (long)i, o.first)) continue;
            const shuf_track_t *a = &t[i], *b = &t[o.first];
            int before = a->disc != b->disc ? a->disc < b->disc : a->track != b->track ? a->track < b->track : i < (size_t)o.first;
            if (before) { want[i] = 0; nwant--; }
        }
    }
    if (c != nwant) FAIL("count %ld, model %ld (n=%zu mode=%d units=%d)", c, nwant, n, o.mode, o.keep_units);
    for (long i = 0; i < c; i++) {
        if (out[i] >= n) { FAIL("index %u out of range", out[i]); goto done; }
        if (seen[out[i]]++) FAIL("index %u twice", out[i]);
        if (!want[out[i]]) FAIL("index %u at %ld not eligible", out[i], i);
    }
    if (first_ok && c > 0 && out[0] != (uint32_t)o.first) FAIL("first %lld not first (got %u)", (long long)o.first, out[0]);

    /* an album or work: together, in disc and track order */
    for (long i = 0; i < c; i++) {
        int g;
        uint32_t k = gkey(&t[out[i]], &o, out[i], &g);
        if (!g) continue;
        long j = i;
        while (j + 1 < c && same_group(t, &o, out[i], out[j + 1])) j++;
        for (long q = i + 1; q <= j; q++) {
            const shuf_track_t *a = &t[out[q - 1]], *b = &t[out[q]];
            int ok = a->disc != b->disc ? a->disc < b->disc : a->track != b->track ? a->track < b->track : out[q - 1] < out[q];
            if (!ok) FAIL("group %u out of order at %ld", k, q);
        }
        for (long q = j + 1; q < c; q++)
            if (same_group(t, &o, out[i], out[q])) { FAIL("group %u split (%ld..%ld, again at %ld)", k, i, j, q); break; }
        i = j;
    }

    if (passed_tail && tn && c > 0 && unique_ids) check_seam(t, n, &o, tail, tn, out, c, first_ok);
done:
    free(want); free(seen);
    free(t); free(tail); free(out); free(out2);
}

int main(int argc, char **argv)
{
    long runs = argc > 1 ? atol(argv[1]) : 3000;
    rng_seed(&R, argc > 2 ? strtoull(argv[2], NULL, 10) : 1, 77);
    for (iter = 0; iter < runs && fails <= 30; iter++) one_run();
    printf("%ld runs, %ld failures\n", iter, fails);
    return fails != 0;
}
