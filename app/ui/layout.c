/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "ui/layout.h"
#include "core/utf8.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "ui/layout_builtin.inc"

const char *const LAYOUT_FILES[LAYOUT_N] = {"nowplaying.layout", "header.layout", "footer.layout", "list.layout", "home.layout",
                                            "albums.layout", "songs.layout", "settings.layout", "artists.layout", "stations.layout"};

const char *const LAYOUT_CALLS[LC_N] = {
#define LAYOUT_CALL(name, where, what) #name,
#include "ui/layout_names.def"
#undef LAYOUT_CALL
};
/* (their lengths: layout_expand looks each text's calls up at every redraw) */
static const uint8_t CALL_LEN[LC_N] = {
#define LAYOUT_CALL(name, where, what) sizeof #name - 1,
#include "ui/layout_names.def"
#undef LAYOUT_CALL
};
const char *const LAYOUT_FLAGS[LF_N] = {
#define LAYOUT_FLAG(name, where, what) #name,
#include "ui/layout_names.def"
#undef LAYOUT_FLAG
};
const char *const LAYOUT_ICON_IMAGES[LII_N] = {
#define LAYOUT_ICON_IMAGE(name, what) #name,
#include "ui/layout_names.def"
#undef LAYOUT_ICON_IMAGE
};
/* Which screens each is for */
/* (Now Playing's calls and states are the footer's and the header's too: what plays, under a
 * list and over every screen) */
enum { WHERE_ANY = 0xFFFF, WHERE_FTR = 1 << LAYOUT_FOOTER, WHERE_HDR = 1 << LAYOUT_HEADER, WHERE_NP = 1 << LAYOUT_NOWPLAYING | WHERE_FTR | WHERE_HDR,
       WHERE_NPONLY = 1 << LAYOUT_NOWPLAYING,
       WHERE_HDRFTR = WHERE_HDR | WHERE_FTR,      /* (the screen's name: the footer's too, for a theme with no header) */
       WHERE_LIST = 1 << LAYOUT_LIST | 1 << LAYOUT_HOME | 1 << LAYOUT_ALBUMS | 1 << LAYOUT_SONGS | 1 << LAYOUT_SETTINGS |
                    1 << LAYOUT_ARTISTS | 1 << LAYOUT_STATIONS };
static const uint16_t CALL_WHERE[LC_N] = {
#define LAYOUT_CALL(name, where, what) WHERE_##where,
#include "ui/layout_names.def"
#undef LAYOUT_CALL
};
static const uint16_t FLAG_WHERE[LF_N] = {
#define LAYOUT_FLAG(name, where, what) WHERE_##where,
#include "ui/layout_names.def"
#undef LAYOUT_FLAG
};

const char *const LAYOUT_KINDS[LK_N] = {"box", "text", "image", "cover", "progress", "icons", "meter", "dial", "backdrop"};
/* ...and the screens each kind is for: the cover is Now Playing's, the status icons the header's (and a
 * Now Playing's that hides the header: finish) */
static const uint16_t KIND_WHERE[LK_N] = {WHERE_ANY, WHERE_NP | WHERE_HDR, WHERE_ANY, WHERE_NPONLY, WHERE_NP | WHERE_HDR,
                                          WHERE_NPONLY | WHERE_HDR, WHERE_NPONLY, WHERE_NP | WHERE_HDR, WHERE_NPONLY};
const char *const LAYOUT_COLORS[LCOL_N] = {"bg", "surface", "text", "text_muted", "select_bg", "select_fg", "signal", "info",
                                           "mode", "battery", "warning", "danger", "artist", "album", "chip_bg", "chip_fg",
                                           "art", "art_dim", "art_text"};
const char *const LAYOUT_FONTS[LFONT_N] = {"meta", "body", "sub", "title", "head", "value"};
const char *const LAYOUT_SOURCES[LSRC_N] = {"position", "battery", "volume", "level", "level_left", "level_right"};
const char *const LAYOUT_ICONS[LAYOUT_ICON_N] = {"play", "shuffle", "repeat", "bluetooth", "wifi", "charging"};
static const char *const SCREEN_NAMES[LAYOUT_N] = {"Now Playing", "the header", "the footer", "a list", "Home", "a list of albums",
                                                   "a list of songs", "Settings", "a list of artists", "Radio and Podcasts"};
/* The lists whose rows have covers (or a station's or a show's picture), and those that are numbered */
static int has_covers(layout_screen_t s) { return s == LAYOUT_LIST || s == LAYOUT_ALBUMS || s == LAYOUT_SONGS || s == LAYOUT_STATIONS; }
static int has_numbers(layout_screen_t s) { return s == LAYOUT_LIST || s == LAYOUT_ALBUMS || s == LAYOUT_SONGS || s == LAYOUT_ARTISTS; }

/* (the header the screens are laid out for: the theme's in use, or the one being checked) */
static layout_header_t g_header = {LAYOUT_HEADER_H, 0, 0};

void layout_use_header(layout_header_t h) { g_header = h; }
layout_header_t layout_header(void) { return g_header; }
int layout_area_y(void) { return g_header.off || g_header.bottom ? 0 : g_header.h; }
int layout_area_h(void) { return LAYOUT_SCREEN_H - (g_header.off ? 0 : g_header.h); }

void layout_area(layout_screen_t screen, int *w, int *h)
{
    *w = LAYOUT_SCREEN_W;
    *h = screen == LAYOUT_HEADER ? g_header.h : screen == LAYOUT_FOOTER ? LAYOUT_FOOTER_H : layout_area_h();
}

void layout_cell(const layout_t *l, int *w, int *h)
{
    layout_area(l->screen, w, h);
    if (l->screen == LAYOUT_NOWPLAYING && l->no_header) *h = LAYOUT_SCREEN_H;
    if (l->screen == LAYOUT_HEADER) *h = l->header.h;   /* (its own: it is read before the header is said) */
    if (l->screen == LAYOUT_FOOTER) *h = l->footer_h;
    if (l->list.tiles) layout_tile(l, w, h);    /* (Home's tiles, the albums' grid) */
    else if (layout_is_list(l->screen) && l->list.rows) *h = (*h - l->list.top - l->list.bottom) / l->list.rows;
}

void layout_tile(const layout_t *l, int *w, int *h)
{
    int cols = l->list.tiles ? l->list.tiles : 1, rows = l->list.rows ? l->list.rows : 1;
    *w = (LAYOUT_SCREEN_W - l->list.margin_l - l->list.margin_r - (cols - 1) * l->list.gap) / cols;
    *h = (layout_area_h() - l->list.top - l->list.bottom) / rows - l->list.gap;
}

int layout_tile_icon_room(const layout_t *l)
{
    int w, h;
    layout_tile(l, &w, &h);
    int s = LAYOUT_TILE_ICON_MAX;
    if (l->list.tile_icon && l->list.tile_icon < s) s = l->list.tile_icon;
    if (w - 2 * LAYOUT_TILE_PAD < s) s = w - 2 * LAYOUT_TILE_PAD;
    if (h - l->list.tile_top - 2 * LAYOUT_TILE_PAD - LAYOUT_TILE_SPACE < s) s = h - l->list.tile_top - 2 * LAYOUT_TILE_PAD - LAYOUT_TILE_SPACE;
    return s;
}

int layout_grid_cover(const layout_t *l, int name_h)
{
    int w, h;
    layout_tile(l, &w, &h);
    int s = w - 2 * LAYOUT_TILE_PAD, room = h - l->list.tile_top - 2 * LAYOUT_TILE_PAD - (name_h ? LAYOUT_TILE_SPACE + name_h : 0);
    if (room < s) s = room;
    if (s > LAYOUT_GRID_COVER_MAX) s = LAYOUT_GRID_COVER_MAX;
    return s < LAYOUT_TILE_ICON_MIN ? 0 : s;
}

int layout_cover_px(int cover, int row_h)
{
    int n = cover ? cover : LAYOUT_COVER;
    if (row_h >= n) return n;
    return row_h - 2 >= LAYOUT_COVER_MIN ? row_h - 2 : 0;   /* (a pixel above and below) */
}

const char *layout_builtin(layout_screen_t screen)
{
    /* (Now Playing under a header taller than Fathom's: drawn closer, to fit in down to 200 px) */
    if (screen == LAYOUT_NOWPLAYING && layout_area_h() < LAYOUT_SCREEN_H - LAYOUT_HEADER_H) return LAYOUT_BUILTIN_NOWPLAYING_SHORT;
    return screen == LAYOUT_NOWPLAYING ? LAYOUT_BUILTIN_NOWPLAYING : screen == LAYOUT_HEADER ? LAYOUT_BUILTIN_HEADER
         : screen == LAYOUT_FOOTER ? "[layout]\nformat = 1\n"   /* (Fathom has none: an empty one) */
         : LAYOUT_BUILTIN_LIST;                    /* (Home's own is the lists') */
}

static struct { int have; uint32_t art, dim, text; } g_art;

/* art_dim and art_text from art: the same at 30 % (a ground for light text), and white or near-black */
static uint32_t art_dim(uint32_t rgb)
{
    unsigned r = rgb >> 16 & 255, g = rgb >> 8 & 255, b = rgb & 255;
    return (r * 30 / 100) << 16 | (g * 30 / 100) << 8 | (b * 30 / 100);
}

static uint32_t art_text(uint32_t rgb)
{
    return theme_contrast(0xFFFFFF, rgb) >= theme_contrast(0x111111, rgb) ? 0xFFFFFF : 0x111111;
}

/* A cover's colour as art shows it. One that neither white nor near-black reads on at 7:1 (reds,
 * greens, blues and violets of middle lightness: 4.3:1 at worst) is moved until one does, so that
 * art_text on art is always a text that can be read: darkened for white, or, when that is much the
 * shorter way (half the steps or fewer), lightened for near-black. */
static int art_reads(uint32_t rgb)
{
    return theme_contrast(0xFFFFFF, rgb) >= 7.0 || theme_contrast(0x111111, rgb) >= 7.0;
}

static uint32_t art_ground(uint32_t rgb)
{
    uint32_t dark = rgb, light = rgb;
    int nd = 0, nl = 0;
    for (; nd < 48 && !art_reads(dark); nd++) {
        unsigned r = dark >> 16 & 255, g = dark >> 8 & 255, b = dark & 255;
        dark = (r * 31 / 32) << 16 | (g * 31 / 32) << 8 | (b * 31 / 32);
    }
    for (; nl < 48 && !art_reads(light); nl++) {
        unsigned r = light >> 16 & 255, g = light >> 8 & 255, b = light & 255;
        light = (r + (255 - r + 31) / 32) << 16 | (g + (255 - g + 31) / 32) << 8 | (b + (255 - b + 31) / 32);
    }
    return nl * 2 <= nd ? light : dark;
}

int layout_set_art(int have, uint32_t rgb)
{
    uint32_t art = 0, dim = 0, text = 0;
    if (have) {
        art = art_ground(rgb);
        dim = art_dim(rgb);                          /* (of the cover's colour itself, as it has been) */
        text = art_text(art);
    }
    if (have == g_art.have && (!have || (art == g_art.art && dim == g_art.dim))) return 0;
    g_art.have = have;
    g_art.art = art;
    g_art.dim = dim;
    g_art.text = text;
    return 1;
}

uint32_t layout_art_colour(const uint16_t *px, int n, int step)
{
    /* each pixel weighted by its chroma squared: a cover's vivid parts, not
     * the mud its average is; a grey cover, its plain average */
    unsigned long long wr = 0, wg = 0, wb = 0, wt = 0, ar = 0, ag = 0, ab = 0, k = 0;
    if (step < 1) step = 1;
    for (int y = 0; y < n; y += step)
        for (int x = 0; x < n; x += step) {
            uint16_t p = px[y * n + x];
            unsigned r = (p >> 11) * 255 / 31, g = ((p >> 5) & 63) * 255 / 63, b = (p & 31) * 255 / 31;
            unsigned mx = r > g ? (r > b ? r : b) : (g > b ? g : b), mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
            unsigned long long w = (unsigned long long)(mx - mn) * (mx - mn) * (mx > 40);
            wr += w * r; wg += w * g; wb += w * b; wt += w;
            ar += r; ag += g; ab += b; k++;
        }
    if (!k) return 0x808080;
    unsigned r, g, b;
    if (wt > k * 400) { r = (unsigned)(wr / wt); g = (unsigned)(wg / wt); b = (unsigned)(wb / wt); }
    else { r = (unsigned)(ar / k); g = (unsigned)(ag / k); b = (unsigned)(ab / k); }
    unsigned mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    if (mx < 170) {                                   /* lit: its brightest part at 170 at least */
        unsigned f = mx ? 170 * 256 / mx : 0;
        r = mx ? r * f / 256 : 170; g = mx ? g * f / 256 : 170; b = mx ? b * f / 256 : 170;
    }
    return (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
}

uint32_t layout_rgb(layout_color_t c, const theme_t *t)
{
    switch (c.role) {
    /* (no cover: as if the theme's accent were the cover's colour) */
    case LCOL_ART: return g_art.have ? g_art.art : t->signal;
    case LCOL_ART_DIM: return g_art.have ? g_art.dim : art_dim(t->signal);
    case LCOL_ART_TEXT: return g_art.have ? g_art.text : art_text(t->signal);
    case LCOL_BG: return t->bg;
    case LCOL_SURFACE: return t->surface;
    case LCOL_TEXT: return t->text;
    case LCOL_TEXT_MUTED: return t->text_muted;
    case LCOL_SELECT_BG: return t->select_bg;
    case LCOL_SELECT_FG: return t->select_fg;
    case LCOL_SIGNAL: return t->signal;
    case LCOL_INFO: return t->info;
    case LCOL_MODE: return t->mode;
    case LCOL_BATTERY: return t->battery;
    case LCOL_WARNING: return t->warning;
    case LCOL_DANGER: return t->danger;
    case LCOL_ARTIST: return t->artist;
    case LCOL_ALBUM: return t->album;
    case LCOL_CHIP_BG: return t->chip_bg;
    case LCOL_CHIP_FG: return t->chip_fg;
    default: return c.rgb & 0xFFFFFF;
    }
}

/* ---------- reading ---------- */

/* The keys, and the kinds of element each is for (bit LK_*; K_SCREEN: [screen]) */
enum { K_X, K_Y, K_W, K_H, K_RIGHT, K_BOTTOM, K_WHEN, K_OPACITY, K_BG, K_COLOR, K_RADIUS, K_BORDER, K_BORDER_COLOR,
       K_TEXT, K_FONT, K_ALIGN, K_VALIGN, K_WRAP, K_LINES, K_OVERFLOW, K_PAD, K_BETWEEN, K_GIVES_WAY, K_FILE, K_SIZE, K_SHADOW,
       K_PAUSE, K_SOURCE, K_STYLE, K_SEGMENTS, K_GAP, K_MARKER, K_MARKER_COLOR, K_KNOB, K_ENDS_BEFORE, K_LEFT_OF,
       K_SPACE, K_BELOW, K_RIGHT_OF, K_LEVEL_WITH, K_FACE, K_FRAMES, K_FPS, K_COLUMNS, K_CASE, K_HIDE, K_BARS, K_PEAK, K_PEAK_COLOR, K_PLAY_COLOR, K_FROM, K_TO, K_HAND, K_DOT, K_INNER, K_SPIN, K_CHARS, K_LETTER_SPACE, K_LINE_SPACE, K_SHADOW_COLOR, K_SHADOW_OFFSET, K_PAUSE_IMAGE, K_PAUSE_COLOR, K_STEPS,
       K_BG_TO, K_COLOR_TO, K_GRADIENT, K_IMAGE, K_BG_IMAGE, K_DIRECTION, K_BLUR, K_DIM, K_N };   /* (in KEYS[]'s order: "it has: ..." lists them so, as the checker does) */
#define B(k) (1u << LK_##k)
#define ALL (B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS) | B(ICONS) | B(METER) | B(DIAL) | B(BACKDROP))
static const struct { const char *name; unsigned kinds; } KEYS[K_N] = {
    [K_X] = {"x", ALL}, [K_Y] = {"y", ALL}, [K_W] = {"w", B(BOX) | B(TEXT) | B(PROGRESS) | B(METER) | B(BACKDROP)},
    [K_H] = {"h", B(BOX) | B(TEXT) | B(PROGRESS) | B(ICONS) | B(METER) | B(BACKDROP)}, [K_RIGHT] = {"right", ALL}, [K_BOTTOM] = {"bottom", ALL},
    [K_WHEN] = {"when", ALL}, [K_OPACITY] = {"opacity", ALL},
    [K_BG] = {"bg", B(BOX) | B(TEXT) | B(COVER) | B(PROGRESS) | B(METER) | B(BACKDROP)},
    [K_COLOR] = {"color", B(TEXT) | B(COVER) | B(PROGRESS) | B(ICONS) | B(METER) | B(DIAL) | B(IMAGE)},
    [K_RADIUS] = {"radius", B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS) | B(METER) | B(BACKDROP)},
    [K_BORDER] = {"border", B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS)},
    [K_BORDER_COLOR] = {"border_color", B(BOX) | B(TEXT) | B(IMAGE) | B(COVER) | B(PROGRESS)},
    [K_TEXT] = {"text", B(TEXT)}, [K_FONT] = {"font", B(TEXT) | B(PROGRESS)}, [K_ALIGN] = {"align", B(TEXT)},
    [K_VALIGN] = {"valign", B(TEXT)}, [K_WRAP] = {"wrap", B(TEXT)}, [K_LINES] = {"lines", B(TEXT)},
    [K_OVERFLOW] = {"overflow", B(TEXT)},
    [K_PAD] = {"pad", B(TEXT)}, [K_BETWEEN] = {"between", B(TEXT)}, [K_GIVES_WAY] = {"gives_way_to", B(TEXT)},
    [K_FILE] = {"file", B(IMAGE)}, [K_SIZE] = {"size", B(COVER) | B(DIAL)}, [K_SHADOW] = {"shadow", B(COVER)},
    [K_PAUSE] = {"pause", B(COVER)}, [K_SOURCE] = {"source", B(PROGRESS) | B(IMAGE) | B(DIAL)}, [K_STYLE] = {"style", B(PROGRESS)},
    [K_SEGMENTS] = {"segments", B(PROGRESS) | B(METER)}, [K_GAP] = {"gap", B(PROGRESS) | B(ICONS) | B(METER)}, [K_MARKER] = {"marker", B(PROGRESS)},
    [K_MARKER_COLOR] = {"marker_color", B(PROGRESS)}, [K_KNOB] = {"knob", B(PROGRESS)},
    [K_ENDS_BEFORE] = {"ends_before", B(TEXT)}, [K_LEFT_OF] = {"left_of", B(ICONS)}, [K_SPACE] = {"space", B(TEXT) | B(ICONS)},
    [K_BELOW] = {"below", B(TEXT) | B(BOX) | B(IMAGE)}, [K_RIGHT_OF] = {"right_of", B(IMAGE)},
    [K_LEVEL_WITH] = {"level_with", B(IMAGE)},
    [K_FACE] = {"face", B(TEXT) | B(PROGRESS)},
    [K_FRAMES] = {"frames", B(IMAGE)}, [K_FPS] = {"fps", B(IMAGE)}, [K_COLUMNS] = {"columns", B(IMAGE)},
    [K_CASE] = {"case", B(TEXT)},
    [K_HIDE] = {"hide", B(ICONS)},
    [K_BARS] = {"bars", B(METER)}, [K_PEAK] = {"peak", B(METER) | B(PROGRESS)}, [K_PEAK_COLOR] = {"peak_color", B(METER) | B(PROGRESS)},
    [K_PLAY_COLOR] = {"play_color", B(ICONS)},
    [K_FROM] = {"from", B(DIAL)}, [K_TO] = {"to", B(DIAL)}, [K_HAND] = {"hand", B(DIAL)}, [K_DOT] = {"dot", B(DIAL)},
    [K_INNER] = {"inner", B(DIAL)}, [K_SPIN] = {"spin", B(COVER)}, [K_CHARS] = {"chars", B(PROGRESS)},
    [K_LETTER_SPACE] = {"letter_space", B(TEXT)}, [K_LINE_SPACE] = {"line_space", B(TEXT)},
    [K_SHADOW_COLOR] = {"shadow_color", B(COVER)}, [K_SHADOW_OFFSET] = {"shadow_offset", B(COVER)},
    [K_PAUSE_IMAGE] = {"pause_image", B(COVER)}, [K_PAUSE_COLOR] = {"pause_color", B(COVER)},
    [K_STEPS] = {"steps", B(IMAGE)},
    [K_BG_TO] = {"bg_to", B(BOX) | B(TEXT) | B(PROGRESS)}, [K_COLOR_TO] = {"color_to", B(PROGRESS)},
    [K_GRADIENT] = {"gradient", B(BOX) | B(TEXT) | B(PROGRESS)},
    [K_IMAGE] = {"image", B(PROGRESS)}, [K_BG_IMAGE] = {"bg_image", B(PROGRESS)}, [K_DIRECTION] = {"direction", B(PROGRESS)},
    [K_BLUR] = {"blur", B(BACKDROP)}, [K_DIM] = {"dim", B(BACKDROP)},
};
/* ...and the ones a state may change, as the properties they are */
static const struct { int key, prop; } STATE_KEYS[] = {
    {K_COLOR, LP_COLOR}, {K_BG, LP_BG}, {K_OPACITY, LP_OPACITY}, {K_TEXT, LP_TEXT}, {K_FILE, LP_FILE},
    {K_BORDER_COLOR, LP_BORDER_COLOR}, {K_X, LP_X}, {K_Y, LP_Y}, {K_RIGHT, LP_RIGHT}, {K_BOTTOM, LP_BOTTOM},
};

typedef struct {
    layout_t *l;
    char *err;
    size_t errcap;
    int bad, line;
    unsigned where;                             /* this screen's bit in the names' "where" */
    uint16_t ref_between[LAYOUT_MAX_ELEMS][2];  /* names (pool) until every element is read */
    uint16_t ref_gives[LAYOUT_MAX_ELEMS], ref_below[LAYOUT_MAX_ELEMS];
    uint16_t ref_ends[LAYOUT_MAX_ELEMS], ref_left[LAYOUT_MAX_ELEMS], ref_right[LAYOUT_MAX_ELEMS];
    uint16_t ref_level[LAYOUT_MAX_ELEMS];
    uint8_t said[LAYOUT_MAX_ELEMS];             /* its text or picture was given, and refused: not also "missing" */
    uint8_t said_font[LAYOUT_MAX_ELEMS];        /* its font or face was given (a bar's: only in characters) */
    uint8_t said_bg[LAYOUT_MAX_ELEMS];          /* its bg was given (bg_to runs from it), and gradient */
    uint8_t said_grad[LAYOUT_MAX_ELEMS];
    int screen_bg;                              /* [screen] bg was said (bg = none: not) */
    int screen_to_line, screen_grad;            /* ...bg_to's line and gradient's (0: not said) */
    int sel_bg, sel_to_line, sel_grad;          /* ...[selection]'s */
    int rows_line;                              /* [list] rows: its line (0: not said), checked with tiles at the end */
    int face_line;                              /* [list] face = extra: its line, checked with the fonts at the end */
    int hdr_h_line, hdr_place_line;             /* the header's [screen] height and place: their lines (0: not said), */
                                                /* ...mistakes with show = no */
} parse_t;

static void fail(parse_t *p, const char *fmt, ...)
{
    p->bad++;
    if (!p->err || !p->errcap) return;
    size_t len = strlen(p->err);
    if (len + 1 >= p->errcap) return;
    int n = p->line ? snprintf(p->err + len, p->errcap - len, "line %d: ", p->line) : 0;
    if (n < 0 || len + (size_t)n + 1 >= p->errcap) return;
    len += (size_t)n;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err + len, p->errcap - len, fmt, ap);
    va_end(ap);
    len = strlen(p->err);
    if (len + 1 < p->errcap) { p->err[len] = '\n'; p->err[len + 1] = '\0'; }
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = '\0';
    return s;
}

static int pick(const char *v, const char *const *opts, int n)
{
    for (int i = 0; i < n; i++) if (!strcmp(v, opts[i])) return i;
    return -1;
}

/* The names of a list, for a message: "left, center, right" */
static const char *names(const char *const *opts, int n)
{
    static char b[800];
    b[0] = '\0';
    for (int i = 0; i < n; i++) snprintf(b + strlen(b), sizeof b - strlen(b), "%s%s", i ? ", " : "", opts[i]);
    return b;
}

static uint16_t pool_add(parse_t *p, const char *s)
{
    layout_t *l = p->l;
    size_t n = strlen(s) + 1;
    if ((size_t)l->pool_len + n > sizeof l->pool) { fail(p, "the layout's texts are too long together"); return 0; }
    memcpy(l->pool + l->pool_len, s, n);
    uint16_t at = (uint16_t)l->pool_len;
    l->pool_len += (int)n;
    return at;
}

/* Digits, with a sign in front or not: nothing else (strtol let " 5" through,
 * the stand-alone checker didn't) */
static int digits(const char *v)
{
    if (*v == '+' || *v == '-') v++;
    if (!*v) return 0;
    for (; *v; v++) if (!isdigit((unsigned char)*v)) return 0;
    return 1;
}

/* v is a whole number from lo to hi (1), into *out; or not (0, and nothing said) */
static int whole(const char *v, int lo, int hi, int *out)
{
    char *end;
    long n = strtol(v, &end, 10);
    if (!digits(v) || *end || n < lo || n > hi) return 0;
    *out = (int)n;
    return 1;
}

/* A whole number from lo to hi */
static int number(parse_t *p, const char *what, const char *v, int lo, int hi, int *out)
{
    if (!whole(v, lo, hi, out)) { fail(p, "%s = %s: a whole number from %d to %d", what, v, lo, hi); return -1; }
    return 0;
}

/* ...into a byte or a 16-bit place of the layout, left as it was if v isn't one */
static void number_u8(parse_t *p, const char *what, const char *v, int lo, int hi, uint8_t *out)
{
    int n = 0;
    if (!number(p, what, v, lo, hi, &n)) *out = (uint8_t)n;
}

static void number_i16(parse_t *p, const char *what, const char *v, int lo, int hi, int16_t *out)
{
    int n = 0;
    if (!number(p, what, v, lo, hi, &n)) *out = (int16_t)n;
}

static int color(parse_t *p, const char *what, const char *v, layout_color_t *out)
{
    int role = pick(v, LAYOUT_COLORS, LCOL_N);
    if (role >= 0 && LCOL_IS_ART(role) && p->l->screen != LAYOUT_NOWPLAYING && p->l->screen != LAYOUT_HEADER) {
        fail(p, "%s = %s: the cover's colours are for Now Playing and the header", what, v);
        return -1;
    }
    if (role >= 0) {
        if (LCOL_IS_ART(role)) p->l->names_art = 1;
        out->set = 1; out->role = (uint8_t)role; out->rgb = 0;
        return 0;
    }
    int hex = v[0] == '#' && strlen(v) == 7;
    for (int i = 1; hex && i < 7; i++) hex = isxdigit((unsigned char)v[i]) != 0;
    if (!hex) {
        fail(p, "%s = %s: one of the theme's colours (%s) or #RRGGBB", what, v, names(LAYOUT_COLORS, LCOL_N));
        return -1;
    }
    out->set = 1;
    out->role = LCOL_OWN;
    out->rgb = (uint32_t)strtoul(v + 1, NULL, 16);
    return 0;
}

/* A text size: one of the theme's, or px of its font */
static void font(parse_t *p, const char *what, const char *v, uint8_t *role, int16_t *px)
{
    int r = pick(v, LAYOUT_FONTS, LFONT_N), n = 0;
    if (r >= 0) { *role = (uint8_t)r; return; }
    if (!whole(v, 8, 120, &n)) {
        fail(p, "%s = %s: one of the theme's text sizes (%s) or a size in px from 8 to 120", what, v, names(LAYOUT_FONTS, LFONT_N));
        return;
    }
    *role = LFONT_PX;
    *px = (int16_t)n;
}

/* One of the words opts into *out (its place in them); if not, `what = v: said`
 * (the words as a message says them: "yes or no") */
static int word(parse_t *p, const char *what, const char *v, const char *const *opts, int n, const char *said, uint8_t *out)
{
    int r = pick(v, opts, n);
    if (r < 0) { fail(p, "%s = %s: %s", what, v, said); return -1; }
    *out = (uint8_t)r;
    return 0;
}

static int yes_no(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const yn[] = {"no", "yes"};
    return word(p, what, v, yn, 2, "yes or no", out);
}

/* One of the words opts (as `what = v: a, b, c` if not) into *out */
static int choice(parse_t *p, const char *what, const char *v, const char *const *opts, int n, uint8_t *out)
{
    return word(p, what, v, opts, n, names(opts, n), out);
}

/* "left", "right" or "none": a line at a row's edge (LEDGE_*) */
static void edge(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const sides[] = {"none", "left", "right"};
    word(p, what, v, sides, 3, "left, right or none", out);
}

/* The theme's font or its [font] extra (LFACE_*) */
static int face(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const faces[] = {"main", "extra"};
    return word(p, what, v, faces, 2, "main or extra", out);
}

/* A corner: the theme's, a pill's, or px from 0 to 120 (LAYOUT_RADIUS_*) */
static void radius(parse_t *p, const char *what, const char *v, int16_t *out)
{
    if (!strcmp(v, "theme")) *out = LAYOUT_RADIUS_THEME;
    else if (!strcmp(v, "pill")) *out = LAYOUT_RADIUS_PILL;
    else number_i16(p, what, v, 0, 120, out);
}

/* "vertical" (top to bottom) or "horizontal" (left to right): which way a fill runs */
static void gradient(parse_t *p, const char *what, const char *v, uint8_t *out)
{
    static const char *const o[] = {"vertical", "horizontal"};
    choice(p, what, v, o, 2, out);
}

/* "playing" or "!radio" */
static int cond(parse_t *p, char *v, layout_cond_t *out)
{
    v = trim(v);
    int neg = *v == '!';
    if (neg) v = trim(v + 1);
    int f = pick(v, LAYOUT_FLAGS, LF_N);
    if (f < 0 || !(FLAG_WHERE[f] & p->where)) {
        if (f >= 0) fail(p, "the state \"%s\" isn't known on this screen (%s)", v, SCREEN_NAMES[p->l->screen]);
        else fail(p, "\"%s\" is not a state (the states: %s)", v, names(LAYOUT_FLAGS, LF_N));
        return -1;
    }
    out->flag = (uint8_t)f;
    out->neg = (uint8_t)neg;
    return 0;
}

/* A text's calls are all known: "{title}", and "{{" for a brace */
static int text_ok(parse_t *p, const char *what, const char *v)
{
    for (const char *s = v; *s; s++) {
        if (*s != '{') continue;
        if (s[1] == '{') { s++; continue; }
        const char *end = strchr(s, '}');
        char name[32];
        if (!end || end - s - 1 >= (int)sizeof name || end == s + 1) {
            fail(p, "%s = %s: a \"{\" opens a call, as {title} (write {{ for a brace itself)", what, v);
            return -1;
        }
        memcpy(name, s + 1, (size_t)(end - s - 1));
        name[end - s - 1] = '\0';
        int c = pick(name, LAYOUT_CALLS, LC_N);
        if (c < 0) { fail(p, "{%s} is not a call (the calls: %s)", name, names(LAYOUT_CALLS, LC_N)); return -1; }
        if (!(CALL_WHERE[c] & p->where)) {
            fail(p, "{%s} isn't known on this screen (%s)", name, SCREEN_NAMES[p->l->screen]);
            return -1;
        }
        s = end;
    }
    return 0;
}

/* A picture of the theme's: a PNG inside its folder */
static int picture_ok(parse_t *p, const char *what, const char *v)
{
    size_t n = strlen(v);
    int where = n ? theme_path_check(v) : THEME_PATH_OUTSIDE;
    if (where == THEME_PATH_OUTSIDE) {
        fail(p, "%s = %s: a file inside the theme's folder", what, v);
        return -1;
    }
    if (where == THEME_PATH_SEPARATOR) {         /* ("img\wood.png", "C:a.png": the same nowhere else) */
        fail(p, "%s = %s: use / between folders (no \\ or :)", what, v);
        return -1;
    }
    if (n < 5 || strcasecmp(v + n - 4, ".png")) { fail(p, "%s = %s: a PNG picture (.png)", what, v); return -1; }
    if (n > LAYOUT_PICTURE_NAME_MAX) { fail(p, "%s: a picture's name of %d characters at most", what, LAYOUT_PICTURE_NAME_MAX); return -1; }
    return 0;
}

static void elem_defaults(layout_elem_t *e, int kind)
{
    memset(e, 0, sizeof *e);
    e->kind = (uint8_t)kind;
    e->x = e->y = e->w = e->h = e->right = e->bottom = LAYOUT_UNSET;
    e->opacity = 100;
    e->h_font = -1;
    e->between[0] = e->between[1] = e->gives_way = e->ends_before = e->left_of = e->below = e->right_of = e->level_with = -1;
    if (kind == LK_TEXT) {
        e->font = LFONT_BODY;
        e->color = (layout_color_t){1, LCOL_TEXT, 0};
        e->space = 8;
    } else if (kind == LK_DIAL) {              /* a dot of the text's colour, a knob's travel: 7 o'clock to 5 */
        e->color = (layout_color_t){1, LCOL_TEXT, 0};
        e->from = -135;
        e->to = 135;
        e->dot = 5;
    } else if (kind == LK_METER) {             /* ten bars of the text's colour, 2 px apart, solid */
        e->color = (layout_color_t){1, LCOL_TEXT, 0};
        e->marker_color = (layout_color_t){1, LCOL_SIGNAL, 0};
        e->bars = 10;
        e->gap = 2;
    } else if (kind == LK_ICONS) {
        e->w = LAYOUT_ICONS_W;
        e->h = 20;
        e->gap = 6;
        e->space = 6;
    } else if (kind == LK_COVER) {
        e->w = e->h = 136;
        e->bg = (layout_color_t){1, LCOL_SURFACE, 0};          /* with no picture: the theme's surface, and the icon on it */
        e->color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
        e->radius = LAYOUT_RADIUS_THEME;
        e->shadow = LSHADOW_THEME;
        e->shadow_off = 4;
        e->shadow_color = (layout_color_t){1, LCOL_OWN, 0x0B0918};
        e->pause = 1;
    } else if (kind == LK_PROGRESS) {
        e->font = LFONT_BODY;                  /* (written in characters: style = text) */
        e->color = (layout_color_t){1, LCOL_SIGNAL, 0};
        e->bg = (layout_color_t){1, LCOL_SURFACE, 0};
        e->marker_color = (layout_color_t){1, LCOL_TEXT, 0};
        e->radius = 3;
        e->segments = 24;
        e->gap = 2;
        e->marker = 1;
    } else if (kind == LK_BACKDROP) {          /* the cover, well blurred and a little darker */
        e->blur = 5;
        e->dim = 30;
    }
}

/* One "key = value" of an element; `what` is "[text title] key" for messages */
static void elem_key(parse_t *p, int idx, int key, const char *what, char *v)
{
    layout_elem_t *e = &p->l->el[idx];
    int n = 0;
    switch (key) {
    case K_X: number_i16(p, what, v, 0, LAYOUT_SCREEN_W, &e->x); break;
    case K_Y: number_i16(p, what, v, 0, LAYOUT_SCREEN_H, &e->y); break;
    case K_RIGHT: number_i16(p, what, v, 0, LAYOUT_SCREEN_W, &e->right); break;
    case K_BOTTOM: number_i16(p, what, v, 0, LAYOUT_SCREEN_H, &e->bottom); break;
    case K_W: number_i16(p, what, v, 1, LAYOUT_SCREEN_W, &e->w); break;
    case K_H: {
        int role = e->kind == LK_TEXT ? pick(v, LAYOUT_FONTS, LFONT_N) : -1;
        if (role >= 0) { e->h_font = (int8_t)role; e->h = LAYOUT_UNSET; }
        else if (!number(p, what, v, 1, LAYOUT_SCREEN_H, &n)) { e->h = (int16_t)n; e->h_font = -1; }
        break;
    }
    case K_WHEN: {
        e->n_when = 0;
        for (char *save = NULL, *tok = strtok_r(v, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            if (e->n_when == LAYOUT_MAX_WHEN) { fail(p, "%s: at most %d states", what, LAYOUT_MAX_WHEN); break; }
            if (!cond(p, tok, &e->when[e->n_when])) e->n_when++;
        }
        break;
    }
    case K_OPACITY: number_u8(p, what, v, 0, 100, &e->opacity); break;
    case K_BG: color(p, what, v, &e->bg); p->said_bg[idx] = 1; break;
    case K_BG_TO: color(p, what, v, &e->bg_to); break;
    case K_COLOR_TO: color(p, what, v, &e->color_to); break;
    case K_GRADIENT: gradient(p, what, v, &e->grad_h); p->said_grad[idx] = 1; break;
    case K_IMAGE: if (!picture_ok(p, what, v)) e->bar_image = pool_add(p, v); break;
    case K_BG_IMAGE: if (!picture_ok(p, what, v)) e->bar_bg = pool_add(p, v); break;
    case K_DIRECTION: {
        static const char *const o[] = {"right", "left", "up", "down"};
        choice(p, what, v, o, 4, &e->direction);
        break;
    }
    case K_BLUR: number_u8(p, what, v, 1, 10, &e->blur); break;
    case K_DIM: number_u8(p, what, v, 0, 90, &e->dim); break;
    case K_COLOR: color(p, what, v, &e->color); break;
    case K_BORDER_COLOR: color(p, what, v, &e->border_color); break;
    case K_MARKER_COLOR: color(p, what, v, &e->marker_color); break;
    case K_RADIUS: radius(p, what, v, &e->radius); break;
    case K_BORDER: number_u8(p, what, v, 0, 8, &e->border); break;
    case K_TEXT: if (!text_ok(p, what, v)) e->text = pool_add(p, v); else p->said[idx] = 1; break;
    case K_FONT: font(p, what, v, &e->font, &e->font_px); p->said_font[idx] = 1; break;
    case K_ALIGN: {
        static const char *const o[] = {"left", "center", "right"};
        choice(p, what, v, o, 3, &e->align);
        break;
    }
    case K_VALIGN: {
        static const char *const o[] = {"top", "middle", "bottom", "caps"};
        choice(p, what, v, o, 4, &e->valign);
        break;
    }
    case K_OVERFLOW: {
        static const char *const o[] = {"dots", "scroll", "clip"};
        choice(p, what, v, o, 3, &e->overflow);
        break;
    }
    case K_WRAP: yes_no(p, what, v, &e->wrap); break;
    case K_LINES: number_u8(p, what, v, 2, 6, &e->lines); break;
    case K_PAD: number_i16(p, what, v, 0, 40, &e->pad); break;
    case K_LETTER_SPACE: if (!number(p, what, v, -4, 20, &n)) e->letter_space = (int8_t)n; break;
    case K_LINE_SPACE: if (!number(p, what, v, -8, 20, &n)) e->line_space = (int8_t)n; break;
    case K_BETWEEN: {
        char *comma = strchr(v, ',');
        if (!comma) { fail(p, "%s = %s: two texts' names, as: between = album, next", what, v); break; }
        *comma = '\0';
        p->ref_between[idx][0] = pool_add(p, trim(v));
        p->ref_between[idx][1] = pool_add(p, trim(comma + 1));
        break;
    }
    case K_GIVES_WAY: p->ref_gives[idx] = pool_add(p, v); break;
    case K_CASE: {
        static const char *const cases[] = {"normal", "upper"};
        choice(p, what, v, cases, 2, &e->upper);
        break;
    }
    case K_FACE: p->said_font[idx] = 1; face(p, what, v, &e->face); break;
    case K_BELOW: {                                   /* "below = title" or "below = title, 4" */
        char *comma = strchr(v, ',');
        if (comma) {
            *comma = '\0';
            if (number(p, what, trim(comma + 1), 0, 40, &n)) break;
            e->below_gap = (int8_t)n;
        }
        p->ref_below[idx] = pool_add(p, trim(v));
        break;
    }
    case K_RIGHT_OF: {                                /* "right_of = format" or "right_of = format, 10" */
        char *comma = strchr(v, ',');
        e->right_of_gap = 6;
        if (comma) {
            *comma = '\0';
            if (number(p, what, trim(comma + 1), 0, 40, &n)) break;
            e->right_of_gap = (int8_t)n;
        }
        p->ref_right[idx] = pool_add(p, trim(v));
        break;
    }
    case K_LEVEL_WITH: p->ref_level[idx] = pool_add(p, v); break;
    case K_ENDS_BEFORE: p->ref_ends[idx] = pool_add(p, v); break;
    case K_LEFT_OF: p->ref_left[idx] = pool_add(p, v); break;
    case K_SPACE: number_i16(p, what, v, 0, 40, &e->space); break;
    case K_FILE:
    case K_KNOB: if (!picture_ok(p, what, v)) e->file = pool_add(p, v); else p->said[idx] = 1; break;
    case K_SIZE: if (!number(p, what, v, e->kind == LK_DIAL ? 8 : 34, LAYOUT_SCREEN_H, &n)) e->w = e->h = (int16_t)n; break;
    case K_FROM: number_i16(p, what, v, -360, 360, &e->from); break;
    case K_TO: number_i16(p, what, v, -360, 360, &e->to); break;
    case K_HAND: {
        static const char *const o[] = {"dot", "needle"};
        choice(p, what, v, o, 2, &e->hand);
        break;
    }
    case K_DOT: number_u8(p, what, v, 1, 24, &e->dot); break;
    case K_INNER: number_u8(p, what, v, 0, 120, &e->inner); break;
    case K_SPIN: number_u8(p, what, v, 1, 60, &e->spin); break;
    case K_SHADOW: {
        static const char *const o[] = {"theme", "none", "hard"};
        choice(p, what, v, o, 3, &e->shadow);
        break;
    }
    case K_PAUSE: yes_no(p, what, v, &e->pause); break;
    case K_PAUSE_IMAGE: if (!picture_ok(p, what, v)) e->file = pool_add(p, v); break;   /* (a cover's file: its pause sign) */
    case K_PAUSE_COLOR: color(p, what, v, &e->marker_color); break;                      /* (a cover's marker_color: the bars') */
    case K_SHADOW_COLOR: color(p, what, v, &e->shadow_color); break;
    case K_SHADOW_OFFSET: number_u8(p, what, v, 1, 16, &e->shadow_off); break;
    case K_HIDE: {                                    /* the icons the row leaves out: "hide = play, shuffle" */
        /* (the value itself, cut where its commas are: a copy of 160 bytes cut a long one short, and refused
         * what the checker read) */
        for (char *save = NULL, *t = strtok_r(v, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
            t = trim(t);
            int r = pick(t, LAYOUT_ICONS, LAYOUT_ICON_N);
            if (r < 0) { fail(p, "%s = %s: %s", what, t, names(LAYOUT_ICONS, LAYOUT_ICON_N)); break; }
            e->hide |= (uint8_t)(1u << r);
        }
        break;
    }
    case K_SOURCE: {
        int r = pick(v, LAYOUT_SOURCES, LSRC_N);
        if (r < 0) fail(p, "%s = %s: %s", what, v, names(LAYOUT_SOURCES, LSRC_N));
        else if (e->kind == LK_IMAGE) e->follow = (uint8_t)(r + 1);
        else e->source = (uint8_t)r;
        break;
    }
    case K_STYLE: {
        static const char *const o[] = {"theme", "bar", "segments", "text"};
        choice(p, what, v, o, 4, &e->style);
        break;
    }
    case K_CHARS: {                                   /* "#.": two characters, the part done and the rest */
        int cps = 0;
        for (const unsigned char *s = (const unsigned char *)v; *s; s++) cps += (*s & 0xC0) != 0x80;
        if (cps != 2 || strchr(v, '{') || strchr(v, '}')) fail(p, "%s = %s: two characters, the part done and the rest, as #.", what, v);
        else e->chars = pool_add(p, v);
        break;
    }
    case K_SEGMENTS: number_u8(p, what, v, 2, 64, &e->segments); break;
    case K_FRAMES: number_u8(p, what, v, 2, 32, &e->frames); break;
    case K_FPS: number_u8(p, what, v, 1, 12, &e->fps); break;
    case K_COLUMNS: number_u8(p, what, v, 1, 32, &e->columns); break;
    case K_STEPS: number_u8(p, what, v, 2, 32, &e->steps); break;
    case K_GAP: number_u8(p, what, v, 0, 8, &e->gap); break;
    case K_BARS: number_u8(p, what, v, 2, LAYOUT_METER_BARS_MAX, &e->bars); break;
    case K_PEAK: yes_no(p, what, v, &e->peak); break;
    case K_PEAK_COLOR:
    case K_PLAY_COLOR: color(p, what, v, &e->marker_color); break;
    case K_MARKER: {                           /* (yes: a line across the bar; square: a square the bar's thickness) */
        static const char *const mk[] = {"no", "yes", "square"};
        word(p, what, v, mk, 3, "yes, no or square", &e->marker);
        break;
    }
    default: break;
    }
}

/* "color.scrubbing = signal": the property while the state holds */
static void elem_state(parse_t *p, int idx, int key, char *flag, const char *what, char *v)
{
    layout_elem_t *e = &p->l->el[idx];
    int prop = -1;
    for (size_t i = 0; i < sizeof STATE_KEYS / sizeof STATE_KEYS[0]; i++)
        if (STATE_KEYS[i].key == key) prop = STATE_KEYS[i].prop;
    if (prop < 0) {
        fail(p, "%s: a state can change color, bg, border_color, opacity, text, file, x, y, right and bottom, not %s", what, KEYS[key].name);
        return;
    }
    /* (the cover's colour and ground are its square's, under the picture: its opacity, border and place change with a state) */
    if (e->kind == LK_COVER && (prop == LP_COLOR || prop == LP_BG)) {
        fail(p, "%s: a state can change the cover's opacity, border_color and place, not its %s", what, KEYS[key].name);
        return;
    }
    if (e->n_state == LAYOUT_MAX_STATES) { fail(p, "%s: at most %d lines like this for an element", what, LAYOUT_MAX_STATES); return; }
    layout_state_t st;
    memset(&st, 0, sizeof st);
    st.prop = (uint8_t)prop;
    int bad = p->bad, n = 0;
    cond(p, flag, &st.on);
    switch (prop) {
    case LP_COLOR:
    case LP_BG:
    case LP_BORDER_COLOR: color(p, what, v, &st.color); break;
    case LP_OPACITY: if (!number(p, what, v, 0, 100, &n)) st.v = (uint16_t)n; break;
    case LP_TEXT: if (!text_ok(p, what, v)) st.v = pool_add(p, v); break;
    case LP_FILE: if (!picture_ok(p, what, v)) st.v = pool_add(p, v); break;
    case LP_X: case LP_RIGHT: if (!number(p, what, v, 0, LAYOUT_SCREEN_W, &n)) st.v = (uint16_t)n; break;
    case LP_Y: case LP_BOTTOM: if (!number(p, what, v, 0, LAYOUT_SCREEN_H, &n)) st.v = (uint16_t)n; break;
    default: break;
    }
    if (bad == p->bad) e->state[e->n_state++] = st;
}

/* "[list] color.current = signal": a list's colour while a row's state holds */
static void list_state(parse_t *p, char *k, char *v)
{
    static const char *const which[LLC_N] = {"color", "value_color", "icon_color", "mark_color"};
    layout_t *l = p->l;
    char *dot = strchr(k, '.');
    *dot = '\0';
    int w = pick(k, which, LLC_N);
    char what[256];
    snprintf(what, sizeof what, "[list] %s.%s", k, dot + 1);
    if (w < 0) { fail(p, "%s: a row's state can change color, value_color, icon_color and mark_color", what); return; }
    if (l->list.n_state == LAYOUT_MAX_STATES) { fail(p, "%s: at most %d lines like this in [list]", what, LAYOUT_MAX_STATES); return; }
    layout_cond_t on;
    layout_color_t c;
    int bad = p->bad;
    cond(p, dot + 1, &on);
    color(p, what, v, &c);
    if (bad != p->bad) return;
    l->list.state[l->list.n_state].which = (uint8_t)w;
    l->list.state[l->list.n_state].on = on;
    l->list.state[l->list.n_state].color = c;
    l->list.n_state++;
}

static int find_elem(const layout_t *l, const char *id)
{
    for (int i = 0; i < l->n; i++) if (!strcmp(l->el[i].id, id)) return i;
    return -1;
}

/* The first element of a kind among the first n (-1: none), and how many of it they have */
static int first_kind(const layout_t *l, int kind, int n)
{
    for (int k = 0; k < n; k++) if (l->el[k].kind == kind) return k;
    return -1;
}

static int count_kind(const layout_t *l, int kind, int n)
{
    int c = 0;
    for (int k = 0; k < n; k++) c += l->el[k].kind == kind;
    return c;
}

/* What only shows once the whole file is read: an element with what it needs,
 * and the elements it names */
static void finish(parse_t *p)
{
    layout_t *l = p->l;
    int W, H;                                       /* (the area its elements are placed in) */
    layout_cell(l, &W, &H);
    for (int i = 0; i < l->n; i++) {
        layout_elem_t *e = &l->el[i];
        char what[64];
        snprintf(what, sizeof what, "[%s %s]", LAYOUT_KINDS[e->kind], e->id);
        p->line = e->line;
        for (int k = 0; k < e->n_state; k++) {      /* a place in a state: moved from its own */
            int pr = e->state[k].prop;
            int16_t own = pr == LP_X ? e->x : pr == LP_Y ? e->y : pr == LP_RIGHT ? e->right : pr == LP_BOTTOM ? e->bottom : 0;
            if (pr >= LP_X && pr <= LP_BOTTOM && own == LAYOUT_UNSET) {
                static const char *const nm[] = {"x", "y", "right", "bottom"};
                fail(p, "%s: %s.%s%s moves it from its own %s: give it %s", what, nm[pr - LP_X],
                     e->state[k].on.neg ? "!" : "", LAYOUT_FLAGS[e->state[k].on.flag], nm[pr - LP_X], nm[pr - LP_X]);
            }
        }
        if (p->ref_between[i][0]) {
            int a = find_elem(l, l->pool + p->ref_between[i][0]), b = find_elem(l, l->pool + p->ref_between[i][1]);
            if (a < 0 || b < 0 || a == i || b == i || l->el[a].kind != LK_TEXT || l->el[b].kind != LK_TEXT)
                fail(p, "%s between: the names of two other texts of this layout", what);
            else if (e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET)
                fail(p, "%s: between places it; leave y and bottom out", what);
            else if (e->h == LAYOUT_UNSET)
                fail(p, "%s: between needs its height (h, in px)", what);
            /* (one placed below another may be below this one: text_top would go round for ever) */
            else if (p->ref_between[a][0] || p->ref_between[b][0] || p->ref_below[a] || p->ref_below[b])
                fail(p, "%s between: two texts that have a place of their own (y or bottom), not between or below others", what);
            else { e->between[0] = (int8_t)a; e->between[1] = (int8_t)b; }
        }
        if (p->ref_below[i]) {
            int a = find_elem(l, l->pool + p->ref_below[i]);
            if (a < 0 || a >= i || (l->el[a].kind != LK_TEXT && l->el[a].kind != LK_BOX && l->el[a].kind != LK_IMAGE))
                fail(p, "%s below: the name of a text, box or picture before it in this layout", what);
            else if (e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET || p->ref_between[i][0])
                fail(p, "%s: below places it; leave y, bottom and between out", what);
            else e->below = (int8_t)a;
        }
        if (p->ref_right[i]) {
            int a = find_elem(l, l->pool + p->ref_right[i]);
            if (a < 0 || a >= i || l->el[a].kind != LK_TEXT)
                fail(p, "%s right_of: the name of a text before it in this layout", what);
            else if (e->x != LAYOUT_UNSET || e->right != LAYOUT_UNSET || e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET ||
                     p->ref_below[i])
                fail(p, "%s: right_of places it, across and down; leave x, right, y, bottom and below out", what);
            else e->right_of = (int8_t)a;
        }
        if (p->ref_level[i]) {
            int a = find_elem(l, l->pool + p->ref_level[i]);
            if (a < 0 || a >= i || l->el[a].kind != LK_TEXT)
                fail(p, "%s level_with: the name of a text before it in this layout", what);
            else if (e->y != LAYOUT_UNSET || e->bottom != LAYOUT_UNSET || p->ref_below[i] || p->ref_right[i])
                fail(p, "%s: level_with places it down the screen; leave y, bottom, below and right_of out", what);
            else e->level_with = (int8_t)a;
        }
        if (p->ref_gives[i]) {
            int a = find_elem(l, l->pool + p->ref_gives[i]);
            if (a < 0 || a == i || l->el[a].kind != LK_TEXT) fail(p, "%s gives_way_to: the name of another text of this layout", what);
            else e->gives_way = (int8_t)a;
        }
        if (p->ref_ends[i]) {
            int a = find_elem(l, l->pool + p->ref_ends[i]);
            if (a < 0 || a == i || (l->el[a].kind != LK_TEXT && l->el[a].kind != LK_ICONS))
                fail(p, "%s ends_before: the name of another text of this layout, or of its icons", what);
            else if (e->x == LAYOUT_UNSET || e->w != LAYOUT_UNSET || e->right != LAYOUT_UNSET)
                fail(p, "%s: ends_before gives its width, from x; leave w and right out", what);
            else e->ends_before = (int8_t)a;
        }
        if (p->ref_left[i]) {
            int a = find_elem(l, l->pool + p->ref_left[i]);
            if (a < 0 || l->el[a].kind != LK_TEXT) fail(p, "%s left_of: the name of a text of this layout", what);
            else if (e->x != LAYOUT_UNSET || e->right != LAYOUT_UNSET) fail(p, "%s: left_of places it; leave x and right out", what);
            else e->left_of = (int8_t)a;
        }
        if (e->kind == LK_BACKDROP) {
            /* the whole area unless it says less: from x (or 0) to right (or the edge), y (or 0) to bottom */
            if (e->x == LAYOUT_UNSET && e->right == LAYOUT_UNSET) e->x = 0;
            if (e->w == LAYOUT_UNSET && (e->x == LAYOUT_UNSET || e->right == LAYOUT_UNSET)) {
                if (e->x == LAYOUT_UNSET) e->x = 0;
                else e->right = 0;
            }
            if (e->y == LAYOUT_UNSET && e->bottom == LAYOUT_UNSET) e->y = 0;
            if (e->h == LAYOUT_UNSET && (e->y == LAYOUT_UNSET || e->bottom == LAYOUT_UNSET)) {
                if (e->y == LAYOUT_UNSET) e->y = 0;
                else e->bottom = 0;
            }
        }
        int has_w = e->w != LAYOUT_UNSET || (e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET) || e->ends_before >= 0;
        int has_h = e->h != LAYOUT_UNSET || (e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET);
        /* both ends given: the size between them, which must be there (x + right past the width left it below 0) */
        if (e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET && e->w == LAYOUT_UNSET && W - e->x - e->right < 1)
            fail(p, "%s: x %d and right %d leave it no width (the area is %d px wide)", what, e->x, e->right, W);
        if (e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET && e->h == LAYOUT_UNSET && H - e->y - e->bottom < 1)
            fail(p, "%s: y %d and bottom %d leave it no height (the area is %d px high)", what, e->y, e->bottom, H);
        if (e->x == LAYOUT_UNSET && e->right == LAYOUT_UNSET && !p->ref_left[i] && !p->ref_right[i])
            fail(p, "%s: where it is across the screen (x, or right)", what);
        if (e->y == LAYOUT_UNSET && e->bottom == LAYOUT_UNSET && e->between[0] < 0 && !p->ref_between[i][0] && !p->ref_below[i] &&
            !p->ref_right[i] && !p->ref_level[i])
            fail(p, "%s: where it is down the screen (y, or bottom)", what);
        if (e->border && !e->border_color.set) e->border_color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
        if (e->bg_to.set && !p->said_bg[i]) fail(p, "%s: bg_to is where its bg runs to: give it bg too", what);
        if (p->said_grad[i] && !e->bg_to.set && !e->color_to.set)
            fail(p, "%s: gradient is for a fill that runs from one colour to another (bg_to%s)", what, e->kind == LK_PROGRESS ? ", color_to" : "");
        /* the music's level: measured for Now Playing alone (while it shows one) */
        int src = e->kind == LK_IMAGE ? e->follow - 1 : e->kind == LK_PROGRESS || e->kind == LK_DIAL ? e->source : -1;
        if (src >= LSRC_LEVEL && l->screen != LAYOUT_NOWPLAYING)
            fail(p, "%s: source = %s is Now Playing's alone (the music's level is measured there)", what, LAYOUT_SOURCES[src]);
        switch (e->kind) {
        case LK_BOX:
            if (!has_w || !has_h) fail(p, "%s: a box needs its size (w and h)", what);
            if (!e->bg.set && !e->border) fail(p, "%s: a box needs a colour (bg) or a border", what);
            break;
        case LK_TEXT:
            if (!e->text && !p->said[i]) fail(p, "%s: what it says (text = ...)", what);
            if (e->face == LFACE_EXTRA && e->font != LFONT_PX) fail(p, "%s: face = extra needs its size in px (font = 40)", what);
            if (e->lines && (e->h != LAYOUT_UNSET || e->h_font >= 0 || e->between[0] >= 0 ||
                             (e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET)))
                fail(p, "%s: lines works out its height, from y down (or from bottom up); leave h and between out, "
                        "and give y or bottom, not both", what);
            else if (e->lines && !has_w) fail(p, "%s: a text of several lines needs its width (w)", what);
            else if (e->lines) e->wrap = 1;
            if (e->wrap && !has_h && !e->lines) fail(p, "%s: a wrapped text needs how tall it is (lines, or h in px)", what);
            if (e->wrap && !e->lines && !has_w) fail(p, "%s: a wrapped text needs its width (w)", what);
            if (e->wrap && e->h_font >= 0) fail(p, "%s: h as a text size is for one line; a wrapped text needs h in px", what);
            if (e->overflow == LOVER_SCROLL && !has_w) fail(p, "%s: a scrolling text needs its width (w)", what);
            if (e->overflow == LOVER_SCROLL && e->wrap) fail(p, "%s: a text scrolls or wraps, not both", what);
            break;
        case LK_IMAGE:
            if (!e->file && !p->said[i]) fail(p, "%s: its picture (file = name.png)", what);
            if (e->fps && !e->frames) fail(p, "%s: fps is for a strip of frames (frames = 2 to 32)", what);
            if (e->follow && !e->frames) fail(p, "%s: source is for a strip of frames (frames = 2 to 32)", what);
            else if (e->follow && e->fps && !e->steps)
                fail(p, "%s: a strip moves by fps or follows its source; both at once take steps (its rows, down)", what);
            if (e->steps && !(e->frames && e->fps && e->follow))
                fail(p, "%s: steps is for a strip that turns and follows a value at once: frames, fps and source with it", what);
            else if (e->steps && e->columns) fail(p, "%s: a strip with steps has its frames across and its steps down: leave columns out", what);
            if (e->frames && !e->fps && !e->follow) e->fps = 4;
            if (e->columns && !e->frames) fail(p, "%s: columns is for a strip of frames (frames = 2 to 32)", what);
            else if (e->columns > e->frames) fail(p, "%s: columns %d, more than its %d frames", what, e->columns, e->frames);
            if (e->frames && !e->columns) e->columns = e->frames;
            break;
        case LK_COVER: {
            int k = first_kind(l, LK_COVER, i);
            if (k >= 0) fail(p, "%s: a layout has one cover ([cover %s] is it)", what, l->el[k].id);
            break;
        }
        case LK_BACKDROP: {
            int k = first_kind(l, LK_BACKDROP, i);
            if (k >= 0) fail(p, "%s: a layout has one backdrop ([backdrop %s] is it)", what, l->el[k].id);
            break;
        }
        case LK_PROGRESS:
            if (e->style == LSTYLE_TEXT) {             /* written in characters: as wide as w, a line of its font high */
                if (!has_w) fail(p, "%s: a bar in characters needs its width (w)", what);
                if (e->face == LFACE_EXTRA && e->font != LFONT_PX) fail(p, "%s: face = extra needs its size in px (font = 40)", what);
                if (e->bg_to.set || e->color_to.set || p->said_grad[i])
                    fail(p, "%s: a bar in characters is in its two colours: color_to, bg_to and gradient are a drawn bar's", what);
                if (e->direction != LDIR_RIGHT) fail(p, "%s: a bar in characters fills towards the right (direction = right)", what);
            } else {
                /* (a bar of pictures: the pictures' size, checked with them, unless w and h say it) */
                if ((!has_w || !has_h) && !e->bar_image && !e->bar_bg) fail(p, "%s: a progress bar needs its size (w and h)", what);
                if (e->chars || p->said_font[i]) fail(p, "%s: chars, font and face are for a bar in characters (style = text)", what);
            }
            if ((e->bar_image || e->bar_bg) && (e->style == LSTYLE_SEGMENTS || e->style == LSTYLE_TEXT))
                fail(p, "%s: a bar of pictures (image, bg_image) is cut where it has got to: style = %s has none", what,
                     e->style == LSTYLE_TEXT ? "text" : "segments");
            if (e->bar_image && e->color_to.set) fail(p, "%s: color_to is for a part done in colours: image draws it", what);
            if (e->bar_bg && e->bg_to.set) fail(p, "%s: bg_to is for a track in colours: bg_image draws it", what);
            if (e->peak && e->source < LSRC_LEVEL)
                fail(p, "%s: peak is for a bar of the music's level (source = level, level_left or level_right)", what);
            else if (e->peak && e->style == LSTYLE_TEXT) fail(p, "%s: peak is for a drawn bar: a bar in characters has none", what);
            else if (e->peak && (e->bar_image || e->bar_bg)) fail(p, "%s: peak is for a bar in colours: a bar of pictures has none", what);
            if (l->screen == LAYOUT_HEADER && e->source == LSRC_POSITION)
                fail(p, "%s: in the header a bar shows the battery or the volume (source = battery or volume)", what);
            /* (each may be 64 segments, an object each: a few bars, not 48) */
            if (count_kind(l, LK_PROGRESS, i + 1) == LAYOUT_MAX_BARS + 1) fail(p, "%s: at most %d progress bars in a layout", what, LAYOUT_MAX_BARS);
            break;
        case LK_DIAL:
            if (e->w == LAYOUT_UNSET) fail(p, "%s: a dial needs its size (size)", what);
            else if (e->dot * 2 > e->w) fail(p, "%s: a dot of %d px in a dial of %d", what, e->dot, e->w);
            else if (e->hand == LHAND_NEEDLE && e->inner * 2 >= e->w) fail(p, "%s: a needle from %d px out, in a dial of %d", what, e->inner, e->w);
            if (e->from == e->to) fail(p, "%s: from and to are the same angle", what);
            else if (abs(e->to - e->from) > 360) fail(p, "%s: from %d to %d is more than a turn", what, e->from, e->to);
            if (l->screen == LAYOUT_HEADER && e->source == LSRC_POSITION)
                fail(p, "%s: in the header a dial shows the battery or the volume (source = battery or volume)", what);
            break;
        case LK_METER: {
            /* (its size: w and h, or what x and right, y and bottom leave between them) */
            int cw, ch;
            layout_cell(l, &cw, &ch);
            int mw = e->w != LAYOUT_UNSET ? e->w : cw - e->x - e->right, mh = e->h != LAYOUT_UNSET ? e->h : ch - e->y - e->bottom;
            if (!has_w || !has_h) fail(p, "%s: a meter needs its size (w and h)", what);
            else if (e->bars + (e->bars - 1) * e->gap > mw)
                fail(p, "%s: %d bars %d px apart need %d px across; it is %d", what, e->bars, e->gap, e->bars + (e->bars - 1) * e->gap, mw);
            else if (e->segments && e->segments * 2 - 1 > mh)
                fail(p, "%s: %d segments need %d px down; it is %d", what, e->segments, e->segments * 2 - 1, mh);
            if (count_kind(l, LK_METER, i + 1) == LAYOUT_MAX_METERS + 1) fail(p, "%s: at most %d meters in a layout", what, LAYOUT_MAX_METERS);
            break;
        }
        case LK_ICONS: {
            if (l->screen == LAYOUT_NOWPLAYING && !l->no_header)
                fail(p, "%s: the status icons are the header's; on Now Playing they need [screen] header = hide", what);
            int k = first_kind(l, LK_ICONS, i);
            if (k >= 0) fail(p, "%s: a header has one row of icons ([icons %s] is it)", what, l->el[k].id);
            break;
        }
        default: break;
        }
    }
    p->line = 0;
}

/* The screen's and the selection's fills that run from one colour to another: from a bg said, and a
 * selection's only where it fills (each said at its line) */
static void fills(parse_t *p)
{
    layout_t *l = p->l;
    static const char *const styles[] = {"theme", "pill", "bar", "outline", "underline", "lines", "none"};
    if ((p->line = p->screen_to_line) && l->bg_to.set && !p->screen_bg) fail(p, "[screen] bg_to is where its bg runs to: give it bg too");
    if ((p->line = p->screen_grad) && !l->bg_to.set) fail(p, "[screen] gradient is for a bg that runs to bg_to");
    if ((p->line = p->sel_to_line) && l->list.sel_bg_to.set) {
        if (!p->sel_bg) fail(p, "[selection] bg_to is where its bg runs to: give it bg too");
        else if (l->list.sel_style >= LSEL_OUTLINE)
            fail(p, "[selection] bg_to: style = %s has no fill (a gradient is for theme, pill and bar)", styles[l->list.sel_style]);
    }
    if ((p->line = p->sel_grad) && !l->list.sel_bg_to.set) fail(p, "[selection] gradient is for a bg that runs to bg_to");
    p->line = 0;
}

/* (what rows may be on Home, said where a list's may not) */
#define TILE_ROWS_TOO(screen) ((screen) == LAYOUT_HOME || (screen) == LAYOUT_ALBUMS ? " (2 to 4 with tiles)" : "")
_Static_assert(LAYOUT_TILE_ROWS_MIN == 2 && LAYOUT_TILE_ROWS_MAX == 4, "TILE_ROWS_TOO says them");

/* A list's rows a screen, now that it is known whether they are rows of tiles; and the tiles' size */
static void list_rows(parse_t *p)
{
    layout_t *l = p->l;
    int line = p->line;
    p->line = p->rows_line;
    if (l->list.tiles && !p->rows_line) l->list.rows = LAYOUT_TILE_ROWS;
    else if (l->list.tiles && l->list.rows > LAYOUT_TILE_ROWS_MAX) {
        fail(p, "[list] rows = %d with tiles: a whole number from %d to %d", l->list.rows, LAYOUT_TILE_ROWS_MIN, LAYOUT_TILE_ROWS_MAX);
        l->list.rows = LAYOUT_TILE_ROWS;
    } else if (!l->list.tiles && p->rows_line && l->list.rows < LAYOUT_ROWS_MIN) {
        fail(p, "[list] rows = %d: a whole number from %d to %d%s", l->list.rows, LAYOUT_ROWS_MIN, LAYOUT_ROWS_MAX, TILE_ROWS_TOO(l->screen));
        l->list.rows = 5;
    }
    p->line = p->face_line;
    if (l->list.face == LFACE_EXTRA && l->list.font != LFONT_PX && l->list.value_font != LFONT_PX)
        fail(p, "[list] face = extra needs font or value_font in px (font = 20)");
    p->line = line;
    int w, h;
    layout_tile(l, &w, &h);
    if (l->list.tiles && (w < LAYOUT_TILE_MIN_W || h < LAYOUT_TILE_MIN_H))
        fail(p, "[list] tiles = %d and rows = %d leave tiles of %d x %d px: at least %d x %d (fewer tiles across or rows, "
                "or a smaller margin, gap or top)", l->list.tiles, l->list.rows, w, h, LAYOUT_TILE_MIN_W, LAYOUT_TILE_MIN_H);
}

/* A list's own parts before its layout says anything of them: Fathom's own rows */
static void list_defaults(layout_t *l)
{
    l->list.rows = 5;
    l->list.gap = 4;
    l->list.margin_l = l->list.margin_r = 6;
    l->list.font = LFONT_BODY;
    l->list.value_font = LFONT_VALUE;
    l->list.color = (layout_color_t){1, LCOL_TEXT, 0};
    l->list.value_color = l->list.icon_color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
    l->list.mark_color = (layout_color_t){1, LCOL_SIGNAL, 0};
    l->list.artist_color = (layout_color_t){1, LCOL_ARTIST, 0};
    l->list.selected_color = (layout_color_t){1, LCOL_SELECT_FG, 0};
    l->list.sel_bg = (layout_color_t){1, LCOL_SELECT_BG, 0};
    l->list.sel_radius = LAYOUT_RADIUS_THEME;
    l->list.sel_line = 2;
    l->list.tile_pad = LAYOUT_TILE_PAD;
    l->list.sel_edge_w = l->list.mark_edge_w = 3;
    l->list.sel_edge_color = (layout_color_t){1, LCOL_SIGNAL, 0};
    l->list.sb_color = (layout_color_t){1, LCOL_TEXT_MUTED, 0};
    l->list.sb_opacity = 60;
    l->list.sb_w = 3;
    l->list.sb_right = 1;
    l->list.sb_radius = 2;
    l->list.sb_x = 6;
    l->list.text_left = LAYOUT_TEXT_LEFT_STD;
    l->list.plain_left = LAYOUT_TEXT_LEFT_STD;
    l->list.sb_len = LAYOUT_UNSET;              /* (across: to as far from the right as x is from the left) */
    /* ([pane]: placed by the layout, nothing until then) */
    l->pane.x = l->pane.y = l->pane.w = l->pane.h = LAYOUT_UNSET;
    l->pane.border_color = (layout_color_t){1, LCOL_SURFACE, 0};
    l->pane.color = (layout_color_t){1, LCOL_TEXT, 0};
    l->pane.font = LFONT_BODY;
}

/* The sections a layout has: [layout], [screen], a list's [list], [selection] and [scrollbar], and
 * an element's; SEC_SKIP, one refused (its lines say nothing more) */
enum { SEC_NONE, SEC_LAYOUT, SEC_SCREEN, SEC_LIST, SEC_SELECTION, SEC_SCROLLBAR, SEC_ELEM, SEC_SKIP,
       SEC_ICON_IMAGES, SEC_PANE };

/* A section's line, "[kind name]" (t, trimmed): the section it starts. An element's is made here:
 * *cur is its number, and what its "[kind name]" for messages. */
static int section(parse_t *p, char *t, int *cur, char *what, size_t whatcap)
{
    layout_t *l = p->l;
    int is_list = layout_is_list(l->screen);
    char *end = strchr(t, ']');
    if (!end || end[1]) { fail(p, "a section is written [kind name], alone on its line"); return SEC_SKIP; }
    *end = '\0';
    char *name = trim(t + 1);
    if (!strcmp(name, "layout")) return SEC_LAYOUT;
    if (!strcmp(name, "screen")) return SEC_SCREEN;
    if (is_list && !strcmp(name, "list")) return SEC_LIST;
    if (is_list && !strcmp(name, "selection")) return SEC_SELECTION;
    if (is_list && !strcmp(name, "scrollbar")) return SEC_SCROLLBAR;
    if (is_list && !strcmp(name, "icon_images")) return SEC_ICON_IMAGES;
    if (is_list && !strcmp(name, "pane")) {
        if (l->screen != LAYOUT_HOME) { fail(p, "[pane]: Home's alone (home.layout)"); return SEC_SKIP; }
        if (!l->pane.on) l->pane.line = p->line;
        l->pane.on = 1;
        return SEC_PANE;
    }
    char *sp = name;
    while (*sp && !isspace((unsigned char)*sp)) sp++;
    char *id = *sp ? trim(sp + 1) : sp;
    *sp = '\0';
    int kind = pick(name, LAYOUT_KINDS, LK_N);
    if (kind < 0) { fail(p, "[%s]: not a kind of element (%s)", name, names(LAYOUT_KINDS, LK_N)); return SEC_SKIP; }
    if (!(KIND_WHERE[kind] & p->where)) {
        fail(p, "[%s %s]: %s", name, id, (p->where & WHERE_LIST) ? "a list's layout has boxes and pictures; its texts are Fathom's"
                                         : kind == LK_COVER ? "the cover is Now Playing's"
                                         : kind == LK_METER ? "a meter is Now Playing's"
                                         : kind == LK_DIAL ? "a dial is Now Playing's or the header's"
                                         : kind == LK_BACKDROP ? "a backdrop is Now Playing's" : "the status icons are the header's");
        return SEC_SKIP;
    }
    int ok = *id && strlen(id) < sizeof l->el[0].id;
    for (const char *c = id; *c; c++) ok = ok && (isalnum((unsigned char)*c) || *c == '_' || *c == '-');
    if (!ok) { fail(p, "[%s %s]: an element needs a name of its own, of letters, digits, _ and -", name, id); return SEC_SKIP; }
    if (find_elem(l, id) >= 0) { fail(p, "[%s %s]: there is an element named %s already", name, id, id); return SEC_SKIP; }
    if (l->n == LAYOUT_MAX_ELEMS) { fail(p, "more than %d elements", LAYOUT_MAX_ELEMS); return SEC_SKIP; }
    if ((p->where & WHERE_LIST) && l->n == LAYOUT_MAX_DECOR) {
        fail(p, "more than %d boxes and pictures in a row", LAYOUT_MAX_DECOR);
        return SEC_SKIP;
    }
    *cur = l->n++;
    elem_defaults(&l->el[*cur], kind);
    snprintf(l->el[*cur].id, sizeof l->el[*cur].id, "%s", id);
    l->el[*cur].line = (uint16_t)p->line;
    snprintf(what, whatcap, "[%s %s]", name, id);
    return SEC_ELEM;
}

/* [layout] format: 1 if the file is written for a newer Fathom (nothing more of it is read: its
 * keys may mean other things) */
static int layout_key(parse_t *p, const char *k, const char *v)
{
    int f = 0;
    if (strcmp(k, "format")) { fail(p, "[layout] has no %s (it has: format)", k); return 0; }
    if (number(p, "[layout] format", v, 1, 9999, &f)) return 0;
    p->l->format = f;
    if (f <= LAYOUT_FORMAT) return 0;
    fail(p, "written for a newer Fathom (layout format %d; this one reads %d)", f, LAYOUT_FORMAT);
    return 1;
}

static void screen_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    layout_screen_t screen = l->screen;
    if (!strcmp(k, "bg") && !strcmp(v, "none") && (screen == LAYOUT_HEADER || screen == LAYOUT_FOOTER))
        l->bg.set = 0, p->screen_bg = 0;              /* (what is behind shows) */
    else if (!strcmp(k, "bg")) { color(p, "[screen] bg", v, &l->bg); p->screen_bg = 1; }
    else if (!strcmp(k, "bg_to")) { color(p, "[screen] bg_to", v, &l->bg_to); p->screen_to_line = p->line; }
    else if (!strcmp(k, "gradient")) { gradient(p, "[screen] gradient", v, &l->grad_h); p->screen_grad = p->line; }
    else if (!strcmp(k, "image")) { if (!picture_ok(p, "[screen] image", v)) l->image = pool_add(p, v); }
    else if (!strcmp(k, "header")) {             /* Now Playing on the whole screen, its header not drawn */
        static const char *const o[] = {"show", "hide"};
        if (screen != LAYOUT_NOWPLAYING) fail(p, "[screen] header = %s: only Now Playing's layout hides the header", v);
        else word(p, "[screen] header", v, o, 2, "show or hide", &l->no_header);
    }
    else if (!strcmp(k, "volume")) {             /* Now Playing shows the volume itself: no pop-up over it */
        static const char *const o[] = {"popup", "layout"};
        if (screen != LAYOUT_NOWPLAYING) fail(p, "[screen] volume = %s: only Now Playing's layout shows the volume itself", v);
        else word(p, "[screen] volume", v, o, 2, "popup or layout", &l->own_volume);
    }
    else if (!strcmp(k, "height") && screen == LAYOUT_FOOTER)   /* the footer's px, at the foot of the lists */
        number_u8(p, "[screen] height", v, 12, 80, &l->footer_h);
    /* the header's px on every screen, at the top or the foot, or none at all (every screen's area follows it) */
    else if (!strcmp(k, "height") && screen == LAYOUT_HEADER) {
        number_u8(p, "[screen] height", v, LAYOUT_HEADER_H_MIN, LAYOUT_HEADER_H_MAX, &l->header.h);
        p->hdr_h_line = p->line;
    }
    else if (!strcmp(k, "place") && screen == LAYOUT_HEADER) {
        static const char *const o[] = {"top", "bottom"};
        word(p, "[screen] place", v, o, 2, "top or bottom", &l->header.bottom);
        p->hdr_place_line = p->line;
    }
    else if (!strcmp(k, "show") && screen == LAYOUT_HEADER) {
        uint8_t on = 1;
        if (!yes_no(p, "[screen] show", v, &on)) l->header.off = !on;
    }
    else fail(p, "[screen] has no %s (it has: bg, bg_to, gradient, image%s)", k, screen == LAYOUT_NOWPLAYING ? ", header, volume"
                                                               : screen == LAYOUT_FOOTER ? ", height"
                                                               : screen == LAYOUT_HEADER ? ", height, place, show" : "");
}

/* The header's height and place said with show = no: there is no header for them (each said at its line) */
static void header_keys(parse_t *p)
{
    layout_t *l = p->l;
    if (!l->header.off) return;
    if ((p->line = p->hdr_h_line)) fail(p, "[screen] height: the header has show = no (none on any screen): leave height out");
    if ((p->line = p->hdr_place_line)) fail(p, "[screen] place: the header has show = no (none on any screen): leave place out");
    p->line = 0;
}

static void list_key(parse_t *p, char *k, char *v)
{
    layout_t *l = p->l;
    layout_screen_t screen = l->screen;
    int n = 0;
    if (!strcmp(k, "rows")) {
        /* (2 to 4 with tiles, which may come after it: checked together at the end) */
        if (!whole(v, LAYOUT_TILE_ROWS_MIN, LAYOUT_ROWS_MAX, &n))
            fail(p, "[list] rows = %s: a whole number from %d to %d%s", v, LAYOUT_ROWS_MIN, LAYOUT_ROWS_MAX, TILE_ROWS_TOO(screen));
        else { l->list.rows = (uint8_t)n; p->rows_line = p->line; }
    }
    else if (!strcmp(k, "gap")) number_u8(p, "[list] gap", v, 0, 12, &l->list.gap);
    else if (!strcmp(k, "margin")) { if (!number(p, "[list] margin", v, 0, 40, &n)) l->list.margin_l = l->list.margin_r = (uint8_t)n; }
    else if (!strcmp(k, "margin_left")) number_u8(p, "[list] margin_left", v, 0, LAYOUT_MARGIN_MAX, &l->list.margin_l);
    else if (!strcmp(k, "margin_right")) number_u8(p, "[list] margin_right", v, 0, LAYOUT_MARGIN_MAX, &l->list.margin_r);
    else if (!strcmp(k, "top")) number_u8(p, "[list] top", v, 0, 40, &l->list.top);
    else if (!strcmp(k, "bottom")) number_u8(p, "[list] bottom", v, 0, 80, &l->list.bottom);
    else if (!strcmp(k, "detail")) {
        static const char *const where[] = {"right", "below"};
        word(p, "[list] detail", v, where, 2, "right or below", &l->list.detail_below);
    }
    else if (!strcmp(k, "font")) font(p, "[list] font", v, &l->list.font, &l->list.font_px);
    else if (!strcmp(k, "value_font")) font(p, "[list] value_font", v, &l->list.value_font, &l->list.value_font_px);
    else if (!strcmp(k, "face")) { if (!face(p, "[list] face", v, &l->list.face)) p->face_line = p->line; }
    else if (strchr(k, '.')) list_state(p, k, v);
    else if (!strcmp(k, "color")) color(p, "[list] color", v, &l->list.color);
    else if (!strcmp(k, "value_color")) { color(p, "[list] value_color", v, &l->list.value_color); l->list.value_said = 1; }
    else if (!strcmp(k, "artist_color")) { color(p, "[list] artist_color", v, &l->list.artist_color); l->list.artist_said = 1; }
    else if (!strcmp(k, "icon_color")) color(p, "[list] icon_color", v, &l->list.icon_color);
    else if (!strcmp(k, "mark_color")) color(p, "[list] mark_color", v, &l->list.mark_color);
    else if (!strcmp(k, "selected_color")) color(p, "[list] selected_color", v, &l->list.selected_color);
    else if (!strcmp(k, "tiles") && screen != LAYOUT_HOME && screen != LAYOUT_ALBUMS)
        fail(p, "[list] tiles: Home's and the albums' alone (home.layout, albums.layout); the other lists are rows");
    else if (!strcmp(k, "tiles")) {
        static const char *const across[] = {"0", "2", "3", "4"};   /* (4 across: the albums' covers alone) */
        uint8_t w = 0;
        if (!word(p, "[list] tiles", v, across, screen == LAYOUT_ALBUMS ? 4 : 3,
                  screen == LAYOUT_ALBUMS ? "2, 3 or 4 (covers across), or 0 (rows)" : "2 or 3 (tiles across), or 0 (rows)", &w))
            l->list.tiles = (uint8_t)(w ? w + 1 : 0);
    }
    else if (!strcmp(k, "cover") && !strcmp(v, "no")) l->list.no_covers = 1;
    else if (!strcmp(k, "cover") && !digits(v))
        fail(p, "[list] cover = %s: px from %d to %d, or no", v, LAYOUT_COVER_MIN, LAYOUT_COVER_MAX);
    else if (!strcmp(k, "cover")) number_u8(p, "[list] cover", v, LAYOUT_COVER_MIN, LAYOUT_COVER_MAX, &l->list.cover);
    else if (!strcmp(k, "cover_radius") && !strcmp(v, "pill")) l->list.cover_radius = 255;
    else if (!strcmp(k, "cover_radius") && !digits(v))
        fail(p, "[list] cover_radius = %s: px from 0 to %d, or pill", v, LAYOUT_COVER_MAX / 2);
    else if (!strcmp(k, "cover_radius")) { if (!number(p, "[list] cover_radius", v, 0, LAYOUT_COVER_MAX / 2, &n)) l->list.cover_radius = (uint8_t)(n + 1); }
    else if (!strcmp(k, "number")) yes_no(p, "[list] number", v, &l->list.number);
    else if (!strcmp(k, "mark_image")) { if (!picture_ok(p, "[list] mark_image", v)) l->list.mark_image = pool_add(p, v); }
    else if (!strcmp(k, "mark_paused")) { if (!picture_ok(p, "[list] mark_paused", v)) l->list.mark_paused = pool_add(p, v); }
    else if (!strcmp(k, "mark_edge")) edge(p, "[list] mark_edge", v, &l->list.mark_edge);
    else if (!strcmp(k, "mark_edge_w")) number_u8(p, "[list] mark_edge_w", v, 1, 8, &l->list.mark_edge_w);
    else if (!strcmp(k, "text_right")) number_i16(p, "[list] text_right", v, -10, 120, &l->list.text_right);
    else if (!strcmp(k, "plain_left")) number_u8(p, "[list] plain_left", v, 0, 40, &l->list.plain_left);
    else if (!strcmp(k, "text_left")) number_u8(p, "[list] text_left", v, 0, 40, &l->list.text_left);
    else if ((!strcmp(k, "tile_icon") || !strcmp(k, "tile_top") || !strcmp(k, "tile_pad") || !strcmp(k, "tile_wrap") ||
              !strcmp(k, "tile_line_space")) && screen != LAYOUT_HOME && (screen != LAYOUT_ALBUMS || !strcmp(k, "tile_icon")))
        fail(p, "[list] %s: Home's tiles alone (home.layout, with tiles)%s", k,
             screen == LAYOUT_ALBUMS ? ": the albums' covers are as large as their tiles hold" : "");
    else if (!strcmp(k, "tile_name") && screen != LAYOUT_ALBUMS)
        fail(p, "[list] tile_name: the albums' grid alone (albums.layout, with tiles)");
    else if (!strcmp(k, "tile_name")) {
        uint8_t on = 1;
        if (!yes_no(p, "[list] tile_name", v, &on)) l->grid_no_name = !on;
    }
    else if (!strcmp(k, "tile_top")) number_u8(p, "[list] tile_top", v, 0, 60, &l->list.tile_top);
    else if (!strcmp(k, "tile_pad")) number_u8(p, "[list] tile_pad", v, 0, 40, &l->list.tile_pad);
    else if (!strcmp(k, "tile_wrap")) yes_no(p, "[list] tile_wrap", v, &l->list.tile_wrap);
    else if (!strcmp(k, "tile_line_space")) {
        if (!number(p, "[list] tile_line_space", v, -8, 12, &n)) l->list.tile_line_space = (int8_t)n;
    }
    else if (!strcmp(k, "tile_icon")) number_u8(p, "[list] tile_icon", v, LAYOUT_TILE_ICON_MIN, LAYOUT_TILE_ICON_MAX, &l->list.tile_icon);
    else if (!strcmp(k, "icons") || !strcmp(k, "mark")) {
        uint8_t on = 1;
        yes_no(p, k[0] == 'i' ? "[list] icons" : "[list] mark", v, &on);
        if (k[0] == 'i') l->list.no_icons = !on; else l->list.no_mark = !on;
    }
    else fail(p, "[list] has no %s (it has: rows, gap, margin, margin_left, margin_right, top, bottom, detail, font, value_font, face, color, value_color, "
                 "artist_color, icon_color, mark_color, selected_color, cover, cover_radius, number, icons, mark, mark_image, mark_paused, mark_edge, mark_edge_w, text_right, text_left, plain_left%s)", k,
                 screen == LAYOUT_HOME ? ", tiles, tile_icon, tile_top, tile_pad, tile_wrap, tile_line_space"
                 : screen == LAYOUT_ALBUMS ? ", tiles, tile_top, tile_pad, tile_wrap, tile_line_space, tile_name" : "");
}

static void selection_key(parse_t *p, const char *k, const char *v)
{
    static const char *const styles[] = {"theme", "pill", "bar", "outline", "underline", "lines", "none"};
    layout_t *l = p->l;
    if (!strcmp(k, "style")) choice(p, "[selection] style", v, styles, 7, &l->list.sel_style);
    else if (!strcmp(k, "line")) number_u8(p, "[selection] line", v, 1, 6, &l->list.sel_line);
    else if (!strcmp(k, "edge")) edge(p, "[selection] edge", v, &l->list.sel_edge);
    else if (!strcmp(k, "edge_w")) number_u8(p, "[selection] edge_w", v, 1, 8, &l->list.sel_edge_w);
    else if (!strcmp(k, "edge_color")) color(p, "[selection] edge_color", v, &l->list.sel_edge_color);
    else if (!strcmp(k, "slice")) number_u8(p, "[selection] slice", v, 0, 40, &l->list.sel_slice);
    else if (!strcmp(k, "bold")) yes_no(p, "[selection] bold", v, &l->list.sel_bold);
    else if (!strcmp(k, "indent")) number_u8(p, "[selection] indent", v, 0, 40, &l->list.sel_indent);
    else if (!strcmp(k, "size")) number_u8(p, "[selection] size", v, 8, 120, &l->list.sel_size);
    else if (!strcmp(k, "bg")) { color(p, "[selection] bg", v, &l->list.sel_bg); p->sel_bg = 1; }
    else if (!strcmp(k, "bg_to")) { color(p, "[selection] bg_to", v, &l->list.sel_bg_to); p->sel_to_line = p->line; }
    else if (!strcmp(k, "gradient")) { gradient(p, "[selection] gradient", v, &l->list.sel_grad_h); p->sel_grad = p->line; }
    else if (!strcmp(k, "radius")) radius(p, "[selection] radius", v, &l->list.sel_radius);
    else if (!strcmp(k, "image")) { if (!picture_ok(p, "[selection] image", v)) l->list.sel_image = pool_add(p, v); }
    else fail(p, "[selection] has no %s (it has: style, bg, bg_to, gradient, radius, image, slice, line, edge, edge_w, edge_color, bold, "
                 "indent, size)", k);
}

enum { SB_SAID_RIGHT = 1, SB_SAID_ACROSS = 2 };   /* ([scrollbar] right; x, y, length or thumb) */

static void scrollbar_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    if (!strcmp(k, "color")) color(p, "[scrollbar] color", v, &l->list.sb_color);
    else if (!strcmp(k, "opacity")) number_u8(p, "[scrollbar] opacity", v, 0, 100, &l->list.sb_opacity);
    else if (!strcmp(k, "w")) number_u8(p, "[scrollbar] w", v, 1, 12, &l->list.sb_w);
    else if (!strcmp(k, "right")) { number_u8(p, "[scrollbar] right", v, 0, 40, &l->list.sb_right); l->list.sb_said |= SB_SAID_RIGHT; }
    else if (!strcmp(k, "direction")) {
        if (!strcmp(v, "vertical")) l->list.sb_across = 0;
        else if (!strcmp(v, "horizontal")) l->list.sb_across = 1;
        else fail(p, "[scrollbar] direction = %s: vertical or horizontal", v);
    } else if (!strcmp(k, "x")) { number_i16(p, "[scrollbar] x", v, 0, LAYOUT_SCREEN_W - 16, &l->list.sb_x); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "y")) { number_i16(p, "[scrollbar] y", v, 0, layout_area_h() - 1, &l->list.sb_y); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "length")) { number_i16(p, "[scrollbar] length", v, 16, LAYOUT_SCREEN_W, &l->list.sb_len); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "thumb")) { number_i16(p, "[scrollbar] thumb", v, 4, LAYOUT_SCREEN_W, &l->list.sb_thumb); l->list.sb_said |= SB_SAID_ACROSS; }
    else if (!strcmp(k, "radius")) {
        if (!strcmp(v, "pill")) l->list.sb_radius = LAYOUT_RADIUS_PILL;
        else number_i16(p, "[scrollbar] radius", v, 0, 6, &l->list.sb_radius);
    } else if (!strcmp(k, "show")) {
        uint8_t on = 1;
        yes_no(p, "[scrollbar] show", v, &on);
        l->list.sb_hide = !on;
    } else fail(p, "[scrollbar] has no %s (it has: color, opacity, w, right, radius, show, direction, x, y, length, thumb)", k);
}

/* [scrollbar] direction = horizontal: x, y, length and thumb, its track in the screen's width and the area's height;
 * right is a vertical bar's, and those a horizontal one's */
static void scrollbar_finish(parse_t *p)
{
    layout_t *l = p->l;
    p->line = 0;
    if (!l->list.sb_across) {
        if (l->list.sb_said & SB_SAID_ACROSS) fail(p, "[scrollbar]: x, y, length and thumb are for a bar across (direction = horizontal)");
        return;
    }
    if (l->list.sb_said & SB_SAID_RIGHT) fail(p, "[scrollbar]: right is for a bar down the side (direction = vertical): across, x and length place it");
    if (l->list.sb_len == LAYOUT_UNSET) l->list.sb_len = (int16_t)(LAYOUT_SCREEN_W - 2 * l->list.sb_x);
    if (l->list.sb_len < 16) fail(p, "[scrollbar]: x = %d leaves a track of %d px: 16 at least", l->list.sb_x, l->list.sb_len);
    else if (l->list.sb_x + l->list.sb_len > LAYOUT_SCREEN_W)
        fail(p, "[scrollbar]: x = %d and length = %d end past the screen's %d px", l->list.sb_x, l->list.sb_len, LAYOUT_SCREEN_W);
    else if (l->list.sb_thumb > l->list.sb_len) fail(p, "[scrollbar]: a thumb of %d px on a track of %d", l->list.sb_thumb, l->list.sb_len);
    if (l->list.sb_y + l->list.sb_w > layout_area_h())
        fail(p, "[scrollbar]: y = %d and w = %d end below the area's %d px", l->list.sb_y, l->list.sb_w, layout_area_h());
}

/* [icon_images]: "albums = disc.png", a picture of the theme's for one of Fathom's icons, and tint. A name that
 * isn't an icon is warned of (layout_validate), not refused: a newer Fathom's icon in an older one */
static void icon_images_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    char what[96];
    if (!strcmp(k, "tint")) { yes_no(p, "[icon_images] tint", v, &l->icon_tint); return; }
    int i = pick(k, LAYOUT_ICON_IMAGES, LII_N);
    if (i < 0) {
        if (l->n_icon_unknown < LAYOUT_ICON_UNKNOWN_MAX) l->icon_unknown[l->n_icon_unknown] = pool_add(p, k);
        if (l->n_icon_unknown < 255) l->n_icon_unknown++;
        return;
    }
    snprintf(what, sizeof what, "[icon_images] %s", k);
    if (!picture_ok(p, what, v)) l->icon_image[i] = pool_add(p, v);
}

/* [pane] (Home's): its place and size in Home's area (320 x 212 under the standard header), what it shows, its box,
 * and a line under its picture */
static void pane_key(parse_t *p, const char *k, const char *v)
{
    layout_t *l = p->l;
    static const char *const shows[] = {"playing", "selected"};
    if (!strcmp(k, "x")) number_i16(p, "[pane] x", v, 0, LAYOUT_SCREEN_W - 1, &l->pane.x);
    else if (!strcmp(k, "y")) number_i16(p, "[pane] y", v, 0, layout_area_h() - 1, &l->pane.y);
    else if (!strcmp(k, "w")) number_i16(p, "[pane] w", v, 1, LAYOUT_SCREEN_W, &l->pane.w);
    else if (!strcmp(k, "h")) number_i16(p, "[pane] h", v, 1, layout_area_h(), &l->pane.h);
    else if (!strcmp(k, "show")) word(p, "[pane] show", v, shows, 2, "playing or selected", &l->pane.show);
    else if (!strcmp(k, "size")) number_u8(p, "[pane] size", v, LAYOUT_PANE_SIZE_MIN, LAYOUT_PANE_SIZE_MAX, &l->pane.size);
    else if (!strcmp(k, "radius")) radius(p, "[pane] radius", v, &l->pane.radius);
    else if (!strcmp(k, "bg")) color(p, "[pane] bg", v, &l->pane.bg);
    else if (!strcmp(k, "border")) number_u8(p, "[pane] border", v, 0, 8, &l->pane.border);
    else if (!strcmp(k, "border_color")) color(p, "[pane] border_color", v, &l->pane.border_color);
    else if (!strcmp(k, "name")) yes_no(p, "[pane] name", v, &l->pane.name);
    else if (!strcmp(k, "font")) font(p, "[pane] font", v, &l->pane.font, &l->pane.font_px);
    else if (!strcmp(k, "color")) color(p, "[pane] color", v, &l->pane.color);
    else fail(p, "[pane] has no %s (it has: x, y, w, h, show, size, radius, bg, border, border_color, name, font, color)", k);
}

int layout_pane_size(const layout_t *l, int name_h)
{
    int in = LAYOUT_PANE_INSET + l->pane.border;
    int w = l->pane.w - 2 * in, h = l->pane.h - 2 * in - name_h, s = w < h ? w : h;
    if (s > LAYOUT_PANE_SIZE_MAX) s = LAYOUT_PANE_SIZE_MAX;
    return l->pane.size && l->pane.size < s ? l->pane.size : s;
}

/* ...placed, beside rows, and room in it for a picture (said where [pane] starts); the rows between the margins */
static void pane_finish(parse_t *p)
{
    layout_t *l = p->l;
    int line = p->line, rows_w = LAYOUT_SCREEN_W - l->list.margin_l - l->list.margin_r;
    if (rows_w < LAYOUT_ROWS_W_MIN)
        fail(p, "[list] margin_left = %d and margin_right = %d leave %d px between them: at least %d", l->list.margin_l,
             l->list.margin_r, rows_w, LAYOUT_ROWS_W_MIN);
    if (!l->pane.on) return;
    p->line = l->pane.line;
    if (l->pane.x == LAYOUT_UNSET || l->pane.y == LAYOUT_UNSET || l->pane.w == LAYOUT_UNSET || l->pane.h == LAYOUT_UNSET)
        fail(p, "[pane]: its place in Home's %d x %d (x, y, w and h, in px)", LAYOUT_SCREEN_W, layout_area_h());
    else if (l->list.tiles)
        fail(p, "[pane]: beside Home's rows, not its tiles (tiles = 0, or no pane)");
    else if (layout_pane_size(l, 0) < LAYOUT_PANE_SIZE_MIN)
        fail(p, "[pane] w = %d and h = %d (border = %d) hold a picture of %d px: at least %d", l->pane.w, l->pane.h, l->pane.border,
             layout_pane_size(l, 0), LAYOUT_PANE_SIZE_MIN);
    p->line = line;
}

/* An element's line: "key = value", or "key.state = value" (what: its "[kind name]") */
static void elem_line(parse_t *p, int cur, const char *what, char *k, char *v)
{
    const layout_elem_t *e = &p->l->el[cur];
    char *dot = strchr(k, '.');
    if (dot) *dot = '\0';
    int key = -1;
    for (int i = 0; i < K_N; i++) if (!strcmp(k, KEYS[i].name)) key = i;
    if (key < 0 || !(KEYS[key].kinds & (1u << e->kind))) {
        char has[400] = "";
        for (int i = 0; i < K_N; i++)
            if (KEYS[i].kinds & (1u << e->kind))
                snprintf(has + strlen(has), sizeof has - strlen(has), "%s%s", has[0] ? ", " : "", KEYS[i].name);
        static const char *const a_kind[LK_N] = {"a box", "a text", "an image", "the cover", "a progress bar", "the icons' row",
                                                 "a meter", "a dial", "a backdrop"};
        fail(p, "%s: %s has no %s (it has: %s)", what, a_kind[e->kind], k, has);
        return;
    }
    /* "[text a] x.playing", whole in what is said of it (cut at 320 bytes, a long list of states lost its end) */
    size_t n = strlen(what) + strlen(k) + (dot ? strlen(dot + 1) : 0) + 3;
    char *full = malloc(n);
    if (!full) { fail(p, "out of memory"); return; }
    snprintf(full, n, "%s %s%s%s", what, k, dot ? "." : "", dot ? dot + 1 : "");
    if (dot) elem_state(p, cur, key, dot + 1, full, v);
    else elem_key(p, cur, key, full, v);
    free(full);
}

void layout_release(layout_t *l)
{
    free(l->el);
    l->el = NULL;
    l->n = 0;
}

int layout_parse(const char *text, layout_screen_t screen, layout_t *l, char *err, size_t errcap)
{
    if (err && errcap) err[0] = '\0';
    layout_release(l);
    memset(l, 0, sizeof *l);
    l->screen = screen;
    l->pool_len = 1;                              /* (pool[0]: the empty text) */
    l->bg = (layout_color_t){screen != LAYOUT_HEADER, LCOL_BG, 0};   /* (the header: none of its own) */
    l->footer_h = screen == LAYOUT_FOOTER ? LAYOUT_FOOTER_H : 0;
    l->header = LAYOUT_HEADER_STD;
    parse_t *p = calloc(1, sizeof *p);
    char *copy = strdup(text ? text : "");
    /* (read into room for the most a layout may have, then kept at its own size) */
    layout_elem_t *work = calloc(LAYOUT_MAX_ELEMS, sizeof *work);
    if (!p || !copy || !work) {
        free(p);
        free(copy);
        free(work);
        if (err && errcap) snprintf(err, errcap, "out of memory\n");
        return -1;
    }
    l->el = work;
    p->l = l;
    p->err = err;
    p->errcap = errcap;
    p->where = 1u << screen;
    int is_list = layout_is_list(screen);
    list_defaults(l);
    int sec = SEC_NONE, cur = -1, newer = 0;
    char what[96] = "";
    char *start = !strncmp(copy, "\xEF\xBB\xBF", 3) ? copy + 3 : copy;
    /* (50 mistakes are enough to say: a long file of them, each with its list of names, took a tenth of a second on the H2) */
    for (char *next = start; next && !newer && p->bad < LAYOUT_MAX_MISTAKES; ) {
        char *line = next;
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        p->line++;
        /* a comment: ";" at the start of a line or after a space (so "a;b" in a text stays) */
        for (char *s = line; *s; s++)
            if (*s == ';' && (s == line || isspace((unsigned char)s[-1]))) { *s = '\0'; break; }
        char *t = trim(line);
        if (!*t) continue;
        if (*t == '[') { sec = section(p, t, &cur, what, sizeof what); continue; }
        char *eq = strchr(t, '=');
        if (!eq) { fail(p, "expected key = value (a comment starts with ;)"); continue; }
        *eq = '\0';
        char *k = trim(t), *v = trim(eq + 1);
        size_t vn = strlen(v);
        if (vn >= 2 && v[0] == '"' && v[vn - 1] == '"') { v[vn - 1] = '\0'; v++; }   /* "  quoted  ": its spaces kept */
        switch (sec) {
        case SEC_SKIP: break;                     /* (a section already refused: its lines said nothing more) */
        case SEC_NONE: fail(p, "%s: before any section; a layout starts with [layout]", k); break;
        case SEC_LAYOUT: newer = layout_key(p, k, v); break;
        case SEC_SCREEN: screen_key(p, k, v); break;
        case SEC_LIST: list_key(p, k, v); break;
        case SEC_SELECTION: selection_key(p, k, v); break;
        case SEC_SCROLLBAR: scrollbar_key(p, k, v); break;
        case SEC_ICON_IMAGES: icon_images_key(p, k, v); break;
        case SEC_PANE: pane_key(p, k, v); break;
        default: elem_line(p, cur, what, k, v); break;
        }
    }
    if (!newer) {
        p->line = 0;
        if (!l->format) fail(p, "no [layout] format: the file starts with [layout] and format = %d", LAYOUT_FORMAT);
        fills(p);
        header_keys(p);
        if (is_list) list_rows(p);
        if (is_list) scrollbar_finish(p);
        if (is_list) pane_finish(p);
        finish(p);
        int sizes[LAYOUT_PX_SIZES_MAX + 1];
        if (layout_font_sizes(l, sizes, LAYOUT_PX_SIZES_MAX + 1) > LAYOUT_PX_SIZES_MAX)
            fail(p, "more than %d text sizes of its own (font = a number)", LAYOUT_PX_SIZES_MAX);
        int cw, ch;
        layout_cell(l, &cw, &ch);
        if (is_list && !l->list.tiles && ch - l->list.gap < LAYOUT_ROW_H_MIN)
            fail(p, "[list] rows = %d and gap = %d leave rows of %d px: at least %d (fewer rows, or a smaller gap or top)", l->list.rows,
                 l->list.gap, ch - l->list.gap, LAYOUT_ROW_H_MIN);
    }
    int bad = p->bad;
    free(copy);
    free(p);
    size_t keep = (size_t)(l->n > 0 ? l->n : 1);   /* (one at least: el is never NULL after a parse) */
    layout_elem_t *fit = keep < LAYOUT_MAX_ELEMS ? malloc(keep * sizeof *fit) : NULL;
    if (fit) {                                    /* (no memory for it: the whole room kept) */
        memcpy(fit, work, keep * sizeof *fit);
        free(work);
        l->el = fit;
    }
    return bad ? -1 : 0;
}

int layout_load_file(const char *path, layout_screen_t screen, layout_t *l, char *err, size_t errcap)
{
    FILE *f = fopen(path, "rbe");
    if (!f) { if (err && errcap) snprintf(err, errcap, "cannot open %s\n", path); return -1; }
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = len >= 0 && len <= LAYOUT_FILE_MAX ? malloc((size_t)len + 1) : NULL;
    size_t got = buf ? fread(buf, 1, (size_t)len, f) : 0;
    fclose(f);
    if (!buf || got != (size_t)len) {
        free(buf);
        if (err && errcap) snprintf(err, errcap, len > LAYOUT_FILE_MAX ? "larger than %d KB\n" : "can't be read\n", LAYOUT_FILE_MAX / 1024);
        return -1;
    }
    buf[got] = '\0';
    int r = layout_parse(buf, screen, l, err, errcap);
    free(buf);
    return r;
}

/* ---------- a theme's layouts ---------- */

static uint32_t be32(const unsigned char *b) { return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3]; }

int layout_png_info(const char *path, int *w, int *h, int *alpha)
{
    FILE *f = fopen(path, "rbe");
    if (!f) return -1;
    unsigned char b[33];
    int ok = fread(b, 1, sizeof b, f) == sizeof b && !memcmp(b, "\x89PNG\r\n\x1a\n", 8) && !memcmp(b + 12, "IHDR", 4);
    if (ok) {
        uint32_t ww = be32(b + 16), hh = be32(b + 20);
        int type = b[25];
        ok = ww > 0 && hh > 0 && ww < 100000 && hh < 100000;
        *w = (int)ww;
        *h = (int)hh;
        *alpha = type == 4 || type == 6;
        /* a tRNS chunk before the pixels: transparency in a picture without an alpha channel */
        for (int guard = 0; ok && !*alpha && guard < 64; guard++) {
            unsigned char c[8];
            if (fread(c, 1, 8, f) != 8 || !memcmp(c + 4, "IDAT", 4) || !memcmp(c + 4, "IEND", 4)) break;
            if (!memcmp(c + 4, "tRNS", 4)) *alpha = 1;
            if (fseek(f, (long)be32(c) + 4, SEEK_CUR)) break;
        }
    }
    fclose(f);
    return ok ? 0 : -1;
}

static void say(char *all, size_t cap, const char *file, const char *msg)
{
    if (!all || !cap) return;
    for (const char *s = msg; *s; ) {             /* (each of its lines, the file's name first) */
        const char *nl = strchr(s, '\n');
        int n = nl ? (int)(nl - s) : (int)strlen(s);
        size_t len = strlen(all);
        if (n && len + 1 < cap) snprintf(all + len, cap - len, "%s: %.*s\n", file, n, s);
        s += n + (nl ? 1 : 0);
    }
}

static void first_line(char *out, size_t cap, const char *msg)
{
    snprintf(out, cap, "%s", msg);
    char *nl = strchr(out, '\n');
    if (nl) *nl = '\0';
}

/* A screen's layout found usable with a warning, or refused: its note the message's first line,
 * and each of its lines in all */
static void report(layout_report_t *r, int s, int status, const char *msg, char *all, size_t allcap)
{
    r->status[s] = status;
    first_line(r->note[s], sizeof r->note[s], msg);
    say(all, allcap, LAYOUT_FILES[s], msg);
}

/* A picture a layout names, as the player would have it: its size and transparency, and in msg
 * why it can't be used ("" if it can) */
static void picture_check(const char *dir, const char *name, int *w, int *h, int *alpha, char *msg, size_t cap)
{
    char path[1400];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    struct stat st;
    long size = stat(path, &st) == 0 && S_ISREG(st.st_mode) ? (long)st.st_size : -1;   /* (a folder of its name: can't be read) */
    msg[0] = '\0';
    if (size < 0 || layout_png_info(path, w, h, alpha))
        snprintf(msg, cap, "picture %s can't be read (a PNG in the theme's folder)", name);
    else if (*w > LAYOUT_SCREEN_W || *h > LAYOUT_SCREEN_H)
        snprintf(msg, cap, "picture %s is %d x %d, larger than the screen's %d x %d", name, *w, *h, LAYOUT_SCREEN_W, LAYOUT_SCREEN_H);
    else if (size > LAYOUT_PICTURE_FILE_MAX)
        snprintf(msg, cap, "picture %s is a file of %ld KB, over %d KB", name, (size + 1023) / 1024, LAYOUT_PICTURE_FILE_MAX / 1024);
}

/* A layout's bars of pictures, their size as their pictures': without w (or h) a bar takes its image's
 * size (or its bg_image's), and with them its pictures must be that size. 0, or -1 with why in msg
 * (the pictures can be read: picture_check has said so). */
static int bar_sizes(const char *dir, layout_t *l, char *msg, size_t cap)
{
    int W, H;
    layout_cell(l, &W, &H);
    for (int i = 0; i < l->n; i++) {
        layout_elem_t *e = &l->el[i];
        if (e->kind != LK_PROGRESS || (!e->bar_image && !e->bar_bg)) continue;
        int pw[2] = {0, 0}, ph[2] = {0, 0}, alpha;
        uint16_t at[2] = {e->bar_image, e->bar_bg};
        for (int k = 0; k < 2; k++) {
            char path[1400];
            snprintf(path, sizeof path, "%s/%s", dir, l->pool + at[k]);
            if (at[k] && layout_png_info(path, &pw[k], &ph[k], &alpha)) pw[k] = ph[k] = 0;
        }
        int k0 = at[0] ? 0 : 1;                   /* (the picture it takes its size from) */
        if (e->w == LAYOUT_UNSET && !(e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET)) e->w = (int16_t)pw[k0];
        if (e->h == LAYOUT_UNSET && !(e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET)) e->h = (int16_t)ph[k0];
        int x, y, w, h;
        layout_place(e, W, H, pw[k0], ph[k0], &x, &y, &w, &h);
        for (int k = 0; k < 2; k++)
            if (at[k] && (pw[k] != w || ph[k] != h)) {
                snprintf(msg, cap, "line %d: [progress %s] %s %s is %d x %d, not the bar's %d x %d (without w and h, a bar is "
                         "its pictures' size)", e->line, e->id, k ? "bg_image" : "image", l->pool + at[k], pw[k], ph[k], w, h);
                return -1;
            }
    }
    return 0;
}

static void warn(char *msg, size_t cap, int *n, const char *fmt, ...);

/* [icon_images]' pictures larger than their place: in a row, LAYOUT_ICON_IMAGE_W_MAX across and the row's height;
 * on Home's tiles, layout_tile_icon_room (less the name's line, which the player measures). Such a one is left out
 * where it doesn't fit, and Fathom's own icon shows. The number of warnings, a line each added to msg. */
static int icon_images_room(const char *dir, const layout_t *l, char *msg, size_t cap)
{
    int n = 0, W, H, rw, rh;
    layout_cell(l, &W, &H);
    if (l->list.tiles) rw = rh = layout_tile_icon_room(l);
    else { rw = LAYOUT_ICON_IMAGE_W_MAX; rh = H - l->list.gap; }
    for (int i = 0; i < LII_N; i++) {
        if (!l->icon_image[i]) continue;
        char path[1400];
        int w, h, alpha;
        snprintf(path, sizeof path, "%s/%s", dir, layout_str(l, l->icon_image[i]));
        if (layout_png_info(path, &w, &h, &alpha) || (w <= rw && h <= rh)) continue;
        if (l->list.tiles)
            warn(msg, cap, &n, "[icon_images] %s = %s is %d x %d: a tile's icon has %d px at most, less its name's line "
                 "(it is left out: Fathom's icon shows)", LAYOUT_ICON_IMAGES[i], layout_str(l, l->icon_image[i]), w, h, rw);
        else
            warn(msg, cap, &n, "[icon_images] %s = %s is %d x %d: a row's icon has %d x %d px at most (it is left out: Fathom's "
                 "icon shows)", LAYOUT_ICON_IMAGES[i], layout_str(l, l->icon_image[i]), w, h, rw, rh);
    }
    return n;
}

/* The heart Fathom's own Now Playing shows for a favourite: heart.png in the theme's folder (layout_builtin's) */
#define FATHOMS_HEART "heart.png"

static int layout_shows(const layout_t *l, const char *call, int src);

/* The header a theme's screens have: its header.layout's height, place and show, if that layout can be
 * used (read, and its pictures there and of the right size); else the standard one (Fathom's own header).
 * Read into l, which is read into again after. */
static layout_header_t theme_header(const char *dir, const char *prefix, layout_t *l)
{
    char path[1400], msg[256];
    const char *pics[LAYOUT_PICTURE_REFS];
    struct stat st;
    snprintf(path, sizeof path, "%s/%s%s", dir, prefix, LAYOUT_FILES[LAYOUT_HEADER]);
    if (stat(path, &st) || !S_ISREG(st.st_mode) || layout_load_file(path, LAYOUT_HEADER, l, NULL, 0)) return LAYOUT_HEADER_STD;
    int np = layout_pictures(l, pics, LAYOUT_PICTURE_REFS);
    for (int i = 0; i < np; i++) {
        int w = 0, h = 0, alpha = 0;
        picture_check(dir, pics[i], &w, &h, &alpha, msg, sizeof msg);
        if (msg[0]) return LAYOUT_HEADER_STD;
    }
    if (bar_sizes(dir, l, msg, sizeof msg)) return LAYOUT_HEADER_STD;
    return l->header;
}

/* A theme that is one file (Fathom's own pixel-pastel.theme, beside the others in one folder):
 * its layouts are its own, named after it (pixel-pastel.nowplaying.layout); a folder's, as they are */
static void layout_prefix(const theme_t *t, char *prefix, size_t cap)
{
    size_t fl = strlen(t->file);
    prefix[0] = '\0';
    if (t->own[0]) snprintf(prefix, cap, "%s.", t->own);
    else if (fl > 6 && !strcmp(t->file + fl - 6, ".theme")) {
        const char *base = strrchr(t->file, '/');
        base = base ? base + 1 : t->file;
        int stem = (int)(strlen(base) - 6);
        if (stem > 0 && stem + 2 < (int)cap) snprintf(prefix, cap, "%.*s.", stem, base);
    }
}

int layout_theme_has_layouts(const theme_t *t)
{
    const char *dir = t ? theme_folder(t) : NULL;
    char prefix[sizeof ((layout_report_t *)0)->prefix], path[1400];
    struct stat st;
    if (!dir || !dir[0]) return 0;
    layout_prefix(t, prefix, sizeof prefix);
    for (int s = 0; s < LAYOUT_N; s++) {
        snprintf(path, sizeof path, "%s/%s%s", dir, prefix, LAYOUT_FILES[s]);
        if (!stat(path, &st) && S_ISREG(st.st_mode)) return 1;
    }
    return 0;
}

void layout_check_theme(const char *dir, const theme_t *t, layout_report_t *r, char *all, size_t allcap)
{
    memset(r, 0, sizeof *r);
    if (!t || !dir) return;                       /* (the theme is needed: its layouts are checked against it) */
    layout_prefix(t, r->prefix, sizeof r->prefix);
    if (all && allcap) all[0] = '\0';
    /* (a layout read, and the theme's pictures each counted once: about 6 KB more, on the heap while it is
     * checked, not kept for good) */
    struct {
        layout_t l;
        char seen[LAYOUT_PICTURES_MAX + 1][LAYOUT_PICTURE_NAME_MAX + 1];
        const char *pics[LAYOUT_PICTURE_REFS];
        long cost[LAYOUT_PICTURE_REFS];            /* (each of pics' memory: counted once its layout passes) */
        char warned[LAYOUT_N][2048];               /* (each layout's warnings: said once it is known to be used) */
    } *c = calloc(1, sizeof *c);                  /* (zeroed: layout_parse reads into c->l) */
    if (!c) return;
    layout_t *l = &c->l;
    char (*seen)[LAYOUT_PICTURE_NAME_MAX + 1] = c->seen;
    const char **pics = c->pics;
    /* (its own fonts, all its layouts': a size in a face each, as the player makes them) */
    int nseen = 0, sizes[LAYOUT_THEME_PX_SIZES_MAX + 1], nsizes = 0, heart = 0;
    int foot_h = 0;                                /* the footer's height (it comes before the lists) */
    int battery = 0;                               /* the footer or a list shows the battery (for a theme with no header) */
    /* the header first: the other screens' areas are what it leaves (their rows, tiles, what reaches outside) */
    const layout_header_t was = g_header;
    layout_use_header(theme_header(dir, r->prefix, l));
    for (int s = 0; s < LAYOUT_N; s++) {
        char path[1400], msg[2048];
        const char *file = LAYOUT_FILES[s];
        snprintf(path, sizeof path, "%s/%s%s", dir, r->prefix, file);
        struct stat st;
        if (stat(path, &st)) continue;
        if (!S_ISREG(st.st_mode)) {                /* (a folder of that name: refused, as the checkers say) */
            report(r, s, LAYOUT_REFUSED, "can't be read: it isn't a file", all, allcap);
            continue;
        }
        if (layout_load_file(path, (layout_screen_t)s, l, msg, sizeof msg)) {
            report(r, s, LAYOUT_REFUSED, msg, all, allcap);
            continue;
        }
        r->status[s] = LAYOUT_OK;
        int np = layout_pictures(l, pics, LAYOUT_PICTURE_REFS);   /* (every one: no layout names more) */
        for (int i = 0; i < np && r->status[s] != LAYOUT_REFUSED; i++) {
            int w = 0, h = 0, alpha = 0;
            picture_check(dir, pics[i], &w, &h, &alpha, msg, sizeof msg);
            if (msg[0]) report(r, s, LAYOUT_REFUSED, msg, all, allcap);
            /* (with transparency: RGB565A8; a refused one's size, up to 2^31 a
             * side from its header, not multiplied: it isn't counted) */
            c->cost[i] = msg[0] ? 0 : (long)w * h * (alpha ? 3 : 2);
        }
        if (r->status[s] != LAYOUT_REFUSED && bar_sizes(dir, l, msg, sizeof msg)) report(r, s, LAYOUT_REFUSED, msg, all, allcap);
        if (r->status[s] == LAYOUT_REFUSED) continue;   /* (its pictures not counted: it isn't used) */
        for (int i = 0; i < np; i++) {
            int known = 0;
            for (int k = 0; k < nseen; k++) known |= !strcmp(seen[k], pics[i]);
            if (!known && nseen <= LAYOUT_PICTURES_MAX) {
                snprintf(seen[nseen++], sizeof seen[0], "%s", pics[i]);
                r->picture_bytes += c->cost[i];
            }
        }
        int mine[LAYOUT_FONT_KEYS_MAX], nm = layout_font_keys(l, t, mine, LAYOUT_FONT_KEYS_MAX);
        for (int i = 0; i < nm && i < LAYOUT_FONT_KEYS_MAX; i++) {
            int known = 0;
            for (int k = 0; k < nsizes && k <= LAYOUT_THEME_PX_SIZES_MAX; k++) known |= sizes[k] == mine[i];
            if (!known && nsizes <= LAYOUT_THEME_PX_SIZES_MAX) sizes[nsizes++] = mine[i];
        }
        int warned = layout_validate(l, t, msg, sizeof msg);
        if (layout_is_list((layout_screen_t)s)) {
            size_t len = strlen(msg);
            warned += icon_images_room(dir, l, msg + len, sizeof msg - len);
        }
        if (s == LAYOUT_FOOTER) foot_h = l->footer_h;
        if (s == LAYOUT_FOOTER || layout_is_list((layout_screen_t)s)) battery |= layout_shows(l, "{battery}", LSRC_BATTERY);
        /* a list under the footer: its rows leave it room ([list] bottom), or its lines go over the last row */
        if (layout_is_list((layout_screen_t)s) && foot_h && l->list.bottom < foot_h && !(s == LAYOUT_HOME && l->list.tiles)) {
            size_t len = strlen(msg);
            snprintf(msg + len, sizeof msg - len, "[list] bottom = %d: the footer is %d px high, over the last rows (bottom = %d)\n",
                     l->list.bottom, foot_h, foot_h);
            warned = 1;
        }
        if (warned) {
            report(r, s, LAYOUT_WARN, msg, NULL, 0);
            snprintf(c->warned[s], sizeof c->warned[s], "%s", msg);
        }
    }
    /* Now Playing Fathom's own (none of the theme's, or one refused): its heart is the theme's heart.png, if
     * it has one the player can use, from the same memory as the layouts' pictures (once: a layout may name it) */
    if (r->status[LAYOUT_NOWPLAYING] == LAYOUT_NONE || r->status[LAYOUT_NOWPLAYING] == LAYOUT_REFUSED) {
        int w = 0, h = 0, alpha = 0, known = 0;
        char msg[200];
        for (int k = 0; k < nseen; k++) known |= !strcmp(seen[k], FATHOMS_HEART);
        picture_check(dir, FATHOMS_HEART, &w, &h, &alpha, msg, sizeof msg);
        if (!known && !msg[0] && nseen <= LAYOUT_PICTURES_MAX) {
            snprintf(seen[nseen++], sizeof seen[0], "%s", FATHOMS_HEART);
            r->picture_bytes += (long)w * h * (alpha ? 3 : 2);
            heart = 1;
        }
    }
    layout_release(&c->l);
    if (r->picture_bytes > LAYOUT_PICTURE_BUDGET || nseen > LAYOUT_PICTURES_MAX || nsizes > LAYOUT_THEME_PX_SIZES_MAX) {
        /* too much for the player's memory, or more than it keeps: none of the theme's layouts is used */
        char msg[200];
        if (nsizes > LAYOUT_THEME_PX_SIZES_MAX)
            snprintf(msg, sizeof msg, "the theme's layouts use more than %d text sizes of their own (font = a number), all together "
                     "(a size in two faces is two)", LAYOUT_THEME_PX_SIZES_MAX);
        else if (nseen > LAYOUT_PICTURES_MAX)
            snprintf(msg, sizeof msg, "the theme names more than %d pictures%s", LAYOUT_PICTURES_MAX,
                     heart ? " (heart.png, Fathom's Now Playing's, among them)" : "");
        else
            snprintf(msg, sizeof msg, "the theme's pictures take %ld KB of memory, over %d KB%s", (r->picture_bytes + 1023) / 1024,
                     LAYOUT_PICTURE_BUDGET / 1024, heart ? " (heart.png, Fathom's Now Playing's, among them)" : "");
        for (int s = 0; s < LAYOUT_N; s++)
            if (r->status[s] != LAYOUT_NONE && r->status[s] != LAYOUT_REFUSED) report(r, s, LAYOUT_REFUSED, msg, all, allcap);
    } else if (foot_h && r->status[LAYOUT_LIST] == LAYOUT_NONE && r->status[LAYOUT_FOOTER] != LAYOUT_REFUSED) {
        static const char m[] = "no list.layout: Fathom's own rows go under the footer (a list.layout with [list] bottom leaves it room)";
        if (r->status[LAYOUT_FOOTER] == LAYOUT_OK) first_line(r->note[LAYOUT_FOOTER], sizeof r->note[LAYOUT_FOOTER], m);
        r->status[LAYOUT_FOOTER] = LAYOUT_WARN;
        size_t len = strlen(c->warned[LAYOUT_FOOTER]);
        snprintf(c->warned[LAYOUT_FOOTER] + len, sizeof c->warned[0] - len, "%s\n", m);
    }
    /* no header: what it showed of the battery, something on the lists should (the footer, or a list's own pictures) */
    if ((r->status[LAYOUT_HEADER] == LAYOUT_OK || r->status[LAYOUT_HEADER] == LAYOUT_WARN) && g_header.off && !battery) {
        static const char m[] = "[screen] show = no: nothing on the lists shows the battery ({battery} in the footer, or a picture, "
                                "bar or dial with source = battery)";
        if (r->status[LAYOUT_HEADER] == LAYOUT_OK) first_line(r->note[LAYOUT_HEADER], sizeof r->note[LAYOUT_HEADER], m);
        r->status[LAYOUT_HEADER] = LAYOUT_WARN;
        size_t len = strlen(c->warned[LAYOUT_HEADER]);
        snprintf(c->warned[LAYOUT_HEADER] + len, sizeof c->warned[0] - len, "%s\n", m);
    }
    /* the warnings of the layouts that are used (a refused one's would be of nothing shown) */
    for (int s = 0; s < LAYOUT_N; s++)
        if (r->status[s] == LAYOUT_WARN) say(all, allcap, LAYOUT_FILES[s], c->warned[s]);
    /* the header its screens have: its own, if it is used (else Fathom's, the standard one) */
    r->header = r->status[LAYOUT_HEADER] == LAYOUT_OK || r->status[LAYOUT_HEADER] == LAYOUT_WARN ? g_header : LAYOUT_HEADER_STD;
    g_header = was;
    free(c);
}

int layout_load_theme(const char *dir, layout_screen_t screen, const theme_t *t, layout_t *l)
{
    layout_report_t r;
    if (!dir || !dir[0]) return -1;
    layout_check_theme(dir, t, &r, NULL, 0);
    return layout_load_checked(dir, screen, &r, l);
}

int layout_load_checked(const char *dir, layout_screen_t screen, const layout_report_t *r, layout_t *l)
{
    char path[1400], err[256];
    if (!dir || !dir[0] || (r->status[screen] != LAYOUT_OK && r->status[screen] != LAYOUT_WARN)) return -1;
    snprintf(path, sizeof path, "%s/%s%s", dir, r->prefix, LAYOUT_FILES[screen]);
    /* (read for the theme's header, as it was checked: the player says the same one in use) */
    const layout_header_t was = g_header;
    g_header = r->header;
    int bad = layout_load_file(path, screen, l, err, sizeof err) || bar_sizes(dir, l, err, sizeof err);   /* (its bars of pictures: their size) */
    g_header = was;
    if (bad) { layout_release(l); return -1; }
    return 0;
}

/* ---------- what a layout asks for ---------- */

int layout_pictures(const layout_t *l, const char **out, int max)
{
    int n = 0;
#define ADD(at) do { if (at) { if (n < max) out[n] = l->pool + (at); n++; } } while (0)
    ADD(l->image);
    ADD(l->list.sel_image);
    ADD(l->list.mark_image);
    ADD(l->list.mark_paused);
    for (int i = 0; i < LII_N; i++) ADD(l->icon_image[i]);
    for (int i = 0; i < l->n; i++) {
        ADD(l->el[i].file);
        ADD(l->el[i].bar_image);
        ADD(l->el[i].bar_bg);
        for (int s = 0; s < l->el[i].n_state; s++)
            if (l->el[i].state[s].prop == LP_FILE) ADD(l->el[i].state[s].v);
    }
#undef ADD
    return n;
}

int layout_font_sizes(const layout_t *l, int *out, int max)
{
    int n = 0;
    /* (its elements' texts, and a list's name, value and selected name: [selection] size takes a font of
     * its own too) */
    /* (and [pane]'s name, when it has one) */
    int pane_px = l->pane.on && l->pane.name && l->pane.font == LFONT_PX ? l->pane.font_px : 0;
    for (int i = -4; i < l->n; i++) {
        int px = i == -4 ? pane_px : i == -3 ? l->list.sel_size
               : i == -2 ? (l->list.font == LFONT_PX ? l->list.font_px : 0)
               : i == -1 ? (l->list.value_font == LFONT_PX ? l->list.value_font_px : 0)
               : LAYOUT_HAS_FONT(&l->el[i]) && l->el[i].font == LFONT_PX ? l->el[i].font_px : 0;
        if (!px) continue;
        int seen = 0;
        for (int k = 0; k < n && k < max; k++) seen |= out[k] == px;
        if (seen) continue;
        if (n < max) out[n] = px;
        n++;
    }
    return n;
}

/* A face as the player makes its fonts (assets.c, px_font_file): extra in the theme's [font] extra, bold in
 * its heavier cut; either in its main font when it has none (the same font, made once) */
static int face_made(const theme_t *t, int face)
{
    if (!t) return face;
    if (face == LFACE_EXTRA && !t->font_file_extra[0]) return LFACE_MAIN;
    if (face == LFACE_BOLD && (t->font_file[0] ? !t->font_file_title[0] : !strcmp(t->font, "vt323") || theme_pixel_family(t->font)))
        return LFACE_MAIN;
    return face;
}

int layout_font_keys(const layout_t *l, const theme_t *t, int *out, int max)
{
    int n = 0;
    /* (its elements' texts; a list's name, value, and selected name: [selection] size, or bold, takes a font of
     * its own; bold at a role's size is the role's, not one of these) */
    int sel_px = l->list.sel_size ? l->list.sel_size : l->list.sel_bold && l->list.font == LFONT_PX ? l->list.font_px : 0;
    int pane_px = l->pane.on && l->pane.name && l->pane.font == LFONT_PX ? l->pane.font_px : 0;   /* ([pane]'s name: the list's face) */
    for (int i = -4; i < l->n; i++) {
        int px = i == -4 ? pane_px : i == -3 ? sel_px
               : i == -2 ? (l->list.font == LFONT_PX ? l->list.font_px : 0)
               : i == -1 ? (l->list.value_font == LFONT_PX ? l->list.value_font_px : 0)
               : LAYOUT_HAS_FONT(&l->el[i]) && l->el[i].font == LFONT_PX ? l->el[i].font_px : 0;
        if (!px) continue;
        int face = i == -3 ? (l->list.sel_bold ? LFACE_BOLD : l->list.face) : i < 0 ? l->list.face : l->el[i].face;
        int key = LAYOUT_FONT_KEY(face_made(t, face), px), seen = 0;
        for (int k = 0; k < n && k < max; k++) seen |= out[k] == key;
        if (seen) continue;
        if (n < max) out[n] = key;
        n++;
    }
    return n;
}

static void warn(char *msg, size_t cap, int *n, const char *fmt, ...)
{
    (*n)++;
    if (!msg || !cap) return;
    size_t len = strlen(msg);
    if (len + 2 >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg + len, cap - len - 1, fmt, ap);
    va_end(ap);
    len = strlen(msg);
    msg[len] = '\n';
    msg[len + 1] = '\0';
}

/* Something in the layout shows this value: a text with its call (or a state's text), a bar, a dial
 * or a picture that follows it */
static int layout_shows(const layout_t *l, const char *call, int src)
{
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        if (e->kind == LK_TEXT && strstr(layout_str(l, e->text), call)) return 1;
        for (int s = 0; s < e->n_state; s++)
            if (e->state[s].prop == LP_TEXT && strstr(layout_str(l, e->state[s].v), call)) return 1;
        if (((e->kind == LK_PROGRESS || e->kind == LK_DIAL) && e->source == src) || (e->kind == LK_IMAGE && e->follow == src + 1)) return 1;
    }
    return 0;
}

/* A colour's contrast on a ground that may run from one colour to another (to set): the worse of its two ends */
static double contrast_on(uint32_t fg, layout_color_t bg, layout_color_t to, const theme_t *t)
{
    double a = theme_contrast(fg, layout_rgb(bg, t));
    if (!to.set) return a;
    double b = theme_contrast(fg, layout_rgb(to, t));
    return b < a ? b : a;
}

int layout_validate(const layout_t *l, const theme_t *t, char *msg, size_t cap)
{
    if (msg && cap) msg[0] = '\0';
    int n = 0, W, H;
    layout_cell(l, &W, &H);
    if (layout_is_list(l->screen)) {
        /* a list's own texts: their size, in rows that hold them, on what is behind them */
        int tiles = l->list.tiles, row_h = tiles ? H : H - l->list.gap;   /* (a tile's cell is the tile) */
        const struct { const char *key; uint8_t role; int px; } f[] = {{"font", l->list.font, l->list.font_px},
                                                                        {"value_font", l->list.value_font, l->list.value_font_px}};
        if (l->list.sel_size && !tiles) {          /* (the selected row's own size: a line a fifth taller than it) */
            if (l->list.sel_size < THEME_MIN_PX && !t->small_text)
                warn(msg, cap, &n, "[selection] size is %d px, under %d px", l->list.sel_size, THEME_MIN_PX);
            if (l->list.sel_size * 6 / 5 > row_h)
                warn(msg, cap, &n, "[selection] size is %d px, in rows of %d px (its line is cut)", l->list.sel_size, row_h);
        }
        if (l->list.face == LFACE_EXTRA && !t->font_file_extra[0])
            warn(msg, cap, &n, "[list] face = extra: the theme has no [font] extra (its own font is used)");
        for (int i = 0; i < 2; i++) {
            if (f[i].role != LFONT_PX) continue;
            if (f[i].px < THEME_MIN_PX && !t->small_text) warn(msg, cap, &n, "[list] %s is %d px, under %d px", f[i].key, f[i].px, THEME_MIN_PX);
            if (f[i].px > row_h) warn(msg, cap, &n, tiles ? "[list] %s is %d px, in tiles %d px high" : "[list] %s is %d px, in rows of %d px",
                                      f[i].key, f[i].px, row_h);
            /* a tile: its name's line (about 5/4 of its size), and an icon over it (the albums': a cover; no name, none) */
            else if (tiles && !i && !l->grid_no_name && row_h - 2 * LAYOUT_TILE_PAD - LAYOUT_TILE_SPACE - f[i].px * 5 / 4 < LAYOUT_TILE_ICON_MIN)
                warn(msg, cap, &n, "[list] font is %d px: tiles %d px high have no room for %s over the name (it shows alone)",
                     f[i].px, row_h, l->screen == LAYOUT_ALBUMS ? "a cover" : "an icon");
        }
        /* covers and numbers: Home has neither, Settings neither, artists no covers, Radio and Podcasts no
         * numbers; covers in rows too low for any */
        static const char *const whose[LAYOUT_N] = {[LAYOUT_HOME] = "Home's rows", [LAYOUT_SETTINGS] = "Settings' rows",
                                                    [LAYOUT_ARTISTS] = "lists of artists", [LAYOUT_STATIONS] = "Radio's and Podcasts' rows"};
        if (!has_covers(l->screen) && l->list.cover) warn(msg, cap, &n, "[list] cover: %s have no covers", whose[l->screen]);
        if (!has_numbers(l->screen) && l->list.number) warn(msg, cap, &n, "[list] number: %s are not numbered", whose[l->screen]);
        if (tiles && l->screen == LAYOUT_ALBUMS && l->list.cover)   /* (the albums' grid: its covers are its tiles') */
            warn(msg, cap, &n, "[list] cover = %d: the grid's covers are as large as its tiles hold (cover is the rows')", l->list.cover);
        else if (has_covers(l->screen) && l->list.cover && !layout_cover_px(l->list.cover, row_h))
            warn(msg, cap, &n, "[list] cover = %d: rows of %d px are too low for covers (%d px at least)", l->list.cover, row_h,
                 l->list.cover < LAYOUT_COVER_MIN + 2 ? l->list.cover : LAYOUT_COVER_MIN + 2);
        if (!l->image) {
            const struct { const char *key; layout_color_t c; } c[] = {{"color", l->list.color}, {"value_color", l->list.value_color},
                                                                      {"icon_color", l->list.icon_color}, {"mark_color", l->list.mark_color},
                                                                      {"artist_color", l->list.artist_color}};
            /* (the artist after a name: its own colour when that is what's drawn, said or the theme's artist) */
            for (int i = 0; i < 4 + (l->list.artist_said || !l->list.value_said); i++) {
                double r = contrast_on(layout_rgb(c[i].c, t), l->bg, l->bg_to, t);
                if (r < 4.5) warn(msg, cap, &n, "[list] %s on the list's background: %.1f < 4.5", c[i].key, r);
            }
            /* ...and in a row's states (a selected row's text is selected_color: measured below) */
            for (int s = 0; s < l->list.n_state; s++) {
                const layout_cond_t on = l->list.state[s].on;
                if (on.flag == LF_selected && !on.neg) continue;
                double r = contrast_on(layout_rgb(l->list.state[s].color, t), l->bg, l->bg_to, t);
                if (r < 4.5) warn(msg, cap, &n, "[list] %s.%s%s on the list's background: %.1f < 4.5",
                                  c[l->list.state[s].which].key, on.neg ? "!" : "", LAYOUT_FLAGS[on.flag], r);
            }
        }
        /* [icon_images]: a name that isn't one of Fathom's icons (a newer Fathom's, or a slip) */
        for (int i = 0; i < l->n_icon_unknown && i < LAYOUT_ICON_UNKNOWN_MAX; i++)
            warn(msg, cap, &n, "[icon_images] %s: not an icon (the icons: %s)", layout_str(l, l->icon_unknown[i]),
                 names(LAYOUT_ICON_IMAGES, LII_N));
        if (l->n_icon_unknown > LAYOUT_ICON_UNKNOWN_MAX)
            warn(msg, cap, &n, "[icon_images]: %d more names that aren't icons", l->n_icon_unknown - LAYOUT_ICON_UNKNOWN_MAX);
        /* rows too narrow to read (margins that leave a pane its room) */
        int rows_w = LAYOUT_SCREEN_W - l->list.margin_l - l->list.margin_r;
        if (rows_w < LAYOUT_ROWS_W_READ)
            warn(msg, cap, &n, "[list] margin_left and margin_right leave %d px between them (%d at least, to read the rows)",
                 rows_w, LAYOUT_ROWS_W_READ);
        /* [pane]: on the screen, beside the rows (not over them, nor the footer's room), its picture's size, its name */
        if (l->pane.on) {
            const int H2 = layout_area_h(), px = l->pane.x, py = l->pane.y, pw = l->pane.w, ph = l->pane.h;
            if (px + pw > LAYOUT_SCREEN_W || py + ph > H2)
                warn(msg, cap, &n, "[pane] reaches outside Home's %d x %d", LAYOUT_SCREEN_W, H2);
            if (px < LAYOUT_SCREEN_W - l->list.margin_r && px + pw > l->list.margin_l)
                warn(msg, cap, &n, "[pane] is over the rows (from %d to %d px across): give it margin_left or margin_right",
                     l->list.margin_l, LAYOUT_SCREEN_W - l->list.margin_r);
            if (l->list.bottom && py + ph > H2 - l->list.bottom)
                warn(msg, cap, &n, "[pane] reaches into [list] bottom's room (the footer's lines)");
            if (l->pane.size && layout_pane_size(l, 0) < l->pane.size)
                warn(msg, cap, &n, "[pane] size = %d: it holds a picture of %d px (drawn so)", l->pane.size, layout_pane_size(l, 0));
            if (l->pane.name && l->pane.font == LFONT_PX && l->pane.font_px < THEME_MIN_PX && !t->small_text)
                warn(msg, cap, &n, "[pane] font is %d px, under %d px", l->pane.font_px, THEME_MIN_PX);
            if (l->pane.name && (l->pane.bg.set || !l->image)) {
                double r = theme_contrast(layout_rgb(l->pane.color, t), layout_rgb(l->pane.bg.set ? l->pane.bg : l->bg, t));
                if (r < 4.5) warn(msg, cap, &n, "[pane] color on %s: %.1f < 4.5", l->pane.bg.set ? "its bg" : "the list's background", r);
            }
        }
        /* a row's state "selected" for a list's colour: the selected row's words are selected_color (it was
         * accepted and never drawn) */
        for (int s = 0; s < l->list.n_state; s++)
            if (l->list.state[s].on.flag == LF_selected && !l->list.state[s].on.neg) {
                static const char *const key[LLC_N] = {"color", "value_color", "icon_color", "mark_color"};
                warn(msg, cap, &n, "[list] %s.selected: the selected row is drawn in selected_color: give that instead",
                     key[l->list.state[s].which]);
            }
        /* (a selection that is a line, an outline, an underline or lines: its text is on the list's background) */
        int line = l->list.sel_style == LSEL_OUTLINE || l->list.sel_style == LSEL_UNDERLINE || l->list.sel_style == LSEL_LINES ||
                   l->list.sel_style == LSEL_NONE;
        /* bold needs a heavier cut of the font: a theme's own font without [font] file_title, or a
         * family that has one weight (VT323, Ark Pixel, Galmuri), draws it as it is */
        if (l->list.sel_bold && t && (t->font_file[0] ? !t->font_file_title[0] : !strcmp(t->font, "vt323") || theme_pixel_family(t->font)))
            warn(msg, cap, &n, "[selection] bold: the theme's font has no heavier weight ([font] file_title): drawn as it is");
        if (!l->list.sel_image && !(line && l->image)) {
            double r = line ? contrast_on(layout_rgb(l->list.selected_color, t), l->bg, l->bg_to, t)
                            : contrast_on(layout_rgb(l->list.selected_color, t), l->list.sel_bg, l->list.sel_bg_to, t);
            if (r < 7.0) warn(msg, cap, &n, line ? "[list] selected_color on the list's background (the selection is a line): %.1f < 7.0"
                                               : "[list] selected_color on the selection: %.1f < 7.0", r);
        }
    }
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        char what[64];
        snprintf(what, sizeof what, "[%s %s]", LAYOUT_KINDS[e->kind], e->id);
        int x, y, w, h;
        layout_place(e, W, H, 0, 0, &x, &y, &w, &h);
        if (x < 0 || y < 0 || x + w > W || y + h > H)
            warn(msg, cap, &n, "%s reaches outside the %s %d x %d", what,
                 l->list.tiles ? "tile's" : layout_is_list(l->screen) ? "row's" : "screen's", W, H);
        if (!LAYOUT_HAS_FONT(e)) continue;
        if (e->font == LFONT_PX && e->font_px < THEME_MIN_PX && !t->small_text)   /* ([font] small = yes: chosen) */
            warn(msg, cap, &n, "%s text is %d px, under %d px", what, e->font_px, THEME_MIN_PX);
        if (e->face == LFACE_EXTRA && !t->font_file_extra[0])
            warn(msg, cap, &n, "%s face = extra: the theme has no [font] extra (its own font is used)", what);
        if (e->kind != LK_TEXT) continue;          /* (a bar in characters: its colours are a bar's) */
        /* its colour on what is behind it: its own bg, or the screen's (a picture there: not measured) */
        /* (or the cover blurred, a backdrop's: it changes with the cover, and is darkened to be read on) */
        if (!e->bg.set && (l->image || first_kind(l, LK_BACKDROP, l->n) >= 0)) continue;
        /* (a ground that runs from one colour to another: the worse of its ends) */
        layout_color_t under = e->bg.set ? e->bg : l->bg.set ? l->bg : (layout_color_t){1, LCOL_BG, 0};
        layout_color_t to = e->bg.set ? e->bg_to : l->bg.set ? l->bg_to : (layout_color_t){0, 0, 0};
        /* (the cover's colours: they change with the cover, and art_text is made to be read on art) */
        int art = LCOL_IS_ART(under.role) || (to.set && LCOL_IS_ART(to.role));
        double c = contrast_on(layout_rgb(e->color, t), under, to, t);
        if (!art && !LCOL_IS_ART(e->color.role) && c < 4.5) warn(msg, cap, &n, "%s text on what is behind it: %.1f < 4.5", what, c);
        for (int s = 0; s < e->n_state && !art; s++) {
            if (e->state[s].prop != LP_COLOR || LCOL_IS_ART(e->state[s].color.role)) continue;
            c = contrast_on(layout_rgb(e->state[s].color, t), under, to, t);
            if (c < 4.5) warn(msg, cap, &n, "%s text while %s%s: %.1f < 4.5", what, e->state[s].on.neg ? "not " : "",
                              LAYOUT_FLAGS[e->state[s].on.flag], c);
        }
    }
    /* what the header (or the pop-up) showed: something on a Now Playing without it should */
    if (l->screen == LAYOUT_NOWPLAYING && l->no_header && !layout_shows(l, "{battery}", LSRC_BATTERY))
        warn(msg, cap, &n, "[screen] header = hide: nothing on Now Playing shows the battery ({battery}, or a bar or dial with source = battery)");
    if (l->screen == LAYOUT_NOWPLAYING && l->own_volume && !layout_shows(l, "{volume}", LSRC_VOLUME)
        && !layout_shows(l, "{volume_db}", LSRC_VOLUME))
        warn(msg, cap, &n, "[screen] volume = layout: nothing on Now Playing shows the volume ({volume}, {volume_db}, or a picture, bar or dial with source = volume)");
    return n;
}

/* ---------- a layout at work ---------- */

void layout_upper(char *s)
{
    for (unsigned char *c = (unsigned char *)s; *c; c++) {
        if (*c >= 'a' && *c <= 'z') { *c -= 32; continue; }
        if ((c[0] & 0xE0) != 0xC0 || (c[1] & 0xC0) != 0x80) continue;
        unsigned u = (unsigned)(c[0] & 0x1F) << 6 | (c[1] & 0x3F), up = u;
        if ((u >= 0xE0 && u <= 0xFE && u != 0xF7) || (u >= 0x3B1 && u <= 0x3CB && u != 0x3C2) || (u >= 0x430 && u <= 0x44F)) up = u - 0x20;
        else if (u == 0x3C2) up = 0x3A3;                          /* final sigma */
        else if (u >= 0x450 && u <= 0x45F) up = u - 0x50;
        else if (((u >= 0x100 && u <= 0x137) || (u >= 0x14A && u <= 0x177)) && (u & 1)) up = u - 1;
        else if (((u >= 0x139 && u <= 0x148) || (u >= 0x179 && u <= 0x17E)) && !(u & 1)) up = u - 1;
        if (up != u && up >= 0x80 && up < 0x800) {               /* (two bytes still: in place) */
            c[0] = (unsigned char)(0xC0 | up >> 6);
            c[1] = (unsigned char)(0x80 | (up & 0x3F));
        }
        c++;
    }
}

int layout_follow_frame(int frames, int at, int max)
{
    if (frames < 1 || max <= 0 || at <= 0) return 0;
    if (at >= max) return frames - 1;
    return (int)((long long)at * frames / max);
}

size_t layout_expand(const char *tmpl, const char *const *values, char *out, size_t cap)
{
    size_t n = 0;
    int cut = 0;                                   /* more to say than fits */
    if (!cap) return 0;
#define PUT(ch) do { if (n + 1 < cap) out[n++] = (ch); else cut = 1; } while (0)
    for (const char *s = tmpl; *s && !cut; s++) {
        if (*s != '{') { PUT(*s); continue; }
        if (s[1] == '{') { PUT('{'); s++; continue; }
        const char *end = strchr(s, '}');
        if (!end) break;
        size_t len = (size_t)(end - s - 1);
        for (int c = 0; c < LC_N; c++) {
            if (len != CALL_LEN[c] || memcmp(s + 1, LAYOUT_CALLS[c], len)) continue;
            for (const char *v = values[c] ? values[c] : ""; *v && !cut; v++) PUT(*v);
            break;
        }
        s = end;
    }
#undef PUT
    /* (cut inside a character of several bytes: that character goes; one whole at
     * the end stays: it went too, "Café" cut after its é said "Caf") */
    if (cut) n = utf8_whole(out, n);
    out[n] = '\0';
    return n;
}

/* A text that names one of Now Playing's calls */
static int names_np_call(const char *s)
{
    for (; *s; s++) {
        if (*s != '{') continue;
        if (s[1] == '{') { s++; continue; }
        const char *end = strchr(s, '}');
        if (!end) return 0;
        size_t len = (size_t)(end - s - 1);
        for (int c = 0; c < LC_N; c++)
            if (len == CALL_LEN[c] && !memcmp(s + 1, LAYOUT_CALLS[c], len)) {
                if (CALL_WHERE[c] == WHERE_NP) return 1;
                break;
            }
        s = end;
    }
    return 0;
}

int layout_names_np(const layout_t *l)
{
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        if (e->kind == LK_TEXT && names_np_call(layout_str(l, e->text))) return 1;
        for (int k = 0; k < e->n_when; k++)
            if (FLAG_WHERE[e->when[k].flag] == WHERE_NP) return 1;
        for (int k = 0; k < e->n_state; k++) {
            if (FLAG_WHERE[e->state[k].on.flag] == WHERE_NP) return 1;
            if (e->state[k].prop == LP_TEXT && names_np_call(layout_str(l, e->state[k].v))) return 1;
        }
    }
    return 0;
}

int layout_names_flag(const layout_t *l, int flag)
{
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        for (int k = 0; k < e->n_when; k++)
            if (e->when[k].flag == flag) return 1;
        for (int k = 0; k < e->n_state; k++)
            if (e->state[k].on.flag == flag) return 1;
    }
    return 0;
}

/* A text that names {lyric} or {lyric_next} (not "{{lyric}}": the word itself, in braces) */
static int names_lyric(const char *s)
{
    for (; *s; s++) {
        if (*s != '{') continue;
        if (s[1] == '{') { s++; continue; }
        const char *end = strchr(s, '}');
        if (!end) return 0;
        size_t len = (size_t)(end - s - 1);
        if ((len == CALL_LEN[LC_lyric] && !memcmp(s + 1, LAYOUT_CALLS[LC_lyric], len)) ||
            (len == CALL_LEN[LC_lyric_next] && !memcmp(s + 1, LAYOUT_CALLS[LC_lyric_next], len)))
            return 1;
        s = end;
    }
    return 0;
}

int layout_names_lyric(const layout_t *l)
{
    for (int i = 0; i < l->n; i++) {
        const layout_elem_t *e = &l->el[i];
        if (e->kind == LK_TEXT && names_lyric(layout_str(l, e->text))) return 1;
        for (int k = 0; k < e->n_when; k++)
            if (e->when[k].flag == LF_lyric) return 1;
        for (int k = 0; k < e->n_state; k++) {
            if (e->state[k].on.flag == LF_lyric) return 1;
            if (e->state[k].prop == LP_TEXT && names_lyric(layout_str(l, e->state[k].v))) return 1;
        }
    }
    return 0;
}

static int holds(layout_cond_t c, layout_flags_t flags) { return ((flags >> c.flag) & 1) != c.neg; }

int layout_shown(const layout_elem_t *e, layout_flags_t flags)
{
    for (int i = 0; i < e->n_when; i++) if (!holds(e->when[i], flags)) return 0;
    return 1;
}

layout_color_t layout_list_color(const layout_t *l, int which, layout_flags_t flags)
{
    const layout_color_t *base[LLC_N] = {&l->list.color, &l->list.value_color, &l->list.icon_color, &l->list.mark_color};
    layout_color_t c = *base[which];
    for (int i = 0; i < l->list.n_state; i++)
        if (l->list.state[i].which == which && holds(l->list.state[i].on, flags)) c = l->list.state[i].color;
    return c;
}

const layout_state_t *layout_state(const layout_elem_t *e, int prop, layout_flags_t flags)
{
    const layout_state_t *st = NULL;
    for (int i = 0; i < e->n_state; i++)
        if (e->state[i].prop == prop && holds(e->state[i].on, flags)) st = &e->state[i];
    return st;
}

void layout_shift(const layout_elem_t *e, layout_flags_t flags, int *dx, int *dy)
{
    *dx = *dy = 0;
    const layout_state_t *st;
    if ((st = layout_state(e, LP_X, flags))) *dx = st->v - e->x;
    else if ((st = layout_state(e, LP_RIGHT, flags))) *dx = e->right - st->v;
    if ((st = layout_state(e, LP_Y, flags))) *dy = st->v - e->y;
    else if ((st = layout_state(e, LP_BOTTOM, flags))) *dy = e->bottom - st->v;
}

void layout_place(const layout_elem_t *e, int W, int H, int cw, int ch, int *x, int *y, int *w, int *h)
{
    *w = e->w != LAYOUT_UNSET ? e->w : e->x != LAYOUT_UNSET && e->right != LAYOUT_UNSET ? W - e->x - e->right : cw;
    *x = e->x != LAYOUT_UNSET ? e->x : e->right != LAYOUT_UNSET ? W - e->right - *w : 0;
    *h = e->h != LAYOUT_UNSET ? e->h : e->y != LAYOUT_UNSET && e->bottom != LAYOUT_UNSET ? H - e->y - e->bottom : ch;
    *y = e->y != LAYOUT_UNSET ? e->y : e->bottom != LAYOUT_UNSET ? H - e->bottom - *h : 0;
}
