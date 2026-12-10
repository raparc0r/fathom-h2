/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Which characters a TrueType/OpenType file has (its cmap): the player's fonts ask it before
 * drawing a character, and a theme's font is checked with it (theme.c: theme_font_file).
 * Without LVGL: the stand-alone theme checker uses it too. */
#include "ui/fontcov.h"
#include "core/bytes.h"

#include <stdint.h>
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

/* ---------- the rest of the file, as tiny_ttf's stb_truetype reads it ----------
 *
 * stb_truetype reads a font through a bare pointer with no bounds ("DO NOT USE
 * THIS ON UNTRUSTED FONT FILES"): a theme's .ttf cut short in a copy, or made
 * wrong, would crash the player, at every start if it's the chosen theme's.
 * What it reads of a TrueType font is checked here first: every table inside
 * the file, the glyphs' places (loca) inside glyf, each glyph's outline or
 * components inside its own bytes, components that name real glyphs and don't
 * come back round to themselves (stb follows them with no limit), the widths
 * (hmtx) and the old kerning table. (GPOS's offsets aren't followed here.) */

typedef struct {
    const uint8_t *f;
    size_t len;
    size_t glyf, glyf_len, loca;
    int long_loca, nglyphs;
    uint8_t *state;             /* per glyph: 0 not looked at, 1 being looked at, 2 good */
    uint32_t *verts;            /* ...and, good, the points stb makes of it, its components' all told */
} outl_t;

/* glyph g's bytes in glyf: 0 (and *a == *b: empty), -1 out of the table */
static int glyph_span(const outl_t *o, int g, size_t *a, size_t *b)
{
    const uint8_t *l = o->f + o->loca;
    *a = o->long_loca ? be32(l + 4 * (size_t)g) : (size_t)be16(l + 2 * (size_t)g) * 2;
    *b = o->long_loca ? be32(l + 4 * (size_t)g + 4) : (size_t)be16(l + 2 * (size_t)g + 2) * 2;
    if (*a > *b || *b > o->glyf_len) return -1;
    return 0;
}

#define COMPOSITE_DEPTH 8
/* The points stb makes of one glyph, components and all (it copies them all
 * again at each component it adds): real glyphs take a few thousand at most.
 * A depth of 8 alone let a 2 KB font's 'A' expand to 12.8 M (4.5 GB). */
#define GLYPH_VERTS_MAX 65536

static int glyph_ok(outl_t *o, int g, int depth)
{
    if (o->state[g] == 2) return 1;
    if (o->state[g] == 1 || depth > COMPOSITE_DEPTH) return 0;   /* round to itself, or too deep */
    size_t a, b;
    if (glyph_span(o, g, &a, &b)) return 0;
    if (a == b) { o->state[g] = 2; return 1; }
    const uint8_t *p = o->f + o->glyf + a;
    size_t n = b - a;
    if (n < 10) return 0;
    int contours = (int16_t)be16(p);
    if (contours >= 0) {                       /* an outline: its points' flags and coordinates all inside */
        size_t at = 10 + 2 * (size_t)contours;
        if (at + 2 > n) return 0;
        size_t points = contours ? (size_t)be16(p + at - 2) + 1 : 0;
        at += 2 + be16(p + at);                /* the instructions */
        size_t xs = 0, ys = 0;
        for (size_t k = 0; k < points;) {
            if (at >= n) return 0;
            uint8_t fl = p[at++];
            size_t rep = 1;
            if (fl & 8) {
                if (at >= n) return 0;
                rep += p[at++];
            }
            xs += rep * ((fl & 2) ? 1 : (fl & 16) ? 0 : 2);
            ys += rep * ((fl & 4) ? 1 : (fl & 32) ? 0 : 2);
            k += rep;
        }
        if (at + xs + ys > n) return 0;
        o->verts[g] = (uint32_t)(points + 2 * (size_t)contours);   /* (stb's array for it) */
        o->state[g] = 2;
        return 1;
    }
    o->state[g] = 1;
    size_t at = 10;
    uint32_t verts = 0;
    for (;;) {
        if (at + 4 > n) return 0;
        unsigned fl = be16(p + at), c = be16(p + at + 2);
        /* as stb reads a component: its offsets only when they are x and y
         * (flag 2); a point to match (not) it skips nothing for, so what
         * follows is read from those bytes, as here */
        at += 4 + ((fl & 2) ? ((fl & 1) ? 4 : 2) : 0);
        at += (fl & 8) ? 2 : (fl & 0x40) ? 4 : (fl & 0x80) ? 8 : 0;
        if (at > n || (int)c >= o->nglyphs || !glyph_ok(o, (int)c, depth + 1)) return 0;
        verts += o->verts[c];
        if (verts > GLYPH_VERTS_MAX) return 0;
        if (!(fl & 0x20)) break;
    }
    o->verts[g] = verts;
    o->state[g] = 2;
    return 1;
}

/* A table's place, 0 and *off, *l if it is there (and inside the file) */
static int table(const uint8_t *f, int ntab, const char *tag, size_t *off, size_t *l)
{
    for (int i = 0; i < ntab; i++) {
        const uint8_t *e = f + 12 + 16 * i;
        if (memcmp(e, tag, 4)) continue;
        *off = be32(e + 8);
        *l = be32(e + 12);
        return 0;
    }
    return -1;
}

static int outlines_ok(const uint8_t *f, size_t len, int ntab)
{
    for (int i = 0; i < ntab; i++) {           /* every table inside the file (a copy cut short) */
        const uint8_t *e = f + 12 + 16 * i;
        size_t off = be32(e + 8), l = be32(e + 12);
        if (off > len || l > len - off) return 0;
    }
    size_t head, head_l, maxp, maxp_l, hhea, hhea_l, hmtx, hmtx_l, loca, loca_l, glyf, glyf_l;
    if (table(f, ntab, "glyf", &glyf, &glyf_l)) return 1;   /* (CFF outlines: stb reads them inside the table, LVGL patch 0006) */
    if (table(f, ntab, "head", &head, &head_l) || head_l < 54 || table(f, ntab, "maxp", &maxp, &maxp_l) || maxp_l < 6 ||
        table(f, ntab, "hhea", &hhea, &hhea_l) || hhea_l < 36 || table(f, ntab, "hmtx", &hmtx, &hmtx_l) ||
        table(f, ntab, "loca", &loca, &loca_l))
        return 0;
    int fmt = (int16_t)be16(f + head + 50), nglyphs = be16(f + maxp + 4), nlong = be16(f + hhea + 34);
    if ((fmt != 0 && fmt != 1) || nglyphs < 1 || nlong < 1 || nlong > nglyphs) return 0;
    if (loca_l < (size_t)(nglyphs + 1) * (fmt ? 4 : 2)) return 0;
    if (hmtx_l < 4 * (size_t)nlong + 2 * (size_t)(nglyphs - nlong)) return 0;
    outl_t o = {.f = f, .len = len, .glyf = glyf, .glyf_len = glyf_l, .loca = loca, .long_loca = fmt, .nglyphs = nglyphs};
    o.state = calloc((size_t)nglyphs, 1);
    o.verts = calloc((size_t)nglyphs, sizeof *o.verts);
    int ok = o.state && o.verts;
    for (int g = 0; ok && g < nglyphs; g++) ok = glyph_ok(&o, g, 0) && o.verts[g] <= GLYPH_VERTS_MAX;
    free(o.state);
    free(o.verts);
    return ok;
}

/* ---------- GPOS, as tiny_ttf's stb_truetype reads it for kerning ----------
 * (stbtt__GetGlyphGPOSInfoAdvance with LVGL patch 0001): the lookup list,
 * each pair-adjustment lookup's subtables, their coverage tables (whose
 * indices pick a pair set before stb compares them with the count), pair
 * sets and class definitions and records. Every byte it can read is checked
 * to be in the file; what it doesn't read (other lookup types, value formats
 * other than an x advance) isn't. */

/* the 2 bytes at `at` inside the file: 1, their value in *v */
static int u16_in(const uint8_t *f, size_t len, size_t at, unsigned *v)
{
    if (at > len || len - at < 2) return 0;
    *v = be16(f + at);
    return 1;
}

/* n bytes from `at` inside the file */
static int span_in(size_t len, size_t at, size_t n) { return at <= len && n <= len - at; }
/* ...n a product of two counts, which a 32-bit size_t (the H2's) can't hold */
static int span_in64(size_t len, size_t at, uint64_t n) { return at <= len && n <= (uint64_t)(len - at); }

/* A coverage table: inside the file, and (limit not -1) every index it gives
 * below limit */
static int gpos_coverage_ok(const uint8_t *f, size_t len, size_t cov, long limit)
{
    unsigned fmt, n;
    if (!u16_in(f, len, cov, &fmt)) return 0;
    if (fmt != 1 && fmt != 2) return 1;          /* (stb: -1, nothing read) */
    if (!u16_in(f, len, cov + 2, &n) || !span_in(len, cov + 4, (size_t)n * (fmt == 1 ? 2 : 6))) return 0;
    if (limit < 0) return 1;
    if (fmt == 1) return (long)n <= limit;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *r = f + cov + 4 + 6 * (size_t)i;
        unsigned lo = be16(r), hi = be16(r + 2), first = be16(r + 4);
        if (hi >= lo && (long)first + (long)(hi - lo) >= limit) return 0;
    }
    return 1;
}

static int gpos_classdef_ok(const uint8_t *f, size_t len, size_t cd)
{
    unsigned fmt, n;
    if (!u16_in(f, len, cd, &fmt)) return 0;
    if (fmt == 1) return u16_in(f, len, cd + 4, &n) && span_in(len, cd + 6, 2 * (size_t)n);
    if (fmt == 2) return u16_in(f, len, cd + 2, &n) && span_in(len, cd + 4, 6 * (size_t)n);
    return 1;
}

static int gpos_pairs_ok(const uint8_t *f, size_t len, size_t t)
{
    unsigned fmt, cov, vf1, vf2;
    if (!u16_in(f, len, t, &fmt) || !u16_in(f, len, t + 2, &cov)) return 0;
    if (fmt != 1 && fmt != 2) return gpos_coverage_ok(f, len, t + cov, -1);
    if (!u16_in(f, len, t + 4, &vf1) || !u16_in(f, len, t + 6, &vf2)) return 0;
    if (vf1 != 4 || vf2 != 0) return gpos_coverage_ok(f, len, t + cov, -1);
    if (fmt == 1) {
        unsigned sets;
        if (!u16_in(f, len, t + 8, &sets) || !span_in(len, t + 10, 2 * (size_t)sets)) return 0;
        if (!gpos_coverage_ok(f, len, t + cov, (long)sets)) return 0;
        for (unsigned k = 0; k < sets; k++) {
            size_t pv = t + be16(f + t + 10 + 2 * (size_t)k);
            unsigned n;
            if (!u16_in(f, len, pv, &n) || !span_in(len, pv + 2, 4 * (size_t)n)) return 0;
        }
        return 1;
    }
    unsigned cd1, cd2, c1, c2;
    if (!gpos_coverage_ok(f, len, t + cov, -1) || !u16_in(f, len, t + 8, &cd1) || !u16_in(f, len, t + 10, &cd2) ||
        !u16_in(f, len, t + 12, &c1) || !u16_in(f, len, t + 14, &c2))
        return 0;
    return gpos_classdef_ok(f, len, t + cd1) && gpos_classdef_ok(f, len, t + cd2) &&
           span_in64(len, t + 16, 2 * (uint64_t)c1 * c2);   /* (65535 x 32769 wrapped to 64 KB on the H2) */
}

static int gpos_ok(const uint8_t *f, size_t len, int ntab)
{
    size_t g, gl;
    unsigned major, minor, list_off, nlook;
    if (table(f, ntab, "GPOS", &g, &gl)) return 1;
    if (!u16_in(f, len, g, &major) || !u16_in(f, len, g + 2, &minor)) return 0;
    if (major != 1 || minor != 0) return 1;      /* (stb reads no further) */
    if (!u16_in(f, len, g + 8, &list_off)) return 0;
    size_t list = g + list_off;
    if (!u16_in(f, len, list, &nlook)) return 0;
    for (unsigned i = 0; i < nlook; i++) {
        unsigned off, type, nsub;
        if (!u16_in(f, len, list + 2 + 2 * (size_t)i, &off)) return 0;
        size_t lk = list + off;
        if (!u16_in(f, len, lk, &type) || !u16_in(f, len, lk + 4, &nsub)) return 0;
        if (type != 2) continue;
        for (unsigned k = 0; k < nsub; k++) {
            unsigned so;
            if (!u16_in(f, len, lk + 6 + 2 * (size_t)k, &so) || !gpos_pairs_ok(f, len, lk + so)) return 0;
        }
    }
    return 1;
}

/* ---------- what stb_truetype reads of any font (TrueType or CFF outlines) ----------
 * The fixed fields it reads of head, hhea and maxp; the old kerning table;
 * and the cmap as it picks and reads one: the last encoding record for
 * Unicode ((3,1), (3,10) or any (0,x)), whatever subtable it points to, read
 * with the counts and search fields that subtable gives (format 4's binary
 * search too), and a glyph number from it, however large, used to read its
 * width from hmtx with no limit. So: the subtable's lookups inside the file
 * (formats 0, 4, 6, 12 and 13; of another stb reads only its format, and
 * finds nothing), and the width of the largest glyph number it can give
 * inside the file. */

#define CMAP_LOOKS_MAX (1u << 20)   /* (a format 4's array entries looked at: a real font's are at most 65,536) */

/* Format 4 as stbtt_FindGlyphIndex searches it: 0, or -1; the largest glyph in *gmax */
static int stb_fmt4(const uint8_t *f, size_t len, uint32_t im, uint32_t *gmax)
{
    if (!span_in(len, im, 14)) return -1;
    uint32_t seg = be16(f + im + 6) >> 1, sr = be16(f + im + 8) >> 1, es = be16(f + im + 10), rs = be16(f + im + 12) >> 1;
    uint32_t endc = im + 14;
    /* the search's reach: rangeShift's jump, then searchRange halved at each of entrySelector's steps */
    uint32_t reach = rs;
    for (uint32_t e = 0, h = sr; e < es && h; e++) reach += (h >>= 1);
    if (!span_in(len, (size_t)endc - 2, 2 * (size_t)reach + 4)) return -1;
    uint32_t items = reach > 0xFFFF ? 0xFFFF : reach;   /* (stb takes the segment's number as 16 bits) */
    if (!span_in(len, endc, 6 * (size_t)seg + 2 + 2 * (size_t)items + 2)) return -1;
    uint32_t looks = 0;
    for (uint32_t i = 0; i <= items; i++) {
        uint32_t last = be16(f + endc + 2 * i), start = be16(f + endc + seg * 2 + 2 + 2 * i);
        uint32_t off = be16(f + endc + seg * 6 + 2 + 2 * i), delta = be16(f + endc + seg * 4 + 2 + 2 * i);
        if (last < start) continue;                 /* (no code point gets past stb's test) */
        if (!off) {
            uint32_t lo = (start + delta) & 0xFFFF, top = lo + (last - start);
            if ((top > 0xFFFF ? 0xFFFF : top) > *gmax) *gmax = top > 0xFFFF ? 0xFFFF : top;
            continue;
        }
        uint32_t at = endc + seg * 6 + 2 + 2 * i + off;
        if (!span_in(len, at, 2 * (size_t)(last - start) + 2)) return -1;
        looks += last - start + 1;
        if (looks > CMAP_LOOKS_MAX) return -1;
        for (uint32_t k = 0; k <= last - start; k++) {
            uint32_t g = be16(f + at + 2 * k);
            if (g > *gmax) *gmax = g;
        }
    }
    return 0;
}

static int stb_cmap_ok(const uint8_t *f, size_t len, size_t cmap, size_t hhea, size_t hmtx)
{
    unsigned n, fmt;
    if (!u16_in(f, len, cmap + 2, &n) || !span_in(len, cmap + 4, 8 * (size_t)n)) return 0;
    uint32_t im = 0;
    for (unsigned i = 0; i < n; i++) {
        const uint8_t *e = f + cmap + 4 + 8 * (size_t)i;
        unsigned plat = be16(e), enc = be16(e + 2);
        if ((plat == 3 && (enc == 1 || enc == 10)) || plat == 0) im = (uint32_t)cmap + be32(e + 4);
    }
    if (!im) return 1;                               /* (stb refuses the font itself: nothing read) */
    if (!u16_in(f, len, im, &fmt)) return 0;
    uint32_t gmax = 0;
    if (fmt == 0) {
        unsigned bytes;
        if (!u16_in(f, len, im + 2, &bytes)) return 0;
        if (bytes > 6) {
            if (!span_in(len, (size_t)im + 6, bytes - 6)) return 0;
            for (unsigned k = 0; k < bytes - 6; k++) if (f[im + 6 + k] > gmax) gmax = f[im + 6 + k];
        }
    } else if (fmt == 6) {
        unsigned count;
        if (!u16_in(f, len, im + 8, &count) || !span_in(len, (size_t)im + 10, 2 * (size_t)count)) return 0;
        for (unsigned k = 0; k < count; k++) if (be16(f + im + 10 + 2 * k) > gmax) gmax = be16(f + im + 10 + 2 * k);
    } else if (fmt == 4) {
        if (stb_fmt4(f, len, im, &gmax)) return 0;
    } else if (fmt == 12 || fmt == 13) {
        if (!span_in(len, im, 16)) return 0;
        uint32_t groups = be32(f + im + 12);
        if (!span_in(len, (size_t)im + 16, 12 * (uint64_t)groups > SIZE_MAX ? SIZE_MAX : (size_t)(12 * (uint64_t)groups))) return 0;
        uint64_t top = 0;
        for (uint32_t k = 0; k < groups; k++) {
            const uint8_t *g = f + im + 16 + 12 * (size_t)k;
            uint32_t lo = be32(g), hi = be32(g + 4), first = be32(g + 8);
            if (hi < lo) continue;
            uint64_t t = fmt == 12 ? (uint64_t)first + (hi - lo) : first;
            if (t > top) top = t;
        }
        gmax = top > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)top;
    }
    /* stbtt_GetGlyphHMetrics: a glyph past the long metrics takes the last
     * one's width and its own side bearing from the array after them */
    uint32_t nlong = be16(f + hhea + 34);
    if (!nlong) return 0;
    uint64_t end = gmax < nlong ? (uint64_t)hmtx + 4 * (uint64_t)gmax + 4
                                : (uint64_t)hmtx + 4 * (uint64_t)nlong + 2 * ((uint64_t)gmax - nlong) + 2;
    if (end < (uint64_t)hmtx + 4 * (uint64_t)nlong) end = (uint64_t)hmtx + 4 * (uint64_t)nlong;
    return end <= len;
}

static int stb_tables_ok(const uint8_t *f, size_t len, int ntab)
{
    size_t cmap, cmap_l, head, head_l, hhea, hhea_l, hmtx, hmtx_l, maxp, maxp_l, kern, kern_l;
    if (table(f, ntab, "cmap", &cmap, &cmap_l) || table(f, ntab, "head", &head, &head_l) ||
        table(f, ntab, "hhea", &hhea, &hhea_l) || table(f, ntab, "hmtx", &hmtx, &hmtx_l))
        return 1;                                    /* (stb refuses the font: nothing more read) */
    if (head_l < 54 || hhea_l < 36) return 0;
    unsigned upem = be16(f + head + 18);                 /* (stb's scale is the size over it: 0 is infinite) */
    if (upem < 16 || upem > 16384) return 0;             /* (the spec's range) */
    if (!table(f, ntab, "maxp", &maxp, &maxp_l) && maxp_l < 6) return 0;
    if (!table(f, ntab, "kern", &kern, &kern_l) && kern) {   /* (stb reads one anywhere but at 0) */
        if (kern_l < 4) return 0;                    /* (stb reads its count whatever its length) */
        if (be16(f + kern + 2) >= 1) {
            if (kern_l < 18) return 0;
            if (be16(f + kern + 8) == 1 && kern_l < 18 + 6 * (size_t)be16(f + kern + 10)) return 0;
        }
    }
    return stb_cmap_ok(f, len, cmap, hhea, hmtx);
}

font_cov_t *font_cov_new(const void *ttf, size_t len)
{
    const uint8_t *f = ttf;
    if (len < 12) return NULL;
    /* one font, as stb_truetype knows one by its first 4 bytes: anything else (a
       collection too) it reads from offset -1, or from another font's tables */
    if (memcmp(f, "\0\1\0\0", 4) && memcmp(f, "true", 4) && memcmp(f, "OTTO", 4) && memcmp(f, "1\0\0\0", 4) &&
        memcmp(f, "typ1", 4))
        return NULL;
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
    if (!outlines_ok(f, len, ntab) || !stb_tables_ok(f, len, ntab) || !gpos_ok(f, len, ntab)) return NULL;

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
