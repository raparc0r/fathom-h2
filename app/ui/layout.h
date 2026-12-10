/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Layout files: a screen described as elements (THEMES.md, "Layouts").
 *
 * A theme in a folder may hold one file per screen (nowplaying.layout ...).
 * Each is `key = value` lines in sections, as theme.ini is: [layout] with the
 * format it was written for, [screen], then one section per element,
 * "[kind name]": a box, a text, an image, the cover, a progress bar. Texts
 * show the player's values by name ("{title}": the calls), `when` shows an
 * element only in some states ("playing, !radio": the flags), and
 * "color.scrubbing = signal" changes a property while a state holds. The
 * names are in layout_names.def. No code runs.
 *
 * This file reads and checks one; nothing here draws (ui_layout.c does), so
 * theme-check and the tests use it as it is. A file that is refused leaves
 * its screen to Fathom's own layout (layout_builtin), which is what every
 * theme without the file gets.
 */
#ifndef FATHOM_LAYOUT_H
#define FATHOM_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#include "ui/theme.h"

#define LAYOUT_FORMAT     1        /* the format this Fathom reads ([layout] format) */
#define LAYOUT_FILE_MAX   (16 * 1024)
#define LAYOUT_MAX_ELEMS  48
#define LAYOUT_MAX_WHEN   4
#define LAYOUT_MAX_STATES 6
#define LAYOUT_POOL       3072     /* its texts and file names, together */
#define LAYOUT_UNSET      INT16_MIN
#define LAYOUT_SCREEN_W   320
#define LAYOUT_SCREEN_H   240
#define LAYOUT_FOOTER_H   40       /* a footer's height when its layout doesn't say ([screen] height, 12 to 80) */
#define LAYOUT_HEADER_H   28       /* the standard header: Now Playing is the 320 x 212 under it (all 320 x 240 with header = hide) */
#define LAYOUT_HEADER_H_MIN 16     /* ...a theme's header.layout may make it this high ([screen] height) */
#define LAYOUT_HEADER_H_MAX 40     /* ...up to this */
#define LAYOUT_MARKER_LINE 1        /* a progress bar's seek marker: a line across it... */
#define LAYOUT_MARKER_SQUARE 2      /* ...or a square as thick as the bar */
#define LAYOUT_TEXT_LEFT_STD 255   /* [list] text_left not said: Fathom's (10, or 24 with the cursor arrow) */

/* The screens a theme may lay out, a file each. From LAYOUT_LIST on they are
 * lists: list.layout is every list's, and the others are a kind of list's own
 * (Home's, albums', songs' ...), each used in its place when the theme has it
 * and list.layout when not. New ones go at the end. */
typedef enum { LAYOUT_NOWPLAYING, LAYOUT_HEADER, LAYOUT_FOOTER, LAYOUT_LIST, LAYOUT_HOME,
               LAYOUT_ALBUMS, LAYOUT_SONGS, LAYOUT_SETTINGS, LAYOUT_ARTISTS, LAYOUT_STATIONS, LAYOUT_N } layout_screen_t;
extern const char *const LAYOUT_FILES[LAYOUT_N];   /* "nowplaying.layout", "header.layout", "footer.layout", "list.layout", "home.layout", "albums.layout" ... */
static inline int layout_is_list(layout_screen_t s) { return s >= LAYOUT_LIST; }
#define LAYOUT_ROWS_MIN 3          /* a list's rows a screen */
#define LAYOUT_PX_SIZES_MAX 6      /* text sizes of its own (font = a number) a layout may use */
#define LAYOUT_THEME_PX_SIZES_MAX 24   /* ...and a theme's layouts together, each in its face (the player keeps a font for each) */
#define LAYOUT_ROWS_MAX 16
#define LAYOUT_ROW_H_MIN 9         /* ...each at least this high */
#define LAYOUT_MAX_DECOR 8         /* a list's boxes and pictures in each row */
#define LAYOUT_MAX_BARS 4          /* progress bars in a layout */
#define LAYOUT_MAX_METERS 2        /* spectrum meters in a layout */
enum { LHAND_DOT, LHAND_NEEDLE };          /* a dial's hand */
/* The status icons a row may leave out ("hide = shuffle, wifi"): what plays (play, pause or
 * stop), shuffle, repeat (and repeat one), Bluetooth, Wi-Fi, charging */
enum { LAYOUT_ICON_PLAY, LAYOUT_ICON_SHUFFLE, LAYOUT_ICON_REPEAT, LAYOUT_ICON_BLUETOOTH, LAYOUT_ICON_WIFI,
       LAYOUT_ICON_CHARGING, LAYOUT_ICON_N };
extern const char *const LAYOUT_ICONS[LAYOUT_ICON_N];
#define LAYOUT_METER_BARS_MAX 32   /* a meter's bars: METER_BANDS (audio/meter.h) */
#define LAYOUT_MAX_MISTAKES 50     /* a file is read no further after this many */
/* Home as tiles ("[list] tiles = 3"): an icon, its name under it, in a grid */
#define LAYOUT_TILE_ROWS_MIN 2     /* tile rows a screen */
#define LAYOUT_TILE_ROWS_MAX 4
#define LAYOUT_TILE_ROWS 3         /* ...when rows isn't said */
#define LAYOUT_TILE_MIN_W 48       /* a tile at least this wide and high */
#define LAYOUT_TILE_MIN_H 40
#define LAYOUT_TILE_PAD 4          /* inside a tile: above, below and at its sides */
#define LAYOUT_TILE_SPACE 2        /* between the icon and the name */
#define LAYOUT_TILE_ICON_MIN 16    /* an icon with less room than this: none, the name alone */
#define LAYOUT_TILE_ICON_MAX 72
#define LAYOUT_TILE_DETAIL_ICON 24 /* the song under Now playing's name: if the icons keep this much with it */
#define LAYOUT_COVER 34            /* a list's covers in rows: px, unless [list] cover says (20 to 72) */
#define LAYOUT_COVER_MIN 20
#define LAYOUT_COVER_MAX 72

/* The calls and the flags, numbered in layout_names.def's order */
enum {
#define LAYOUT_CALL(name, where, what) LC_##name,
#include "ui/layout_names.def"
#undef LAYOUT_CALL
    LC_N
};
enum {
#define LAYOUT_FLAG(name, where, what) LF_##name,
#include "ui/layout_names.def"
#undef LAYOUT_FLAG
    LF_N
};
/* (what the limits must stay within: the states are bits of a 64-bit word, an
 * element's number is an int8_t, a place in the pool a uint16_t, the screens'
 * where a bit of 16) */
_Static_assert(LF_N <= 64, "the states fit layout_flags_t");
_Static_assert(LAYOUT_MAX_ELEMS <= 127, "an element's number fits an int8_t");
_Static_assert(LAYOUT_POOL <= 65535, "a place in the pool fits a uint16_t");
extern const char *const LAYOUT_CALLS[LC_N];
extern const char *const LAYOUT_FLAGS[LF_N];
/* Fathom's icons in Home's items and a list's rows, which a list's [icon_images] may give a picture
 * of the theme's ("albums = disc.png"), numbered in layout_names.def's order */
enum {
#define LAYOUT_ICON_IMAGE(name, what) LII_##name,
#include "ui/layout_names.def"
#undef LAYOUT_ICON_IMAGE
    LII_N
};
extern const char *const LAYOUT_ICON_IMAGES[LII_N];
#define LAYOUT_ICON_IMAGE_W_MAX 48 /* a row's icons' column: as wide as the layout's widest such picture, up to this */
#define LAYOUT_ICON_UNKNOWN_MAX 4  /* names in [icon_images] that aren't icons, kept to be warned of */

typedef enum { LK_BOX, LK_TEXT, LK_IMAGE, LK_COVER, LK_PROGRESS, LK_ICONS, LK_METER, LK_DIAL, LK_BACKDROP, LK_N } layout_kind_t;
#define LAYOUT_ICONS_W 132         /* the header's status icons: room for six, drawn from its right end */
extern const char *const LAYOUT_KINDS[LK_N];

/* The theme's colours, as [color] names them, and its text sizes, as [font] does */
enum { LCOL_BG, LCOL_SURFACE, LCOL_TEXT, LCOL_TEXT_MUTED, LCOL_SELECT_BG, LCOL_SELECT_FG, LCOL_SIGNAL, LCOL_INFO,
       LCOL_MODE, LCOL_BATTERY, LCOL_WARNING, LCOL_DANGER, LCOL_ARTIST, LCOL_ALBUM, LCOL_CHIP_BG, LCOL_CHIP_FG,
       LCOL_ART, LCOL_ART_DIM, LCOL_ART_TEXT,      /* the cover's: Now Playing's and the header's only */
       LCOL_N, LCOL_OWN = 0xFF };
#define LCOL_IS_ART(r) ((r) == LCOL_ART || (r) == LCOL_ART_DIM || (r) == LCOL_ART_TEXT)
extern const char *const LAYOUT_COLORS[LCOL_N];
enum { LFONT_META, LFONT_BODY, LFONT_SUB, LFONT_TITLE, LFONT_HEAD, LFONT_VALUE, LFONT_N, LFONT_PX = 0xFF };
enum { LFACE_MAIN, LFACE_EXTRA, LFACE_BOLD };   /* (BOLD: the font's heavier weight, [font] file_title's; for a selected row) */
extern const char *const LAYOUT_FONTS[LFONT_N];

/* A colour: one of the theme's (role) or the layout's own (#RRGGBB) */
typedef struct { uint8_t set, role; uint32_t rgb; } layout_color_t;
uint32_t layout_rgb(layout_color_t c, const theme_t *t);
/* The cover's colours (art, art_dim, art_text): from the colour picked from
 * the cover showing now (have 1), or, with none, from the theme's signal as
 * if it were the cover's. Returns 1 if they changed. */
int layout_set_art(int have, uint32_t rgb);
/* The colour a cover gives: its most vivid colours, on average, lit enough to
 * be seen (RGB565 pixels, n x n, every step-th looked at) */
uint32_t layout_art_colour(const uint16_t *px, int n, int step);

typedef struct { uint8_t flag, neg; } layout_cond_t;
/* The states that hold, a bit each (bit LF_*) */
typedef uint64_t layout_flags_t;
#define LAYOUT_BIT(f) ((layout_flags_t)1 << (f))

/* The properties a state may change ("color.scrubbing = signal") */
enum { LP_COLOR, LP_BG, LP_OPACITY, LP_TEXT, LP_FILE, LP_BORDER_COLOR,
       LP_X, LP_Y, LP_RIGHT, LP_BOTTOM,   /* "x.playing = 40": placed there in the state (moved by the difference from its own x) */
       LP_N };
typedef struct {
    uint8_t prop;
    layout_cond_t on;
    layout_color_t color;     /* LP_COLOR, LP_BG, LP_BORDER_COLOR */
    uint16_t v;               /* LP_OPACITY: 0..100; LP_TEXT, LP_FILE: where in the pool; LP_X ... LP_BOTTOM: px */
} layout_state_t;

enum { LAYOUT_RADIUS_THEME = -1, LAYOUT_RADIUS_PILL = -2 };
/* A list's colours that a row's state may change */
enum { LLC_COLOR, LLC_VALUE, LLC_ICON, LLC_MARK, LLC_N };

enum { LALIGN_LEFT, LALIGN_CENTER, LALIGN_RIGHT };
enum { LVALIGN_TOP, LVALIGN_MIDDLE, LVALIGN_BOTTOM, LVALIGN_CAPS };
enum { LOVER_DOTS, LOVER_SCROLL, LOVER_CLIP };
enum { LSTYLE_THEME, LSTYLE_BAR, LSTYLE_SEGMENTS, LSTYLE_TEXT };   /* a progress bar's (TEXT: characters, "#."); the cover's shadow: THEME, NONE, HARD */
enum { LSHADOW_THEME, LSHADOW_NONE, LSHADOW_HARD };
enum { LSEL_THEME, LSEL_PILL, LSEL_BAR, LSEL_OUTLINE, LSEL_UNDERLINE, LSEL_LINES, LSEL_NONE };   /* a list's selection (outline, underline, lines: lines, no fill; none: nothing behind it) */
enum { LEDGE_NONE, LEDGE_LEFT, LEDGE_RIGHT };              /* a line at a row's left or right edge */
enum { LDIR_RIGHT, LDIR_LEFT, LDIR_UP, LDIR_DOWN };        /* the way a bar fills: towards its right end (from its left), ... */
enum { LSRC_POSITION, LSRC_BATTERY, LSRC_VOLUME, LSRC_LEVEL, LSRC_LEVEL_LEFT, LSRC_LEVEL_RIGHT, LSRC_N };   /* (LEVEL...: the music's, Now Playing's alone) */
extern const char *const LAYOUT_SOURCES[LSRC_N];

typedef struct {
    char     id[24];
    uint8_t  kind;
    uint16_t line;                     /* its section's line in the file */
    /* Where: any of these, in px inside the screen's area. x or right (both: the
     * width between them), y or bottom; w and h left out are the content's. */
    int16_t  x, y, w, h, right, bottom;
    layout_cond_t when[LAYOUT_MAX_WHEN];
    uint8_t  n_when;
    uint8_t  opacity;                  /* 0..100 */
    layout_color_t color, bg, border_color, marker_color;   /* (marker_color: a meter's peak_color, the icons' play_color, the cover's pause_color) */
    int16_t  radius;                   /* px, LAYOUT_RADIUS_*; all square unless the theme's corners are round */
    uint8_t  border;
    /* text */
    uint16_t text;                     /* in the pool: "{artist} - {album}" */
    uint8_t  font;                     /* LFONT_*, or LFONT_PX with font_px */
    uint8_t  face;                     /* LFACE_*: the theme's font, or its [font] extra (at font_px) */
    uint8_t  upper;                    /* "case = upper": shown in capitals */
    uint8_t  hide;                     /* an [icons] row's "hide = ...": the icons left out, LAYOUT_ICON_* bits */
    uint8_t  bars;                     /* a meter's bars, 2 to 32 (its segments, gap, color and bg as a progress bar's) */
    uint8_t  peak;                     /* ...and "peak = yes": a segment held at each bar's top a moment (marker_color) */
    int16_t  from, to;                 /* a dial's hand: its angle at none and at all of its value, degrees clockwise from 12 o'clock */
    uint8_t  hand, dot, inner;         /* ...a dot (LHAND_DOT) or a needle; the dot's size or the needle's width; where a needle starts */
    uint8_t  spin;                     /* the cover's turns a minute while it plays (0: still); round with radius = pill */
    int16_t  font_px;
    uint8_t  align, valign, overflow, wrap;
    uint8_t  lines;                    /* wrapped onto this many lines at most, its height worked out from its text size (0: not said) */
    int16_t  pad;                      /* room left and right of the text, inside its box */
    int8_t   letter_space, line_space; /* px added between a text's letters, and between its lines (0: the font's own) */
    int8_t   h_font;                   /* h given as a text size ("h = sub": a line of it); -1: px or none */
    int8_t   between[2];               /* placed between two other texts (elements); -1: not */
    int8_t   gives_way;                /* hidden while it would touch this element's text; -1: none */
    int8_t   ends_before;              /* its width ends `space` px before this element (a text, the icons); -1: no */
    int8_t   left_of;                  /* the icons: placed `space` px to the left of this text; -1: by x or right */
    int8_t   below;                    /* placed under this text, box or picture (one before it in the file):
                                        * a text as tall as its letters are now; below_gap px lower; where
                                        * it is when it shows nothing; -1: by y or bottom */
    int8_t   below_gap;
    int8_t   right_of;                 /* a picture placed right_of_gap px after this text's box (a pill's too), centred
                                        * on it, following it as the text changes; -1: by x or right */
    int8_t   right_of_gap;
    int8_t   level_with;               /* a picture level with this text's first line (centred on its capitals),
                                        * following it as the text moves; -1: by y or bottom */
    int16_t  space;
    /* image; a progress bar's knob */
    uint16_t file;                     /* (a cover's: its pause_image) */
    uint8_t  frames, fps;              /* an image that is a strip of frames side by side, played at fps (frames 0: still) */
    uint8_t  columns;                  /* ...in a grid this many across, read left to right, then down (0: all in a row) */
    uint8_t  follow;                   /* ...or the frame chosen by a value: LSRC_* + 1 ("source = position"; 0: by fps) */
    uint8_t  steps;                    /* ...or both: frames across turning at fps, steps down chosen by the value (0: not) */
    /* cover */
    uint8_t  shadow, pause;
    uint8_t  shadow_off;               /* ...its hard shadow's px down and right (4) */
    layout_color_t shadow_color;       /* ...and colour (a near-black, #0B0918) */
    /* progress */
    uint8_t  source, style, segments, gap, marker;   /* (marker: LAYOUT_MARKER_*) */
    uint16_t chars;                    /* style = text: the two characters it is written in, done and not (pool; 0: "#.") */
    layout_state_t state[LAYOUT_MAX_STATES];
    uint8_t  n_state;
    /* a fill that runs from one colour to another: bg to bg_to, a bar's done part color to color_to
     * (not set: one colour); top to bottom, or left to right (grad_h) */
    layout_color_t bg_to, color_to;
    uint8_t  grad_h;
    /* a bar drawn from pictures: its part done cut from bar_image where it has got to, its track bar_bg
     * whole behind it (pool; 0: in colours); and the way a bar fills (LDIR_*: towards its right end
     * by default), its segments' and its pictures' too */
    uint16_t bar_image, bar_bg;
    uint8_t  direction;
    /* a backdrop: the cover blurred (blur, 1 to 10: how much) and darkened (dim, 0 to 90 %) to fill its box */
    uint8_t  blur, dim;
} layout_elem_t;

/* The header's place and size, as a theme's header.layout says ([screen] height, place, show): every
 * other screen's area (Now Playing's, the lists', Home's ...) is what it leaves of the screen, under it
 * or above it. With off there is no header on any screen, and each has the whole 320 x 240. */
typedef struct {
    uint8_t h;                         /* px high, LAYOUT_HEADER_H_MIN to _MAX (LAYOUT_HEADER_H) */
    uint8_t bottom;                    /* place = bottom: at the screen's foot, the screens' areas above it */
    uint8_t off;                       /* show = no: no header, on any screen */
} layout_header_t;
#define LAYOUT_HEADER_STD ((layout_header_t){LAYOUT_HEADER_H, 0, 0})
/* The header the screens are laid out for: what layout_area, layout_cell and the checks of a layout
 * (its rows' height, its tiles', what reaches outside) go by. The theme's in use, or the one being
 * checked (layout_check_theme says it while it checks a theme's folder, then puts back what was);
 * LAYOUT_HEADER_STD until said. */
void layout_use_header(layout_header_t h);
layout_header_t layout_header(void);
/* ...and the area every screen has beside it (a list's, Home's; Now Playing's with the header): where
 * it starts, px from the screen's top, and how high it is */
int layout_area_y(void);
int layout_area_h(void);

typedef struct {
    int      format;
    layout_screen_t screen;
    layout_color_t bg;                 /* [screen] bg; not set: none (the header's: what is behind shows) */
    layout_color_t bg_to;              /* [screen] bg_to: it runs from bg to this (not set: one colour) */
    uint8_t  grad_h;                   /* [screen] gradient = horizontal: left to right (else top to bottom) */
    uint8_t  names_art;                /* a colour of it is the cover's (art, art_dim, art_text) */
    uint16_t image;                    /* [screen] image: a picture behind everything (pool; 0: none) */
    /* a list's (list.layout, home.layout, albums.layout ...): its rows, and what its own parts
     * look like. Its elements are boxes and pictures drawn in every row's cell
     * (320 px wide, as high as from one row to the next). */
    struct {
        uint8_t  rows, gap, margin_l, margin_r;   /* [list]: rows a screen; px between rows; px from the left and right sides */
        uint8_t  top;                  /* ...px left empty above the first row */
        uint8_t  bottom;               /* ...and below the last (where footer.layout's lines go) */
        uint8_t  font, value_font;     /* a row's name, and what is at its right: LFONT_*, or LFONT_PX */
        uint8_t  detail_below;         /* what follows a row's name (an album's artist) on a line under it, not after it */
        int16_t  font_px, value_font_px;
        uint8_t  face;                 /* LFACE_*: the sizes in px in the theme's font, or its [font] extra */
        layout_color_t color, value_color, icon_color, mark_color, selected_color;
        layout_color_t artist_color;   /* the artist after an album's or a song's name: the theme's artist unless said, */
        uint8_t  value_said, artist_said;   /* ...or value_color when the layout says that and not this */
        /* ...and in a row's states ("color.current = signal"): which (LLC_*), when, what */
        struct { uint8_t which; layout_cond_t on; layout_color_t color; } state[LAYOUT_MAX_STATES];
        uint8_t  n_state;
        uint8_t  sel_style;            /* [selection]: LSEL_* */
        layout_color_t sel_bg;
        layout_color_t sel_bg_to;      /* [selection] bg_to: its fill runs from sel_bg to this; sel_grad_h: left to right */
        uint8_t  sel_grad_h;
        int16_t  sel_radius;
        uint16_t sel_image;            /* a picture in its place (pool; 0: none) */
        uint8_t  sel_slice;            /* ...stretched to the selection's size, this many px at its sides kept (0: as it is) */
        uint8_t  sel_line;             /* style = outline, underline: the line's px (2), in sel_bg */
        uint8_t  sel_edge, sel_edge_w; /* a line at the selection's left or right edge (LEDGE_*), px wide (3) */
        layout_color_t sel_edge_color; /* ...its colour (signal) */
        uint8_t  sel_bold;             /* [selection] bold: the selected row's name in the font's heavier weight */
        uint8_t  sel_indent;           /* [selection] indent: the selected row's words moved right, px (0-40) */
        uint8_t  sel_size;             /* [selection] size: the selected row's name in px (8-120; 0: as the others) */
        uint16_t mark_image, mark_paused;   /* [list] the playing mark as a picture, and paused (pool; 0: the dot or bars) */
        uint8_t  mark_edge, mark_edge_w;    /* ...or a line at the playing row's edge (LEDGE_*), px wide (3), in mark_color */
        int16_t  text_right;           /* [list] px kept free at a row's right: its words and value end before (a lamp drawn there);
                                        * down to -10: nearer the row's edge than Fathom's own 10 px */
        uint8_t  plain_left;           /* [list] ...to its words in a row with no number, picture or icon before them
                                        * (LAYOUT_TEXT_LEFT_STD: as text_left) */
        uint8_t  text_left;            /* [list] px from a row's left edge to what it holds first, its words or icon (LAYOUT_TEXT_LEFT_STD: 10,
                                        * or 24 with the theme's cursor arrow) */
        uint8_t  tile_icon;            /* [list] Home's tiles: their icons' largest size, px (0: as large as the tile allows) */
        uint8_t  tile_top;             /* [list] ...px kept free at each tile's top: what it shows centred in the rest */
        uint8_t  tile_pad;             /* [list] ...px at the sides of a tile's words (LAYOUT_TILE_PAD) */
        uint8_t  tile_wrap;            /* [list] ...a name too long for a line on two (1), not cut */
        int8_t   tile_line_space;      /* [list] ...px added between a tile's lines of words (its name's, the song's): -8 to 12 */
        uint8_t  tiles;                /* Home's and albums.layout's: a grid this many tiles across (2, 3; the albums' 4 too), rows of them a screen; 0: rows */
        uint8_t  cover;                /* [list] cover: px of the covers in rows (0: not said, LAYOUT_COVER) */
        uint8_t  cover_radius;         /* [list] cover_radius: their corners, px + 1 (255: pill, a disc); 0: not said, the theme's */
        uint8_t  number;               /* [list] number = yes: each row's number before it */
        uint8_t  no_covers;            /* [list] cover = no: no covers nor pictures in rows */
        uint8_t  no_icons;             /* [list] icons = no: no icons before rows' names */
        uint8_t  no_mark;              /* [list] mark = no: no dot or bars on what is playing (its colour in the current state tells it) */
        /* [scrollbar]: the bar in the right margin of a list longer than the screen */
        layout_color_t sb_color;       /* ...its colour (text_muted) */
        uint8_t  sb_opacity;           /* ...0 to 100 (60) */
        uint8_t  sb_w, sb_right;       /* ...px wide (3), px from the screen's right side (1) */
        uint8_t  sb_hide;              /* ...show = no: none */
        int16_t  sb_radius;            /* ...px or LAYOUT_RADIUS_PILL (2; square unless the theme's corners are round) */
        uint8_t  sb_across;            /* ...direction = horizontal: a bar across the list's area, its thumb moving from left to right */
        uint8_t  sb_said;              /* ...(the keys given: SB_SAID_*, for the checks) */
        int16_t  sb_x, sb_y, sb_len;   /* ...(across) its track's left (px from the screen's), top (from the area's), length */
        int16_t  sb_thumb;             /* ...(across) the thumb's length, px (0: as long as the part of the list that shows) */
    } list;
    layout_elem_t *el;                 /* n of them (on the heap, as many as the layout has:
                                        * layout_parse makes them, layout_release gives them back) */
    int      n;
    char     pool[LAYOUT_POOL];        /* pool[0] is "": 0 means none */
    int      pool_len;
    uint8_t  no_header;                /* [screen] header = hide (Now Playing's): its area is the whole screen, and the header isn't drawn while it shows */
    uint8_t  own_volume;               /* [screen] volume = layout (Now Playing's): it shows the volume itself, so Fathom's
                                        * volume pop-up doesn't come over it */
    uint8_t  footer_h;                 /* [screen] height (the footer's): px at the foot of every list it takes */
    layout_header_t header;            /* [screen] height, place and show (the header's; LAYOUT_HEADER_STD in the others) */
    /* [icon_images] (a list's): pictures of the theme's in place of Fathom's icons */
    uint16_t icon_image[LII_N];        /* ...each icon's (pool; 0: Fathom's own) */
    uint8_t  icon_tint;                /* ...tint = yes: coloured as the icons are (icon_color, selected_color, the states) */
    uint8_t  n_icon_unknown;           /* ...names that aren't icons (warned of), the first few kept (pool) */
    uint16_t icon_unknown[LAYOUT_ICON_UNKNOWN_MAX];
    /* [pane] (home.layout's): a picture beside Home's rows, as an iPod classic's: the cover of what plays, or
     * the selected item's icon, in a box of its own */
    struct {
        uint8_t  on;                   /* a [pane] was given */
        uint8_t  show;                 /* LPANE_PLAYING: the cover of what plays, else the selected item's icon; LPANE_SELECTED */
        int16_t  x, y, w, h;           /* px in Home's area: 320 x 212 under the standard header (LAYOUT_UNSET: not said, a mistake) */
        uint8_t  size;                 /* the picture's px (0: as large as the pane holds, up to LAYOUT_PANE_SIZE_MAX) */
        uint8_t  border;               /* px, 0 to 8 */
        int16_t  radius;               /* its corners: px or LAYOUT_RADIUS_* (0) */
        layout_color_t bg, border_color;   /* none (what is behind shows) and surface unless said */
        uint8_t  name;                 /* name = yes: a line under the picture (the item's name, or the song's) */
        uint8_t  font;                 /* ...in this size, LFONT_* or LFONT_PX (body) */
        int16_t  font_px;
        layout_color_t color;          /* ...and colour (text) */
        int      line;                 /* [pane]'s line in the file */
    } pane;
    /* albums.layout's grid ([list] tiles = 2, 3 or 4: each album's cover, its name under it) */
    uint8_t  grid_no_name;             /* [list] tile_name = no: the covers alone, larger (no name shows, the selected one's neither) */
} layout_t;
enum { LPANE_PLAYING, LPANE_SELECTED };
#define LAYOUT_PANE_SIZE_MIN 34    /* [pane] size: px of its picture */
#define LAYOUT_PANE_SIZE_MAX 200
#define LAYOUT_PANE_INSET 4        /* ...kept free inside its edges (and its border) */
#define LAYOUT_MARGIN_MAX 240      /* a list's margin_left, margin_right (a pane's room beside the rows) */
#define LAYOUT_ROWS_W_MIN 40       /* ...the rows between them at least this wide */
#define LAYOUT_ROWS_W_READ 100     /* ...and warned of under this */
/* A pane's picture, px: [pane] size, or as large as it holds, less name_h (its name's line and the space over it) */
int layout_pane_size(const layout_t *l, int name_h);
/* albums.layout's grid: up to 4 covers across (Home's tiles: 3), each as large as its tile holds less its name's
 * line, never larger than the library's large cover; under LAYOUT_TILE_ICON_MIN: none, the name alone */
#define LAYOUT_GRID_ACROSS_MAX 4
#define LAYOUT_GRID_COVER_MAX 136
/* A grid's cover, px (0: none): the tile less LAYOUT_TILE_PAD round it, tile_top, and name_h (its name's lines, which
 * the player measures; 0 with tile_name = no) and LAYOUT_TILE_SPACE over them */
int layout_grid_cover(const layout_t *l, int name_h);

/* The size of a screen's area, which its elements are placed in: what the header in use
 * (layout_header) leaves of the screen. A list's is one row's cell, which depends on its rows, a
 * Now Playing without the header is the whole screen, and the header's is its own height:
 * layout_cell says it for a layout. */
void layout_area(layout_screen_t screen, int *w, int *h);
void layout_cell(const layout_t *l, int *w, int *h);
/* A tiled Home's tile (its cell): as wide as the room between the margins and
 * gaps allows its columns, as high as a tile row's pitch less the gap */
void layout_tile(const layout_t *l, int *w, int *h);
/* A tile's icon at most, px: LAYOUT_TILE_ICON_MAX, [list] tile_icon, the tile less its padding across, and less
 * tile_top, its padding and the space above the name down (the name's own line is the player's to measure) */
int layout_tile_icon_room(const layout_t *l);
/* A list's covers in rows of row_h px: cover px (0: LAYOUT_COVER) in rows as high; in lower
 * rows the row's height less 2, down to LAYOUT_COVER_MIN; 0 in rows lower still (none) */
int layout_cover_px(int cover, int row_h);

/* Read a layout. 0: usable. -1: refused, and err says why, a line each
 * ("line 12: ..."). A layout written for a newer format is refused whole.
 * l: zeroed the first time (a static one, or calloc); read into again, its
 * elements before are given back. */
int layout_parse(const char *text, layout_screen_t screen, layout_t *l, char *err, size_t errcap);
/* Its elements given back (before l itself is freed); l is then empty. */
void layout_release(layout_t *l);
int layout_load_file(const char *path, layout_screen_t screen, layout_t *l, char *err, size_t errcap);

/* Fathom's own layout of a screen: its text (assets/layouts, compiled in). Now Playing's under the
 * header in use (layout_use_header): nowplaying-short.layout's under one taller than 28 px. */
const char *layout_builtin(layout_screen_t screen);

/* ---------- a theme's layouts: its folder's files, with their pictures ---------- */

/* A theme's pictures are PNGs no larger than the screen, and together take at
 * most this much memory once read: 2 bytes a pixel, 4 with transparency. Only
 * the theme in use has its pictures in memory. */
#define LAYOUT_PICTURE_BUDGET   (600 * 1024)
#define LAYOUT_PICTURE_FILE_MAX (512 * 1024)
#define LAYOUT_PICTURES_MAX     48         /* different pictures a theme names, all its layouts together */
#define LAYOUT_PICTURE_NAME_MAX 95         /* characters in a picture's name (with its folders) */
#define LAYOUT_PICTURE_REFS     (4 + LAYOUT_MAX_ELEMS * (1 + LAYOUT_MAX_STATES) + LII_N)   /* the most one layout can name */

/* A PNG's size and whether it has transparency, from the start of its file.
 * 0, or -1 (not there, not a PNG). */
int layout_png_info(const char *path, int *w, int *h, int *alpha);

enum { LAYOUT_NONE, LAYOUT_OK, LAYOUT_WARN, LAYOUT_REFUSED };
typedef struct {
    char prefix[64];              /* a theme in one file: its layouts' names start with its own ("pixel-pastel.") */
    int  status[LAYOUT_N];        /* no file; usable; usable, with a warning; refused (Fathom's own is used) */
    char note[LAYOUT_N][240];     /* the first warning, or why it is refused */
    long picture_bytes;           /* what the theme's pictures take in memory, all its layouts' together */
    layout_header_t header;       /* the header its screens have: its header.layout's if that is used, else the standard */
} layout_report_t;
/* The layouts in a theme's folder, each read and checked with its pictures, for the theme t
 * (not NULL: its layouts are checked against it; with none, the report says no layouts).
 * Their pictures count towards LAYOUT_PICTURE_BUDGET once their layout passes; and with
 * Now Playing Fathom's own, the heart it shows (heart.png in dir, if the player can use it).
 * all (may be NULL) gets every message, a line each, its file's name first. */
void layout_check_theme(const char *dir, const theme_t *t, layout_report_t *r, char *all, size_t allcap);
/* 1 if the theme has layouts of its own (any of LAYOUT_FILES, in its folder): its designer's
 * look, which the theme editor and some settings leave as it is */
int layout_theme_has_layouts(const theme_t *t);
/* A theme's layout for a screen, if its folder has one that is usable: 0, and
 * l is it; else -1 (none, or refused: Fathom's own is the one to use). Read for the
 * header in use (layout_use_header): the theme's, the report's header, for its screens. */
int layout_load_theme(const char *dir, layout_screen_t screen, const theme_t *t, layout_t *l);
/* The same with the theme's folder checked already (r: layout_check_theme's
 * report of it): the file alone is read. For a theme's screens made one after
 * the other, the folder checked once. */
int layout_load_checked(const char *dir, layout_screen_t screen, const layout_report_t *r, layout_t *l);

/* What a usable layout should still be warned about, with the theme t it is
 * for: text under THEME_MIN_PX, text too faint on what is behind it, an
 * element outside the screen. The number of warnings, a line each in msg. */
int layout_validate(const layout_t *l, const theme_t *t, char *msg, size_t cap);

/* The pictures it names, relative to the theme's folder (pointers into the
 * layout). Returns how many (at most max are written). */
int layout_pictures(const layout_t *l, const char **out, int max);

/* The text sizes it asks for beside the theme's own ("font = 40"), each once.
 * Returns how many (at most max are written). */
int layout_font_sizes(const layout_t *l, int *out, int max);
/* ...and the fonts the player makes for them, for the theme t (NULL: every face its own): each a size in
 * a face (LAYOUT_FONT_KEY), once. A face the theme has no file for (face = extra without [font] extra,
 * [selection] bold in a font of one weight) is its main font, the same font. Returns how many. */
#define LAYOUT_FONT_KEY(face, px) ((face) << 8 | (px))
#define LAYOUT_FONT_KEYS_MAX 32                  /* (one layout's at most: 6 sizes, in up to 3 faces) */
int layout_font_keys(const layout_t *l, const theme_t *t, int *out, int max);
/* An element written in a font: a text, or a bar written in characters (style = text) */
#define LAYOUT_HAS_FONT(e) ((e)->kind == LK_TEXT || ((e)->kind == LK_PROGRESS && (e)->style == LSTYLE_TEXT))

/* A text with its calls filled in: "{position} / {length}" with values[LC_*]
 * (NULL: empty). "{{" is a brace. Returns the length written (cut at cap). */
size_t layout_expand(const char *tmpl, const char *const *values, char *out, size_t cap);
/* Whether it names one of Now Playing's calls or states (not those every screen has): a
 * header's is then told what plays, at each change; one that doesn't is cheaper to keep */
int layout_names_np(const layout_t *l);
/* ...one of its parts is shown, or looks another way, by the state `flag` (LF_cover) */
int layout_names_flag(const layout_t *l, int flag);
/* It shows a line of the lyrics: {lyric} or {lyric_next} in a text (or a state's), or the lyric state */
int layout_names_lyric(const layout_t *l);
/* A text in capitals, in place ("case = upper"): Latin (Latin-1 and Extended-A), Greek and
 * Cyrillic letters; others (ß, digits, signs) as they are. The length doesn't change. */
void layout_upper(char *s);
/* The frame of a strip that follows a value (an image's "source"): 0 to frames - 1 as at
 * goes from 0 to max; 0 with no max (the radio) */
int layout_follow_frame(int frames, int at, int max);

/* Whether an element shows, and a property's value, in the states of `flags`
 * (bit LF_*). layout_state returns the last state line that holds for prop,
 * or NULL (the element's own value). */
int layout_shown(const layout_elem_t *e, layout_flags_t flags);
const layout_state_t *layout_state(const layout_elem_t *e, int prop, layout_flags_t flags);
/* An element's colour, number (opacity, a pool place) in the states that hold, else its own */
static inline layout_color_t layout_color_in(const layout_elem_t *e, int prop, layout_flags_t f, layout_color_t own)
{
    const layout_state_t *st = layout_state(e, prop, f);
    return st ? st->color : own;
}
static inline int layout_v_in(const layout_elem_t *e, int prop, layout_flags_t f, int own)
{
    const layout_state_t *st = layout_state(e, prop, f);
    return st ? st->v : own;
}

/* How far an element is moved in the states of `flags` ("x.playing = 40": from its own x to
 * 40; "right.paused = 10": from its own right to 10), px right and down; 0, 0 in none */
void layout_shift(const layout_elem_t *e, layout_flags_t flags, int *dx, int *dy);

/* An element's box in an area W x H, given its content's size (cw, ch: what
 * the text or picture needs; used where w or h is left out). */
void layout_place(const layout_elem_t *e, int W, int H, int cw, int ch, int *x, int *y, int *w, int *h);

static inline const char *layout_str(const layout_t *l, uint16_t at) { return l->pool + at; }

/* A list's colour `which` in a row whose states are `flags`: the last state line that holds, or its own */
layout_color_t layout_list_color(const layout_t *l, int which, layout_flags_t flags);

#endif
