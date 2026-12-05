/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Which characters a TrueType/OpenType file has (its cmap): the player's fonts ask it before
 * drawing a character, and a theme's font is checked with it (theme.c: theme_font_file).
 * Without LVGL: the stand-alone theme checker uses it too. */
#include "ui/fontcov.h"
#include "core/bytes.h"

#include <stdlib.h>
#include <string.h>

/* ---------- cmap coverage ---------- */

typedef struct { uint32_t lo, hi; } range_t;

struct font_cov {
    range_t *r;
    int n, cap;
};


/* More ranges than any font has (a few thousand at most): one made to take memory, refused. */
#define COV_MAX 65536

static int cov_add(font_cov_t *c, uint32_t lo, uint32_t hi)
{
    if (c->n && c->r[c->n - 1].hi + 1 >= lo && c->r[c->n - 1].lo <= lo) {
        if (hi > c->r[c->n - 1].hi) c->r[c->n - 1].hi = hi;
        return 0;
    }
    if (c->n >= COV_MAX) return -1;
    if (c->n == c->cap) {
        int cap = c->cap ? c->cap * 2 : 64;
        range_t *r = realloc(c->r, (size_t)cap * sizeof *r);
        if (!r) return -1;
        c->r = r;
        c->cap = cap;
    }
    c->r[c->n++] = (range_t){lo, hi};
    return 0;
}

static int cmp_range(const void *a, const void *b)
{
    const range_t *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo;
}

/* Merge overlapping or adjacent ranges after sorting. */
static void cov_normalise(font_cov_t *c)
{
    if (!c->n) return;
    qsort(c->r, (size_t)c->n, sizeof *c->r, cmp_range);
    int w = 0;
    for (int i = 1; i < c->n; i++) {
        if (c->r[i].lo <= c->r[w].hi + 1) {
            if (c->r[i].hi > c->r[w].hi) c->r[w].hi = c->r[i].hi;
        } else {
            c->r[++w] = c->r[i];
        }
    }
    c->n = w + 1;
}

/* Format 4: BMP segments. A code point is covered when it maps to a glyph other than 0. */
static int parse_fmt4(font_cov_t *c, const uint8_t *t, size_t avail)
{
    if (avail < 14) return -1;
    size_t len = be16(t + 2);
    if (len > avail) len = avail;
    int segx2 = be16(t + 6) & ~1;                     /* (two bytes a segment: an odd count read a byte past the table) */
    size_t ends = 14, starts = ends + (size_t)segx2 + 2, deltas = starts + (size_t)segx2,
           offs = deltas + (size_t)segx2;
    if (offs + (size_t)segx2 > len) return -1;
    /* The segments come in order, each past the one before: so each code point
     * is looked at once, 65,536 in all. (A table of 32,767 segments that each
     * said 0 to 65,534, a glyph for every other one, was 2,000 million looks
     * and as many ranges as memory would hold.) */
    uint32_t next = 0;
    for (int s = 0; s < segx2; s += 2) {
        uint32_t end = be16(t + ends + s), start = be16(t + starts + s);
        uint16_t delta = be16(t + deltas + s), ro = be16(t + offs + s);
        if (start > end || end < next) continue;
        uint32_t run_lo = 0;
        int in_run = 0;
        for (uint32_t cp = start < next ? next : start; cp <= end && cp != 0xFFFF; cp++) {
            uint16_t g;
            if (!ro) {
                g = (uint16_t)(cp + delta);
            } else {
                size_t at = offs + (size_t)s + ro + 2 * (cp - start);
                if (at + 2 > len) { g = 0; }
                else {
                    g = be16(t + at);
                    if (g) g = (uint16_t)(g + delta);
                }
            }
            if (g && !in_run) { run_lo = cp; in_run = 1; }
            if (!g && in_run) { if (cov_add(c, run_lo, cp - 1)) return -1; in_run = 0; }
        }
        if (in_run && cov_add(c, run_lo, end == 0xFFFF ? 0xFFFE : end)) return -1;
        next = end + 1;
    }
    return 0;
}

/* Format 12: groups over all planes. */
static int parse_fmt12(font_cov_t *c, const uint8_t *t, size_t avail)
{
    if (avail < 16) return -1;
    uint32_t n = be32(t + 12);
    if ((size_t)n > (avail - 16) / 12) return -1;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *g = t + 16 + 12 * i;
        uint32_t lo = be32(g), hi = be32(g + 4), glyph = be32(g + 8);
        if (lo > hi || hi > 0x10FFFF) continue;
        if (glyph == 0) { if (lo == hi) continue; lo++; }   /* first code maps to .notdef */
        if (cov_add(c, lo, hi)) return -1;
    }
    return 0;
}

font_cov_t *font_cov_new(const void *ttf, size_t len)
{
    const uint8_t *f = ttf;
    if (len < 12) return NULL;
    int ntab = be16(f + 4);
    if (12 + (size_t)ntab * 16 > len) return NULL;
    const uint8_t *cmap = NULL;
    size_t cmap_len = 0;
    for (int i = 0; i < ntab; i++) {
        const uint8_t *e = f + 12 + 16 * i;
        if (memcmp(e, "cmap", 4)) continue;
        size_t off = be32(e + 8), l = be32(e + 12);
        if (off > len || l > len - off) return NULL;
        cmap = f + off;
        cmap_len = l;
    }
    if (!cmap || cmap_len < 4) return NULL;

    /* Prefer a full-Unicode table (format 12), then BMP (format 4). */
    const uint8_t *best = NULL;
    size_t best_avail = 0;
    int best_fmt = 0, n = be16(cmap + 2);
    for (int i = 0; i < n && 4 + 8 * (size_t)i + 8 <= cmap_len; i++) {
        const uint8_t *e = cmap + 4 + 8 * i;
        int plat = be16(e), enc = be16(e + 2);
        size_t off = be32(e + 4);
        if (off > cmap_len - 2) continue;             /* (not off + 2: near 4 GB that wraps where size_t is 32 bits) */
        int unicode = plat == 0 || (plat == 3 && (enc == 1 || enc == 10));
        int fmt = be16(cmap + off);
        if (!unicode || (fmt != 4 && fmt != 12)) continue;
        if (fmt > best_fmt) { best = cmap + off; best_avail = cmap_len - off; best_fmt = fmt; }
    }
    if (!best) return NULL;

    font_cov_t *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    int err = best_fmt == 12 ? parse_fmt12(c, best, best_avail) : parse_fmt4(c, best, best_avail);
    if (err || !c->n) { font_cov_free(c); return NULL; }
    cov_normalise(c);
    return c;
}

int font_cov_has(const font_cov_t *c, uint32_t cp)
{
    int lo = 0, hi = c->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (cp < c->r[mid].lo) hi = mid - 1;
        else if (cp > c->r[mid].hi) lo = mid + 1;
        else return 1;
    }
    return 0;
}

void font_cov_free(font_cov_t *c)
{
    if (!c) return;
    free(c->r);
    free(c);
}
