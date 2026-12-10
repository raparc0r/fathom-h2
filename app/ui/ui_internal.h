/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The interface's own header: what ui.c and the files beside it share and nothing
 * outside app/ui includes. The screen's layout numbers, the kinds of page, row,
 * setting and menu action, the one state of the interface (S), the small helpers
 * every screen is built with, and the functions one of its files has for the
 * others. The public API is ui.h.
 */
#ifndef FATHOM_UI_INTERNAL_H
#define FATHOM_UI_INTERNAL_H

#include "ui/ui.h"
#include "ui/coverflow.h"
#include "ui/fonts.h"
#include "ui/layout.h"
#include "core/lang.h"
#include "core/settings.h"
#include "core/datetime.h"
#include "core/tz.h"
#include "library/cue.h"
#include "library/playlist.h"
#include "core/rng.h"
#include "net/radiodir.h"
#include "net/radioicon.h"
#include "net/podcast.h"
#include "net/podsync.h"
#include "net/coverfind.h"
#include "net/netclock.h"
#include "net/lyricfind.h"
#include "core/clock.h"
#include "core/utf8.h"

#include <math.h>
#include <stddef.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

/* The header's place and size, and the area every screen has beside it (the lists', Home's, the cover
 * flow's, Now Playing's with the header): 320 x 28 at the top and 320 x 212 under it, unless the
 * theme's header.layout says other ([screen] height, place, show: layout_header). Set as a theme is
 * applied (geo_set in ui.c), and the screens' parts placed for them. */
#define HDR_Y   (S.hdr_y)
#define HDR_H   (S.hdr_h)
#define AREA_Y  (S.area_y)
#define AREA_H  (S.area_h)
#define AREA_DY (AREA_Y + AREA_H / 2 - UI_H / 2)   /* the area's middle, from the screen's (14 px lower under the standard header) */
/* The lists' measures. Fathom's own are 5 rows of 38 px, 42 px apart, 6 px
 * from the sides; a theme's layout may say others (S.geo, list_geo in ui.c),
 * so these are what the list shown now has, not constants. Up to ROWS_MAX rows
 * a screen: what the rows keep per slot is that many and the two spare ones. */
#define ROWS_MAX   16
#define SLOTS_MAX  (ROWS_MAX + 2)
#define ROW_PITCH  (S.geo.pitch)
#define ROW_H      (S.geo.row_h)
#define ROWS       (S.geo.rows)
#define ROW_Y0     ((ROW_H - 38) / 2)   /* the playing-bars marker, centred in a row */
#define ROW_MARGIN (S.geo.margin)          /* from the left */
#define ROW_W (UI_W - S.geo.margin - S.geo.margin_r)   /* between the margins */
#define POSBAR_W   3     /* the position bar, in the right margin (clear of the pill) */
#define POSBAR_PAD 4
#define POSBAR_MIN 16
#define SLOTS      (ROWS + 2)   /* one spare row above and below for scrolling */
/* The EQ editor's curve, over the top of the list as Battery's graph is: 20 Hz
 * to 20 kHz on a log scale across the plot, +-12 dB top to bottom, worked out
 * at EQG_PTS points */
#define EQG_X0 10
#define EQG_X1 (UI_W - 10)
#define EQG_Y0 4
#define EQG_Y1 72
#define EQG_RANGE 12.0
#define EQG_PTS 100
#define ABOUT_MAX  16           /* Settings > About: the device's rows at most */
/* A row's value at its right, and what follows a name on its line (an album's
 * artist, the song after "Now playing"): 16 px in Atkinson, where meta is 15
 * (the owner, 2026-11-25); meta itself in the pixel families and a theme's own font. */
#define VALUE_FONT (S.f->value ? S.f->value : S.f->meta)
#define STEP       4            /* stepped-corner notch and hard-shadow offset (Pixel Pastel) */

#define DUR_SELECT 110          /* ms: pill moves to a neighbouring row */
#define DUR_SCROLL 120          /* ms: rows slide by one */
#define DUR_PUSH   200          /* ms: open a section / go back */
#define DUR_SHEET  240          /* ms: Now Playing slides up / down */
#define UNDER_SHIFT (UI_W / 3)  /* px the covered layer drifts (parallax) */
#define UNDER_DIM  110          /* opacity the covered layer loses (of 255) */
#define MOTION_STEP 8           /* px per step for `motion = stepped` */

/* ---------- menus ---------- */

/* (Items added later come after Settings in this numbering, which pixel_icons.h
 * follows; on Home they go before Settings.) */
enum { H_NOWPLAYING, H_SHUFFLE, H_SEARCH, H_ALBUMS, H_ARTISTS, H_ALBUM_ARTISTS, H_SONGS, H_PLAYLISTS,
       H_FAVOURITES, H_RECENT_ADDED, H_HISTORY, H_RADIO, H_SETTINGS, H_GENRES, H_COMPOSERS, H_YEARS, H_FOLDERS,
       H_PODCASTS, H_SHUFFLE_ALBUMS, H_N };
/* Home's "Update available!": first on Home while a newer Fathom is on offer
 * (update.found, from the update check) and not ignored (update.ignored); not
 * an item Settings > Interface > Home screen items shows, hides or moves. Its icon: circle-arrow-up
 * (Tabler), and Pixel Pastel's own after the items' (pixel_icons.h). */
#define H_UPDATE H_N
#define UPDATE_ICON 0xf703
/* Home's "Get language packs": after the update's row and like it, while the
 * library has names a pack would draw and that pack isn't there
 * (ui_pack_t.songs) nor put off (packs.ignored). The update's icon. It opens
 * Settings > Interface > Language packs. */
#define H_PACKS (H_N + 2)
#define PODCAST_ICON 0xe000   /* drawn into the icon font: tools/fonts/add_podcast_icon.py */
#define SHUFFLE_ALBUMS_ICON 0xe001   /* (and Shuffle all albums': tools/fonts/add_shuffle_albums_icon.py) */
/* Playlists: a smart playlist's icon, sparkles (Tabler, copied into the icon
 * font), and Pixel Pastel's own after the update's; yours have Home's playlist */
#define SMART_ICON 0xf6d7
#define PIXEL_SMART (H_N + 1)
/* Settings > Interface > Home screen items: the item being moved (Menu), arrows
 * up and down in its icon's place (Tabler's arrows-up-down, drawn into the icon
 * font: tools/fonts/add_move_icon.py), and Pixel Pastel's own after the smart one's */
#define MOVE_ICON 0xe002
#define PIXEL_MOVE (H_N + 2)
#define PIXEL_ICON_SCALE 2
#define ICON_W 22     /* the icon's column; the text starts after it */
#define ICON_GAP 10
#define BT_DEV_ROW 4   /* Settings > Bluetooth: on/off, Find headphones, Audio, Ear detection, then the devices */
#define SWATCH_W 30   /* Settings > Interface > Theme: a little picture of each theme */
#define SWATCH_H 20

/* Settings' pages, in their order (their names: SETTINGS in ui.c) */
enum { SET_SOUND, SET_PLAYBACK, SET_INTERFACE, SET_WIFI, SET_BLUETOOTH, SET_PODCASTS, SET_DISPLAY, SET_LIBRARY, SET_USB,
       SET_SHARE, SET_POWER, SET_SSH, SET_ABOUT };

/* Rows of the quick settings panel and of Settings > Display. */
typedef enum {
    ST_BRIGHTNESS, ST_SHUFFLE, ST_REPEAT, ST_SLEEP, ST_STOP_AFTER, ST_TIMEOUT,
    ST_DIM, ST_ON_CHARGING, ST_COVERS, ST_ALBUM_FLOW, ST_OUTPUT, ST_EQ, ST_LEVELLING, ST_DAC_FILTER, ST_PAUSE_UNPLUG, ST_AUTO_OFF,
    ST_RESCAN, ST_USB_DRIVE, ST_USB_COMPUTER, ST_USB_DAC, ST_N_SONGS, ST_N_ALBUMS, ST_N_ARTISTS, ST_N_PLAYLISTS,
    ST_BT, ST_WIFI,
    ST_SHUF_FRESH, ST_SHUF_INTERLUDES, ST_SHUF_WORKS, ST_SHUF_SPOKEN, ST_BALANCE, ST_VOL_LIMIT, ST_PURE, ST_TRANSPORT, ST_BATTERY, ST_LANGUAGE,
    ST_THEME, ST_ALBUM_ARTISTS, ST_POD_AUTO, ST_POD_KEEP, ST_POD_CLEAN, ST_POD_SPEED, ST_FIND_COVERS, ST_CROSSFEED, ST_WIDTH,
    ST_HOME_SCREEN, ST_N_UNREAD, ST_PACKS, ST_WRAP,
    ST_DARK_KEYS, ST_DARK_PLAY, ST_DARK_TRACK, ST_DARK_VOLUME,   /* Display > Keys with screen off, and its rows */
    ST_CLOCK_HOURS,                                              /* Interface > Clock: 24-hour or 12-hour */
} setting_t;

/* The theme editor: its colours, as it names them, and its rows */
enum { TC_BG, TC_SURFACE, TC_TEXT, TC_MUTED, TC_SELBG, TC_SELFG, TC_SIGNAL, TC_MODE, TC_INFO, TC_BATTERY,
       TC_ARTIST, TC_ALBUM, TC_CHIPBG, TC_CHIPFG, TC_WARNING, TC_DANGER, TC_N };
enum { TE_NAME, TE_BASE, TE_ACCENT, TE_COLOURS, TE_FONT, TE_SIZE, TE_SELECTION, TE_CORNERS, TE_RADIUS,
       TE_PROGRESS, TE_PLAYING, TE_CURSOR, TE_SHADOW, TE_MOTION, TE_SAVE, TE_DELETE, TE_N };

/* Context menu actions. */
typedef enum {
    CTX_PLAY, CTX_PLAY_NEXT, CTX_ADD_QUEUE, CTX_SHOW_QUEUE, CTX_GO_ALBUM, CTX_GO_ARTIST, CTX_INFO,
    CTX_Q_PLAY, CTX_Q_MOVE, CTX_Q_REMOVE, CTX_Q_CLEAR, CTX_FAV_ADD, CTX_FAV_REMOVE,
    CTX_ADD_PLAYLIST, CTX_PL_REMOVE, CTX_PL_MOVE, CTX_PL_DELETE, CTX_PL_RENAME,
    CTX_BT_FORGET, CTX_WIFI_FORGET,
    CTX_RADIO_PLAY, CTX_RADIO_ADD, CTX_RADIO_REMOVE,
    CTX_POD_REFRESH, CTX_POD_UNSUB, CTX_POD_DOWNLOAD, CTX_POD_CANCEL, CTX_POD_DELETE, CTX_POD_PLAYED, CTX_POD_UNPLAYED,
    CTX_POD_CHAPTERS, CTX_POD_SPEED, CTX_FIND_COVER, CTX_REMOVE_COVER, CTX_FIND_ANOTHER,
    CTX_SHUFFLE, CTX_LYRICS, CTX_FAVS,
    /* a set of several albums (an artist's, a genre's...): its songs shuffled, or its albums (each in order);
     * Menu on Home's Songs and Albums: the whole library's */
    CTX_SHUFFLE_SONGS, CTX_SHUFFLE_ALBUMS, CTX_SHUFFLE_ALL_SONGS, CTX_SHUFFLE_ALL_ALBUMS,
    CTX_HOME_HIDE,            /* Menu on a Home item (not Settings): hidden, as Home screen items does */
    CTX_HOME_EDIT,            /* Menu on any Home item, last: Settings > Interface > Home screen items */
} ctx_action_t;

/* Rows of the track info screen. */
enum { INFO_TITLE, INFO_ARTIST, INFO_ALBUM, INFO_TRACK, INFO_FORMAT, INFO_LENGTH, INFO_FILE, INFO_N };
#define LYR_SLOTS 28    /* the Lyrics screen: lines drawn at once, a screen's worth above and below what shows included */

/* ---------- ui_layout.c: a screen drawn from a layout (ui/layout.h) ---------- */

/* What the calls and the states are now, as the screen's own code says them */
typedef struct {
    const char *text[LC_N];             /* each call's text (NULL: nothing) */
    layout_flags_t flags;               /* the states that hold: LAYOUT_BIT(LF_*) */
    int num[LSRC_N], max[LSRC_N];       /* what a progress bar shows, of how much */
    int marker;                         /* the seek marker's place, of max[LSRC_POSITION] (-1: none) */
    int icons_w;                        /* how wide the status icons that are on are together, drawn from their row's right end */
} lay_values_t;
/* The cover's parts: the screen's code puts the picture or an icon there */
typedef struct {
    lv_obj_t *shadow, *art, *img, *icon, *icon_px, *pause;
    int size, shadow_on, pause_on;
    int spin, round;            /* turns a minute while it plays (0: still); cut round by its own alpha (radius = pill) */
} lay_cover_t;
/* One element as drawn */
typedef struct {
    lv_obj_t *obj;              /* the box, the label, the image, the cover's square, the bar's track */
    lv_obj_t *fill, *marker;    /* a progress bar's */
    lv_obj_t *knob;             /* ...and its picture that moves along it (NULL: none) */
    int knob_w, knob_h, knob_x;
    uint16_t file;              /* an image's picture as drawn (in the layout's pool; 0: none yet) */
    uint32_t ink;               /* ...and its one colour as drawn (0xFF000000 | rgb; 0: its own colours) */
    lv_obj_t **seg;
    lv_obj_t *shadow;           /* the cover's */
    const lv_font_t *font;
    int x, y, w, h;             /* where it was put; w -1: as wide as its text */
    int tw;                     /* a text's width, as last set */
    int empty;                  /* a text with nothing to say now */
    int text_h;                 /* how tall its letters are now: the lines it uses (for what is placed below it) */
    int lit, fill_w, marker_x;  /* a bar as drawn */
    int32_t pk;                 /* a level bar's peak (peak = yes): the level held, in 256ths (0..100 << 8) */
    uint32_t pk_at;             /* ...since when (ms), before it falls */
    uint8_t opa;                /* 0..100 as drawn */
    int dx, dy;                 /* moved by its states ("x.playing"), px, as drawn */
    uint8_t segments;           /* drawn as segments */
    lv_obj_t *strip;            /* an image of frames: the strip, moved in obj (its window, a frame wide) */
    int frame_w, frame_h, frame;   /* ...a frame's size, and the one showing */
    int step;                   /* ...with steps: the row showing (the value's) */
    /* a bar in characters (style = text): obj the part done, rest the part not, in cells of cell_w px */
    lv_obj_t *rest;
    int cells, cell_w;
    char ch_done[5], ch_rest[5];
    /* a bar of pictures: its image in fill, kept where the bar is as fill grows (NULL: in colours); its
     * track a picture (bg_image) */
    lv_obj_t *done;
    uint8_t bg_pic;
    int knob_y;                 /* ...its knob's place down, as drawn (a bar that fills up or down moves it so) */
} lay_part_t;
typedef struct lay_view {
    const layout_t *l;
    lv_obj_t *parent;
    int W, H;
    lay_part_t part[LAYOUT_MAX_ELEMS];
    lay_cover_t cover;
    int has_cover;
    lv_obj_t *icons;            /* the header's row of status icons, filled by the screen's code (NULL: the layout has none) */
    int n_anim;                 /* its images that are strips of frames */
    int n_anim_on;              /* ...those shown now, in its states (lay_update): the timer moves only those */
    int marquee;                /* its long texts may scroll now (lay_marquee): one that changes starts again */
    int n_meter;                /* its spectrum meters */
    uint32_t meter_ms;          /* ...as last moved */
    uint32_t level_ms;          /* its level bars' peaks, as last moved (lay_levels) */
    /* the music's level: its bars, dials and strips that show it (source = level ...), moved between its
     * lay_updates by lay_levels, in the values and states lay_update last had (vals) and shown as it left them */
    int n_level;
    lay_values_t vals;
    uint8_t on[LAYOUT_MAX_ELEMS];
    /* its backdrop (the cover blurred, Now Playing's): the element (NULL: none), its picture over its
     * bg, shown while the cover is; the pixels lay_backdrop made, w x h RGB565, freed at the next lay_build */
    const layout_elem_t *bd;
    lv_obj_t *bd_img;
    uint16_t *bd_px;
    lv_image_dsc_t bd_dsc;
} lay_view_t;
/* Its backdrop made again from the cover (art: n x n RGB565), if it has one: once per cover */
void lay_backdrop(lay_view_t *v, const uint16_t *art, int n);
/* Its elements that show the music's level at it now (level, left, right: 0..100), and nothing else */
/* (ms: a clock, for the peaks of bars with peak = yes, held a moment, then falling: 1 while one
 * is still above its level) */
int lay_levels(lay_view_t *v, const int level[3], uint32_t ms);
/* Its strips of frames at the frame due at ms (a clock in ms): only those
 * shown move, each at its fps. */
void lay_animate(lay_view_t *v, uint32_t ms);
lv_obj_t *lay_deco_make(lv_obj_t *parent, const layout_t *l, const layout_elem_t *e, int W, int H, int dy, uint16_t *file);
void lay_deco_apply(lv_obj_t *o, const layout_t *l, const layout_elem_t *e, layout_flags_t flags, uint16_t *file, int shown);
/* Its meters towards these bands (n_bands of them, 0..255; NULL: nothing
 * plays, they fall) at ms: up at once, down slowly, peaks held a moment. 1
 * while a bar or a peak is still up. */
int lay_meter(lay_view_t *v, const uint8_t *bands, int n_bands, uint32_t ms);
int lay_meter_level(const lay_view_t *v);   /* (the checks: its highest bar, 0..255) */
int lay_dial_tenths(const lay_view_t *v);   /* (the checks: its first dial's angle, tenths of a degree; INT32_MIN: none) */
/* v's parts made again from l, in parent, which is emptied first; l is kept, not copied */
void lay_build(lay_view_t *v, lv_obj_t *parent, const layout_t *l);
void lay_update(lay_view_t *v, const lay_values_t *val);
void lay_marquee(lay_view_t *v, int on);        /* its scrolling texts scroll, or rest */
/* Square RGB565 pixels, sn a side, made dn a side: averaged when smaller, smoothed when larger */
void lay_scale_565(const uint16_t *src, int sn, uint16_t *dst, int dn);
const lay_cover_t *lay_cover(const lay_view_t *v);   /* (there even when the layout has no cover: unseen) */
/* A text size of a layout: one of the theme's (LFONT_*), or px of its font */
const lv_font_t *lay_font(int role, int px, int face);
/* An element's corners, in px: square unless the theme's corners are round */
int lay_radius(int radius);
/* A picture stretched to w x h, k px at each of its sides kept as they are and the middle
 * stretched ([selection] slice): made once into *out (its pixels freed and made again on the
 * next call; w 0 frees them). 0, or -1 (no room: *out unusable). */
typedef struct { lv_image_dsc_t dsc; void *px; } lay_sliced_t;
int lay_slice(lay_sliced_t *out, const lv_image_dsc_t *src, int w, int h, int k);
/* A picture of the theme's own, by its name in a layout (NULL: none to be had) */
const lv_image_dsc_t *lay_picture(const layout_t *l, uint16_t at);
/* The label of the first text that says exactly this ("{screen}": the header's title), or NULL */
lv_obj_t *lay_text(const lay_view_t *v, const char *tmpl);
int  lay_has_cover(const lay_view_t *v);
/* ui.c, for it: where a font's capitals start below the top of its line and how
 * tall they are; a label's pauses at each end when it scrolls */
void cap_metrics(const lv_font_t *f, int *cap_top, int *cap_h);
void marquee_calm(lv_obj_t *l);

/* ---------- state ---------- */

typedef enum {
    L_HOME, L_ALBUMS, L_ALBUM_ARTISTS, L_ARTIST_ALBUMS, L_ARTISTS, L_CREDIT_ALBUMS, L_CREDIT_TRACKS,
    L_GENRES, L_GENRE_ALBUMS, L_COMPOSERS, L_COMPOSER_ALBUMS, L_COMPOSER_TRACKS, L_YEARS, L_YEAR_ALBUMS, L_FOLDER,
    L_TRACKS, L_SONGS, L_PLAYLISTS, L_PLAYLIST_TRACKS, L_HOME_EDIT,
    L_FAVOURITES, L_RECENT_ADDED, L_RECENT_PLAYED, L_MOST_PLAYED, L_HISTORY,
    L_SETTINGS, L_INTERFACE, L_THEMES, L_QUICK, L_DISPLAY, L_SOUND, L_EQ, L_EQ_EDIT, L_EQ_BAND, L_THEME_EDIT, L_THEME_COLOURS, L_BLUETOOTH, L_WIFI, L_WIFI_PASS, L_SHARE, L_SSH, L_USB, L_PLAYBACK, L_POD_SETTINGS, L_POWER, L_LIBRARY, L_ABOUT, L_SIGNAL,
    L_CONTEXT, L_INFO, L_QUEUE, L_PICK_PLAYLIST, L_SEARCH, L_RENAME, L_USB_ASK, L_WIFI_ASK, L_RADIO,
    /* Home > Radio > Find stations: its menu, genres, countries, a list of stations, search by name */
    L_RDIR, L_RDIR_GENRES, L_RDIR_COUNTRIES, L_RDIR_RESULTS, L_RDIR_SEARCH, L_PODCASTS, L_POD_SHOW, L_POD_SEARCH, L_POD_CHAPTERS,
    L_UPDATE, L_BATTERY, L_BAT_SPAN, L_BAT_HISTORY, L_UNINSTALL, L_PACKS, L_UPD_ASK, L_COVER_FIND,
    L_SMART_TRACKS,   /* a smart playlist's songs (parent: LIB_SMART_*) */
    L_UNREAD,         /* Settings > Library > Files not read */
    L_FAV_MENU,       /* Home > Favourites: a row per kind of favourite that has some */
    L_NP_FAVS,        /* Now Playing > Menu > Favourites: this song, album, artist (each a favourite or not) */
    L_DARK_KEYS       /* Settings > Display > Keys with screen off: the player's keys that act with it off */
} list_kind_t;

typedef struct {
    list_kind_t kind;
    int sel, top;
    int64_t parent;         /* artist, album or playlist id */
    int64_t parent2;        /* L_CREDIT_TRACKS, L_COMPOSER_TRACKS: the album (parent: the artist, composer) */
    lib_list_t items;       /* library-backed levels: row ids */
    char title[128];
    int title_ui;           /* the title is the UI's own words (translated), not a name */
    int back_to_np;         /* opened from Now Playing: closing it goes back there */
    int from_np;            /* opened from Now Playing's menu, and closing it goes to the lists (Go to album, Go to artist) */
    int typed;              /* a typing screen with results: the typing was left for them (typing_on) */
    int fav;                /* L_ALBUMS, L_ARTISTS, L_PLAYLISTS: the favourite ones alone (Favourites) */
} level_t;

typedef enum { R_SNAP, R_ANIMATE, R_CONTENT } render_mode_t;
typedef enum { TR_NONE, TR_FORWARD, TR_BACK, TR_NP_IN, TR_NP_OUT } trans_t;

/* Home > Favourites' rows: the kinds of favourite */
enum { FAVM_SONGS, FAVM_ALBUMS, FAVM_ARTISTS, FAVM_PLAYLISTS, FAVM_RADIO, FAVM_N };

struct ui_state {
    /* The themes found (the hooks' array: a rescan writes it again, themes_rescan), and cur_theme the
     * place among them of the one in use (-1: it's no longer there). The one in use is a copy, T():
     * the screens made with it stay as they are whatever the folders now hold. Two copies, used in
     * turn: what a theme asked for (its fonts' sizes, assets.c) is known by the theme_t that asked,
     * and the theme before's is given back once the next one's screens are made. */
    const theme_t *themes; int n_themes, cur_theme;
    theme_t live[2]; int live_at;
    const ui_fonts_t *fonts; int n_fonts;
    const ui_fonts_t *f;

    level_t stack[10]; int depth;   /* (ten: an EQ's band, quick settings over it and a network's password need nine) */
    int now_playing_view;   /* 1 when Now Playing is shown */
    /* Now Playing: the wheel moves a marker (scrub_s); OK jumps there, Back or
     * SCRUB_IDLE_MS without turning cancel */
    int scrubbing, scrub_s;
    uint32_t scrub_last, scrub_seq;
    int battery_pct;        /* -1 = unknown (hidden) */
    int vol_value, vol_max; /* the volume now, of how much (ui_volume); vol_value -1: not known */
    int vol_cdb;            /* ...in 1/100 dB (UI_VOLUME_NO_DB: no dB scale, or not known) */
    int meter_on;           /* the player measures for a spectrum meter (Now Playing shows one, lit) */
    int meter_busy;         /* ...and its bars are up, or falling (the timer runs on till they are down) */
    int level_on;           /* ...it measures the music's level (Now Playing shows a bar, dial or strip of it) */
    int level_busy;         /* ...still above 0, falling */
    int level_peak;         /* ...a bar's peak (peak = yes) still above its level, falling */
    int level_q[3];         /* ...as shown: level, left, right, 0..100 in 256ths (a VU meter's ballistics) */
    uint32_t level_ms;      /* ...as last moved */
    uint32_t key_lit[2];    /* Prev's and Next's light ([prev_key], [next_key] states) until then (lv_tick), 0: off */
    lv_obj_t *toast, *toast_lbl;
    lv_timer_t *toast_timer;
    int toast_held;               /* a toast that stays until <Back> (ms 0): <Back> puts it away */
    lv_obj_t *lvl, *lvl_lbl, *lvl_bar;     /* level bar overlay (brightness) */
    lv_obj_t *letter, *letter_lbl;          /* fast scrolling: the current initial */
    lv_timer_t *letter_timer;
    uint32_t wheel_last; int wheel_streak;  /* wheel acceleration */
    int wrapped;            /* the list just went round: +1 past its end to its start, -1 back (the rows slide that way) */

    /* typing with the wheel (Search, Rename): the text, and the letter shown.
     * ENTRY_CAP bytes with its end (63 of text); a Wi-Fi password one more,
     * for a router's key of 64 hexadecimal digits */
#define ENTRY_CAP 64
    char entry[ENTRY_CAP + 1];
    int entry_ch;                           /* index into the letters; == strlen(letters): results / done */
    int entry_back;                         /* the cursor: how many letters from the end (<Prev>, <Next>); 0: at the end */
    /* A Wi-Fi password is typed over another typing screen (quick settings,
     * from Search or a name): that screen's text and wheel, kept meanwhile */
    char entry_kept[ENTRY_CAP + 1];
    int entry_kept_ch, entry_kept_back, entry_kept_on;
    /* Find stations and Find podcasts search by themselves a moment after
     * the typing stops (find_timer); find_jump: the answer, when it comes,
     * takes the selection to the first one found (asked for with <Menu> or
     * the wheel's Search, not while typing) */
    lv_timer_t *find_timer;
    int find_jump;
    char pod_asked[64];                     /* the podcast search last asked for */
    lib_search_t found;                     /* Search: the results */
    int64_t rename_id;
    lv_timer_t *lvl_timer;
    int charging;
    ui_hooks_t hooks;
    int editing;            /* a value row is being changed with the wheel */

    int moving;             /* Queue: the selected track moves with the wheel */
    int64_t move_track;     /* ...which one (its row changes when the song does) */
    int home_order[H_N];    /* every Home item, in the order set in Settings > Interface > Home screen items */
    int home_hidden[H_N];   /* by item */
    int home[H_N + 2], home_n;  /* the items shown on Home (+ H_UPDATE and H_PACKS, first, when there are) */
    lv_timer_t *marquee_timer;  /* starts scrolling long text after a pause */
    lv_timer_t *anim_timer;     /* moves a layout's strips of frames (only while one has some, the screen lit) */
    lv_obj_t *np_pause, *empty;
    int lib_counts[4];      /* songs, albums, artists, playlists (Library screen) */
    int lib_unread;         /* music files the scans couldn't read (its last row, and that list) */
    uint32_t reset_armed;   /* About > Reset: first press time; a second within 3 s resets */
    uint32_t uni_armed;     /* About > Uninstall Fathom > Uninstall: the same */
    ui_pack_t packs[UI_MAX_PACKS];   /* Language packs: the packs, as the device last gave them */
    int packs_all;          /* ...every pack the library needs is being fetched, one after another */
    int npacks;
    uint32_t pack_armed;    /* ...Remove: the first press's time */
    int pack_armed_i;
    ui_uninstall_t uni;     /* its state, as the device last gave it */
    lv_obj_t *uni_ov;       /* the screen while it waits for the H2 to be switched off */
    char output[80];
    int pure, bitperfect;   /* Pure mode for this output; ...and nothing changes the samples */
    uint32_t seek_last; int seek_streak;

    /* the context menu's subject and actions */
    ctx_action_t ctx[16]; int ctx_n;
    int64_t ctx_track, ctx_album, ctx_artist, ctx_playlist;
    int ctx_credited;                         /* ctx_artist from Artists (credited), not Album artists */
    int ctx_group;                            /* a genre's, composer's, year's or folder's row: its list's view (LIB_GENRES...), else 0 */
    int64_t ctx_group_id;                     /* ...and its id (a folder's: its own, not the list's -id) */
    int smart_n[LIB_SMART_N];                 /* Playlists: each smart playlist's songs, as last opened */
    int ctx_qidx;           /* queue row the menu is for, -1 if none */
    int ctx_plpos;          /* row in your own playlist the menu is for, -1 if none */
    lib_list_t pick_ids;    /* "Add to playlist": the tracks to add */
    int pick_gen;           /* ...+1 each time they're chosen: an older list of playlists left open isn't for them */
    lib_list_t pick_pls;    /* ...and your playlists to choose from */
    uint32_t delete_armed;  /* "Delete playlist": first press time */
    uint32_t clear_armed;   /* "Clear queue": first press time */
    uint32_t forget_armed;  /* "Forget this device" or "...network": first press time */

    library_t *lib;
    player_t *player;
    player_now_t now;       /* refreshed on every render */
    uint32_t np_seq;        /* player seq the Now Playing art belongs to */
    uint16_t art_px[LIB_ART_LARGE * LIB_ART_LARGE];
    uint32_t art_rgb;       /* the colour the cover in art_px gives (layout_art_colour) */
    lv_image_dsc_t art_dsc;
    uint16_t *art_fit;      /* ...at the size of a layout's cover, where that isn't the library's (NULL: it is) */
    int art_fit_size;
    int art_fit_round;      /* ...with an alpha plane after it that cuts it round (a spinning cover's, radius = pill) */
    int64_t spin_acc;       /* a spinning cover: how far it has turned (tenths of a degree x 60000) */
    int spin_at;            /* ...and its angle as drawn, tenths of a degree */
    uint32_t spin_ms;       /* ...as last moved */
    /* Find cover (net/coverfind.h): the album, the match shown, its picture */
    lv_obj_t *cf, *cf_art, *cf_img, *cf_title, *cf_artist, *cf_meta, *cf_note, *cf_hint;
    uint16_t *cf_px;        /* (LIB_ART_LARGE square: made when a picture shows, gone with the screen: cf_px_free) */
    lv_image_dsc_t cf_dsc;
    int64_t cf_album;
    int cf_k;                 /* the match shown */
    int cf_drawn;             /* what's drawn: (find state, matches, picture state, k) */
    unsigned cf_batch_seq;    /* Find missing covers: the last batch said */

    /* what the list showed last time, to decide which animation applies */
    int last_depth, last_top, last_np;
    list_kind_t last_kind; int64_t last_parent;

    /* animation state (current values, so new input can retarget smoothly) */
    int pill_y, pill_target, rows_off, colored_slot;
    layout_flags_t colored_common;   /* the states the rows were coloured in (a change: coloured again) */

    /* screen transitions: a snapshot ("ghost") of the old screen moves with the new one */
    lv_obj_t *ghost;
    lv_draw_buf_t *ghost_buf, *pending;
    trans_t tr;
    int text_x0;            /* left text indent for rows (room for the cursor) */

    struct { int rows, pitch, row_h, margin, margin_r, top, bottom; } geo;   /* the list's measures (ROWS, ROW_PITCH, ROW_H, ROW_MARGIN), and
                                                            * the room a layout leaves above the first row */

    /* widgets */
    /* the header: drawn from a layout (ui_layout.c). h_left: its title's label (NULL: the layout has none) */
    lv_obj_t *scr, *header, *h_left;
    lay_view_t hdr_view;
    /* the footer: a theme's lines at the foot of every list (footer.layout), what plays */
    lv_obj_t *foot;
    lay_view_t foot_view;
    int foot_on;            /* the theme has one */
    char hdr_title[160];    /* what the title says */
    int hdr_icons_w;        /* the status icons that are on: how wide together */
    lv_obj_t *list, *rows_box, *pill, *pill_notch[4], *pill_cursor;
    lv_obj_t *rows_win;     /* what of the rows' box shows: whole rows, down the list's room (the next one never peeks in) */
    lv_obj_t *posbar;       /* where the selection is in a list longer than the screen */
    lv_obj_t *row[SLOTS_MAX], *row_lbl[SLOTS_MAX], *row_meta[SLOTS_MAX], *row_dot[SLOTS_MAX], *row_eq[SLOTS_MAX][3];
    lv_obj_t *row_mimg[SLOTS_MAX];  /* the playing mark as the layout's picture ([list] mark_image) */
    lv_obj_t *row_medge[SLOTS_MAX]; /* ...or a line at the playing row's edge ([list] mark_edge) */
    lv_obj_t *pill_edge;            /* a line at the selection's edge ([selection] edge) */
    lv_obj_t *row_line[SLOTS_MAX], *row_lt[SLOTS_MAX], *row_la[SLOTS_MAX];   /* album rows: title and artist, one line */
    lv_obj_t *row_icon[SLOTS_MAX], *row_picon[SLOTS_MAX];   /* Home: an icon glyph, or a pixel icon */
    lv_obj_t *row_mark[SLOTS_MAX];                      /* a podcast episode on the card: an arrow onto a line */
    lv_obj_t *row_sw[SLOTS_MAX], *row_sw_part[SLOTS_MAX][3];  /* Theme: a little picture of each (bar, text, accent) */
    lv_obj_t *row_cov[SLOTS_MAX];       /* Albums: each album's cover, the library's 34 px thumbnail */
    lv_image_dsc_t cov_dsc[SLOTS_MAX];  /* (their pixels: g_cov, only while Albums is shown) */
    int64_t cov_id[SLOTS_MAX];          /* the album each slot shows (-1: to be read) */
    unsigned char cov_has[SLOTS_MAX];   /* ...and whether it has a picture (Podcasts: a show without one shows an icon) */
    lv_obj_t *row_num[SLOTS_MAX];       /* a layout's "number = yes": the row's number, first (NULL: not made) */
    lv_obj_t *row_wheel[SLOTS_MAX], *row_ch[SLOTS_MAX][3];   /* the typing row: letter before, the wheel's (larger), after */
    /* a list's layout's boxes and pictures, in each row's cell; the picture each image shows (the layout's pool) */
    lv_obj_t *row_deco[SLOTS_MAX][LAYOUT_MAX_DECOR];
    uint16_t deco_file[SLOTS_MAX][LAYOUT_MAX_DECOR];
    unsigned char slot_shown[SLOTS_MAX];   /* the slot has a row of the list */
    lv_obj_t *pill_img, *list_bg;       /* the selection as a picture; a picture behind the list (NULL: none) */
    int slot_playing[SLOTS_MAX];
    int la_artist[SLOTS_MAX];     /* what follows the row's name is an artist (an album's, a song's): [list] artist_color */
    int slot_accent[SLOTS_MAX];   /* drawn in the theme's accent colour (Home's Update available!) */
    int slot_mark[SLOTS_MAX];     /* the on-the-card mark before the meta (a downloaded podcast episode) */
    unsigned char slot_opens[SLOTS_MAX];   /* the row opens more (row_opens_more): a layout's state opens_more */
    /* album rows (line_layout): shown so, and how wide the title and the
     * artist are in full */
    int line_on[SLOTS_MAX], line_tw[SLOTS_MAX], line_aw[SLOTS_MAX];
    /* Settings > About's rows from the device (about_look): read at most once
     * a second, not for every count and row (the battery's are read from the
     * PMIC: scrolling there lagged) */
    int about_n, help_shown;
    uint32_t about_at;
    char about_lbl[ABOUT_MAX][32], about_val[ABOUT_MAX][48];
    dt_t clk;               /* About > Clock: the date and time being set */
    lv_obj_t *clk_ov;       /* ...on its own screen, over everything */
    /* "Turn on Wi-Fi?" answered Turn on, or something asked for while Wi-Fi
     * was still joining: what to do once it connects, if the screen it was
     * asked from is still there (wifi_then_run) */
    struct {
        int what, armed, depth, sel, q_null;
        list_kind_t kind;
        uint32_t at;
        rdir_query_t q;
    } wifi_then;
    lv_obj_t *np_radio, *np_radio_px;   /* the radio's sign where a cover would be */
    /* Albums as cover flow (Settings > Interface > Cover flow): a panel over the
     * rows of a list of albums. The picture (ui/coverflow.c) and what is under it. */
    lv_obj_t *flow, *flow_img, *flow_title, *flow_by, *flow_track, *flow_thumb;
    lv_obj_t *flow_az[27];              /* "#", A to Z along the foot: where in the alphabet (a list by name) */
    lv_obj_t *flow_az_pill;             /* round themes: a small pill behind the letter that's on */
    int flow_az_every;                  /* 1: every letter drawn; 2: every other (a wide font), and the one that's on */
    int flow_az_on;                     /* the letter lit (0 "#", 1..26; -1: none) */
    lv_image_dsc_t flow_dsc;
    int flow_shift;                     /* the slide under way (FLOW_STEPs: 0 at rest) */
    int flow_sel;                       /* the album the picture is of, of flow_ids (-1: none yet) */
    const int64_t *flow_ids;            /* ...the list it belongs to, as last drawn */
    unsigned flow_gen;                  /* ...and the library then */
    int flow_theme;                     /* ...and the theme */
    int64_t flow_named;                 /* the album the two lines under it name */
    lv_timer_t *flow_more;              /* covers still to read: the picture is drawn again */
    /* Now Playing: drawn from a layout (ui_layout.c); the cover's parts are the view's, filled here */
    lv_obj_t *np, *np_img, *h_mode;
    lay_view_t np_view;
    /* header indicators: each slot shows the theme's icon or the built-in symbol */
#define HDR_SLOTS 6
    lv_obj_t *h_slot_img[HDR_SLOTS], *h_slot_sym[HDR_SLOTS];
    lv_obj_t *h_pulse;      /* the charging icon, pulsing (NULL: none) */
    int h_pulse_opa;        /* ...how bright it is now */
    int h_pulse_moved;      /* ...and it went with the header's parts (a theme applied): the pulse goes on, on the new icon */
    int hdr_off;            /* Now Playing has the whole screen (its layout's header = hide), or the theme has no header
                             * (show = no): the header is hidden, not kept up to date */
    /* the header's place and size, and the area every screen has beside it (HDR_Y ... AREA_H) */
    int hdr_y, hdr_h, area_y, area_h;
    int hdr_none;           /* the theme's header.layout says show = no: none on any screen */
    lv_obj_t *np_slot_img[HDR_SLOTS], *np_slot_sym[HDR_SLOTS];   /* ...and the status icons' places in its own row (NULL: it has none) */
    int pending_top, ghost_top;   /* where the snapshot for a transition was: under the header, or at the screen's top */
    int asleep;             /* the screen is off: no animations, nothing drawn */
    int media_key;          /* the key being handled is from the headphones' buttons (ui_media_key) */
    int theme_gen;          /* +1 at each apply_theme() (the header lays itself out again) */
    render_mode_t wake_mode;   /* the render put off while asleep: R_SNAP if a level or view changed */
    int ticking;            /* rendering for ui_tick_1s (nothing asked for it) */
    unsigned lib_gen;       /* +1 when the library changed (rows read again) */
    struct fill_sig {       /* a library list's rows as last filled */
        const level_t *l; list_kind_t kind; int64_t parent, parent2, track, album;
        const int64_t *ids; int n, top, sel, active, moving, theme_gen; unsigned lib_gen;
    } fill_sig;
    int64_t next_id; unsigned next_gen;   /* Now Playing's "Next:", as last read */
    int cov_size;           /* the rows' pictures' size now (cov_px): 34, less in a layout's lower rows, 0 none */
    int cov_radius;         /* ...and their corners as shaped (cov_radius: -1 the theme's) */
    int64_t np_fav_id; unsigned np_fav_gen, fav_gen; int np_fav;   /* whether the song playing is a favourite, as last asked */
    int favm_n[5], favm_row[5], favm_rows;   /* Favourites: each kind's count (FAVM_*), the kinds shown in order */
    int npf_kind[3], npf_n; int64_t npf_id[3];   /* Now Playing's Favourites: song, album, artist (NPF_*) and their ids */
    char next_text[256];
    char next_artist[256], next_album[256];   /* ...its artist and album ({next_artist}, {next_album}) */
    /* Settings > Bluetooth, as of the last look */
    ui_bt_dev_t bt[16];
    int bt_n, bt_on, bt_link, wifi_link;
    char bt_busy[32], ctx_bt[18];
    int bt_back_to, bt_back_gone;   /* Settings > Bluetooth: the row to select again once Bluetooth is back on (0: none), and
                                     * that its rows have been seen to go (the H2 takes a moment to stop it) */
    /* Settings > Wi-Fi, as of the last look */
    ui_wifi_status_t wifi_st;
    ui_wifi_net_t wifi[24];
    int wifi_n, wifi_on;
    char wifi_busy[32], wifi_pass_ssid[33], ctx_wifi[33];
    /* Settings > Network drive, as of the last look */
    ui_share_t share;
    int share_on;
    ui_ssh_t ssh;
    int ssh_on;
    /* the EQ: the output playing now, its profile ("" = off), the profiles on the card */
    char eq_out[64], eq_name[64];
    char eq_names[64][64];
    int eq_n;
    /* the EQ editor: the profile being edited, its name, a delete awaiting confirmation */
    eq_profile_t eqe;
    char eqe_name[64];
    uint32_t eqe_del_armed;
    /* Radio: the stations on the card (-1: no fathom/radio.txt), as many as
     * radio_n (radio_fetch: no room kept for RADIO_MAX) */
    radio_station_t *radio;
    int radio_n;
    int64_t radio_key[RADIO_MAX];   /* each one's picture in the list's cache (COV_RADIO | its icon's id; -1: no icon) */
    int radio_art;          /* art_px holds the radio's cover */
    int radio_logo;         /* ...or, the song having none, the station's logo: */
    char logo_url[520];     /* the station whose icon was read for it, or tried ("?": to be read again) */
    unsigned logo_seq, ricon_seq;   /* the icons on the card as last looked at (ricon_seq), for it and for the list */
    /* Find stations (net/radiodir.h): the request running (RD_JOB_*) for the
     * level at rd_job_depth; the open list's stations (Results, Search) and its
     * query; the countries; how the last request for the list went; the
     * station a context menu is for */
    int rd_job, rd_job_depth;
    /* Where the station on air was started from: a list of the directory still
     * open (its level's depth: Next and Previous go through that list), such
     * a list since left with the station not one of the user's (-1: it plays
     * alone, no Next), or anything else (0: the user's stations, Random). */
    int radio_from;
    int rd_state;           /* RD_IDLE, RD_FAILED (rd_msg says why) */
    char rd_msg[96];
    rdir_query_t rd_q;
    radio_station_t *rd_st;
    rdir_meta_t *rd_meta;
    int rd_n;
    rdir_country_t *rd_cty;
    int rd_cty_n;
    radio_station_t rd_ctx;
    int rd_ctx_i;           /* its row in rd_st, -1 if it isn't one */
    uint32_t rd_del_armed;  /* "Remove from your stations": first press time */
    /* Updates: as of the last look; the progress screen over everything while
     * one downloads, unpacks or installs (NULL: not shown) */
    ui_update_t upd;
    lv_obj_t *upd_ov, *upd_title, *upd_bar, *upd_detail, *upd_hint;
    lv_obj_t *scan_ov, *scan_step, *scan_count, *scan_left, *scan_file;   /* Rescan's progress (ui_show_scan) */
    lv_timer_t *scan_timer;
    int scan_was;           /* the step shown (-1: none yet) */
    uint32_t scan_t0, scan_left_at;
    lv_obj_t *wn_ov, *wn_body, *wn_hint;   /* What's new: the panel, its points, the hint */
    lv_obj_t *wn_row[16];     /* ...each point (the wheel moves through them a whole point at a time) */
    int wn_h[16], wn_n, wn_first, wn_last;
    char wn_ver[24], wn_text[1024];
    /* Settings > Power > Battery: the history as of bat_at (ms), its graph
     * (over the list, which moves down below it: list_y0), the span shown */
    batrep_t bat;
    int bat_days, bat_span;   /* bat_span: -1 since full charge, else one of bat.span */
    uint32_t bat_at;
    lv_obj_t *bat_graph, *bat_lbl[9];
    lv_obj_t *eq_graph, *eq_lbl[3], *eq_warn;   /* the EQ editor's curve (eq_place) */
    eq_profile_t eqg_for;                     /* the profile eqg_db[] was worked out for */
    int eqg_have;
    float eqg_db[EQG_PTS];                    /* its bands' response, preamp left out */
    /* the theme editor (Settings > Interface > Theme, Menu on a theme) */
    theme_t the;                              /* the theme being made or changed */
    theme_t the_saved;                        /* ...as it was opened or last saved (the_changed) */
    char the_file[128];                       /* its file in the themes folder ("" = not saved yet) */
    int the_dirty;                            /* changed since it was opened or saved */
    int the_acc;                              /* the accent picked (ACCENTS), -1 = its own colours */
    int the_pal;                              /* the colour being picked (the_pal_at), -1 = its own */
    uint32_t the_back_armed, the_del_armed;
    int rename_theme;                         /* the name entry names the theme, not a playlist */
    int rename_eq;                            /* ...or an EQ: 1 a new one, 2 the one being edited (named rename_eq_from) */
    char rename_eq_from[64];
    /* Podcasts (Home > Podcasts; net/podsync.h): read from the card when the
     * pages open, and again when the worker changed something */
    pod_show_t *pod_shows; int pod_n;
    char pod_cur[13]; int pod_ci;             /* the show open (its id; its index in pod_shows, -1 none) */
    pod_episode_t *pod_eps; int pod_ne;
    pod_state_t *pod_st; int pod_nst;
    unsigned char pod_on_card[POD_MAX_EPISODES];
    int64_t pod_seen;                         /* the open show: episodes newer than this are new */
    unsigned pod_changed, pod_failed, pod_imported;
    pod_show_t *pod_found; int pod_nf, pod_search;   /* Find podcasts: the shows found, how it went */
    pod_show_t *pod_found2;       /* a search's answer comes in here, then takes pod_found's place */
    int pod_kept;                 /* the shows found are an earlier search's: what's typed now found none (typing) */
    char pod_opml[300];                       /* an OPML file to import ("" none) */
    int pod_ctx;                              /* the episode (or show) a menu is for */
    char pod_ctx_key[13], pod_ctx_url[512];   /* ...which (found again when the lists are read again) */
    uint32_t pod_del_armed;
    struct { char id[13], key[13]; uint32_t pos, len, saved, told; int marked; } pod_play;   /* the episode playing: kept on the card
                                                                                 (marked: Mark as played on it, which its saves keep;
                                                                                 told: the place a stream couldn't start at, said) */
    uint32_t pod_auto_at;
    pod_chapter_t pod_ch[64]; int pod_nch;    /* the episode playing's chapters */
    char pod_ch_key[13];
    int pod_cover;                            /* Now Playing shows the show's cover */
    lv_obj_t *thp, *thp_in, *thp_hd, *thp_bat, *thp_mode[2], *thp_sel, *thp_notch[4], *thp_cur, *thp_sel_t,
             *thp_sel_m, *thp_dot, *thp_eq[3], *thp_row_t, *thp_row_m, *thp_track, *thp_fill, *thp_seg[10],
             *thp_warn;                       /* its preview over the list (the_place) */
    int list_y0;
    /* Lyrics (ui_lyrics.c): the screen, whose song, how its lookup stands */
    lv_obj_t *lyr_ov, *lyr_title, *lyr_artist, *lyr_body, *lyr_pagewin, *lyr_page, *lyr_msg, *lyr_hint;
    /* behind the words: the album's cover over the whole screen, blurred and shaded with the theme's background */
    lv_obj_t *lyr_bg;
    uint16_t *lyr_bg_px;                      /* UI_W x UI_H, held while the screen is up */
    lv_image_dsc_t lyr_bg_dsc;
    int64_t lyr_bg_album;                     /* whose cover it is */
    int lyr_bg_on;                            /* there is one (the album has a cover) */
    uint32_t lyr_bg_ink;                      /* its colour at its nearest to the words': they are kept clear of it */
    /* timed lyrics: a strip of lines, one label each, that slides when the line being sung changes */
    lv_obj_t *lyr_win, *lyr_roll, *lyr_slot[LYR_SLOTS];   /* (the window the strip shows through) */
    int lyr_slot_line[LYR_SLOTS];             /* the line each shows (-1: none) */
    int16_t lyr_slot_y[LYR_SLOTS], lyr_slot_h[LYR_SLOTS];
    int lyr_shift;                            /* px the strip is from its place, while it slides */
    lv_timer_t *lyr_timer;
    lyrics_t lyr;                 /* the lyrics shown */
    lf_song_t lyr_song;
    int64_t lyr_track;
    int lyr_state;                /* LF_* */
    int lyr_online, lyr_tried;    /* it is, or was, looked up online; it was before, and not found */
    int lyr_follow;               /* the song playing: its place and its changes are followed */
    int lyr_auto;                 /* timed lyrics move with the song (Menu: or only with the wheel) */
    int lyr_from_np, lyr_depth;
    int lyr_line;                 /* timed, read with the wheel: the line in the middle; a page: its first line */
    int lyr_last;                 /* a page: its last line */
    int lyr_skip, lyr_rows_more;  /* a page whose first line is taller than it: its rows read past, and more below */
    int lyr_manual;               /* the wheel moved it, at lyr_manual_at: not following the song until it rests */
    uint32_t lyr_manual_at;
    int lyr_drawn, lyr_drawn_sung;   /* as drawn: the line in the middle, the line being sung */
    /* {lyric} and {lyric_next}: the song playing's timed lyrics, read (lf_ask, from the card alone) while a
     * layout in use names them, and the line sung, followed by a timer (ui_lyrics.c) */
    lv_timer_t *ll_timer;
    lyrics_t ll;
    int64_t ll_track;             /* whose they are (0: none playing) */
    int ll_state;                 /* LL_* */
    int ll_line;                  /* the line being sung (-1: none: before the first, after the last) */
};
/* The one there is (ui.c). The interface's files have always called it S: the
 * name the linker sees is longer, so that it can meet no other. */
extern struct ui_state g_ui;
#define S g_ui

/* The rows' fields per slot (S.row[j], S.row_lbl[j]...), listed once: the
 * objects rows_build makes (SLOT_OBJS: cleared when it makes a set) and what
 * a fill says of each row (SLOT_VALUES). All of them move with their rows
 * (rows_move) and are kept with a set of rows (row_set): a field per slot
 * added to struct ui_state goes in one of these lists. (cov_dsc is not one:
 * each row's image points at its own, which stays where it is.) */
#define SLOT_OBJS(X) X(row) X(row_lbl) X(row_meta) X(row_dot) X(row_eq) X(row_mimg) X(row_medge) X(row_line) \
    X(row_lt) X(row_la) X(row_icon) X(row_picon) X(row_mark) X(row_sw) X(row_sw_part) X(row_cov) X(row_num) \
    X(row_wheel) X(row_ch) X(row_deco) X(deco_file)
#define SLOT_VALUES(X) X(cov_id) X(cov_has) X(slot_shown) X(slot_playing) X(slot_accent) X(slot_mark) X(slot_opens) \
    X(line_on) X(line_tw) X(line_aw) X(la_artist)
#define SLOT_FIELDS(X) SLOT_OBJS(X) SLOT_VALUES(X)

enum { RD_JOB_NONE, RD_JOB_LIST, RD_JOB_RANDOM };
enum { RD_IDLE, RD_FAILED };
enum { RD_MENU_SEARCH, RD_MENU_RANDOM, RD_MENU_POPULAR, RD_MENU_GENRES, RD_MENU_COUNTRIES, RD_MENU_N };

/* ---------- helpers ---------- */

static inline lv_color_t C(uint32_t rgb) { return lv_color_hex(rgb); }
static inline const theme_t *T(void) { return &S.live[S.live_at]; }

static inline lv_obj_t *box(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static inline lv_obj_t *label(lv_obj_t *parent)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    return l;
}

/* fill() and show() change an object only when it differs: LVGL redraws an
 * object on every style or flag call, even one that changes nothing, and the
 * screens are rendered again every second (a whole screen redrawn and sent
 * to the panel once a second, at rest). */
static inline void fill(lv_obj_t *o, uint32_t rgb)
{
    if (!lv_color_eq(lv_obj_get_style_bg_color(o, 0), C(rgb))) lv_obj_set_style_bg_color(o, C(rgb), 0);
    if (lv_obj_get_style_bg_opa(o, 0) != LV_OPA_COVER) lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
}

/* ...and a fill that runs from its colour to `to` (set 1), top to bottom or left to right (horizontal 1),
 * with LVGL's own gradient (no picture: nothing held), which our LVGL dithers to the panel's 16 bits
 * as it draws (patches/lvgl/0003: no bands); set 0, one colour again */
static inline void fill_to(lv_obj_t *o, int set, uint32_t to, int horizontal)
{
    lv_grad_dir_t dir = !set ? LV_GRAD_DIR_NONE : horizontal ? LV_GRAD_DIR_HOR : LV_GRAD_DIR_VER;
    if (lv_obj_get_style_bg_grad_dir(o, 0) != dir) lv_obj_set_style_bg_grad_dir(o, dir, 0);
    if (set && !lv_color_eq(lv_obj_get_style_bg_grad_color(o, 0), C(to))) lv_obj_set_style_bg_grad_color(o, C(to), 0);
}

/* An edge's colour and a corner's radius, set only when they differ (setting
 * one again, the same, has LVGL draw the object again: the screens are
 * rendered every second) */
static inline void set_border_color(lv_obj_t *o, uint32_t rgb)
{
    if (!lv_color_eq(lv_obj_get_style_border_color(o, 0), C(rgb))) lv_obj_set_style_border_color(o, C(rgb), 0);
}

static inline void set_radius(lv_obj_t *o, int r)
{
    if (lv_obj_get_style_radius(o, 0) != r) lv_obj_set_style_radius(o, r, 0);
}

/* Pixels the UI makes itself, described for LVGL to draw: w by h, a byte
 * each of coverage (LV_COLOR_FORMAT_A8) or two of colour (RGB565) */
static inline void image_dsc(lv_image_dsc_t *d, lv_color_format_t cf, int w, int h, const void *px, size_t size)
{
    d->header.magic = LV_IMAGE_HEADER_MAGIC;
    d->header.cf = cf;
    d->header.w = w;
    d->header.h = h;
    d->header.stride = w * (cf == LV_COLOR_FORMAT_A8 ? 1 : 2);
    d->data_size = size;
    d->data = px;
}

static inline void style_label(lv_obj_t *l, const lv_font_t *font, uint32_t color)
{
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, C(color), 0);
}

static inline void show(lv_obj_t *o, int on)
{
    if (!on == lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (on) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

#ifdef FATHOM_UI_SHOW
extern int g_set_text_fail;   /* (the checks: the next copies made without memory) */
#define SET_TEXT_FAILS() (g_set_text_fail > 0 && g_set_text_fail--)
#else
#define SET_TEXT_FAILS() 0
#endif

/* Change a label only when something really differs: any text or style update
 * makes LVGL lay the label out again, which restarts a scrolling label from
 * its start (the screens re-render every second). */
static inline void text_copy_free(lv_event_t *e) { free(lv_obj_get_user_data(lv_event_get_target(e))); }

/* The comparison is with a copy of what was set (the label's user data): a
 * label cut short with "..." holds its text with the dots in, so it never
 * compares equal, and was laid out and redrawn every second. (Labels set
 * here are set only here, once they have been.) */
static inline void set_text(lv_obj_t *l, const char *s)
{
    char *had = lv_obj_get_user_data(l);
    if (had ? !strcmp(had, s) : !strcmp(lv_label_get_text(l) ? lv_label_get_text(l) : "", s)) return;
    lv_label_set_text(l, s);
    size_t n = strlen(s) + 1;
    char *copy = SET_TEXT_FAILS() ? NULL : realloc(had, n);
    /* (no memory for the copy: the label as if never set here, its freeing at its
     * end taken off too; left on, the next copy put a second one on, and the copy
     * was freed twice when the label went) */
    if (!copy) {
        free(had);
        lv_obj_set_user_data(l, NULL);
        if (had) lv_obj_remove_event_cb(l, text_copy_free);
        return;
    }
    memcpy(copy, s, n);
    if (!had) lv_obj_add_event_cb(l, text_copy_free, LV_EVENT_DELETE, NULL);
    lv_obj_set_user_data(l, copy);
}

/* How wide a text is on one line in a font, in px */
static inline int text_w(const char *s, const lv_font_t *font)
{
    lv_point_t sz;
    lv_text_get_size(&sz, s, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

/* A translated text with a number in it: tr_num(b, n, "%s songs", 12) */
static inline void tr_num(char *out, size_t cap, const char *fmt_en, long v)
{
    char num[24];
    snprintf(num, sizeof num, "%ld", v);
    tr_fill(out, cap, fmt_en, num, NULL);
}

static inline void set_pos_width(lv_obj_t *o, int x, int y, int w)
{
    if (lv_obj_get_style_x(o, 0) != x || lv_obj_get_style_y(o, 0) != y) lv_obj_set_pos(o, x, y);
    if (lv_obj_get_style_width(o, 0) != w) lv_obj_set_width(o, w);
}

static inline void set_text_color(lv_obj_t *o, lv_color_t c)
{
    if (!lv_color_eq(lv_obj_get_style_text_color(o, 0), c)) lv_obj_set_style_text_color(o, c, 0);
}

static inline void fmt_time(char *b, size_t n, int secs, int neg)
{
    snprintf(b, n, "%s%d:%02d", neg ? "-" : "", secs / 60, secs % 60);
}

/* For `motion = stepped`: snap the remaining distance to whole steps. */
static inline int quantize(int v, int target)
{
    if (!T()->motion_stepped) return v;
    return target + (v - target) / MOTION_STEP * MOTION_STEP;
}

/* ---------- ui_graphs.c: Battery's page and the EQ editor's curve ---------- */

#define BAT_GRAPH_H 90          /* the graph above the rows (three fit below it) */
int ui_zone(void);                       /* the time zone times are shown in (clock.tz) */
const char *ui_month(int mon);           /* a month's short name (1-12), translated */
const char *ui_weekday(int64_t local);   /* a day's name (local: seconds since 1970 in the time zone), translated */
int ui_clock_12h(void);                  /* Settings > Interface > Clock: 12-hour (clock.hours = 12), not 24 */
/* The time of day as 14:05, or on a 12-hour clock (h12) as 2:05 PM ("AM" and "PM" translated) */
void ui_time_text(int hour, int min, int h12, char *out, size_t cap);
/* ui_lyrics.c: the Lyrics screen */
void lyrics_open(int64_t track, int from_np);
void lyrics_close(void);
int  lyrics_key(ui_key_t k);       /* a key while it shows: 1 if it was its */
void lyrics_awake(int on);         /* the screen on or off */
/* {lyric}, {lyric_next}: followed while a layout in use names them (on), else not (their lyrics freed);
 * the line being sung (next: the one after it), "" for none; np_lyric_moved (ui.c) when it changes */
void lyric_line_want(int on);
const char *lyric_line(int next);
void np_lyric_moved(void);
#ifdef FATHOM_UI_SHOW
void lyrics_settle(void);
void lyrics_still(void);
#endif
/* ui.c, for it: the network usable (1), else Wi-Fi asked for or why not said (0) */
int  ui_net_or_ask(const char *need);

void bat_day(char *b, size_t n, int64_t t);
void battery_row(list_kind_t k, int i, char *main, size_t mn, char *meta, size_t tn);
void battery_labels(void);
int battery_place(list_kind_t k);
void eqg_update(void);
void eqg_render(void);
int eq_place(list_kind_t k);


/* ---------- ui_covers.c: the rows' pictures, their cache, the reader and the previews ---------- */

/* Albums' covers: the last COV_CACHE read, so scrolling a row reads one, not a
 * screenful (2.3 KB each from the card's art cache, no decoding), and each
 * visible row's pixels. Taken when Albums is drawn, given back when it goes
 * or the screen turns off: about 45 KB, and nothing elsewhere. The same cache
 * holds the pictures of Podcasts' shows and Radio's stations, under keys of
 * their own: COV_POD | a show's id (12 hex digits) as a number, for its
 * ID/thumb.565; COV_RADIO | a station's icon's id, the same way (radio_read).
 * A layout's covers over 34 px are made from the large picture (136 px, Now
 * Playing's: 37 KB read, no decoding), scaled once when it is read and cached
 * at the rows' size, for the rows that show and 4 more: at most (3 rows of
 * 70 px, cover = 70) about 195 KB, 37 KB of it the large picture being read;
 * 4 rows of 49 px with covers of 47, about 120 KB. */
#define COV_POD (1LL << 60)
#define COV_RADIO (1LL << 61)
#define COV_KEY_BITS 0xFFFFFFFFFFFFLL
#define COV_CACHE 12
struct covers {
    struct cov { int64_t id; uint32_t used; int ok; uint16_t *px; } cache[COV_CACHE];
    int n_cache;                   /* those in use: COV_CACHE; with covers over 34 px, SLOTS + 4 */
    int n, e;                      /* the rows' pictures' size; the cache's (34, shrunk to the rows' as each is shown; or n) */
    uint16_t *cache_px;            /* (the cache's pixels: n_cache pictures e x e) */
    uint16_t *large;               /* (covers over 34 px: one read at LIB_ART_LARGE, to be scaled) */
    /* a row's picture as LVGL draws it: its pixels, then how much of each
     * shows (RGB565A8's alpha plane: the corners rounded off, covers_shape) */
    uint8_t *slot;                 /* (`slots` of them, slot_bytes apart) */
    size_t slot_bytes;
    int slots;                     /* SLOTS when they were taken: the rows' count then, and two */
    uint32_t tick;
};
#define COV_LATER_OF(id) (-2 - (int64_t)(id))   /* a slot's cover asked for and not come yet (-1: to be read) */
#define SPIN_MS 80              /* steps closer than this: spinning */
extern struct covers *g_cov;
void covers_shape(void);
int covers_take(void);
void covers_ahead(const level_t *l, int n);
void covers_free(void);
int64_t thumb_key(const level_t *l, int i);
uint16_t rgb565_of(uint32_t rgb);
int cover_cached(int64_t id);
const uint16_t *cover_px(int64_t id);
void thumbs_reset(int64_t tag);
void covers_reset(int forget);
extern int g_spinning;
extern int g_wheel_step;
extern uint32_t g_last_step_ms;
void rd_request(int64_t id);
void rd_request_grid(int64_t id, int e);
void rd_forget(void);
void rd_tiny_want(void);
void covers_later_arm(void);
void slot_cover_show(int j, int64_t id, const uint16_t *px, int cover);
int slot_preview(int j, int64_t id);
int cover_preview(int64_t id, uint16_t *to, int cs);   /* (a grid's tile: its preview at cs px, while the wheel spins) */
void cover_previews_want(void);

/* ---------- ui_rows.c: the lists' rows, made, kept, filled and moved ---------- */

#define WHEEL_W 84             /* the typing row's letters, at its right */
#define WHEEL_CAP 48           /* a wheel word (Results, space), translated */
#define MARK_PX 12      /* a podcast episode on the card: its mark before the meta (on_card_mark) */
#define MARK_GAP 5
#define ROW_FONT  g_row_font
extern const lv_font_t *g_row_bfont;
void row_sel_look(int j, int sel);   /* a row's name bold and its words indented while it is the selected one (ui_rows.c) */
#define ROW_VFONT g_row_vfont
#define NUM_GAP 8       /* after the rows' numbers' column (num_col) */
#define MARQUEE_REST_MS 2000   /* the rest at each end of a scroll (LVGL's own: 0.3 s) */
#define MARQUEE_PASSES  2      /* to the end and back, twice; then it rests cut with "...", till a key or a new text */
/* What every row of a page shares, worked out once a fill (fill_slots) */
struct page_ctx { int arrow_w, page_thumbs, page_covers, artists_on, num_w; };
extern int g_rows_reused;
void rows_build(void);
extern uint32_t g_last_key_ms;
void rows_ahead_arm(void);
void rows_ahead_awake(void);
int two_lines(void);
void set_x_if(lv_obj_t *o, int x);
void line_scroll_cb(void *var, int32_t v);
void line_scroll(int j, int on);
void text_w_forget(void);
int text_w_kept(const char *s, const lv_font_t *font);
int text_is(lv_obj_t *l, const char *s);
void row_words(const level_t *l, int i, char *main, size_t mn, char *meta, size_t tn, int *playing, int translate);
extern int g_rows_full;
extern int g_rows_moved;
void page_ctx_of(const level_t *l, int n, struct page_ctx *c);
void fill_slot(const level_t *l, int n, int j, const struct page_ctx *c);
int rows_move(int d);
void fill_slots(const level_t *l, int n);

/* ---------- ui_home.c: Home's items, and Home as tiles ---------- */

typedef struct { int kind, pack; } pack_row_t;  /* a row of Language packs (packs_rows, ui.c) */
#define TILES_MAX (3 * LAYOUT_TILE_ROWS_MAX)
struct tiles {
    lv_obj_t *box, *sel, *sel_img, *notch[4], *dot, *bar;
    lv_obj_t *mimg, *medge;                              /* the layout's playing mark: [list] mark_image, mark_edge */
    lv_obj_t *tile[TILES_MAX], *icon[TILES_MAX], *name[TILES_MAX], *detail[TILES_MAX];
    lv_obj_t *pic[TILES_MAX];                            /* an icon that is the layout's own picture ([icon_images]) */
    lv_obj_t *deco[TILES_MAX][LAYOUT_MAX_DECOR];
    uint16_t deco_file[TILES_MAX][LAYOUT_MAX_DECOR];
    unsigned char shown[TILES_MAX], playing[TILES_MAX], accent[TILES_MAX];
    unsigned char opens[TILES_MAX];     /* the item opens more (a list, a page): a layout's state opens_more */
    int cols, rows, n, w, h, pitch_x, pitch_y, x0, y0, bottom;   /* the grid, in the tiles' box (bottom: the footer's room) */
    int icon_px, icon_base, detail_on, icon_y, name_y;   /* inside a tile */
    int name_h, line_step;                               /* ...its name's height (two lines with tile_wrap), a line and its space */
    const lv_font_t *name_font;                          /* ...its name's font (how many lines a name takes) */
    int on;                                              /* showing: Home is on top */
    int first;                                           /* the first item shown (a row of tiles' first) */
    int colored;                                         /* the tile in the selected colours (-1: none) */
    layout_flags_t colored_common;                       /* ...and the states they were coloured in */
    int from_x, from_y, to_x, to_y, from_k, to_k;        /* the selection sliding */
};
const char *update_offered(void);
int id_listed(const char *ids, const char *id);
extern int g_packs_fresh;
int packs_offered(int *at);
int packs_offered_now(int *at);
void home_load(void);
void shuffle_library(int albums);
void home_save(void);
void home_changed(void);
void home_hide(int h);
void home_sync(void);
int home_index(int h);
/* Settings > Interface > Home screen items, opened as if chosen there (from Home's Menu) */
void home_edit_open(void);
extern struct tiles g_tiles;
void tiles_leave(void);
void tiles_build(void);
void tiles_marquee(int on);
void render_tiles(render_mode_t mode);

/* ---------- ui_flow.c: albums as cover flow ---------- */

#define FLOW_HELD 10
struct flow_mem {
    uint16_t px[FLOW_W * FLOW_H];
    struct flow_ent {
        int64_t id;
        uint32_t used;          /* 0: free */
        int has;                /* its cover read; 0: the album has none */
        uint16_t full[FLOW_COVER * FLOW_COVER], narrow[FLOW_NARROW * FLOW_COVER];
    } e[FLOW_HELD];
    uint32_t tick;
    /* an album with no cover: a record drawn on a tile, in the theme's colours */
    uint16_t none_full[FLOW_COVER * FLOW_COVER], none_narrow[FLOW_NARROW * FLOW_COVER];
    int none_theme;
    /* `touch /tmp/fathom-flow` before a cover flow is opened: each slide's
     * frames and what drawing them took go to the log (measured on the H2) */
    int timed, frames, reads;
    long paint_us, paint_max, read_us, began_ms;
    long frame_at;              /* the last frame of the slide under way (0: its first is to come) */
    const char *took_what;      /* the longest thing the UI's thread did since that frame (ui_took) */
    long took_us;
};
extern struct flow_mem *g_flow;
int flow_on(const level_t *l);
int flow_lettered(const level_t *l);
void flow_free(void);
int render_flow(render_mode_t mode);

/* ---------- ui_coverfind.c: covers found online ---------- */

/* once Wi-Fi connects: nothing, OK again, ask the directory again, search for the podcast typed */
enum { WT_NONE, WT_OK, WT_RDIR, WT_POD_SEARCH };
void cf_px_free(void);
void render_cf(void);
void cover_changed(int64_t album);
void cover_find_open(int64_t album, int from_np);
void cover_find_key(ui_key_t k);
void covers_find_all(void);
int cf_poll(void);

/* ---------- ui_eq.c: the EQ editor ---------- */

extern const char *const EQ_TYPE_NAME[];
void fmt_hz(char *out, size_t cap, double f);
void eqe_row(int i, char *main, size_t mn, char *meta, size_t tn);
void eqe_band_row(int b, int i, char *main, size_t mn, char *meta, size_t tn);
int band_by_freq(const void *a, const void *b);
void eqe_changed(int save);
void eqe_adjust(const level_t *l, int d);
void eqe_open(const char *name);
int eq_taken(const char *name, const char *self);
void eqe_new(void);
void eqe_make(const char *name);

/* ---------- ui_theme_edit.c: the theme editor ---------- */

/* An accent the theme editor offers: its name, hue and saturation */
struct accent { const char *name; int hue, sat; };
extern const struct accent ACCENTS[];
int the_rows(void);
void the_row(int i, char *main, size_t mn, char *meta, size_t tn);
uint32_t the_pal_at(int i, char *name, size_t cap);
void the_colour_row(int i, char *main, size_t mn, char *meta, size_t tn);
int is_theme_page(list_kind_t k);
void the_preview(void);
int the_place(list_kind_t k);
void the_open(int i);
void themes_rescan(void);
void the_adjust(const level_t *l, int d);
void the_ok(level_t *l);
int the_changed(void);

/* ---------- ui_radio.c: your stations and the station directory ---------- */

int radio_fetch(int none);
void radio_keys(void);
void radio_read(void);
int rd_on_air(const radio_station_t *st);
int rd_random_filter(rdir_query_t *q, char *name, size_t cap);
void rd_random_row(char *main, size_t mn);
void rd_free_list(void);
void rd_free_countries(void);
void rd_stop(void);
int rd_ready(char *why, size_t cap);
void rd_ask(const rdir_query_t *q);
void rd_open_results(const char *title, int ui, const rdir_query_t *q, const char *by);
void rd_play(const radio_station_t *st, const rdir_meta_t *meta, int n, int i);
void rd_random(const rdir_query_t *q);
int rd_poll(void);
int radio_to_yours(void);

/* ---------- ui_podcasts.c: Podcasts ---------- */

const char *pod_dir(void);
void pod_read_episodes(void);
void pod_free(void);
void pod_speed_text(int pct, char *out, size_t cap);
int pod_chapter_at(uint32_t ms);
int pod_subscribed(const char *url);
void pod_shows_row(int i, char *main, size_t mn, char *meta, size_t tn, int *playing);
void pod_episode_row(int i, char *main, size_t mn, char *meta, size_t tn, int *playing);
void pod_found_row(int i, char *main, size_t mn, char *meta, size_t tn, int *playing);
int pod_net(int then);
void pod_save_play(int played);
int pod_track(void);
void pod_play_episode(int i);
void pod_open(void);
void pod_open_show(int i);
void pod_search_run(void);
int pod_poll(void);
void pod_second(void);

/* ---------- ui_clock.c: About > Clock ---------- */

/* (a switch's labels) the keys that stay the music's and the screen's while a screen is over everything */
#define KEYS_PLAYERS UI_KEY_PLAY: case UI_KEY_PREV: case UI_KEY_NEXT: case UI_KEY_SEEK_BACK: case UI_KEY_SEEK_FWD: \
                     case UI_KEY_BRIGHTER: case UI_KEY_DIMMER
/* About > Clock's screen, as it is now (CK) */
struct clock_screen {
    int cur, editing;
    int zone, zone0;                   /* the zone shown, and as it was (clock.tz) */
    int typed;                         /* a field of the date or time changed */
    lv_obj_t *field[DT_FIELDS], *val[DT_FIELDS], *zfield, *zlbl, *offs, *up, *down, *hint, *title;
    lv_obj_t *ampm;                    /* on a 12-hour clock: AM or PM after the minutes (NULL: a 24-hour one) */
    int asking;                        /* opened to ask for the zone (ui_ask_time_zone): Play or Back leaves */
};
extern struct clock_screen CK;
void clock_close(void);
void clock_open(void);
int clock_key(ui_key_t k);
void tz_ask_now(void);

/* ---------- ui_overlays.c: the toast, the screens over everything, the level bar ---------- */

/* Uninstall Fathom's rows, by its state: what it found, then what to do. */
enum { UR_STATUS, UR_LOOK, UR_VERSION, UR_GO };
/* Language packs' rows: "Needed by your library" while it needs any; the
 * packs, those it has names for first; "Chinese characters as" with two packs
 * that share some; "Hide from Home" while Home offers. */
enum { PR_NEEDED, PR_PACK, PR_SHARED, PR_HIDE };
#define PACK_ROWS (UI_MAX_PACKS + 3)
/* What a page shows has changed: while it is the one on top (PC_QUICK: or
 * quick settings is) its selection is kept within its rows and it is drawn
 * again. PC_SNAP: at once where the selection had to move (the list got
 * shorter under it). PC_FLOOR: with no rows left, the selection is row 0. */
enum { PC_QUICK = 1, PC_SNAP = 2, PC_FLOOR = 4 };
void toast_hide(lv_timer_t *t);
void popup_style(lv_obj_t *pop, lv_obj_t *lbl, const lv_font_t *font);
void popups_restyle(void);
void popup_arm(lv_timer_t **timer, lv_timer_cb_t hide, uint32_t ms);
int scan_overlay_key(ui_key_t k);
void whats_new_open(void);
void points_open(int welcome);
int whats_new_key(ui_key_t k);
int update_overlay_key(ui_key_t k);
void update_ok(int sel);
void uninstall_overlay_close(void);
int uninstall_overlay_key(ui_key_t k);
void uninstall_overlay_again(void);
int pressed_again(uint32_t *armed, uint32_t now);
void press_arm(uint32_t *armed, uint32_t at, const char *again);
void uninstall_ok(int sel);
void packs_ok(int sel);
void page_changed(list_kind_t kind, int how);
void toast_show(const char *text, int ms, const lv_font_t *font);

/* ---------- ui_typing.c: typing with the wheel ---------- */

extern const char SEARCH_CHARS[];
const char *entry_letters(list_kind_t k);
int entry_cur(void);
int entry_before(const char *s, int i);
int entry_after(const char *s, int i);
void search_row(int r, char *main, size_t mn, char *meta, size_t tn);
void search_run(void);
void search_settle(void);
void search_idle(void);
void entry_empty(void);
int level_find(list_kind_t kind);
void entry_keep(void);
void entry_unkeep(void);
void find_soon(level_t *l);
void entry_finish(level_t *l);

/* ---------- ui_scroll.c: fast scrolling, long texts scrolling, a run of the wheel timed ---------- */

/* `touch /tmp/fathom-scroll`: each run of the wheel on a list (from its first
 * step until 700 ms without a step or a frame) says in the log how many steps
 * and frames, how long frames took to make (layout and drawing: LVGL's
 * refresh, from its start to "rendered"), the longest gap between two frames,
 * the steps' own work, and the longest thing the UI's thread did meanwhile
 * (ui_took). For the owner's "smooth navigation and scrolling" on the H2.
 * Looked for at a run's first step: off, it costs one access() a run. */
struct scroll_timing {
    int on, keys, frames;
    long t0, last, last_frame, refr_t0;
    long gap, frame_sum, frame_max, key_sum, key_max, took_us;
    long words_us, pics_us, fill_us;   /* fill_slots' time: the rows' words (list_item), their pictures, in all */
    long screen_us, sleep_us;          /* waited for the panel, asleep (ui_waited) */
    long last_key;                     /* the last step's time (gaps counted while steps come) */
    int gap_at;                        /* the frame after the longest gap */
    int refills, shifts;               /* steps whose rows were all filled again, moved with one new */
    unsigned hits0, asks0;             /* the font pairs kept, at the start (ui_font_pair_stats) */
    const char *took_what;
    lv_timer_t *watch;
};
extern struct scroll_timing g_scroll;
void scroll_timing_key(long us);
int wraps(const level_t *l);
int letter_first(const level_t *l, int i);
int letter_next(const level_t *l, int i);
void show_initial(const level_t *l);
void marquee_set(int on);
void marquee_arm(void);
/* (ui.c) a screen over everything shows (Lyrics, About > Clock ...): nothing under it moves;
 * ...said by each as it opens and is put away */
int ui_covered(void);
void ui_cover_changed(void);

/* ---------- ui_context.c: the context menu ---------- */

/* Now Playing's Favourites: the song, its album, its artist */
enum { NPF_SONG, NPF_ALBUM, NPF_ARTIST };
/* Settings > Wi-Fi's rows: on/off, then (while on) the connection, search
 * and the networks in range (*net: which). */
enum { WR_TOGGLE, WR_LINK, WR_SEARCH, WR_NET };
int open_context(void);
void queue_move_follow(level_t *l);
void run_context(ctx_action_t a);

/* ---------- ui_settings.c: Settings' rows, values and help ---------- */

/* About's rows: the device's, then Check for updates and Check automatically
 * (with updates), Uninstall Fathom (when it can), Reset all settings. */
enum { AB_INFO, AB_WHATSNEW, AB_TIPS, AB_CHECK, AB_AUTO, AB_UNINSTALL, AB_RESET };
/* How many a table has */
#define COUNT_OF(a) ((int)(sizeof (a) / sizeof (a)[0]))
/* The pages whose rows are settings (setting_at), as a switch's labels:
 * `case SETTING_PAGES:` */
#define SETTING_PAGES L_QUICK: case L_DISPLAY: case L_SOUND: case L_PLAYBACK: case L_POWER: case L_LIBRARY: case L_USB: \
                      case L_POD_SETTINGS: case L_INTERFACE: case L_DARK_KEYS
int sound_of(setting_t st);
int brightness(void);
void set_brightness(int v);
int screen_timeout(void);
int quick_n(void);
int sound_rows(setting_t *r);
setting_t setting_at(const level_t *l, int i);
int setting_rows(list_kind_t k);
int is_setting_level(list_kind_t k);
const char *on_off(int v);
void lib_counts_load(void);
void unread_row(int i, char *main, size_t mn);
void setting_row(setting_t st, int editing, char *main, size_t mn, char *meta, size_t tn);
int show_help(const level_t *l);
void help_hide(void);
void shuffle_prefs_apply(void);
void setting_ok(setting_t st);

/* ---------- ui.c, for the files beside it ---------- */
int is_album_list(list_kind_t k);
int cov_px(void);
int cov_radius(void);
enum { UI_COVERS_ALBUMS = 1, UI_COVERS_SONGS = 2, UI_COVERS_STATIONS = 4 };
int covers_theme_parts(void);
void flow_forget(int all);
int capture_check(void);
int library_backed(list_kind_t k);
lib_view_t lview(const level_t *l);
int album_artists_on(void);
void entry_row(list_kind_t k, char *main, size_t mn, char wheel[3][WHEEL_CAP]);
int is_typing_row(const level_t *l, int i);
int typing_on(level_t *l);
int search_kind(int r, int64_t *id);
uint32_t the_get(int r);
void list_item(const level_t *l, int i, char *main, size_t mn, char *meta, size_t tn, int *playing);
extern size_t g_row_title_len;
extern const struct fill_sig *g_words_sig;
void words_forget(void);
extern const layout_t *g_look;
extern const lv_font_t *g_row_font, *g_row_vfont;
const layout_t *look_of(list_kind_t k);
void look_set(const layout_t *l);
const lv_font_t *wheel_font(int big);
void rows_style(void);
int off_when_selected(const layout_elem_t *e);
void deco_cover_cb(lv_event_t *e);
void deco_draw_cb(lv_event_t *e);
void rows_fonts_bg(void);
void rows_box_place(void);
void rows_win_place(list_kind_t k);
void stop_list_anims(void);
const lv_image_dsc_t *on_card_mark(void);
int ui_text_list(list_kind_t k);
int covers_in(list_kind_t k);
int thumbs_in(list_kind_t k);
int num_col(const level_t *l, int n);
int row_opens(const level_t *l, int i);
/* A row that opens more when chosen: another list or a page (an album its songs, an artist their
 * albums, a Home item its list, a Settings row its page), not one that plays or changes in place */
int row_opens_more(const level_t *l, int i);
int arrow_page(const level_t *l, int n);
void slot_icon(const level_t *l, int i, int j, int playing, int blank, int *x);
void render(render_mode_t mode);
extern const char *const HOME_ID[];
extern int g_new_install;
int home_hidden_by_default(int h);
extern const uint32_t HOME_ICON[H_N];
void packs_look(void);
int list_count(const level_t *l);
int packs_rows(pack_row_t *r);
extern layout_t g_list_layout, g_home_layout;
extern int g_home_own;
void posbar_style(lv_obj_t *o, const layout_t *l);
void posbar_place(lv_obj_t *o, const layout_t *l, int shown, int all, int at, int bottom);
extern lay_sliced_t g_sel_sliced, g_tile_sliced;
int sel_bar_of(const layout_t *l);
int sel_radius(const layout_t *l, int bar);
int sel_line(const layout_t *l);
void sel_line_style(lv_obj_t *o, const layout_t *l);
void hdr_title(const char *s);
void level_head(const level_t *l, char *head, size_t n);
void anim_run(lv_obj_t *var, lv_anim_exec_xcb_t cb, int from, int to, int ms);
void start_transition(trans_t tr);
const lv_image_dsc_t *pixel_icon(int k);
/* The layout's own picture for icon k (pixel_icon's numbers: a Home item's, H_UPDATE, PIXEL_SMART, PIXEL_MOVE), from
 * its [icon_images]; NULL: Fathom's own */
const lv_image_dsc_t *icon_picture(const layout_t *l, int k);
/* Home's pane (home.layout's [pane], ui_pane.c): shown, and what it shows, as the list l is drawn (hidden on
 * another list, its memory given back); a bar selection's span beside it; the scroll bar's x left of it */
void pane_render(const level_t *l);
/* Pictures changed (kind 0: the albums' covers, found, removed, the library read again; 'p' a show's,
 * 'r' a station's): the pane's read again as it is drawn, if it shows one of those */
void pane_forget(char kind);
void pane_bar_span(const layout_t *l, int *x, int *w);
int pane_posbar_x(const layout_t *l);
/* A cover's round corners: how much of each of its size x size pixels shows (A8, after its pixels), radius r */
void cover_corners(uint8_t *a, int size, int r);
/* The albums as a grid (albums.layout's "[list] tiles = 2, 3 or 4", ui_grid.c): grid_layout that layout, if the
 * theme's has a grid (ui.c); grid_on whether list l shows as it; render_grid render_list's work for it; grid_leave
 * the grid hidden for rows (its covers given back once no list of albums is open); grid_drop the theme changed;
 * grid_covers_forget covers changed; grid_marquee the selected name scrolling */
const layout_t *grid_layout(void);
int grid_on(const level_t *l);
int grid_shown(void);
void render_grid(render_mode_t mode);
void grid_leave(void);
void grid_drop(void);
void grid_covers_forget(void);
void grid_cover_in(int64_t id, int e, int ok, const uint16_t *px);   /* (a cover the reader read for the grid) */
void grid_marquee(int on);
/* Settings > Interface > Theme: the selected theme's own preview ([theme] preview) over the list, or none
 * (and its memory given back) on a theme without one or on any other list (ui_theme_edit.c) */
void themes_preview_render(const level_t *l);
void utf8_of(uint32_t c, char out[5]);
layout_flags_t states_now(void);
extern long g_render_head_us;
int row_initial(const level_t *l, int i);
int push(list_kind_t kind, const char *title, int64_t parent);
void load_art(void);
int stack_full(void);
int net_or_ask(int then, const char *need);
void pop(void);
int push_ui(list_kind_t kind, const char *title, int64_t parent);
int press_twice(uint32_t *armed, const char *again);
int wheel_step(int n);
void capture(void);
int push_as(list_kind_t kind, const char *title, int64_t parent, int ui, int fav);
int wifi_ask_if_off(int then);
lv_obj_t *overlay_new(void);
void overlay_close(lv_obj_t **ov);
void update_look(void);
void uninstall_look(void);
int packs_first(void);
int uninstall_row(int i);
void fmt_mb(char *out, size_t cap, uint64_t bytes);
void failure_toast(int need_mb, const char *message);
int packs_needed(int *at);
int packs_getting(void);
int packs_rows_now(pack_row_t *r);
extern layout_t g_np_layout;
void np_art_fresh(void);
void hdr_art_refresh(void);
void logo_forget(void);
void render_np(void);
void foot_refresh(void);   /* the footer said again, if it shows */
void render_header_status(void);
void playlists_load(level_t *l);
void playlists_changed(void);
int rename_load(int64_t id);
int slot_under_pill(void);
extern const char *const HOME[];
int is_track_list(list_kind_t k);
int wifi_row(int i, int *net);
void pod_speed_next(void);
void favs_changed(void);
void level_load(level_t *l);
void pop_level(int stay);
int push_from_here(list_kind_t kind, const char *title, int64_t parent, int ui);
void np_levels_close(void);
int about_row(int i);
void battery_load(void);

#endif
