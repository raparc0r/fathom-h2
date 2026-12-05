/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "shuffle.h"

#include <stdlib.h>
#include <string.h>

#include "../core/rng.h"

/* Scores and positions are fixed-point (Q32: 1.0 is 1 << 32), not doubles:
 * the H2's build has no hardware floating point, and a shuffle of 50,000
 * songs spent most of its 4 s in the soft-float routines these sorts and sums
 * called. The options' weights (doubles, three of them) are turned to Q16
 * once. */
typedef int64_t fx_t;
#define FX_ONE ((fx_t)1 << 32)
#define FRESH_SECONDS (30 * 86400)
#define JITTER_PCT 15                  /* +-0.15 of a step */

typedef struct {
    uint32_t kind;   /* 0 = standalone, 1 = grouped */
    uint32_t key;    /* track index (standalone) or album/unit key (grouped) */
    uint16_t disc, track;
    uint32_t idx;    /* index into tracks */
} member_t;

typedef struct {
    uint32_t first;  /* range in the members array */
    uint32_t count;
    uint32_t artist;
    uint32_t album;
    union {          /* (one, then the other: 32 bytes a unit, not 48; 0.8 MB less at 50,000 songs) */
        fx_t score;  /* higher = earlier within its album (until the units are sorted by it) */
        fx_t pos;    /* position on the 0..1 line (from then on) */
    };
    uint32_t heard_lo;  /* 1 - freshness, 0..1 in 32.32: how recently heard (33 bits: heard_hi) */
    uint8_t  tail;   /* contains a track from the previous cycle's tail */
    uint8_t  gap_artist;
    uint8_t  gap_album;
    uint8_t  heard_hi;
} unit_t;
_Static_assert(sizeof(unit_t) == 32, "a unit in 32 bytes");

static inline fx_t unit_heard(const unit_t *x) { return (fx_t)x->heard_hi << 32 | x->heard_lo; }

void shuf_default_opts(shuf_opts_t *o, int64_t now)
{
    memset(o, 0, sizeof *o);
    o->mode = SHUF_MODE_SONGS;
    o->freshness = 1;
    o->w_fresh = 0.6;
    o->w_skip = 0.4;
    o->w_recent = 0.6;
    o->skip_interludes = 1;
    o->interlude_ms = 45000;
    o->keep_units = 0;
    o->exclude_spoken = 0;
    o->now = now;
    o->seam = 30;
    o->max_artist_gap = 4;
    o->max_album_gap = 8;
    o->repair_window = 64;
    o->first = -1;
}

/* ---- sorting helpers (qsort has no context argument: a pointer of the
 *      file's, one per thread, as a big Shuffle all's order is made on a
 *      worker while the UI's thread may shuffle an album) ---- */

static _Thread_local const unit_t *g_units;

static int cmp_member(const void *a, const void *b)
{
    const member_t *x = a, *y = b;
    if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    if (x->disc != y->disc) return x->disc < y->disc ? -1 : 1;
    if (x->track != y->track) return x->track < y->track ? -1 : 1;
    return x->idx < y->idx ? -1 : (x->idx > y->idx);
}

static int cmp_artist_album_score(const void *a, const void *b)
{
    const unit_t *x = &g_units[*(const uint32_t *)a], *y = &g_units[*(const uint32_t *)b];
    if (x->artist != y->artist) return x->artist < y->artist ? -1 : 1;
    if (x->album != y->album) return x->album < y->album ? -1 : 1;
    if (x->score != y->score) return x->score > y->score ? -1 : 1;
    return x->first < y->first ? -1 : (x->first > y->first);
}

static int cmp_album(const void *a, const void *b)
{
    const unit_t *x = &g_units[*(const uint32_t *)a], *y = &g_units[*(const uint32_t *)b];
    if (x->album != y->album) return x->album < y->album ? -1 : 1;
    return x->first < y->first ? -1 : (x->first > y->first);
}

static int cmp_pos(const void *a, const void *b)
{
    const unit_t *x = &g_units[*(const uint32_t *)a], *y = &g_units[*(const uint32_t *)b];
    if (x->pos != y->pos) return x->pos < y->pos ? -1 : 1;
    return x->first < y->first ? -1 : (x->first > y->first);
}

/* ---- sorting by a 64-bit key, stable (LSD radix, 11 bits a pass, only the
 * bits in use) ----
 * qsort over the units went through a comparison function and, for each
 * comparison, two units picked from all over a few megabytes: with 50,000
 * songs most of a shuffle's 1.9 s of ordering on the H2. Keys laid side by
 * side and counted into place are several times quicker; qsort stays for
 * the small sorts and when there's no memory for the keys. */
typedef struct { uint64_t key; uint32_t v; } kv_t;

static void radix_sort(kv_t *a, kv_t *tmp, size_t n)
{
    uint64_t any = 0;
    for (size_t i = 0; i < n; i++) any |= a[i].key;
    kv_t *from = a, *to = tmp;
    for (int shift = 0; shift < 64 && (any >> shift); shift += 11) {
        uint32_t count[2048] = {0};
        for (size_t i = 0; i < n; i++) count[(from[i].key >> shift) & 2047]++;
        uint32_t at = 0;
        for (int d = 0; d < 2048; d++) { uint32_t c = count[d]; count[d] = at; at += c; }
        for (size_t i = 0; i < n; i++) to[count[(from[i].key >> shift) & 2047]++] = from[i];
        kv_t *sw = from; from = to; to = sw;
    }
    if (from != a) memcpy(a, from, n * sizeof *a);
}

/* The units' order (ord, n of them) sorted by one of their keys, stable,
 * least digit first: the same as radix_sort on (key, index) pairs gave,
 * with a scratch of n indexes in place of two arrays of pairs (0.2 MB,
 * not 1.6, at 50,000 songs). 0, or -1 without the memory. */
enum { BY_POS, BY_SCORE_DOWN, BY_ARTIST_ALBUM, BY_ALBUM };

static inline uint64_t unit_key(const unit_t *x, int by)
{
    switch (by) {
    case BY_POS: return (uint64_t)(x->pos + (FX_ONE << 4));            /* (positions lie well within +-16) */
    case BY_SCORE_DOWN: return (uint64_t)((FX_ONE << 4) - x->score);   /* (higher scores first; scores too) */
    case BY_ALBUM: return x->album;
    default: return (uint64_t)x->artist << 32 | x->album;
    }
}

static int sort_units(uint32_t *ord, uint32_t n, const unit_t *u, int by)
{
    uint32_t *tmp = malloc((size_t)n * sizeof *tmp);
    if (!tmp) return -1;
    uint64_t any = 0;
    for (uint32_t i = 0; i < n; i++) any |= unit_key(&u[ord[i]], by);
    uint32_t *from = ord, *to = tmp;
    for (int shift = 0; shift < 64 && (any >> shift); shift += 11) {
        uint32_t count[2048] = {0};
        for (uint32_t i = 0; i < n; i++) count[(unit_key(&u[from[i]], by) >> shift) & 2047]++;
        uint32_t at = 0;
        for (int d = 0; d < 2048; d++) { uint32_t c = count[d]; count[d] = at; at += c; }
        for (uint32_t i = 0; i < n; i++) to[count[(unit_key(&u[from[i]], by) >> shift) & 2047]++] = from[i];
        uint32_t *sw = from; from = to; to = sw;
    }
    if (from != ord) memcpy(ord, from, (size_t)n * sizeof *ord);
    free(tmp);
    return 0;
}

/* ---- scoring ---- */

static fx_t freshness_of(const shuf_track_t *t, int64_t now)
{
    if (t->last_played == 0) return FX_ONE;
    int64_t secs = now - (int64_t)t->last_played;
    if (secs <= 0) return 0;
    return secs >= FRESH_SECONDS ? FX_ONE : (secs << 32) / FRESH_SECONDS;
}

static fx_t skip_rate_of(const shuf_track_t *t)
{
    unsigned total = (unsigned)t->play_count + t->skip_count;
    return total ? ((fx_t)t->skip_count << 32) / total : 0;
}

/* A weight in Q16, held to 0..8 (none past it, negative or not a number: 0),
 * so that scores and positions stay within the sort keys' +-16 (and a
 * weight of 32,768 or more no longer overflows). */
static int32_t weight_q16(double w)
{
    return !(w > 0) ? 0 : w > 8 ? 8 << 16 : (int32_t)(w * 65536.0);
}

/* x * w, w in Q16 */
static fx_t fx_w(fx_t x, int32_t w16) { return (x * w16) >> 16; }

/* Uniform in 0..span (span up to 1.0) */
static fx_t fx_rand(rng_t *r, fx_t span) { return (fx_t)(((uint64_t)span * rng_u32(r)) >> 32); }

/* Spread `count` items evenly on 0..1 with a random offset and small jitter,
 * on a circle: a position the jitter takes below 0 comes in again under 1,
 * and one past 1 just above 0. (Left below 0, one artist in 13 with a single
 * song jumped ahead of every big artist's first: the head of a 20,000-song
 * shuffle was one song an artist, and the biggest artist, a tenth of the
 * library, was in its first 20 one time in five, not two times a cycle.) */
static fx_t spread_pos(rng_t *r, fx_t offset, uint32_t i, uint32_t count)
{
    fx_t step = FX_ONE / count;
    fx_t unit = (step * ((int64_t)(rng_u32(r) >> 8) - (1 << 23))) >> 23;   /* -1..1 of a step */
    fx_t p = offset + (fx_t)i * step + unit * JITTER_PCT / 100;
    return p < 0 ? p + FX_ONE : p >= FX_ONE ? p - FX_ONE : p;
}

/* Units required between two units of a group holding `group` of `total`
 * units: half the ideal distance (slack for the rest), but 1 at least
 * wherever there's room for one between every two (an artist with 34-50 %
 * of a playlist had 0, and nearly as many back-to-back as at random: 10 a
 * cycle at 40 %). The caps are 255 at most (a gap is a byte). */
static uint8_t gap_for(uint32_t total, uint32_t group, uint32_t cap)
{
    if (group == 0) return 0;
    uint32_t spacing = total / group;          /* ideal distance */
    uint32_t g = spacing >= 2 ? (spacing - 1) / 2 : 0;  /* leave slack */
    if (spacing >= 2 && g < 1) g = 1;
    if (cap > 255) cap = 255;
    return (uint8_t)(g < cap ? g : cap);
}

/* What played last in the previous cycle, latest first, a unit each: the
 * places before this cycle's first. */
typedef struct { uint32_t artist, album; } prev_t;

static int violates(const unit_t *u, const uint32_t *ord, uint32_t i, uint32_t cand,
                    uint32_t seam, uint32_t lookback, const prev_t *pv, uint32_t npv)
{
    const unit_t *c = &u[cand];
    if (i < seam && c->tail) return 1;
    for (uint32_t d = 1; d <= lookback; d++) {
        uint32_t artist, album;
        if (d <= i) { const unit_t *p = &u[ord[i - d]]; artist = p->artist; album = p->album; }
        else if (d - i - 1 < npv) { artist = pv[d - i - 1].artist; album = pv[d - i - 1].album; }
        else break;
        if (artist == c->artist && d <= c->gap_artist) return 1;
        if (album == c->album && d <= c->gap_album) return 1;
    }
    return 0;
}

static int cmp_kv(const void *a, const void *b)
{
    const kv_t *x = a, *y = b;
    if (x->key != y->key) return x->key < y->key ? -1 : 1;
    return x->v < y->v ? -1 : (x->v > y->v);
}

long shuf_build(const shuf_track_t *t, size_t n, const shuf_opts_t *o,
                uint64_t seed, const uint32_t *prev_tail, size_t prev_tail_n,
                uint32_t *out)
{
    if (n == 0) return 0;
    if (n > UINT32_MAX / 2) return -1;

    /* (memory: with 50,000 songs a Shuffle all's build was the H2's peak, ~7 MB
     * with the songs' rows, and the player was killed for it with Wi-Fi,
     * Bluetooth and the network drive on (2026-11-30). The members' sort
     * reuses its keys' second half for its copy, and the units are made after
     * the keys are gone: ~4.6 MB.) */
    member_t *m = malloc(n * sizeof *m);
    unit_t *u = NULL;
    uint32_t *ord = NULL;
    kv_t *tail = NULL;          /* the previous cycle's tail: (id, place in it), by id */
    uint32_t *tail_unit = NULL; /* each place's unit here, or UINT32_MAX */
    if (prev_tail && prev_tail_n) {
        tail = malloc(prev_tail_n * (sizeof *tail + sizeof *tail_unit));
        tail_unit = tail ? (uint32_t *)(tail + prev_tail_n) : NULL;
    }
    if (!m || (prev_tail_n && prev_tail && !tail)) {
        free(m); free(tail);
        return -1;
    }

    rng_t rng;
    rng_seed(&rng, seed, 0x46415448u /* "FATH" */);
    const int32_t w_fresh = weight_q16(o->w_fresh), w_skip = weight_q16(o->w_skip),
                  w_recent = weight_q16(o->w_recent);

    /* 1. Eligible tracks -> members, grouped into units. */
    uint32_t nm = 0;
    for (uint32_t i = 0; i < n; i++) {
        const shuf_track_t *x = &t[i];
        int grouped = (o->mode == SHUF_MODE_ALBUMS) || (o->keep_units && x->unit != 0);
        if (x->flags & SHUF_F_NEVER) continue;
        if (o->exclude_spoken && (x->flags & SHUF_F_SPOKEN) && (int64_t)i != o->first) continue;   /* (one picked plays) */
        if (o->skip_interludes && !grouped && x->duration_ms > 0 &&
            x->duration_ms < o->interlude_ms && (int64_t)i != o->first)
            continue;
        member_t *mm = &m[nm++];
        mm->kind = grouped ? 1 : 0;
        mm->key = grouped ? (o->mode == SHUF_MODE_ALBUMS ? x->album : x->unit) : i;
        mm->disc = x->disc;
        mm->track = x->track;
        mm->idx = i;
    }
    if (nm == 0) {
        free(m); free(tail);
        return 0;
    }
    /* (grouped members by album or unit, disc, track; standalone ones each
     * their own: the same order cmp_member gives, keys side by side) */
    _Static_assert(sizeof(member_t) <= sizeof(kv_t), "the sorted members are written over the sort's spare keys");
    kv_t *kv = malloc(2 * (size_t)nm * sizeof *kv), *kv2 = kv ? kv + nm : NULL;
    member_t *ms = (member_t *)kv2;   /* (radix_sort leaves its result in kv: kv2 is free after it) */
    if (kv) {
        int fits = 1;
        for (uint32_t i = 0; i < nm; i++) {
            fits &= m[i].key < 0x80000000u;
            kv[i].key = m[i].kind ? (1ULL << 63) | ((uint64_t)m[i].key << 32) | ((uint64_t)m[i].disc << 16) | m[i].track
                                  : (uint64_t)m[i].key;
            kv[i].v = i;
        }
        if (fits) {
            radix_sort(kv, kv2, nm);
            for (uint32_t i = 0; i < nm; i++) ms[i] = m[kv[i].v];
            memcpy(m, ms, (size_t)nm * sizeof *m);
        } else qsort(m, nm, sizeof *m, cmp_member);
    } else qsort(m, nm, sizeof *m, cmp_member);
    free(kv);

    u = malloc((size_t)nm * sizeof *u);               /* (a unit per member at most) */
    ord = malloc((size_t)nm * sizeof *ord);
    if (!u || !ord) {
        free(m); free(u); free(ord); free(tail);
        return -1;
    }

    if (tail) {
        for (size_t p = 0; p < prev_tail_n; p++) {
            tail[p].key = prev_tail[p];
            tail[p].v = (uint32_t)p;
            tail_unit[p] = UINT32_MAX;
        }
        qsort(tail, prev_tail_n, sizeof *tail, cmp_kv);
    }

    uint32_t nu = 0;
    for (uint32_t i = 0; i < nm; i++) {
        if (i == 0 || m[i].kind == 0 || m[i].kind != m[i - 1].kind || m[i].key != m[i - 1].key) {
            unit_t *x = &u[nu++];
            memset(x, 0, sizeof *x);
            x->first = i;
            x->artist = t[m[i].idx].artist;
            x->album = t[m[i].idx].album;
        }
        u[nu - 1].count++;
    }

    /* 2. Scores (random + freshness - skips) and tail marks. */
    int32_t first_unit = -1;
    for (uint32_t k = 0; k < nu; k++) {
        fx_t fresh = 0, skip = 0;
        for (uint32_t j = 0; j < u[k].count; j++) {
            const shuf_track_t *x = &t[m[u[k].first + j].idx];
            fresh += freshness_of(x, o->now);
            skip += skip_rate_of(x);
            if (tail) {   /* (the places this id has in the tail: ids may repeat) */
                size_t lo = 0, hi = prev_tail_n;
                while (lo < hi) { size_t mid = (lo + hi) / 2; if (tail[mid].key < x->id) lo = mid + 1; else hi = mid; }
                for (; lo < prev_tail_n && tail[lo].key == x->id; lo++) tail_unit[tail[lo].v] = k;
            }
            if ((int64_t)m[u[k].first + j].idx == o->first)
                first_unit = (int32_t)k;
        }
        fresh /= u[k].count;                          /* (0 = heard just now .. 1 = not for 30+ days, or never) */
        fx_t heard = FX_ONE - fresh;
        u[k].heard_lo = (uint32_t)heard;
        u[k].heard_hi = (uint8_t)(heard >> 32);
        u[k].score = (fx_t)rng_u32(&rng);
        if (o->freshness)
            u[k].score += fx_w(fresh, w_fresh) - fx_w(skip / u[k].count, w_skip);
        ord[k] = k;
    }

    /* The seam: the first `seam` places hold no unit from the end of the
     * previous cycle. A third of the units at most, and 1 where there are
     * two or more; the tail's latest units only, as many as there are places
     * after the seam (a 10-song playlist's 30-id tail held every song, none
     * could be swapped, and the song that just ended came first again one
     * time in 10; 2 albums shuffled: one time in 2). Its units are counted
     * walking the tail back from its end, as they played. The same walk
     * gives the repair pass the units that played last, so that a new cycle
     * doesn't open with the artist or album that just ended one. */
    uint32_t seam = o->seam;
    if (seam > nu / 3) seam = nu / 3;
    if (seam == 0 && o->seam > 0 && nu >= 2) seam = 1;
    uint32_t lookback = o->max_artist_gap > o->max_album_gap ? o->max_artist_gap : o->max_album_gap;
    if (lookback > 255) lookback = 255;                  /* (no gap is more) */
    prev_t pv[255];
    uint32_t npv = 0;
    if (tail) {
        uint32_t limit = nu - seam, marked = 0, last = UINT32_MAX;
        for (size_t p = prev_tail_n; p-- > 0;) {
            uint32_t k = tail_unit[p];
            if (k == UINT32_MAX) continue;              /* (not in this cycle) */
            if (k != last && npv < lookback) { pv[npv].artist = u[k].artist; pv[npv].album = u[k].album; npv++; }
            last = k;
            if (marked < limit && !u[k].tail && (int32_t)k != first_unit) { u[k].tail = 1; marked++; }
        }
    }

    /* 3. Within each artist, spread albums; then spread artists over the cycle. */
    g_units = u;
    /* An album's gap from all its units, whatever their artists: a
     * compilation's songs each have their track artist's key, and counted
     * by (artist, album) each was its album's only song, with a gap of 8
     * the repair pass couldn't keep (40 songs of a compilation in a
     * 100-song playlist: 62 % of them in the cycle's last quarter, and 31
     * back-to-back a cycle). ord is put back in unit order after. */
    if (sort_units(ord, nu, u, BY_ALBUM)) qsort(ord, nu, sizeof *ord, cmp_album);
    for (uint32_t b = 0; b < nu;) {
        uint32_t b_end = b;
        while (b_end < nu && u[ord[b_end]].album == u[ord[b]].album) b_end++;
        uint8_t gap = gap_for(nu, b_end - b, o->max_album_gap);
        for (uint32_t i = b; i < b_end; i++) u[ord[i]].gap_album = gap;
        b = b_end;
    }
    for (uint32_t k = 0; k < nu; k++) ord[k] = k;
    /* by artist, album, then best score first (as cmp_artist_album_score):
     * by score, then, keeping that order, by artist and album */
    if (sort_units(ord, nu, u, BY_SCORE_DOWN) || sort_units(ord, nu, u, BY_ARTIST_ALBUM))
        qsort(ord, nu, sizeof *ord, cmp_artist_album_score);
    for (uint32_t a = 0; a < nu;) {
        uint32_t a_end = a;
        while (a_end < nu && u[ord[a_end]].artist == u[ord[a]].artist) a_end++;
        for (uint32_t b = a; b < a_end;) {
            uint32_t b_end = b;
            while (b_end < a_end && u[ord[b_end]].album == u[ord[b]].album) b_end++;
            uint32_t cnt = b_end - b;
            fx_t off = fx_rand(&rng, FX_ONE / cnt);
            for (uint32_t i = 0; i < cnt; i++)    /* best score first */
                u[ord[b + i]].pos = spread_pos(&rng, off, i, cnt);
            b = b_end;
        }
        qsort(ord + a, a_end - a, sizeof *ord, cmp_pos);
        uint32_t cnt = a_end - a;
        uint8_t gap = gap_for(nu, cnt, o->max_artist_gap);
        fx_t off = fx_rand(&rng, FX_ONE / cnt);
        for (uint32_t i = 0; i < cnt; i++) {
            unit_t *x = &u[ord[a + i]];
            x->pos = spread_pos(&rng, off, i, cnt);
            x->gap_artist = gap;
            /* recently heard songs move later in the whole cycle; the repair pass re-spaces */
            if (o->freshness)
                x->pos += fx_w(unit_heard(x), w_recent);
        }
        a = a_end;
    }
    /* along the 0..1 line (positions run from 0 to under 1 + w_recent) */
    if (sort_units(ord, nu, u, BY_POS)) qsort(ord, nu, sizeof *ord, cmp_pos);

    /* 4. A requested first track goes to the front. */
    uint32_t fixed = 0;
    if (first_unit >= 0) {
        uint32_t p = 0;
        while (ord[p] != (uint32_t)first_unit) p++;
        memmove(ord + 1, ord, p * sizeof *ord);
        ord[0] = (uint32_t)first_unit;
        u[first_unit].tail = 0;
        fixed = 1;
    }

    /* 5. Seam: no unit from the previous cycle's tail in the first `seam` positions. */
    if (tail && seam > 0) {
        uint32_t next = seam;
        for (uint32_t i = fixed; i < seam; i++) {
            if (!u[ord[i]].tail) continue;
            while (next < nu && u[ord[next]].tail) next++;
            if (next >= nu) break;
            uint32_t tmp = ord[i]; ord[i] = ord[next]; ord[next] = tmp;
            next++;
        }
    }

    /* 6. Repair: enforce minimum artist/album gaps with forward swaps (from
     * the units that ended the previous cycle, too). */
    for (uint32_t i = fixed; i < nu; i++) {
        if (!violates(u, ord, i, ord[i], seam, lookback, pv, npv)) continue;
        uint32_t lim = o->repair_window < nu - 1 - i ? i + o->repair_window : nu - 1;   /* (a big window went past 2^32 and round) */
        for (uint32_t k = i + 1; k <= lim; k++) {
            if (!violates(u, ord, i, ord[k], seam, lookback, pv, npv)) {
                uint32_t tmp = ord[i]; ord[i] = ord[k]; ord[k] = tmp;
                break;
            }
        }
    }

    /* 7. Expand units into track indices. The first unit, if it holds the
     * requested track, from that track on (an album shuffled from its song 7:
     * 7, 8... then the next album, as an album started part way; its 1-6
     * wait for the next cycle). It began with the unit's first track, not
     * the one chosen, and turning shuffle on mid-song played 2 next. */
    long w = 0;
    for (uint32_t i = 0; i < nu; i++) {
        const unit_t *x = &u[ord[i]];
        uint32_t j0 = 0;
        if (i == 0 && fixed)
            for (uint32_t j = 0; j < x->count; j++)
                if ((int64_t)m[x->first + j].idx == o->first) { j0 = j; break; }
        for (uint32_t j = j0; j < x->count; j++)
            out[w++] = m[x->first + j].idx;
    }

    g_units = NULL;
    free(m); free(u); free(ord); free(tail);
    return w;
}
