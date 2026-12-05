/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A theme's own files (app/ui/assets.c): what a made-up theme on the card may cost at start-up. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

#include "ui/assets.h"
#include "ui/fonts.h"
#include "test_util.h"

static char g_dir[PATH_MAX];      /* the card's themes folder */

static void put32(unsigned char *p, uint32_t v) { p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16); p[2] = (unsigned char)(v >> 8); p[3] = (unsigned char)v; }

static void chunk(FILE *f, const char *type, const unsigned char *data, size_t n)
{
    unsigned char b[4];
    put32(b, (uint32_t)n);
    fwrite(b, 1, 4, f);
    fwrite(type, 1, 4, f);
    if (n) fwrite(data, 1, n, f);
    uLong crc = crc32(crc32(0, (const Bytef *)type, 4), data, (uInt)n);
    put32(b, (uint32_t)crc);
    fwrite(b, 1, 4, f);
}

/* An RGBA PNG of w x h in the folder `theme` of the themes folder: every pixel
 * transparent black (pixels 1), or pixel data cut short (pixels 0: a decoder
 * fails on it, the header alone reads fine), or far more data than its size
 * needs (pixels 2: 64 MB of zeros, packed in a small file); `pad` bytes of
 * text before them. */
static void write_png(const char *theme, const char *name, uint32_t w, uint32_t h, int pixels, size_t pad)
{
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/%s/%s", g_dir, theme, name);
    FILE *f = fopen(path, "wb");
    if (!f) { CHECKF(0, "cannot write %s", path); return; }
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    unsigned char ihdr[13] = {0};
    put32(ihdr, w);
    put32(ihdr + 4, h);
    ihdr[8] = 8;    /* bits */
    ihdr[9] = 6;    /* RGBA */
    chunk(f, "IHDR", ihdr, sizeof ihdr);
    if (pad) {
        unsigned char *text = calloc(1, pad);
        memcpy(text, "Comment", 8);
        chunk(f, "tEXt", text, pad);
        free(text);
    }
    /* the rows (a filter byte and the pixels, all zero), deflated a little at a
     * time: the test keeps no buffer the size of the picture itself */
    size_t cap = 256 * 1024, n = 0;
    unsigned char *z = malloc(cap);
    static const unsigned char zeros[4096];
    z_stream s;
    memset(&s, 0, sizeof s);
    deflateInit(&s, Z_BEST_COMPRESSION);
    s.next_out = z;
    s.avail_out = (uInt)cap;
    unsigned long long left = pixels == 2 ? 64ull << 20 : pixels ? (unsigned long long)h * (1 + 4ull * w) : 8;
    while (left) {
        size_t now = left < sizeof zeros ? (size_t)left : sizeof zeros;
        s.next_in = (Bytef *)zeros;
        s.avail_in = (uInt)now;
        deflate(&s, Z_NO_FLUSH);
        left -= now;
    }
    int r = deflate(&s, Z_FINISH);
    n = cap - s.avail_out;
    deflateEnd(&s);
    CHECKF(r == Z_STREAM_END, "the picture's data fits the test's buffer");
    chunk(f, "IDAT", z, n);
    chunk(f, "IEND", NULL, 0);
    free(z);
    fclose(f);
}

/* A theme in its own folder; `extra` is appended to its theme.ini. */
static void write_theme(const char *theme, const char *extra)
{
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/%s", g_dir, theme);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/%s/theme.ini", g_dir, theme);
    FILE *f = fopen(path, "w");
    if (!f) { CHECKF(0, "cannot write %s", path); return; }
    fprintf(f, "[theme]\nname = %s\n[color]\nbg = #000000\nsurface = #101010\ntext = #FFFFFF\n"
               "text_muted = #CCCCCC\nselect_bg = #FFFFFF\nselect_fg = #000000\nsignal = #FFFFFF\n%s",
            theme, extra);
    fclose(f);
}

/* A text file in a theme's folder (a layout) */
static void write_file(const char *theme, const char *name, const char *text)
{
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/%s/%s", g_dir, theme, name);
    FILE *f = fopen(path, "w");
    if (!f) { CHECKF(0, "cannot write %s", path); return; }
    fputs(text, f);
    fclose(f);
}

/* A file in a theme's folder made `size` bytes long (zeros after what it had: after a PNG's end, nothing it reads) */
static void grow_file(const char *theme, const char *name, long size)
{
    char path[PATH_MAX + 128];
    snprintf(path, sizeof path, "%s/%s/%s", g_dir, theme, name);
    CHECKF(truncate(path, size) == 0, "making %s %ld bytes", path, size);
}

/* How many of Fathom's own themes the list has (they come first) */
static int fathoms(const theme_t *t, int n)
{
    int k = 0;
    while (k < n && t[k].builtin) k++;
    return k;
}

static const theme_t *find(const theme_t *t, int n, const char *name)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(t[i].name, name)) return &t[i];
    return NULL;
}

/* A copy of one of our fonts in a theme's folder, made `size` bytes long (0: as it is) */
static void copy_font(const char *theme, const char *name, const char *ours, long size)
{
    char from[PATH_MAX], to[PATH_MAX + 128];
    static char buf[256 * 1024];
    snprintf(from, sizeof from, "%s/fonts/%s", FATHOM_ASSETS_DIR, ours);
    snprintf(to, sizeof to, "%s/%s/%s", g_dir, theme, name);
    FILE *in = fopen(from, "rb"), *out = fopen(to, "wb");
    size_t n = in ? fread(buf, 1, sizeof buf, in) : 0;
    CHECKF(in && out && n > 0 && n < sizeof buf && fwrite(buf, 1, n, out) == n, "copying %s", ours);
    if (in) fclose(in);
    if (out) {
        fflush(out);
        if (size) CHECKF(ftruncate(fileno(out), size) == 0, "making %s %ld bytes", name, size);
        fclose(out);
    }
}

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }

/* A font file that is only a cmap table, its one subtable (format 4) `sub`
 * bytes long at the file's very end: where that subtable starts. */
static unsigned char *bare_font(unsigned char *f, size_t sub)
{
    memset(f, 0, 40 + sub);
    put16(f + 4, 1);                                  /* one table */
    memcpy(f + 12, "cmap", 4);
    put32(f + 20, 28);                                /* at 28, */
    put32(f + 24, (uint32_t)(12 + sub));              /* this long */
    put16(f + 28 + 2, 1);                             /* one encoding: */
    put16(f + 28 + 4, 3), put16(f + 28 + 6, 1);       /* Windows, Unicode BMP, */
    put32(f + 28 + 8, 12);                            /* its subtable right after */
    put16(f + 40, 4);
    put16(f + 42, (unsigned)sub);
    return f + 40;
}

/* ---- a font's table of characters, made to take memory and time ---- */
static void test_cmap(void)
{
    /* 500 segments that each say "0 to 65,534" and share one list of glyphs,
     * every other one missing: 15,000 ranges a segment, 7.7 million in all
     * (61 MB), from a table of 64 KB. Segments come in order: the first counts. */
    enum { N = 500, L = 65534, G = 16 + 8 * N };
    static unsigned char file[40 + L];
    unsigned char *t = bare_font(file, L);
    put16(t + 6, 2 * N);
    for (int i = 0; i < N; i++) {
        put16(t + 14 + 2 * i, 0xFFFE);                /* end; start and delta stay 0 */
        put16(t + 16 + 6 * N + 2 * i, (unsigned)(2 * N - 2 * i));   /* to the glyphs after the segments */
    }
    for (int cp = 0; G + 2 * cp + 1 < L; cp += 2) put16(t + G + 2 * cp, 1);
    long before = t_peak_kb();
    font_cov_t *c = font_cov_new(file, sizeof file);
    long grew = t_peak_kb() - before;
    CHECKF(grew < 8 * 1024, "a 64 KB table of characters took %ld KB", grew);
    CHECKF(c && font_cov_has(c, 0) && !font_cov_has(c, 1) && font_cov_has(c, 2) && !font_cov_has(c, 0xFFF0),
          "and reads as its first segment says");
    font_cov_free(c);

    /* An odd count of segment bytes (3): the second "segment" took a byte from
     * past the table's end, here the first byte after the font itself. What
     * the font covers can't depend on that byte. */
    static unsigned char odd[40 + 28 + 1];
    int differ = 0, loaded = 0;
    for (int cp = -1; cp < 0x200; cp++) {
        int has[2] = {0, 0};
        for (int k = 0; k < 2; k++) {
            t = bare_font(odd, 28);
            put16(t + 6, 3);
            put16(t + 14, 0x41), put16(t + 19, 0x41), put16(t + 22, 1);   /* (as a count of 3 lays it out) "A" alone, */
            put16(t + 16, 0x100), t[21] = 0x01;                           /* then U+0100, its glyph by the byte outside */
            odd[40 + 28] = k ? 0xFF : 0x00;
            c = font_cov_new(odd, 40 + 28);
            if (c) loaded++;
            has[k] = c && cp >= 0 ? font_cov_has(c, (uint32_t)cp) : 0;
            font_cov_free(c);
        }
        if (has[0] != has[1]) differ++;
    }
    CHECKF(loaded && !differ, "a byte outside the font changes what it covers (%d code points)", differ);

    /* A subtable said to start nearly 4 GB into the table: not there. (Where
     * size_t is 32 bits, as on the H2, "offset + 2" wrapped to 0 and the two
     * bytes before the table were read as its format; a 64-bit computer never
     * saw that, so here this only shows such a font is refused.) */
    t = bare_font(odd, 28);
    put32(odd + 28 + 8, 0xFFFFFFFEu);
    CHECKF(font_cov_new(odd, 40 + 28) == NULL, "a subtable 4 GB away");
    put32(odd + 28 + 8, 0xFFFFFFFFu);
    CHECKF(font_cov_new(odd, 40 + 28) == NULL, "a subtable 4 GB away");
}
static theme_t g_themes[UI_MAX_THEMES];

int main(void)
{
    char tmpl[PATH_MAX];
    t_mkdtemp(tmpl, sizeof tmpl, "fathom-assets");
    snprintf(g_dir, sizeof g_dir, "%s", tmpl);

    /* ---- a theme's icons: only a picture of an icon's size is ever decoded ---- */
    write_theme("Good", "[icons]\nplay = play.png\n");
    write_png("Good", "play.png", 16, 16, 1, 0);
    write_theme("Huge", "[icons]\nplay = play.png\n");
    write_png("Huge", "play.png", 2048, 2048, 1, 0);        /* 17 MB of pixels in a 17 KB file */
    write_theme("Cut", "[icons]\nplay = play.png\n");
    write_png("Cut", "play.png", 2048, 2048, 0, 0);         /* its header says so; its pixels don't decode */
    write_theme("Fat", "[icons]\nplay = play.png\n");
    write_png("Fat", "play.png", 16, 16, 1, 70 * 1024);     /* an icon's size, in a file no icon needs */
    /* 64 KB is the most (its picture, then nothing after its end); one byte more is refused */
    write_theme("Edge", "[icons]\nplay = play.png\n");
    write_png("Edge", "play.png", 16, 16, 1, 0);
    grow_file("Edge", "play.png", 64 * 1024);
    write_theme("Over", "[icons]\nplay = play.png\n");
    write_png("Over", "play.png", 16, 16, 1, 0);
    grow_file("Over", "play.png", 64 * 1024 + 1);
    /* not a PNG (stb reads a JPEG, and the player drew one), nor a folder, nor empty; "\" between folders */
    write_theme("Jpeg", "[icons]\nplay = play.jpg\n");
    write_file("Jpeg", "play.jpg", "\xFF\xD8\xFF\xE0 not really a JPEG");
    write_theme("IconDir", "[icons]\nplay = play.png\n");
    {
        char path[PATH_MAX + 128];
        snprintf(path, sizeof path, "%s/IconDir/play.png", g_dir);
        mkdir(path, 0755);
    }
    write_theme("IconEmpty", "[icons]\nplay = play.png\n");
    write_file("IconEmpty", "play.png", "");
    write_theme("Backslash", "[icons]\nplay = icons\\play.png\n");

    long before = t_peak_kb();
    int n = ui_load_themes(FATHOM_ASSETS_DIR, g_dir, g_themes, UI_MAX_THEMES);
    long grew = t_peak_kb() - before;
    /* (and a ninth, Side A, in Fathom's own code: not in its public copy) */
    struct stat side_a;
    int fathom_n = 8 + !stat(FATHOM_ASSETS_DIR "/themes/Side A", &side_a);
    CHECKF(fathoms(g_themes, n) == fathom_n, "Fathom's own themes: the four files, Hifi system, Nocturne, Shell and Side B: %d", fathoms(g_themes, n));
    CHECKF(n == fathoms(g_themes, n) + 10, "the built-in themes and the ten made here: %d", n);
    CHECKF(grew < 4 * 1024, "reading the themes took %ld KB (a 2048 x 2048 icon decoded is over 30 MB)", grew);

    const theme_t *t = find(g_themes, n, "Good");
    CHECKF(t && t->status == THEME_OK, "a 16 x 16 icon is fine: %s", t ? t->note : "(no theme)");
    CHECKF(t && ui_theme_icon(t, THEME_ICON_PLAY), "and is drawn");
    t = find(g_themes, n, "Huge");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "2048x2048"), "a huge icon is named with its size: %s", t ? t->note : "");
    CHECKF(t && !ui_theme_icon(t, THEME_ICON_PLAY), "and not used");
    t = find(g_themes, n, "Cut");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "2048x2048"),
          "the size comes from the header (the pixels are never decoded): %s", t ? t->note : "");
    t = find(g_themes, n, "Fat");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "play.png is 71 KB, over 64 KB"), "an icon file over 64 KB is not read: %s", t ? t->note : "");
    CHECKF(t_peak_kb() - before < 4 * 1024, "nor does asking for the icons take memory");
    t = find(g_themes, n, "Edge");
    CHECKF(t && t->status == THEME_OK && ui_theme_icon(t, THEME_ICON_PLAY), "an icon file of 64 KB is used: %s", t ? t->note : "");
    t = find(g_themes, n, "Over");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "play.png is 65 KB, over 64 KB"), "one byte more is not (KB rounded up): %s", t ? t->note : "");
    t = find(g_themes, n, "Jpeg");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "icon play.jpg isn't a PNG"), "an icon that isn't a PNG: %s", t ? t->note : "");
    CHECKF(t && !ui_theme_icon(t, THEME_ICON_PLAY), "and not drawn");
    t = find(g_themes, n, "IconDir");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "icon play.png not found"), "a folder named as an icon: %s", t ? t->note : "");
    t = find(g_themes, n, "IconEmpty");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "icon play.png is empty"), "an empty icon: %s", t ? t->note : "");
    t = find(g_themes, n, "Backslash");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "[icons] play = icons\\play.png: use / between folders"),
           "a \"\\\" between folders: %s", t ? t->note : "");

    test_cmap();

    /* ---- a theme's own font: 2 MB at most (read whole at every start, kept once shown) ---- */
    char fdir[PATH_MAX + 16];
    snprintf(fdir, sizeof fdir, "%s/fonts-test", tmpl);
    mkdir(fdir, 0755);
    snprintf(g_dir, sizeof g_dir, "%s", fdir);
    write_theme("BigFont", "[font]\nfile = big.ttf\n");
    copy_font("BigFont", "big.ttf", "AtkinsonHyperlegibleNext-Regular.ttf", 12L * 1024 * 1024);
    /* [font] extra checked as the others (a text with face = extra drew in the main font, without a
     * word); a file that is empty, or no font */
    write_theme("NoExtra", "[font]\nextra = fonts/Nope.ttf\n");
    write_theme("EmptyFont", "[font]\nfile = empty.ttf\n");
    write_file("EmptyFont", "empty.ttf", "");
    write_theme("NotFont", "[font]\nfile = text.ttf\n");
    write_file("NotFont", "text.ttf", "Just some text, saved with a font's name.\n");
    /* (themes with two font files each, three with one) */
    static const char *const own[] = {"Own1", "Own2", "Own3", "Own4", "Own5", "Own6", "Own7", "Own8", "Own9", "Solo1",
                                      "Own10", "Solo2", "Solo3"};
    enum { N_OWN = sizeof own / sizeof own[0] };
    for (int i = 0; i < N_OWN; i++) {
        int two = own[i][0] == 'O';
        write_theme(own[i], two ? "[font]\nfile = text.ttf\nfile_title = title.ttf\n" : "[font]\nfile = text.ttf\n");
        copy_font(own[i], "text.ttf", "AtkinsonHyperlegibleNext-Regular.ttf", 0);
        if (two) copy_font(own[i], "title.ttf", "AtkinsonHyperlegibleNext-Medium.ttf", 0);
    }
    before = t_peak_kb();
    n = ui_load_themes(FATHOM_ASSETS_DIR, g_dir, g_themes, UI_MAX_THEMES);
    grew = t_peak_kb() - before;
    CHECKF(n == fathoms(g_themes, n) + 4 + N_OWN, "the built-in themes and those with fonts: %d", n);
    CHECKF(grew < 4 * 1024, "checking the themes' fonts took %ld KB (one is a 12 MB file)", grew);
    t = find(g_themes, n, "BigFont");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "big.ttf is 12288 KB, over 2 MB"), "a font file over 2 MB is not read: %s", t ? t->note : "");
    t = find(g_themes, n, "NoExtra");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "font file fonts/Nope.ttf not found"), "[font] extra not there: %s", t ? t->note : "");
    t = find(g_themes, n, "EmptyFont");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "font file empty.ttf is empty"), "an empty font file: %s", t ? t->note : "");
    t = find(g_themes, n, "NotFont");
    CHECKF(t && t->status == THEME_ERROR && strstr(t->note, "font file text.ttf isn't a font"), "a font file that isn't one: %s", t ? t->note : "");
    /* accented letters: a font that lacks what the default font lacks too, and nothing more
     * (VT323: only the long s, which the default font lacks), no warning; one with no letters
     * at all (the icons' font), a warning naming the first few */
    write_theme("Terminal", "[font]\nfile = term.ttf\n");
    copy_font("Terminal", "term.ttf", "VT323-Regular.ttf", 0);
    write_theme("NoLetters", "[font]\nfile = icons.ttf\n");
    copy_font("NoLetters", "icons.ttf", "TablerIcons-Home.ttf", 0);
    {
        static theme_t ft[UI_MAX_THEMES];
        int nf = ui_load_themes(FATHOM_ASSETS_DIR, fdir, ft, UI_MAX_THEMES);
        const theme_t *vt = find(ft, nf, "Terminal"), *no = find(ft, nf, "NoLetters");
        CHECKF(vt && !strstr(vt->note, "accented"), "a font with the default font's accented letters: %s", vt ? vt->note : "(not found)");
        CHECKF(no && no->status == THEME_WARN && strstr(no->note, "icons.ttf lacks") && strstr(no->note, "(\xC3\x80 \xC3\x81 ") &&
               strstr(no->note, "they show in another font"), "a font with no accented letters: %s", no ? no->note : "(not found)");
    }
    t = find(g_themes, n, "Own1");
    CHECKF(t && t->status == THEME_OK, "a font of ordinary size is fine: %s", t ? t->note : "");

    /* ---- the font files kept: twenty-four. One more is refused (it was read again for
     * each size of the set, and every copy kept), and a set that has no room for
     * both its files takes none: the place left is still there for a set of one.
     * A file the same as one kept shares its bytes (these are all copies of Atkinson's) ---- */
    lv_init();
    /* (ours are four: Atkinson's two, Noto, the icons) */
    static const int loads[N_OWN] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 1, 0};   /* 6 ... 22, 23, (25), 24, (25) files */
    before = t_peak_kb();
    for (int i = 0; i < N_OWN; i++) {
        t = find(g_themes, n, own[i]);
        const ui_fonts_t *f = t ? ui_theme_fonts(t) : NULL;
        if (loads[i]) CHECKF(f && f->body && f->title, "%s: its fonts load", own[i]);
        else CHECKF(!f, "%s: no room for its font files, so the built-in fonts are used", own[i]);
    }
    /* (20 copies of 48 KB kept would be 960 KB; their fonts' own caches are a few KB each) */
    CHECKF(t_peak_kb() - before < 700, "the same font in eleven themes took %ld KB", t_peak_kb() - before);
    t = find(g_themes, n, "Own1");
    CHECKF(t && ui_theme_fonts(t), "and those loaded stay");

    /* ---- a theme's layouts: one that can't be used leaves its screen to Fathom's own,
     * and the theme list says why; its pictures are never larger than the screen
     * and never more than the budget ---- */
#define LAY "[layout]\nformat = 1\n"
    char ldir[PATH_MAX + 16];
    snprintf(ldir, sizeof ldir, "%s/layouts-test", tmpl);
    mkdir(ldir, 0755);
    snprintf(g_dir, sizeof g_dir, "%s", ldir);
    write_theme("Laid", "");
    write_file("Laid", "nowplaying.layout", LAY "[image a]\nx = 0\ny = 0\nfile = a.png\n[text t]\nx = 1\ny = 40\ntext = {title}\nfont = 40\n");
    write_png("Laid", "a.png", 32, 32, 1, 0);
    write_theme("Typo", "");
    write_file("Typo", "nowplaying.layout", LAY "[text t]\nx = 1\ny = 1\ntext = {titel}\n");
    write_theme("NoPic", "");
    write_file("NoPic", "nowplaying.layout", LAY "[image a]\nx = 0\ny = 0\nfile = gone.png\n");
    write_theme("BigPic", "");
    write_file("BigPic", "nowplaying.layout", LAY "[image a]\nx = 0\ny = 0\nfile = a.png\n");
    write_png("BigPic", "a.png", 2048, 2048, 1, 0);
    write_theme("Bomb", "");
    write_file("Bomb", "nowplaying.layout", LAY "[image a]\nx = 0\ny = 0\nfile = a.png\n");
    write_png("Bomb", "a.png", 320, 240, 2, 0);             /* the screen's size, and 64 MB of data packed in it */
    write_theme("Heavy", "");
    write_file("Heavy", "nowplaying.layout", LAY "[image a]\nx = 0\ny = 0\nfile = a.png\n[image b]\nx = 0\ny = 0\nfile = b.png\n"
                                                 "[image c]\nx = 0\ny = 0\nfile = c.png\n");
    write_png("Heavy", "a.png", 320, 240, 1, 0);            /* 225 KB each, with transparency (3 bytes a pixel): three are over 600 KB */
    write_png("Heavy", "b.png", 320, 240, 1, 0);
    write_png("Heavy", "c.png", 320, 240, 1, 0);
    write_theme("Faint", "");
    write_file("Faint", "nowplaying.layout", LAY "[text t]\nx = 1\ny = 1\ntext = {title}\ncolor = surface\n");
    write_theme("LayDir", "");                              /* a folder named as a layout: refused, as the checkers say */
    {
        char path[PATH_MAX + 128];
        snprintf(path, sizeof path, "%s/LayDir/nowplaying.layout", g_dir);
        mkdir(path, 0755);
    }
    {   /* a theme that is one file, with a layout beside it in the themes folder: not its own */
        char path[PATH_MAX + 64];
        snprintf(path, sizeof path, "%s/Flat.theme", g_dir);
        FILE *f = fopen(path, "w");
        if (f) {
            fputs("[theme]\nname = Flat\n[color]\nbg = #000000\nsurface = #101010\ntext = #FFFFFF\ntext_muted = #CCCCCC\n"
                  "select_bg = #FFFFFF\nselect_fg = #000000\nsignal = #FFFFFF\n", f);
            fclose(f);
        }
        snprintf(path, sizeof path, "%s/nowplaying.layout", g_dir);
        f = fopen(path, "w");
        if (f) { fputs("nonsense\n", f); fclose(f); }
    }
    before = t_peak_kb();
    n = ui_load_themes(FATHOM_ASSETS_DIR, g_dir, g_themes, UI_MAX_THEMES);
    CHECKF(n == fathoms(g_themes, n) + 9, "the built-in themes and those with layouts: %d", n);
    CHECKF(t_peak_kb() - before < 4 * 1024, "checking the themes' layouts took %ld KB", t_peak_kb() - before);
    static layout_t lay;
    t = find(g_themes, n, "Laid");
    CHECKF(t && t->status == THEME_OK && theme_folder(t), "a layout with its picture is fine: %s", t ? t->note : "(no theme)");
    CHECK(t && layout_load_theme(theme_folder(t), LAYOUT_NOWPLAYING, t, &lay) == 0 && lay.n == 2);
    const theme_t *laid = t;
    t = find(g_themes, n, "Typo");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "nowplaying.layout: line 6: {titel} is not a call"),
           "a layout with a mistake: the theme loads, and says where: %s", t ? t->note : "");
    CHECK(t && layout_load_theme(theme_folder(t), LAYOUT_NOWPLAYING, t, &lay) == -1);
    t = find(g_themes, n, "NoPic");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "picture gone.png can't be read"), "a picture that isn't there: %s", t ? t->note : "");
    t = find(g_themes, n, "BigPic");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "a.png is 2048 x 2048, larger than the screen"), "a picture larger than the screen: %s", t ? t->note : "");
    CHECK(t && !ui_theme_picture(t, "a.png"));               /* ...and never decoded, asked for all the same */
    t = find(g_themes, n, "Heavy");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "pictures take 675 KB of memory, over 600 KB"), "pictures over the budget: %s", t ? t->note : "");
    CHECK(t && layout_load_theme(theme_folder(t), LAYOUT_NOWPLAYING, t, &lay) == -1);
    const theme_t *heavy = t;
    t = find(g_themes, n, "Faint");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "[text t] text on what is behind it"), "a faint text is warned of: %s", t ? t->note : "");
    CHECK(t && layout_load_theme(theme_folder(t), LAYOUT_NOWPLAYING, t, &lay) == 0);   /* (and used all the same) */
    t = find(g_themes, n, "LayDir");
    CHECKF(t && t->status == THEME_WARN && strstr(t->note, "nowplaying.layout: can't be read: it isn't a file"),
           "a folder named nowplaying.layout: %s", t ? t->note : "");
    t = find(g_themes, n, "Flat");
    CHECKF(t && t->status == THEME_OK && !theme_folder(t), "a one-file theme has no layouts: %s", t ? t->note : "");
    CHECK(layout_load_theme(NULL, LAYOUT_NOWPLAYING, &g_themes[0], &lay) == -1);       /* nor has a built-in one */

    /* the pictures: read once, kept while their theme is the one asked for */
    const lv_image_dsc_t *pic = laid ? ui_theme_picture(laid, "a.png") : NULL;
    CHECK(pic && pic->header.w == 32 && pic->header.h == 32 && pic->header.cf == LV_COLOR_FORMAT_RGB565A8);   /* (with transparency) */
    CHECK(laid && ui_theme_picture(laid, "a.png") == pic);
    CHECK(laid && !ui_theme_picture(laid, "gone.png") && !ui_theme_picture(laid, "../Heavy/a.png"));
    CHECK(!ui_theme_picture(&g_themes[0], "a.png"));         /* a built-in theme has none */
    {   /* dithered for the panel's 16 bits: a colour it shows exactly stays so; one between two of
         * its steps comes out as both, in the right share (a gradient doesn't fall into bands) */
        uint8_t px[4 * 4 * 4];
        for (int i = 0; i < 16; i++) { px[4 * i] = 40; px[4 * i + 1] = 44; px[4 * i + 2] = 248; px[4 * i + 3] = 255; }
        ui_dither_565(px, 4, 4, NULL, 0);
        int same = 1;
        for (int i = 0; i < 16; i++) same &= px[4 * i] >> 3 == 5 && px[4 * i + 1] >> 2 == 11 && px[4 * i + 2] >> 3 == 31;
        CHECK(same);
        for (int i = 0; i < 16; i++) { px[4 * i] = 45; px[4 * i + 1] = 45; px[4 * i + 2] = 255; px[4 * i + 3] = 255; }
        ui_dither_565(px, 4, 4, NULL, 0);
        int r = 0, g = 0, top = 1;
        for (int i = 0; i < 16; i++) { r += (px[4 * i] >> 3) << 3; g += (px[4 * i + 1] >> 2) << 2; top &= px[4 * i + 2] >> 3 == 31; }
        CHECKF(r == 45 * 16 && g == 45 * 16, "red %d, green %d over 16 pixels", r, g);   /* (45 on average: 40 x 6 and 48 x 10; 44 x 12 and 48 x 4) */
        CHECK(top);                                                   /* (255 stays the brightest) */
        /* a theme's colour stays as it is, though between two steps: Fathom draws it undithered beside the
         * picture (a flat #C6C6C6 came out 3/4 of a step lighter: a seam where it met the theme's surface) */
        const uint32_t keep[] = {0x123456, 0xC6C6C6};
        for (int i = 0; i < 16; i++) { px[4 * i] = px[4 * i + 1] = px[4 * i + 2] = 0xC6; px[4 * i + 3] = 255; }
        ui_dither_565(px, 4, 4, keep, 2);
        int kept = 1;
        for (int i = 0; i < 16; i++) kept &= px[4 * i] == 0xC6 && px[4 * i + 1] == 0xC6 && px[4 * i + 2] == 0xC6;
        CHECK(kept);
        for (int i = 0; i < 16; i++) { px[4 * i] = px[4 * i + 1] = px[4 * i + 2] = 0xC6; px[4 * i + 3] = 255; }
        ui_dither_565(px, 4, 4, keep, 1);                             /* (not one of them: dithered as before) */
        int moved = 0;
        for (int i = 0; i < 16; i++) moved += px[4 * i] >> 3 != 0xC6 >> 3;
        CHECKF(moved == 12, "%d of 16 pixels a step up", moved);
    }
    /* a picture whose data unpacks to far more than its size: refused, without
     * the memory (stb's buffer doubled until it held 64 MB) */
    t = find(g_themes, n, "Bomb");
    before = t_peak_kb();
    CHECK(t && !ui_theme_picture(t, "a.png"));
    CHECKF(t_peak_kb() - before < 3 * 1024, "a picture packed with too much data took %ld KB", t_peak_kb() - before);
    /* over the budget, asked for one by one: the third is not read */
    before = t_peak_kb();
    CHECK(heavy && ui_theme_picture(heavy, "a.png") && ui_theme_picture(heavy, "b.png") && !ui_theme_picture(heavy, "c.png"));
    CHECKF(t_peak_kb() - before < 3 * 1024, "a theme's pictures took %ld KB", t_peak_kb() - before);
    {   /* one without transparency: the panel's 2 bytes a pixel (the test theme's background) */
        static theme_t tt[UI_MAX_THEMES];
        int nt = ui_load_themes(FATHOM_ASSETS_DIR, FATHOM_ASSETS_DIR "/../tests/data/themes", tt, UI_MAX_THEMES);
        const theme_t *lt = find(tt, nt, "Layout Test");
        CHECKF(lt && lt->status == THEME_OK, "the test theme: %s", lt ? lt->note : "(not found)");
        pic = lt ? ui_theme_picture(lt, "back.png") : NULL;
        CHECK(pic && pic->header.w == 320 && pic->header.h == 212 && pic->header.cf == LV_COLOR_FORMAT_RGB565);
        /* its first pixel, 30, 38, 48, dithered (+0 red, +2 green, +7 blue at that place in the pattern) */
        CHECK(pic && ((const uint16_t *)pic->data)[0] == ((30 >> 3) << 11 | (40 >> 2) << 5 | 55 >> 3));
        pic = lt ? ui_theme_picture(lt, "knob.png") : NULL;
        CHECK(pic && pic->header.w == 14 && pic->header.cf == LV_COLOR_FORMAT_RGB565A8);
        /* a layout's own text sizes: a font each, the same one next time, 64 at most */
        const lv_font_t *f34 = lt ? ui_theme_font_px(lt, 34, 0) : NULL;
        CHECK(f34 && lv_font_get_line_height(f34) >= 34 && lt && ui_theme_font_px(lt, 34, 0) == f34);
        int made = 1;
        for (int px = 50; px < 120; px++) made += lt && ui_theme_font_px(lt, px, 0) != NULL;
        CHECKF(made == 64, "%d sizes made", made);
        CHECK(lt && ui_theme_font_px(lt, 34, 0) == f34 && !ui_theme_font_px(lt, 7, 0) && !ui_theme_font_px(lt, 200, 0));
        /* another theme applied: this one's sizes and pictures are given back, and
         * that one's sizes can be made (they had run out of places) */
        const theme_t *other = NULL;                           /* one of the built-in files, in another family */
        for (int i = 0; i < nt && !other; i++)
            if (tt[i].own[0] && lt && strcmp(tt[i].font, lt->font)) other = &tt[i];
        CHECK(other != NULL);
        if (other) ui_theme_applied(other);
        made = 0;
        for (int px = 91; px < 121; px++) made += lt && ui_theme_font_px(lt, px, 0) != NULL;
        CHECKF(made == 30, "%d new sizes made after another theme", made);
        long kb = t_peak_kb();
        if (other) ui_theme_applied(other);
        pic = lt ? ui_theme_picture(lt, "back.png") : NULL;      /* (read again: it had gone) */
        CHECK(pic && pic->header.w == 320);
        CHECKF(t_peak_kb() - kb < 2 * 1024, "the pictures read again took %ld KB", t_peak_kb() - kb);

        /* two themes of one family (the same files) chosen one after the other, 20 times round, each asking for
         * 12 sizes of its own as its screens are made: once one is applied, the sizes it asked for are all that
         * are kept. (Only the files were looked at: Fathom's own themes share their families', and switching
         * between them kept every one's sizes, until there was no room and a theme's fell back to its roles'.
         * fathom-sim's ui-checks do the same with the UI itself.) */
        const theme_t *kin = NULL;
        for (int i = 0; i < nt && !kin; i++)
            if (tt[i].own[0] && lt && !strcmp(tt[i].font, lt->font) && !tt[i].font_file[0] && !lt->font_file[0]) kin = &tt[i];
        CHECK(kin != NULL);
        int most = 0, over = 0, fell = 0;
        for (int round = 0; round < 20 && kin; round++)
            for (int which = 0; which < 2; which++) {
                const theme_t *th = which ? kin : lt;
                for (int k = 0; k < 12; k++) fell += !ui_theme_font_px(th, 20 + 12 * which + k, LFACE_MAIN);
                ui_theme_applied(th);
                over += ui_theme_px_fonts() != 12;
                if (ui_theme_px_fonts() > most) most = ui_theme_px_fonts();
            }
        CHECKF(!over && !fell && most == 12, "fonts kept after a theme: %d at most, %d times more than it asked for, %d sizes not made",
               most, over, fell);
    }

    {   /* a themes folder with more files beside its themes than there is room for themes (one-file
         * themes' layouts and pictures, notes): every theme is found all the same (the first 32 names
         * the folder gave were taken, whatever they were, and themes past them left out) */
        char cdir[PATH_MAX + 16], path[PATH_MAX + 64];
        snprintf(cdir, sizeof cdir, "%s/crowded", tmpl);
        mkdir(cdir, 0755);
        for (int i = 0; i < 40; i++) {
            snprintf(path, sizeof path, "%s/a%02d.nowplaying.layout", cdir, i);
            FILE *f = fopen(path, "w");
            if (f) { fputs("[layout]\nformat = 1\n", f); fclose(f); }
        }
        static const char *const late[] = {"zz-one", "zz-two", "zz-three"};
        for (int i = 0; i < 3; i++) {
            snprintf(path, sizeof path, "%s/%s.theme", cdir, late[i]);
            FILE *f = fopen(path, "w");
            if (f) {
                fprintf(f, "[theme]\nname = %s\n[color]\nbg = #000000\nsurface = #101010\ntext = #FFFFFF\ntext_muted = #CCCCCC\n"
                           "select_bg = #FFFFFF\nselect_fg = #000000\nsignal = #FFFFFF\n", late[i]);
                fclose(f);
            }
        }
        static theme_t ct[UI_MAX_THEMES];
        int nc = ui_load_themes(FATHOM_ASSETS_DIR, cdir, ct, UI_MAX_THEMES);
        CHECKF(nc == fathoms(ct, nc) + 3, "the three themes among 40 other files: %d of 3 found", nc - fathoms(ct, nc));
        for (int i = 0; i < 3; i++) CHECKF(find(ct, nc, late[i]) != NULL, "%s found", late[i]);
        /* read again (Settings > Interface > Theme opened): Fathom's own kept as they were, the folder's as it now is */
        snprintf(path, sizeof path, "%s/zz-two.theme", cdir);
        unlink(path);
        theme_t mine0 = ct[0];
        int nr = ui_reload_user_themes(cdir, ct, UI_MAX_THEMES);
        CHECKF(nr == nc - 1 && find(ct, nr, "zz-two") == NULL && find(ct, nr, "zz-three") != NULL, "read again: %d of %d", nr, nc);
        CHECK(fathoms(ct, nr) == fathoms(ct, nc) && !memcmp(&ct[0], &mine0, sizeof mine0));
        static theme_t none[2];
        CHECK(ui_reload_user_themes(cdir, none, 2) == -1);   /* (Fathom's own never read: nothing to keep) */
    }

    {   /* more themes than there is room for, among folders that are no themes: the first by name, as many
         * as there is room for beside Fathom's own (the first 32 names the folder gave were taken, folders
         * without a theme.ini among them, and which themes showed hung on the folder's own order) */
        char mdir[PATH_MAX + 16], path[PATH_MAX + 64];
        snprintf(mdir, sizeof mdir, "%s/many", tmpl);
        mkdir(mdir, 0755);
        snprintf(g_dir, sizeof g_dir, "%s", mdir);
        for (int i = 39; i >= 0; i--) {                    /* (written last to first: the folder's order is not the names') */
            snprintf(path, sizeof path, "%s/a%02d", mdir, i);
            mkdir(path, 0755);                              /* (no theme.ini: not a theme) */
            snprintf(path, sizeof path, "t%02d", i);
            if (i % 2) write_theme(path, "");               /* (half folders, half files) */
            else {
                snprintf(path, sizeof path, "%s/t%02d.theme", mdir, i);
                FILE *f = fopen(path, "w");
                if (f) {
                    fprintf(f, "[theme]\nname = t%02d\n[color]\nbg = #000000\nsurface = #101010\ntext = #FFFFFF\ntext_muted = #CCCCCC\n"
                               "select_bg = #FFFFFF\nselect_fg = #000000\nsignal = #FFFFFF\n", i);
                    fclose(f);
                }
            }
        }
        static theme_t mt[UI_MAX_THEMES];
        int nm = ui_load_themes(FATHOM_ASSETS_DIR, mdir, mt, UI_MAX_THEMES), first = fathoms(mt, nm), in_order = 1;
        CHECKF(nm == UI_MAX_THEMES, "%d themes listed, of room for %d", nm, UI_MAX_THEMES);
        for (int i = first; i < nm; i++) {
            char want[8];
            snprintf(want, sizeof want, "t%02d", i - first);
            in_order &= !strcmp(mt[i].name, want);
        }
        CHECKF(in_order, "the first %d by name: %s ... %s", nm - first, mt[first].name, mt[nm - 1].name);
    }

    {   /* a NAME.theme file whose name is longer than the player keeps: listed as an error (cut to fit, it was
         * another file's name: the editor saved a second file, and its delete found nothing) */
        char ldir2[PATH_MAX + 16], path[PATH_MAX + 300], name[200];
        snprintf(ldir2, sizeof ldir2, "%s/long", tmpl);
        mkdir(ldir2, 0755);
        memset(name, 'x', 130);
        snprintf(name + 130, sizeof name - 130, ".theme");
        snprintf(path, sizeof path, "%s/%s", ldir2, name);
        FILE *f = fopen(path, "w");
        if (f) {
            fputs("[theme]\nname = Long\n[color]\nbg = #000000\nsurface = #101010\ntext = #FFFFFF\ntext_muted = #CCCCCC\n"
                  "select_bg = #FFFFFF\nselect_fg = #000000\nsignal = #FFFFFF\n", f);
            fclose(f);
        }
        static theme_t lt2[UI_MAX_THEMES];
        int nl = ui_load_themes(FATHOM_ASSETS_DIR, ldir2, lt2, UI_MAX_THEMES);
        const theme_t *lg = nl > fathoms(lt2, nl) ? &lt2[nl - 1] : NULL;
        CHECKF(lg && lg->status == THEME_ERROR && strstr(lg->note, "its file name is too long (127 characters at most)"),
               "a file name too long: %s", lg ? lg->note : "(not listed)");
    }

    {   /* a theme made in the editor whose name ends in dots ("Night..."), or has two together: saved
         * again after an edit, and deleted. Its file was "Night....theme", and a name with ".." in it
         * was refused as if it went up a folder: the first save worked, every later one and the
         * delete failed */
        char udir[PATH_MAX + 16], saved[300], again[300];
        snprintf(udir, sizeof udir, "%s/editor", tmpl);
        static theme_t ed;
        ed = g_themes[0];
        static const char *const names[] = {"Night...", "A..B", "Dr. Who"};
        for (int i = 0; i < 3; i++) {
            snprintf(ed.name, sizeof ed.name, "%s", names[i]);
            int r = ui_theme_write(udir, &ed, NULL, saved, sizeof saved);
            CHECKF(r == 0, "\"%s\" saved", names[i]);
            if (r) continue;
            CHECKF(ui_theme_write(udir, &ed, saved, again, sizeof again) == 0 && !strcmp(saved, again),
                   "\"%s\" saved again, as %s", names[i], saved);
            CHECKF(ui_theme_delete(udir, saved) == 0, "\"%s\" deleted (%s)", names[i], saved);
        }
        /* ...and still nothing outside the themes folder */
        CHECK(ui_theme_write(udir, &ed, "../out.theme", saved, sizeof saved) != 0);
        CHECK(ui_theme_write(udir, &ed, "a/../../out.theme", saved, sizeof saved) != 0);
        CHECK(ui_theme_write(udir, &ed, "/tmp/out.theme", saved, sizeof saved) != 0);
        CHECK(ui_theme_delete(udir, "..") != 0 && ui_theme_delete(udir, "../editor/theme.ini") != 0);
        CHECK(ui_theme_delete(udir, "x/..") != 0);
    }

    if (t_rm_rf(tmpl)) printf("(could not remove %s)\n", tmpl);
    return t_result();
}
