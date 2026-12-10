/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Fathom player UI (LVGL). Platform code (simulator or device) feeds keys and ticks. */
#ifndef FATHOM_UI_H
#define FATHOM_UI_H

#include "audio/eq.h"
#include "core/batlog.h"
#include "library/library.h"
#include "lvgl.h"
#include "player/player.h"
#include "audio/meter.h"
#include "ui/theme.h"

/* The screen: the H2's 320x240. */
#define UI_W 320
#define UI_H 240

typedef enum {
    UI_KEY_UP,          /* wheel counter-clockwise */
    UI_KEY_DOWN,        /* wheel clockwise */
    UI_KEY_OK,          /* centre (Play) key: select in lists, play/pause in Now Playing */
    UI_KEY_BACK,
    UI_KEY_BACK_LONG,   /* toggle Now Playing <-> where you were */
    UI_KEY_MENU,        /* short press: context menu for the selection or the playing track */
    UI_KEY_MENU_LONG,   /* held: quick settings */
    UI_KEY_BRIGHTER,    /* wheel turned while Menu is held */
    UI_KEY_DIMMER,
    UI_KEY_PLAY,        /* play/pause from anywhere */
    UI_KEY_PREV,
    UI_KEY_NEXT,
    UI_KEY_SEEK_BACK,   /* Prev / Next held: repeats while held */
    UI_KEY_SEEK_FWD,
} ui_key_t;

/* Fonts for one family at the fixed UI sizes. */
struct ui_fonts {
    const char *family;      /* matches theme_t.font */
    const lv_font_t *meta;   /* 15 px: status bar, metadata */
    const lv_font_t *value;  /* a row's value at its right, and what follows a name on its line (an album's
                              * artist): meta, or 1 px bigger where the family has room (16 px in Atkinson) */
    const lv_font_t *body;   /* 20 px: list rows */
    const lv_font_t *sub;    /* 18 px: artist line */
    const lv_font_t *title;  /* 22 px medium: Now Playing title */
    const lv_font_t *head;   /* 15-16 px medium: header */
    const lv_font_t *icon;   /* list-size icons (Home): Tabler Icons, NULL = none */
    const lv_font_t *icon_big;   /* the same at 72 px: the radio's sign where a cover would be */
    int px[5];               /* the sizes, px: meta, body, sub, title, head (THEME_PX_*) */
    int value_px;            /* ...and value's */
};

/* Screen brightness levels (perceptual steps; the platform maps them to PWM). */
#define UI_BRIGHTNESS_LEVELS  16
#define UI_BRIGHTNESS_DEFAULT 3   /* (since the 50 kHz backlight, kept with 200 kHz; was 9) */
#define UI_TIMEOUT_DEFAULT    30   /* seconds; 0 = never */
/* Defaults of settings read in more than one place (settings.ini keeps
 * only what was changed: someone who never changed one gets a new default) */
#define UI_COVERS_DEFAULT          1   /* display.covers: 1 Albums, 2 Songs, 3 both */
#define UI_ALBUM_FLOW_DEFAULT      0   /* display.album_flow: albums as a cover flow (1 every list of them, 2 an artist's only) */
#define UI_WRAP_DEFAULT            1   /* display.wrap: a list goes round, from its last row to its first and back */
#define UI_DIM_DEFAULT             1   /* display.dim: dimmed 5 s before the screen goes off */
#define UI_ON_CHARGING_DEFAULT     0   /* display.on_charging: the screen stays on while plugged in */
/* Settings > Display > Keys with screen off: which of the player's own keys
 * still act while the screen is off (display.dark_play, display.dark_track,
 * display.dark_volume; each on unless turned off, as it always was). Power
 * always does, and so do the headphones' buttons. */
enum { UI_DARK_PLAY = 1, UI_DARK_TRACK = 2, UI_DARK_VOLUME = 4, UI_DARK_ALL = 7 };
unsigned ui_dark_keys(void);   /* the mask of those on, read from the settings */
#define UI_TRANSPORT_DEFAULT       0   /* sound.transport: the USB DAC's transport mode */
#define UI_PAUSE_ON_UNPLUG_DEFAULT 1   /* playback.pause_on_unplug: headphones out pause */
#define UI_AUTO_OFF_DEFAULT        15  /* power.auto_off: minutes idle and paused; 0 = never */
#define UI_BT_RANGE_DEFAULT        1   /* bluetooth.range: 1 longer range (the default: fathom-bt agrees), 0 best sound */
#define UI_SHUF_FRESH_DEFAULT      1   /* shuffle.freshness: the less played first */
#define UI_SHUF_INTERLUDES_DEFAULT 1   /* shuffle.skip_interludes */
#define UI_SHUF_WORKS_DEFAULT      0   /* shuffle.keep_works: a work's movements together */
#define UI_EXCLUDE_SPOKEN_DEFAULT  1   /* shuffle.exclude_spoken: audiobooks out of shuffle */
#define UI_UPDATE_AUTO_DEFAULT     1   /* update.auto: ask GitHub three times a day, never download */

/* What the UI asks of the platform when a setting changes (either may be NULL). */
typedef struct ui_fonts ui_fonts_t;

/* Settings > Bluetooth: one device, as the platform knows it. */
/* battery: "L:90% R:90%" for headphones that report it (AirPods), else ""; battery_case "case:75%" or "" */
typedef struct { char addr[18]; char name[64]; int paired, connected; char battery[24], battery_case[16]; } ui_bt_dev_t;
enum { UI_BT_TOGGLE, UI_BT_SCAN, UI_BT_PRESS, UI_BT_FORGET, UI_BT_RANGE };
/* Wi-Fi (Settings > Wi-Fi): the state, a network in range, what to do */
typedef enum { UI_WIFI_OFF, UI_WIFI_ON, UI_WIFI_CONNECTING, UI_WIFI_CONNECTED } ui_wifi_state_t;
typedef struct { int state; char ssid[33]; char ip[16]; int dbm; } ui_wifi_status_t;
/* secured: 0 open, 1 a password, UI_WIFI_WPA3_ONLY a network that asks for
 * WPA3 (SAE) only, which the H2's Wi-Fi chip can't do: shown, not joined */
enum { UI_WIFI_WPA3_ONLY = 2 };
typedef struct { char ssid[33]; int dbm, secured, saved, connected; } ui_wifi_net_t;
enum { UI_WIFI_TOGGLE, UI_WIFI_SCAN, UI_WIFI_CONNECT, UI_WIFI_FORGET };
/* The network drive (Settings > Network drive): the music folder over Wi-Fi */
enum { UI_SHARE_OFF, UI_SHARE_WAITING, UI_SHARE_STARTING, UI_SHARE_ON, UI_SHARE_FAILED };
typedef struct { int state; char host[32]; char ip[16]; char user[16]; char password[65]; char cert[24]; } ui_share_t;
enum { UI_SHARE_TOGGLE, UI_SHARE_NEW_PASSWORD };
/* SSH (Settings > SSH): root's login over the USB link and Wi-Fi, and SFTP */
enum { UI_SSH_OFF, UI_SSH_STARTING, UI_SSH_ON, UI_SSH_FAILED };
typedef struct { int state; char usb_ip[16]; char wifi_ip[16]; char password[65]; } ui_ssh_t;

/* How far a scan has got (ui_hooks_t.scan_progress): its step; songs read or
 * albums looked at, done of total; the file it's reading (a song's name) */
enum { UI_SCAN_LOOKING, UI_SCAN_SONGS, UI_SCAN_ALBUMS, UI_SCAN_COVERS };
typedef struct { int step, done, total; char file[96]; } ui_scan_t;   /* (UI_SCAN_LOOKING: done songs found; total -1: done files checked) */
enum { UI_SSH_TOGGLE, UI_SSH_NEW_PASSWORD };
enum { UI_SOUND_BALANCE, UI_SOUND_LIMIT, UI_SOUND_CROSSFEED, UI_SOUND_WIDTH };
/* Updates (Settings > About > Check for updates): only ever when asked.
 * The state, the versions, the release's size and the work's progress
 * (bytes done of total, while downloading, checking and unpacking). */
enum { UI_UPD_IDLE, UI_UPD_CHECKING, UI_UPD_LATEST, UI_UPD_AVAILABLE, UI_UPD_DOWNLOADING, UI_UPD_VERIFYING,
       UI_UPD_UNPACKING, UI_UPD_READY, UI_UPD_INSTALLING, UI_UPD_RESTARTING, UI_UPD_FAILED };
typedef struct {
    int state;
    char current[48], latest[32];
    int64_t size;
    uint64_t done, total;
    char message[96];       /* UI_UPD_FAILED: why (English: the UI translates it) */
    int need_mb;            /* and for want of space: how many MB it needs (0: not that) */
    int no_net;             /* UI_UPD_FAILED: the update is on the card (ready again once there's room, or to
                             * be finished at a restart): Try again asks nothing of the network */
} ui_update_t;
enum { UI_UPD_CHECK, UI_UPD_START, UI_UPD_CANCEL, UI_UPD_INSTALL };
/* Uninstall Fathom (Settings > About > Uninstall Fathom): HiBy's update file
 * found on the card and checked (progress: bytes read of total), then made
 * ready (its bootloader listed, named update.upt); then it waits for the
 * restart into HiBy's recovery, which installs it. */
enum { UI_UNI_IDLE, UI_UNI_CHECKING, UI_UNI_FAILED, UI_UNI_READY, UI_UNI_APPLYING, UI_UNI_PENDING };
typedef struct {
    int state;
    char file[64];          /* the file's name on the card */
    char ver[16];           /* HiBy's release, by date: "2025-11-11" */
    uint64_t done, total;
    char message[96];       /* UI_UNI_FAILED: why (English: the UI translates it) */
    int need_mb;            /* and for want of space: how many MB it needs (0: not that) */
    int no_file;            /* and for want of a file: none on the card (where to get one is shown) */
} ui_uninstall_t;
enum { UI_UNI_CHECK, UI_UNI_APPLY, UI_UNI_CANCEL, UI_UNI_RESTART };

/* Settings > Interface > Language packs: the character packs there are
 * (Japanese...), each downloaded once when the user asks, or removed. */
#define UI_MAX_PACKS 8
enum { UI_PACK_ABSENT, UI_PACK_GETTING, UI_PACK_THERE, UI_PACK_FAILED };
typedef struct {
    char id[12];            /* "ja", "zh-hans": which it is, whatever its name reads */
    char name[32];          /* "Japanese" (English: the UI translates it) */
    int state;
    int percent;            /* UI_PACK_GETTING: 0..100; under 0 while nothing of it has come yet ("Connecting...") */
    int64_t bytes;          /* the download's size */
    char message[64];       /* UI_PACK_FAILED: why (English: the UI translates it) */
    int han;                /* it has the characters Chinese and Japanese share */
    char brief[24];         /* ...and its name beside the others that do: "Simplified" */
    int first;              /* ...and of those that are there, it is the one whose are used */
    int songs;              /* songs in the library with names it would draw (0: none, or not known):
                             * while it isn't there, Home offers it */
} ui_pack_t;
enum { UI_PACK_GET, UI_PACK_CANCEL, UI_PACK_REMOVE, UI_PACK_FIRST };

typedef struct {
    void (*brightness)(int level);        /* 1..UI_BRIGHTNESS_LEVELS: apply now */
    void (*screen_timeout)(int seconds);  /* 0 = never */
    /* The fonts for a theme, loaded on demand (ui/assets.h: ui_theme_fonts).
     * NULL: pick from the fonts given to ui_init by family name. */
    const ui_fonts_t *(*fonts)(const theme_t *t);
    /* A theme's own header icon (THEME_ICON_*), or NULL for the built-in symbol. */
    const lv_image_dsc_t *(*icon)(const theme_t *t, int which);
    /* A size of a theme's font beside its five (a layout's "font = 40"); NULL,
     * or NULL from it: none to be had, and the nearest of the five is used. */
    const lv_font_t *(*font_px)(const theme_t *t, int px, int face);   /* face: the theme's font (0) or its [font] extra (1) */
    /* A picture of a theme's own (a layout's "file = glow.png"), read once and
     * kept while that theme is the one in use; NULL: none, and nothing is drawn. */
    const lv_image_dsc_t *(*picture)(const theme_t *t, const char *file);
    /* Called once a theme is applied and every screen made again in it: what
     * the theme before had of its own can be given back. */
    void (*theme_applied)(const theme_t *t);
    /* Sound > DAC filter (the H2's own DAC); NULL hides the row. */
    void (*dac_filter_name)(char *out, size_t cap);
    void (*dac_filter_next)(void);
    /* Sound > Balance and Volume limit, for the output playing now (NULL hides
     * them): the value as shown, and a step along it (dir -1 or +1; 0 only
     * asks). sound_adjust returns -1 when the output has no such setting (line
     * out's fixed level), having said why. */
    void (*sound_value)(int what, char *out, size_t cap);
    int  (*sound_adjust)(int what, int dir);
    /* Sound > Pure mode, for the output playing now (NULL hides it): the EQ,
     * balance and levelling bypassed. The device says when it's on with
     * ui_set_pure(). */
    void (*pure_toggle)(void);
    /* Sound > Transport mode (NULL hides it): switch "sound.transport". With a
     * USB DAC playing, the H2 then only feeds it (Bluetooth off, the screen off
     * soon). */
    void (*transport_toggle)(void);
    /* Settings > Power > Battery: the charge and, on battery, the time left
     * ("62 %, about 9 h left"). NULL hides the row. */
    void (*battery_info)(char *out, size_t cap);
    /* Settings > Display > Language: the translations on the card (core/lang.h),
     * and using one ("" = English). The UI keeps the choice in display.language. */
    int  (*languages)(char names[][64], int max);
    void (*language_set)(const char *name);
    /* Sound > Output: the signal path, row i's label and value; -1 past the last. */
    int  (*signal_path)(int i, char *label, size_t lc, char *value, size_t vc);
    /* Settings > Sound > EQ (NULL: none): the profiles' names, and choosing one
     * for the output playing now ("" = off). */
    int  (*eq_list)(char names[][64], int max);
    void (*eq_set)(const char *name);
    /* The editor: read a profile (0 = loaded), save one (0 = saved; it plays
     * if it's the output's choice), play one now while it's edited (NULL =
     * back to the output's choice), delete one (0 = deleted). */
    int  (*eq_get)(const char *name, eq_profile_t *p);
    int  (*eq_put)(const char *name, const eq_profile_t *p);
    void (*eq_preview)(const eq_profile_t *p);
    int  (*eq_remove)(const char *name);
    /* A profile renamed, its file and every output that had it chosen; -1 if it can't be (the
     * name taken, the card) */
    int  (*eq_rename)(const char *from, const char *to);
    /* The theme editor (Settings > Interface > Theme, Menu on a theme; NULL:
     * none). theme_save writes t to the card's themes folder, over `file`
     * (relative to it, as theme_t.file) or, with file "", to a new file named
     * after the theme; the file it wrote goes in saved (0 = saved).
     * themes_reload reads the catalogue again into the array ui_init was
     * given and returns how many there are (after a save or a delete, and each
     * time Settings > Interface > Theme opens: the theme in use is a copy the
     * UI keeps, so it may change there meanwhile); theme_remove deletes a theme's
     * file (0 = deleted). */
    /* Home > Podcasts (net/podsync.h, started by the caller): an OPML file to
     * offer to import ("Import NAME.opml"): 1 and its path, or 0 (none). */
    int  (*podcast_opml)(char *path, size_t cap);
    int  (*theme_save)(const theme_t *t, const char *file, char *saved, size_t cap);
    int  (*themes_reload)(void);
    int  (*theme_remove)(const char *file);
    /* Library > Rescan: look for new music now (in the background). */
    void (*rescan)(void);
    /* Start the player again (after Reset all settings: everything from the
     * defaults, the language, the EQ and levelling included). NULL: no restart. */
    void (*restart)(void);
    /* USB drive mode: lend the card to the computer (the player exits for it). */
    void (*usb_drive)(void);
    /* USB DAC mode: play the computer's audio through the H2 (Sound > USB DAC mode). */
    void (*usb_dac)(void);
    /* Settings > Bluetooth (NULL: not available). bt_state: 1 on, 0 off; busy gets
     * what it's doing ("Starting", "Searching", ...) or "". bt_devices: paired
     * first, then those found nearby. bt_do: UI_BT_TOGGLE, UI_BT_SCAN, or for
     * a device UI_BT_PRESS (pair, connect or disconnect) and UI_BT_FORGET. */
    int  (*bt_state)(char *busy, size_t cap);
    int  (*bt_devices)(ui_bt_dev_t *out, int max);
    void (*bt_do)(int what, const char *addr);
    /* Settings > Wi-Fi (NULL: not available). wifi_state: 1 on; busy gets what
     * it's doing ("Starting", "Searching", "Connecting") or ""; st the
     * connection. wifi_networks: those in range, strongest first. wifi_do:
     * UI_WIFI_TOGGLE, UI_WIFI_SCAN, UI_WIFI_CONNECT (ssid, password: "" for a
     * saved or open network), UI_WIFI_FORGET (ssid). wifi_wake (may be NULL):
     * something is waiting for a connection, so with nothing joined look for
     * a network now, not at the next slow look. */
    int  (*wifi_state)(char *busy, size_t cap, ui_wifi_status_t *st);
    int  (*wifi_networks)(ui_wifi_net_t *out, int max);
    void (*wifi_do)(int what, const char *ssid, const char *password);
    void (*wifi_wake)(void);
    /* Settings > Network drive (NULL: not available). share_state: 1 when it's
     * on (wanted; st says whether it's serving, waiting for Wi-Fi...). share_do:
     * UI_SHARE_TOGGLE, UI_SHARE_NEW_PASSWORD. */
    int  (*share_state)(ui_share_t *st);
    void (*share_do)(int what);
    /* Settings > SSH (NULL: not available). ssh_state: 1 when it's on; ssh_do:
     * UI_SSH_TOGGLE, UI_SSH_NEW_PASSWORD. */
    int  (*ssh_state)(ui_ssh_t *st);
    void (*ssh_do)(int what);
    /* Home > Radio (NULL: no stations): read the stations (fathom/radio.txt),
     * how many, -1 without the file. radio_ready: 0 when a station can be
     * played now, else why not (e.g. Wi-Fi is off), shown as it is. */
    int  (*radio_stations)(radio_station_t *out, int max);
    int  (*radio_ready)(char *why, size_t cap);
    /* Find stations: add a station to fathom/radio.txt or remove one (by its
     * stream), the file made from the example first if there's none yet
     * (player/radio.h: radio_add, radio_remove; their results). NULL: no
     * Add / Remove in the menus. */
    int  (*radio_add)(const radio_station_t *st);
    int  (*radio_remove)(const char *url);
    /* About: row i's label and value; returns -1 past the last row. Row 0 is
     * UI_ABOUT_CREDIT, alone (row 1 the version): with its help (UI_ABOUT_NOTICE) it is
     * the "Appropriate Legal Notices" of GPLv3 section 0, which the attribution
     * term in LICENSE (section 7(b)) asks a modified version to keep. */
#define UI_ABOUT_CREDIT "Fathom by m11n/raparc0r"
#define UI_ABOUT_NOTICE "Copyright 2026 m11n/raparc0r. GPL 3 or later with " \
                        "added terms, no warranty. " \
                        "Licence: fathom/LICENSE."
    int  (*about)(int i, char *label, size_t lc, char *value, size_t vc);
    /* A background scan running (after USB drive mode, Rescan...): 1, with
     * how far (ui_scan_t); 0 none */
    int  (*scan_progress)(ui_scan_t *p);
    /* About > Clock, set by hand (Date and time): t is seconds since 1970, UTC.
     * 0 once it's set (and kept for the next start). NULL: not settable here. */
    int  (*clock_set)(int64_t t);
    /* About > Check for updates (NULL hides it). update_do: UI_UPD_CHECK (ask
     * GitHub), UI_UPD_START (download, check and unpack the release offered),
     * UI_UPD_CANCEL, UI_UPD_INSTALL (then the H2 restarts). The device says
     * when the state changes with ui_update_changed(). */
    void (*update_state)(ui_update_t *st);
    void (*update_do)(int what);
    /* About > Uninstall Fathom (NULL hides it). uninstall_do: UI_UNI_CHECK
     * (find HiBy's update file and check it), UI_UNI_APPLY (make it ready),
     * UI_UNI_CANCEL (put it back as it was), UI_UNI_RESTART (into HiBy's recovery). The device
     * says when the state changes with ui_uninstall_changed(). */
    void (*uninstall_state)(ui_uninstall_t *st);
    void (*uninstall_do)(int what);
    /* Settings > Interface > Language packs (NULL hides it). packs_state: the
     * packs into out (cap at most), how many. packs_do: UI_PACK_GET (download
     * it), UI_PACK_CANCEL, UI_PACK_REMOVE, UI_PACK_FIRST (its shapes for the
     * characters several packs have), for the pack at that place. The
     * device says when anything of it changes with ui_packs_changed(). */
    int  (*packs_state)(ui_pack_t *out, int cap);
    void (*packs_do)(int index, int what);
    /* Settings > Power > Battery: the history for a graph of `days` (1 or 7),
     * from core/batlog.c. 0, or -1 (none: Battery shows only the charge). */
    int  (*battery_report)(batrep_t *rep, int days);
    /* The screen as last drawn, rows y to y+h-1 of the whole width, RGB565 into dst
     * (stride bytes a row): 0, or -1 (NULL or -1: the UI draws it again for a
     * slide's picture of what was there, lv_snapshot, ~a key's work) */
    int  (*screen_copy)(int y, int h, uint16_t *dst, int stride);
    /* Settings > Interface > Theme: a theme's preview ([theme] preview), shown while its row is selected: read
     * then, kept until the next call (another theme's, or NULL: let go). NULL: none, and nothing shows. */
    const lv_image_dsc_t *(*preview)(const theme_t *t);
} ui_hooks_t;

/* lib and player may be NULL (empty library, no playback). Settings
 * (core/settings.h) must be loaded first: the UI reads and writes them. */
void ui_init(lv_obj_t *screen, const theme_t *themes, int n_themes,
             const ui_fonts_t *fonts, int n_fonts, library_t *lib, player_t *player);
void ui_key(ui_key_t k);
/* A key from the headphones' buttons (Play, Prev, Next): playback, whatever
 * screen is open (on a typing screen the H2's own Prev and Next move the cursor). */
void ui_media_key(ui_key_t k);
int ui_tick(void);              /* ~10x per second: follows the player; 0 when it needn't until a key */
/* Measuring (a cover flow's slides timed to the log: `touch /tmp/fathom-flow`
 * before one is opened): 1 while it is on, and then what the platform did on
 * the UI's thread and how long it took, for a late frame to name. */
/* A progress screen's parts, the same for the interface's own (a rescan) and
 * the platform's screens before the interface is up (a first scan): a column
 * on `parent`, its rows (wrap: the title; else one line, kept when empty),
 * the note at the foot, and, once the note has its text, the column cut to
 * whole rows above it. They need no ui_init. */
lv_obj_t *ui_scan_column(lv_obj_t *parent);
lv_obj_t *ui_scan_label(lv_obj_t *col, const lv_font_t *f, uint32_t colour, int wrap);
lv_obj_t *ui_scan_note(lv_obj_t *parent, const lv_font_t *f, uint32_t colour);
void ui_scan_fit(lv_obj_t *col, lv_obj_t *note);
/* About > Clock's value for a time (seconds since 1970, UTC): the date and
 * time in the zone chosen there, "27 Nov 2026, 06:10" (6:10 AM on a 12-hour
 * clock: Settings > Interface > Clock), with " UTC" when none is. For the
 * platform's About rows (the H2's and the simulator's). */
void ui_clock_text(int64_t now, char *out, size_t cap);
/* How long is left, in words ("About 3 minutes left"), for a scan's screen:
 * the interface's own and the device's first-scan and tidying screens. It
 * needs no ui_init. */
void ui_left_words(uint32_t left_s, char *t, size_t n);
int ui_timing(void);
void ui_took(const char *what, long us);
/* The device's waits, for the scroll timing (`touch /tmp/fathom-scroll`):
 * UI_WAIT_SCREEN the panel taking a frame (DIRTYFB waits for the one before),
 * UI_WAIT_SLEEP the main loop asleep in poll() */
enum { UI_WAIT_SCREEN, UI_WAIT_SLEEP };
void ui_waited(int what, long us);
void ui_tick_1s(void);
/* What's new in this version: the release notes' summary, one point per line
 * (fathom/assets/whatsnew.txt). Shown at once if `show` (the first start of a
 * new version), and from then on in Settings > About > What's new. */
/* Before ui_init: a fresh install (no library before this start), whose Home
 * starts shorter (Genres and Folders hidden, one switch away in Settings >
 * Home); an existing owner's stays as it was. */
void ui_set_new_install(int on);
/* A fresh install's welcome: the keys nobody would guess (also Settings >
 * About > Tips), shown over everything until Play or Back */
void ui_show_welcome(void);
/* The time zone asked for, once (clock.tz_asked): if none is set, the clock's screen on its
 * zone, as soon as nothing else is over the screen (the welcome, What's new, a scan).
 * A fresh install's first start and an update's call it. */
void ui_ask_time_zone(void);
/* The card has no Music folder (an empty library then says so, not just
 * that there's no music). */
void ui_set_music_missing(int missing);
void ui_set_whats_new(const char *version, const char *text, int show);          /* refreshes position and progress */
void ui_set_theme(int index);
/* Before the player exits: what the UI keeps on the card now and then (where
 * a podcast episode was left), kept now. */
void ui_save_state(void);
void ui_set_hooks(const ui_hooks_t *h);
void ui_bt_changed(void);       /* Bluetooth state or devices changed: refresh its screen */
void ui_wifi_changed(void);     /* Wi-Fi state or networks changed: refresh its screens and the header */
void ui_share_changed(void);    /* the network drive's state changed: refresh its screen */
void ui_ssh_changed(void);      /* SSH's state changed: refresh its screen */
void ui_update_changed(void);   /* the update's state or progress changed: refresh its screens */
void ui_uninstall_changed(void);   /* Uninstall Fathom's state or progress changed */
/* A character pack's state or progress changed: its screen is refreshed. drawn:
 * one came or went (the device has named the packs' folder again, ui_packs_dir):
 * everything on the screen is drawn again. */
void ui_packs_changed(int drawn);
/* Whether the library's names have been counted yet (ui_pack_t.songs says
 * something). Until they have, the toast for names drawn as boxes waits: Home
 * may be about to say it, and better. Not for ever: a minute after being told
 * "not yet" the toast is free again (a start with no scan). Counted, unless told. */
void ui_packs_counted(int counted);
/* The library changed (a rescan): the open lists are read again, in place. */
void ui_library_changed(void);
/* Covers were made (a scan in the background): shown where they were missing. */
void ui_covers_changed(void);
/* Connected to a computer: ask what to be (USB drive, USB DAC, or keep playing). */
void ui_usb_prompt(void);
void ui_usb_prompt_close(void);   /* the cable came out: the question no longer stands */
/* A full-screen message (title and a line or two), drawn over everything:
 * the screen left up while the player is away (USB drive mode). */
lv_obj_t *ui_message_screen(const char *title, const char *body);
/* USB DAC mode's screen: the stream's format (lavender) and whether it reaches
 * the DAC untouched (mint when it does), over a hint; format "" = nothing playing. */
lv_obj_t *ui_dac_screen(void);
void ui_dac_screen_set(lv_obj_t *scr, const char *format, const char *note, int exact, const char *hint);
/* What to do on a computer (settings key usb.computer). */
enum { UI_USB_ASK, UI_USB_DRIVE, UI_USB_CHARGE, UI_USB_DAC };
/* A short message over the current screen for `ms` milliseconds. */
void ui_toast(const char *text, int ms);
/* A labelled bar over the current screen (volume, brightness): `value` of `max`,
 * with `text` (e.g. "-32.0 dB") or, if NULL, "value / max". */
void ui_level(const char *label, int value, int max, const char *text);
/* The volume of what plays now: `value` of `max` (value < 0: not known), `cdb` the same in 1/100 dB
 * (a layout's {volume_db}; UI_VOLUME_NO_DB: none), and
 * how the pop-up says it (`text`, "-32.0 dB"; NULL: "value / max"). For
 * layouts ({volume}, a knob turned by source = volume). `shown`: the user
 * turned it, and the volume pop-up shows it, except over a Now Playing whose
 * layout shows the volume itself ([screen] volume = layout). */
void ui_volume(int value, int max, int cdb, const char *text, int shown);
#define UI_VOLUME_NO_DB (-2147483647 - 1)   /* cdb: the output has no dB scale (Bluetooth), or it isn't known */
int ui_test_level_shown(void);   /* (the checks: the volume or brightness pop-up shows) */
int ui_test_uninstall_screen(void);   /* (Uninstall's own screen is up, over everything) */
int ui_test_np_text(const char *text);   /* (and a text of Now Playing's layout says this) */
int ui_test_np_part(int i, int *x, int *w);   /* (Now Playing's part i: -1 none, 0 hidden, 1 shown; where, how wide) */
int ui_test_np_y(int i);                      /* (...and where it is down the screen) */
int ui_test_foot_text(const char *text);   /* (the footer shows, and a text of it says this) */
int ui_test_hdr_text(const char *text);    /* (the header shows, and a text of it that shows says this) */
int ui_test_anim(void);          /* (the timer for strips of frames, meters and a turning cover is awake) */
int ui_test_mark(void);          /* (the playing row's or tile's mark: 1 dot, 2 picture, 4 paused picture, 8 edge; -1 none) */
int ui_test_graph_ground(uint32_t *rgb);   /* (the Battery or EQ graph: -1 none, 0 see-through, 1 in *rgb) */
/* (the checks and screenshots: spectrum meters show these METER_BANDS bands,
 * not the player's; NULL: the player's again) */
void ui_test_meter(const uint8_t *bands);
int ui_test_meter_level(void);   /* (Now Playing's meters: the highest bar, 0..255; -1: it isn't showing) */
int ui_test_meter_on(void);      /* (the player measures for one) */
int ui_test_music_level(int k);  /* (the music's level as shown: 0 both channels, 1 left, 2 right, 0..100; with
                                  *  ui_test_meter's bands, a sample: 72, 76, 66 while it plays) */
int ui_test_level_on(void);      /* (the player measures it: Now Playing shows a bar, dial or strip of it) */
const char *ui_test_lyric_line(int next);   /* ({lyric}, or next: {lyric_next}; NULL: no layout names them) */
int ui_test_backdrop(void);      /* (Now Playing's backdrop: -1 none, 0 no pixels made, 1 made, not shown (no cover:
                                  *  its bg), 2 the cover blurred shows) */
int ui_test_dial(void);          /* (Now Playing's first dial: its angle, tenths of a degree) */
int ui_test_spin(void);          /* (a spinning cover's angle as drawn, tenths of a degree) */
/* The radio's cover for the song playing (LIB_ART_LARGE square, RGB565,
 * copied), or NULL: the radio sign. */
void ui_set_radio_art(const uint16_t *px);
/* Where the sound goes, shown on Now Playing ("Headphones", a USB DAC's name). */
void ui_set_output(const char *name);
/* Pure mode is on for the output playing now; bitperfect: and the samples
 * reach the DAC untouched (Now Playing's "Bit-perfect", under the progress bar). */
void ui_set_pure(int pure, int bitperfect);
/* The screen is lit (1) or off (0): animations run only while it's lit. */
void ui_set_awake(int on);
/* Header battery indicator. percent < 0 hides it. */
void ui_set_battery(int percent, int charging);
/* The header's Bluetooth icon: UI_BT_LINK_NONE (hidden: Bluetooth is off),
 * _CONNECTING (dimmed: on, with no headphones connected yet), _CONNECTED
 * (headphones connected). */
enum { UI_BT_LINK_NONE, UI_BT_LINK_CONNECTING, UI_BT_LINK_CONNECTED };
void ui_set_bt_link(int state);
/* The EQ on the output playing now: its profile's name ("" = off) and the
 * output's name (Settings > Sound > EQ; Now Playing's format chip says EQ). */
void ui_set_eq(const char *profile, const char *output);
int  ui_theme_count(void);
/* The theme in use: its name, and its place among the themes (-1: no longer there) (tests). */
const char *ui_test_theme(int *index);
/* Jump to a named screen for screenshots: "home", "albums", "tracks", "playlists",
 * "playlist", "radio", "share", "ssh", "nowplaying", "themes", "quick", "context", "info",
 * "about", "update" (Settings > About > Check for updates, in the state update_state gives);
 * Radio > Find stations: "rdir", "rdirgenres", "rdircountries", "rdirresults", "rdirsearch",
 * "rdirctx", "rdirbusy" (still asking), "rdirerror" (when the directory can't be reached). */
/* The scan's progress over everything (Settings > Library > Rescan), while
 * one runs (scan_progress); it goes when the scan ends, or on Back. */
void ui_show_scan(void);
void ui_show(const char *what);
/* For the simulator's checks: how deep the lists go (1: Home; 0: Now Playing
 * shown), the open list's selected row and its number of rows; home_edit: 1
 * when it is Settings > Interface > Home screen items (OK there changes Home's rows). */
int ui_list_state(int *sel, int *n, int *home_edit);
/* Home as tiles (tests): how many across (0: Home isn't tiles, or isn't shown);
 * where the selection is drawn, in the tiles' box, and the name on the tile there. */
int ui_test_tiles(int *x, int *y, const char **name);
/* The albums as a grid (tests): how many across (0: not showing); where the selection is drawn, the name on the tile
 * there (NULL with tile_name = no), the covers shown; and always the covers read so far and the bytes they are kept in */
int ui_test_grid(int *x, int *y, const char **name, int *covers, int *reads, long *bytes);
/* ...and its fills' gradients (tests): 1 if its ground runs to [screen] bg_to, 2 if its selection to [selection]
 * bg_to (0: neither, or no grid made) */
int ui_test_grid_gradients(void);
int ui_test_grid_previews(void);
int ui_test_grid_read_in(void);    /* (the albums' grid: covers the reader read for it, ahead or while spinning) */   /* (the albums' grid: tiles showing their previews now, the wheel spinning) */
/* Home's pane (tests): 1 if it shows, what it shows (its key: "a<album>", "i"...), whether a cover, and the colour
 * (RGB565) of the cover's middle pixel */
int ui_test_pane(const char **key, int *cover, unsigned *middle);
/* The theme list's preview of the selected theme (tests): 1 if one shows, where its frame is and the picture's size */
int ui_test_theme_list_preview(int *x, int *y, int *w, int *h);
/* The shown list's rows (tests): how many a screen, and their pitch and covers' size in px */
int ui_test_rows(int *pitch, int *cover);
int ui_test_cover_slots(void);   /* (the rows' pictures: how many were made room for; 0: none held) */
int ui_test_footer(void);      /* the footer: -1 not shown, 0 behind the list, 1 in front of it, 2 that under Now Playing */
/* The header's title as it is now (tests). */
const char *ui_test_title(void);
/* What's typed on a typing screen, and where the cursor is in it (tests). */
const char *ui_test_entry(int *cursor);
/* Whether the wheel is typing there (0: the typing row was left for the results). */
int ui_test_typing(void);
/* The row of the open list that the highlight is drawn on (tests: it is the
 * selected row, whatever happened to the list). */
int ui_test_pill_row(void);
int ui_test_top(void);         /* (the checks: the open list's first row shown) */
/* The row of an action in the menu that is open, by its label in English
 * ("Go to artist"); -1: no menu open, or no such action in it (tests). */
int ui_test_ctx_row(const char *label);
/* The open list's row that reads `text` (a setting's name, a network's);
 * -1: none does (tests). */
const char *ui_test_empty(void);   /* (the open list's message when it has no rows; NULL: none shows) */
int ui_test_row(const char *text);
/* What the open list's row i shows on its right (its meta: "On", "Connected"); "" none (tests). */
const char *ui_test_row_meta(int i);
/* The message over the screen now (a toast, a setting's help); NULL: none (tests). */
const char *ui_test_toast(void);
/* The Lyrics screen (tests): -2 it isn't up; else how its song's lyrics stand
 * (net/lyricfind.h's LF_*), and with lyrics shown, the line in the middle
 * (timed ones) or the page's words. */
int ui_test_lyrics(char *now, size_t cap);
/* ...and for timed lyrics, the tallest stretch of the screen with no line in
 * it as drawn this instant, in px (-1: no timed lyrics shown). */
int ui_test_lyrics_gap(void);
/* ...and its heading's height in px (-1: the screen isn't up). */
int ui_test_lyrics_heading(void);
/* ...and for a page, where its words are cut at the foot, in px from the
 * screen's top, and the top of the line under them (-1: no page shown);
 * *skip: the rows of its first line read past (one taller than the page). */
int ui_test_lyrics_page(int *hint_y, int *skip);
/* ...and the bytes the cover behind its words holds (0: none, the album has no cover). */
size_t ui_test_lyrics_backdrop(void);
/* What Podcasts holds in memory, in bytes: its shows, episodes and searches' (tests). */
size_t ui_test_pod_held(void);
/* The theme editor's preview: the colour of its selection (0: no preview) (tests). */
uint32_t ui_test_theme_preview(void);
/* The cover flow's cache: 1 if it holds this album's cover, 0 if it holds the
 * album as having none, -1 if it doesn't hold it (or there is no cache) (tests). */
int ui_test_flow_cover(int64_t album);
/* How many times the cover flow's picture has been drawn; an album's cover changed (tests). */
int ui_test_flow_paints(void);
void ui_test_cover_changed(int64_t album);
/* Whether one of the list's rows is scrolling its text (tests). */
int ui_test_row_scrolls(void);
/* Find cover's title (a match's, or "Nothing found"); *fits: all of it shown, not cut; *small:
 * in a smaller font than the theme's title (tests). */
const char *ui_test_cf_title(int *fits, int *small);
/* Album covers read on a thread of their own while the wheel spins: started
 * after ui_init (the device; without it, the simulator reads them on the UI's
 * thread), and stopped before the library is closed */
void ui_covers_reader_start(void);
void ui_covers_reader_stop(void);
/* Search on a thread of its own (the H2), with a read-only connection to the
 * library's file while Search is open; stopped before the library is closed */
void ui_search_worker_start(void);
void ui_search_worker_stop(void);
int ui_test_search_asked(void);   /* (the checks: a search is asked of the worker and not answered yet) */
int ui_test_covers_pending(void);  /* covers asked of the reader and not in their rows yet */
int ui_test_covers_read(void);     /* covers the reader brought to their rows */
int ui_test_previews(void);        /* rows that showed a cover's preview while the wheel spun */
int ui_test_rows_moved(void);      /* how many times rows moved with what they show (rows_move) */
unsigned ui_test_words_kept(void);   /* how many fills took a row's words as kept ([selection] bold's) */
void ui_test_at_rest(void);        /* what every OK and Back does first: any slide put at its end, the layers at rest */
int ui_test_rows_reused(void);     /* row sets shown again for their layout, not made again */
int ui_test_rows_made_ahead(void); /* row sets made ahead while nothing was pressed */
int ui_test_rows_made(void);       /* row sets made (not shown again from one kept) */
void ui_test_rows_full(int on);    /* every row filled again at every step (as before rows moved with what they show) */
void ui_test_rows_dump(char *out, size_t cap);   /* each row's state, as text */
int ui_test_row_icon(const char *text, uint32_t *cp, int *ink, const void **pic);   /* a row's icon: its glyph, or its picture */
int ui_test_row_opa(const char *text);   /* a row's opacity (255: whole; -1: no such row shown) */
int ui_test_row_ink(const char *text, uint32_t *rgb);   /* a row's text colour, or its title's (0: no such row shown) */
int ui_test_set_text_oom(void);    /* a label's text copy freed how many times once a copy had no memory (1) */

#endif
