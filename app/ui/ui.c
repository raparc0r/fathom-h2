/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Phase-0 UI skeleton: one list model (28 px header + 5 rows at a 42 px pitch),
 * Now Playing, live theme switching, and motion:
 *   - the selection pill slides between rows and retargets mid-flight,
 *   - rows slide when the list scrolls (one extra row rendered above and below),
 *   - open/back: the new level slides over the old one (snapshot) with parallax,
 *   - Now Playing slides up over the list like a sheet, and back down.
 * Themes with `motion = stepped` move in whole 8 px steps. Animations never
 * block input: every new key retargets from wherever things currently are.
 * Lists come from the music library (row ids only; text per visible row) and
 * Now Playing from the player.
 */
#include "ui/ui_internal.h"
#include "core/thread.h"
#include "core/wifitxt.h"

#include <sys/stat.h>

/* FATHOM_CAPTURE_CHECK set (by hand, in a shell): the screen's snapshots and
 * rows made are timed and checked on stderr. Read once. */
int capture_check(void)
{
    static int on = -1;
    if (on < 0) on = getenv("FATHOM_CAPTURE_CHECK") != NULL;
    return on;
}

/* ---------- menus ---------- */

/* Home: every item, in the default order. Settings > Interface > Home screen items shows, hides and
 * reorders them (settings key home.items: ids in order, "-" before a hidden
 * one); Settings always stays. */
const char *const HOME[] = {"Now playing", "Shuffle all songs", "Search", "Albums", "Artists",
                                   "Album artists", "Songs", "Playlists", "Favourites", "Recently added",
                                   "History", "Radio", "Settings", "Genres", "Composers", "Years", "Folders",
                                   "Podcasts", "Shuffle all albums"};
const char *const HOME_ID[] = {"nowplaying", "shuffle", "search", "albums", "artists",
                                      "albumartists", "songs", "playlists", "favourites", "recent",
                                      "history", "radio", "settings", "genres", "composers", "years", "folders",
                                      "podcasts", "shufflealbums"};
_Static_assert(sizeof HOME / sizeof HOME[0] == H_N, "a name for each Home item");
_Static_assert(sizeof HOME_ID / sizeof HOME_ID[0] == H_N, "an id for each Home item");
/* Hidden until shown in Settings > Interface > Home screen items (fewer people tag them); on a fresh
 * install also Genres and Folders, for a shorter Home (ui_set_new_install) */
int g_new_install;
int home_hidden_by_default(int h)
{
    return h == H_COMPOSERS || h == H_YEARS || h == H_SHUFFLE_ALBUMS || (g_new_install && (h == H_GENRES || h == H_FOLDERS));
}

void ui_set_new_install(int on) { g_new_install = on; }
static int g_music_missing;
void ui_set_music_missing(int missing) { g_music_missing = missing; }
/* Their icons: Tabler Icons code points (player-play, arrows-shuffle, search,
 * disc, microphone-2, users, music, playlist, heart, clock-plus, history,
 * radio, settings; then category, feather, calendar, folder, the podcast's, and Shuffle all albums': the
 * shuffle's arrows from two albums), and Pixel Pastel's own, drawn on its 10 px grid (pixel_icons.h,
 * from tools/icons/pixel_icons.py), in the same order. */
const uint32_t HOME_ICON[H_N] = {0xed46, 0xf000, 0xeb1c, 0xea90, 0xef2c, 0xebf2,
                                        0xeafc, 0xeec0, 0xeabe, 0xf7c5, 0xebea, 0xef2d, 0xeb20,
                                        0xf1f6, 0xee8b, 0xea53, 0xeaad,    /* category, feather, calendar, folder */
                                        PODCAST_ICON, SHUFFLE_ALBUMS_ICON};
#include "pixel_icons.h"

/* A password's letters (PASS_CHARS, ui_typing.c) in the groups Menu jumps between: a, A, 0, symbols */
static const int PASS_GROUPS[] = {0, 26, 52, 62};
static const char *const HISTORY[] = {"Recently played", "Most played"};
/* Settings' pages, in the order the owner set (2026-11-23): what's most
 * wanted first. (The Home screen's page is a row of Interface's.) */
static const char *const SETTINGS[] = {"Sound", "Playback", "Interface", "Wi-Fi", "Bluetooth", "Podcasts", "Display",
                                       "Library", "USB connection", "Network drive", "Power", "SSH", "About"};

static const char *const CTX_LABEL[] = {
    "Play", "Play next", "Add to queue", "Show queue", "Go to album", "Go to artist", "Info",
    "Play now", "Move", "Remove from queue", "Clear queue", "Add to favourites", "Remove from favourites",
    "Add to playlist", "Remove from playlist", "Move", "Delete playlist", "Rename playlist",
    "Forget this device", "Forget this network",
    "Play", "Add to your stations", "Remove from your stations",
    "Check for new episodes", "Unsubscribe", "Download", "Cancel download", "Delete download", "Mark as played",
    "Mark as not played", "Chapters", "Speed", "Find cover", "Remove cover", "Find another cover",
    "Shuffle", "Lyrics", "Favourites",
    "Shuffle songs", "Shuffle albums", "Shuffle all songs", "Shuffle all albums", "Hide from Home",
    "Edit home screen",
};
_Static_assert(sizeof CTX_LABEL / sizeof CTX_LABEL[0] == CTX_HOME_EDIT + 1, "a label for each menu action");

/* An action's name in the menu: on a whole kind of favourites (Menu on Home >
 * Favourites' rows), "Play all", "Shuffle all"... */
static const char *ctx_label(ctx_action_t a)
{
    if (S.ctx_group == LIB_FAVOURITES || S.ctx_group == LIB_FAV_ALBUMS || S.ctx_group == LIB_FAV_ARTISTS ||
        S.ctx_group == LIB_FAV_PLAYLISTS)
        switch (a) {
        case CTX_PLAY: return "Play all";
        case CTX_SHUFFLE: return "Shuffle all";
        case CTX_SHUFFLE_SONGS: return "Shuffle all songs";
        case CTX_SHUFFLE_ALBUMS: return "Shuffle all albums";
        case CTX_PLAY_NEXT: return "Play all next";
        case CTX_ADD_QUEUE: return "Add all to queue";
        case CTX_ADD_PLAYLIST: return "Add all to playlist";
        default: break;
        }
    return CTX_LABEL[a];
}

struct ui_state g_ui;   /* (S: ui_internal.h) */

static const char *const RD_MENU[] = {"Search by name", "Random station", "Popular", "Genres", "Countries"};

int library_backed(list_kind_t k)
{
    return k == L_ALBUMS || k == L_ALBUM_ARTISTS || k == L_ARTIST_ALBUMS || k == L_ARTISTS ||
           k == L_CREDIT_ALBUMS || k == L_CREDIT_TRACKS || k == L_TRACKS || k == L_SONGS ||
           k == L_PLAYLISTS || k == L_PLAYLIST_TRACKS || k == L_FAVOURITES || k == L_RECENT_ADDED ||
           k == L_RECENT_PLAYED || k == L_MOST_PLAYED || k == L_GENRES || k == L_GENRE_ALBUMS ||
           k == L_COMPOSERS || k == L_COMPOSER_ALBUMS || k == L_COMPOSER_TRACKS || k == L_YEARS ||
           k == L_YEAR_ALBUMS || k == L_FOLDER || k == L_SMART_TRACKS;
}

/* Lists of songs (play from the chosen one) and lists of albums (open one). */
int is_track_list(list_kind_t k)
{
    return k == L_TRACKS || k == L_SONGS || k == L_PLAYLIST_TRACKS || k == L_FAVOURITES ||
           k == L_RECENT_PLAYED || k == L_MOST_PLAYED || k == L_CREDIT_TRACKS || k == L_COMPOSER_TRACKS ||
           k == L_SMART_TRACKS;
}

int is_album_list(list_kind_t k)
{
    return k == L_ALBUMS || k == L_ARTIST_ALBUMS || k == L_RECENT_ADDED || k == L_CREDIT_ALBUMS ||
           k == L_GENRE_ALBUMS || k == L_COMPOSER_ALBUMS || k == L_YEAR_ALBUMS;
}

static lib_view_t view_of(list_kind_t k)
{
    switch (k) {
    case L_ALBUMS: return LIB_ALBUMS;
    case L_ALBUM_ARTISTS: return LIB_ALBUM_ARTISTS;
    case L_ARTIST_ALBUMS: return LIB_ARTIST_ALBUMS;
    case L_ARTISTS: return LIB_ARTISTS;
    case L_CREDIT_ALBUMS: return LIB_CREDIT_ALBUMS;
    case L_CREDIT_TRACKS: return LIB_CREDIT_TRACKS;
    case L_TRACKS: return LIB_ALBUM_TRACKS;
    case L_PLAYLISTS: return LIB_PLAYLISTS;
    case L_PLAYLIST_TRACKS: return LIB_PLAYLIST_TRACKS;
    case L_FAVOURITES: return LIB_FAVOURITES;
    case L_RECENT_ADDED: return LIB_RECENT_ADDED;
    case L_RECENT_PLAYED: return LIB_RECENT_PLAYED;
    case L_MOST_PLAYED: return LIB_MOST_PLAYED;
    case L_GENRES: return LIB_GENRES;
    case L_GENRE_ALBUMS: return LIB_GENRE_ALBUMS;
    case L_COMPOSERS: return LIB_COMPOSERS;
    case L_COMPOSER_ALBUMS: return LIB_COMPOSER_ALBUMS;
    case L_COMPOSER_TRACKS: return LIB_COMPOSER_TRACKS;
    case L_YEARS: return LIB_YEARS;
    case L_YEAR_ALBUMS: return LIB_YEAR_ALBUMS;
    case L_FOLDER: return LIB_FOLDER;
    case L_SMART_TRACKS: return LIB_SMART;
    default: return LIB_SONGS;
    }
}

/* A level's list, its favourites alone in Favourites (each kind its own list: a favourite
 * album's songs aren't favourite songs) */
lib_view_t lview(const level_t *l)
{
    if (l->fav) switch (l->kind) {
        case L_ALBUMS: return LIB_FAV_ALBUMS;
        case L_ARTISTS: return LIB_FAV_ARTISTS;
        case L_PLAYLISTS: return LIB_FAV_PLAYLISTS;
        default: break;
    }
    return view_of(l->kind);
}

/* Favourites' rows: songs, albums, artists, playlists, your stations */
static const char *const FAVM_NAME[FAVM_N] = {"Songs", "Albums", "Artists", "Playlists", "Radio stations"};
static const char *const NPF_NAME[3] = {"This song", "This album", "This artist"};
static void favm_load(void);

/* Settings > Bluetooth: what the platform says now. Read where the page is
 * drawn (render_list) and nowhere else: read at every count of its rows, a
 * key acted on a list newer than the one on the screen. The selection is a
 * device, not a row: it stays on its device when the list comes in another
 * order. (The same for Wi-Fi's networks, below: by row, a search that put
 * the strongest first left the highlight on another network, which <Play>
 * then joined.) */
static void bt_look(void)
{
    char was[sizeof S.stack / sizeof S.stack[0]][18];
    for (int d = 0; d < S.depth; d++) {
        int i = S.stack[d].sel - BT_DEV_ROW;
        snprintf(was[d], sizeof was[d], "%s", S.stack[d].kind == L_BLUETOOTH && i >= 0 && i < S.bt_n ? S.bt[i].addr : "");
    }
    S.bt_n = 0;
    S.bt_on = 0;
    S.bt_busy[0] = '\0';
    if (!S.hooks.bt_state) return;
    S.bt_on = S.hooks.bt_state(S.bt_busy, sizeof S.bt_busy);
    if (S.bt_on && S.hooks.bt_devices) S.bt_n = S.hooks.bt_devices(S.bt, (int)(sizeof S.bt / sizeof S.bt[0]));
    for (int d = 0; d < S.depth; d++)
        for (int i = 0; was[d][0] && i < S.bt_n; i++)
            if (!strcmp(S.bt[i].addr, was[d])) { S.stack[d].sel = BT_DEV_ROW + i; break; }
}

/* Settings > Wi-Fi: what the platform says now. */
static void about_look(void)
{
    if (S.about_at && lv_tick_elaps(S.about_at) < 1000) return;
    S.about_at = lv_tick_get() | 1;
    S.about_n = 0;
    while (S.hooks.about && S.about_n < ABOUT_MAX &&
           S.hooks.about(S.about_n, S.about_lbl[S.about_n], sizeof S.about_lbl[0],
                         S.about_val[S.about_n], sizeof S.about_val[0]) == 0)
        S.about_n++;
}

static void wifi_look(void)
{
    char was[sizeof S.stack / sizeof S.stack[0]][33];
    for (int d = 0; d < S.depth; d++) {
        int i = S.stack[d].sel - 3;                  /* (its networks' rows: wifi_row) */
        snprintf(was[d], sizeof was[d], "%s", S.stack[d].kind == L_WIFI && i >= 0 && i < S.wifi_n ? S.wifi[i].ssid : "");
    }
    S.wifi_n = 0;
    S.wifi_on = 0;
    S.wifi_busy[0] = '\0';
    memset(&S.wifi_st, 0, sizeof S.wifi_st);
    if (!S.hooks.wifi_state) return;
    S.wifi_on = S.hooks.wifi_state(S.wifi_busy, sizeof S.wifi_busy, &S.wifi_st);
    if (S.wifi_on && S.hooks.wifi_networks)
        S.wifi_n = S.hooks.wifi_networks(S.wifi, (int)(sizeof S.wifi / sizeof S.wifi[0]));
    /* the one joined is in its row at the top: not again in the list */
    int k = 0;
    for (int i = 0; i < S.wifi_n; i++)
        if (!S.wifi[i].connected && !(S.wifi_st.state == UI_WIFI_CONNECTED && !strcmp(S.wifi[i].ssid, S.wifi_st.ssid)))
            S.wifi[k++] = S.wifi[i];
    S.wifi_n = k;
    for (int d = 0; d < S.depth; d++)
        for (int i = 0; was[d][0] && i < S.wifi_n; i++)
            if (!strcmp(S.wifi[i].ssid, was[d])) { S.stack[d].sel = 3 + i; break; }
}

static void share_look(void)
{
    memset(&S.share, 0, sizeof S.share);
    S.share_on = S.hooks.share_state ? S.hooks.share_state(&S.share) : 0;
}

static void ssh_look(void)
{
    memset(&S.ssh, 0, sizeof S.ssh);
    S.ssh_on = S.hooks.ssh_state ? S.hooks.ssh_state(&S.ssh) : 0;
}

void update_look(void)
{
    memset(&S.upd, 0, sizeof S.upd);
    if (S.hooks.update_state) S.hooks.update_state(&S.upd);
}

void uninstall_look(void)
{
    memset(&S.uni, 0, sizeof S.uni);
    if (S.hooks.uninstall_state) S.hooks.uninstall_state(&S.uni);
}

int about_row(int i)
{
    if (i < S.about_n) return AB_INFO;
    i -= S.about_n;
    if (S.wn_text[0] && i-- == 0) return AB_WHATSNEW;   /* (a release's: not in builds of my own) */
    if (i-- == 0) return AB_TIPS;                       /* (the welcome's) */
    if (S.hooks.update_do) {
        if (i < 2) return i == 0 ? AB_CHECK : AB_AUTO;
        i -= 2;
    }
    if (S.hooks.uninstall_do && i-- == 0) return AB_UNINSTALL;
    return AB_RESET;
}

/* Language packs: the packs, as the device has them now. Asked again only when the
 * device says something changed (ui_packs_changed): Home counting its items asked for
 * every pack's file on the card (a stat each) several times a key and every second. */
void packs_look(void)
{
    g_packs_fresh = 1;
    S.npacks = S.hooks.packs_state ? S.hooks.packs_state(S.packs, UI_MAX_PACKS) : 0;
    if (S.npacks < 0) S.npacks = 0;
    if (S.npacks > UI_MAX_PACKS) S.npacks = UI_MAX_PACKS;
}

/* With two or more packs there that share characters (Japanese and a Chinese,
 * the two Chinese): the one whose shapes are used, for the list's last row,
 * "Chinese characters as". -1: fewer than two, no such row. */
int packs_first(void)
{
    int there = 0, first = -1, marked = -1;
    for (int i = 0; i < S.npacks; i++) {
        if (!S.packs[i].han || S.packs[i].state != UI_PACK_THERE) continue;
        there++;
        if (first < 0) first = i;
        if (S.packs[i].first && marked < 0) marked = i;
    }
    return there < 2 ? -1 : marked >= 0 ? marked : first;
}

static int uninstall_rows(void)
{
    switch (S.uni.state) {
    case UI_UNI_FAILED: return 2;               /* why, look again */
    case UI_UNI_READY: return 2;                /* HiBy's release, uninstall */
    default: return 1;                          /* checking, getting ready... */
    }
}
int uninstall_row(int i)
{
    if (S.uni.state == UI_UNI_FAILED) return i == 0 ? UR_STATUS : UR_LOOK;
    if (S.uni.state == UI_UNI_READY) return i == 0 ? UR_VERSION : UR_GO;
    return S.uni.state == UI_UNI_IDLE ? UR_LOOK : UR_STATUS;
}

int wifi_row(int i, int *net)
{
    *net = -1;
    if (i == 0) return WR_TOGGLE;
    if (i <= 2) return i == 1 ? WR_LINK : WR_SEARCH;
    *net = i - 3;
    return WR_NET;
}

int list_count(const level_t *l)
{
    if (library_backed(l->kind)) return l->items.n;
    switch (l->kind) {
    case L_HOME: home_sync(); return S.home_n;
    case L_UPD_ASK: return 2;                      /* install, ignore */
    case L_HOME_EDIT: return H_N;
    case L_USB_ASK: return 3;
    case L_WIFI_ASK: return 2;
    case L_SETTINGS: return (int)(sizeof SETTINGS / sizeof SETTINGS[0]);
    case L_BLUETOOTH: return S.bt_on ? BT_DEV_ROW + S.bt_n : 1;     /* (as last drawn: bt_look) */
    case L_WIFI: return S.wifi_on ? 3 + S.wifi_n : 1;   /* see wifi_row */
    case L_WIFI_PASS: return 1;
    case L_SHARE: share_look(); return !S.share_on ? 1 : S.share.state == UI_SHARE_ON ? 7 : 2;   /* on/off, then how to reach it */
    case L_SSH: ssh_look(); return !S.ssh_on ? 1 : S.ssh.state == UI_SSH_ON ? 6 : 2;
    case L_HISTORY: return (int)(sizeof HISTORY / sizeof HISTORY[0]);
    case L_RADIO: return 1 + (S.radio_n > 0 ? S.radio_n : 0);   /* Find stations, yours */
    case L_RDIR: return RD_MENU_N;
    case L_RDIR_GENRES: return RDIR_N_GENRES;
    case L_RDIR_COUNTRIES: return S.rd_cty_n;
    case L_RDIR_RESULTS: return S.rd_n > 0 ? 1 + S.rd_n : 0;   /* Random station, the stations */
    case L_RDIR_SEARCH:   /* typing; the stations, or a line saying how the search goes */
        return 1 + (S.rd_n > 0 ? S.rd_n : S.rd_job == RD_JOB_LIST || S.rd_state == RD_FAILED || S.rd_n == 0 ? 1 : 0);
    case L_THEMES: return S.n_themes + (S.hooks.theme_save != NULL);   /* the themes, New theme */
    case L_PODCASTS: return 1 + (S.pod_n ? S.pod_n : !S.pod_opml[0]) + (S.pod_opml[0] != '\0');   /* Find podcasts, the shows (or how to add some), Import */
    case L_POD_SHOW: return S.pod_ne > 0 ? S.pod_ne : 1;                /* (or a line saying why there are none) */
    case L_POD_SEARCH: return 1 + (S.pod_nf > 0 ? S.pod_nf : S.pod_search != -1 ? 1 : 0);
    case L_POD_CHAPTERS: return S.pod_nch;
    case L_THEME_EDIT: return the_rows();
    case L_THEME_COLOURS: return TC_N;
    case L_EQ: return 1 + S.eq_n + 1;              /* Off, the profiles, New EQ */
    case L_EQ_EDIT: return 2 + S.eqe.n + (S.eqe.n < EQ_MAX_BANDS) + 1;   /* name, preamp, bands, add, delete */
    case L_EQ_BAND: return 5;                      /* type, frequency, gain, Q, remove */
    case L_QUICK: return quick_n();
    case L_USB: case L_DISPLAY: case L_INTERFACE: case L_SOUND: case L_PLAYBACK: case L_POWER:
    case L_POD_SETTINGS: case L_LIBRARY: case L_DARK_KEYS: return setting_rows(l->kind);
    case L_PACKS: return packs_rows(NULL);
    case L_UNREAD: return S.lib_unread > 0 ? S.lib_unread : 1;
    case L_SIGNAL: {
        int n = 0;
        char a[8], b[8];
        while (S.hooks.signal_path && n < 16 && S.hooks.signal_path(n, a, sizeof a, b, sizeof b) == 0) n++;
        return n;
    }
    case L_ABOUT:
        about_look();
        return S.about_n + (S.wn_text[0] != 0) + 1 + 2 * (S.hooks.update_do != NULL) + (S.hooks.uninstall_do != NULL) + 1;   /* about_row */
    case L_UNINSTALL: uninstall_look(); return uninstall_rows();
    case L_UPDATE: update_look(); return S.upd.state == UI_UPD_AVAILABLE || S.upd.state == UI_UPD_FAILED ? 2 : 1;
    case L_BATTERY: return 3;                      /* the graph's range, since full charge, history */
    case L_BAT_SPAN: return 2 + BL_ACTS;            /* on battery, at this rate, each activity */
    case L_BAT_HISTORY: return S.bat.nspans ? S.bat.nspans + 1 : 0;   /* + the average */
    case L_CONTEXT: return S.ctx_n;
    case L_INFO: return INFO_N;
    case L_QUEUE: return S.player ? player_queue_len(S.player) : 0;
    case L_PICK_PLAYLIST: return 1 + S.pick_pls.n;   /* "New playlist" + yours */
    case L_FAV_MENU: return S.favm_rows;
    case L_NP_FAVS: return S.npf_n;
    case L_SEARCH: return 1 + S.found.n;
    case L_RENAME: return 1;
    default: return 1;
    }
}

/* (each 1 if the level was opened, 0 if every level is in use: stack_full) */
/* A level titled with a name (an album, an artist, a device) */
int push(list_kind_t kind, const char *title, int64_t parent) { return push_as(kind, title, parent, 0, 0); }
/* A level titled with the UI's own words ("Albums", "Settings"): translated */
int push_ui(list_kind_t kind, const char *title, int64_t parent) { return push_as(kind, title, parent, 1, 0); }
/* Albums, Artists or Playlists: the favourite ones alone (Home > Favourites) */
static int push_fav(list_kind_t kind, const char *title) { return push_as(kind, title, 0, 1, 1); }
static void about_look(void);
static void open_selected(void);

static void info_row(int64_t track, int i, char *main, size_t mn, char *meta, size_t tn)
{
    static const char *const LABEL[INFO_N] = {"Title", "Artist", "Album", "Track", "Format", "Length", "File"};
    snprintf(meta, tn, "%s", tr(LABEL[i]));   /* (the song's own words in main: never translated) */
    lib_track_t t;
    if (!S.lib || library_track(S.lib, track, &t)) { snprintf(main, mn, "-"); return; }
    switch (i) {
    case INFO_TITLE: snprintf(main, mn, "%s", t.title); break;
    case INFO_ARTIST: snprintf(main, mn, "%s", t.artist); break;
    case INFO_ALBUM: snprintf(main, mn, "%s", t.album); break;
    case INFO_TRACK:
        if (t.disc > 1) {
            char d[16], n[16];
            snprintf(d, sizeof d, "%d", t.disc);
            snprintf(n, sizeof n, "%d", t.track);
            tr_fill(main, mn, "Disc %s, track %s", d, n);
        }
        else snprintf(main, mn, "%d", t.track);
        break;
    case INFO_FORMAT:
        if (t.bits == 1) snprintf(main, mn, "%s %.4g MHz", t.codec, t.sample_rate / 1e6);   /* DSD */
        else if (t.bits) snprintf(main, mn, "%s %d-bit %.1f kHz", t.codec, t.bits, t.sample_rate / 1000.0);
        else snprintf(main, mn, "%s %.1f kHz", t.codec, t.sample_rate / 1000.0);
        break;
    case INFO_LENGTH: snprintf(main, mn, "%u:%02u", t.duration_ms / 60000, (t.duration_ms / 1000) % 60); break;
    case INFO_FILE: {
        const char *b = strrchr(t.path, '/'), *sfx = cue_part_suffix(t.path);   /* a CUE track: its file */
        b = b ? b + 1 : t.path;
        snprintf(main, mn, "%.*s", sfx ? (int)(sfx - b) : 255, b);
        break;
    }
    }
}

int ui_test_top(void) { return S.stack[S.depth - 1].top; }
int ui_test_pill_row(void) { return S.stack[S.depth - 1].top + S.pill_target / ROW_PITCH; }
int ui_test_ctx_row(const char *label)
{
    for (int i = 0; S.stack[S.depth - 1].kind == L_CONTEXT && i < S.ctx_n; i++)
        if (!strcmp(ctx_label(S.ctx[i]), label)) return i;
    return -1;
}

/* Favourites' counts, and the kinds that have some, in order (as it opens, and back on it) */
static void favm_load(void)
{
    static const lib_view_t v[4] = {LIB_FAVOURITES, LIB_FAV_ALBUMS, LIB_FAV_ARTISTS, LIB_FAV_PLAYLISTS};
    for (int k = 0; k < 4; k++) S.favm_n[k] = S.lib ? library_count(S.lib, v[k], 0) : 0;
    /* your stations: Radio's own list (adding a station to them is its favourite) */
    S.favm_n[FAVM_RADIO] = radio_fetch(0);
    S.radio_n = S.favm_n[FAVM_RADIO];
    radio_keys();
    S.favm_rows = 0;
    for (int k = 0; k < FAVM_N; k++)
        if (S.favm_n[k] > 0) S.favm_row[S.favm_rows++] = k;
}

/* A favourite added or taken away: every favourites list open in the stack shows it (one
 * further down, under Now Playing's Favourites or a menu, kept its items till reopened),
 * and Favourites' own menu its counts */
void favs_changed(void)
{
    for (int d = 0; d < S.depth; d++) {
        level_t *l = &S.stack[d];
        if (l->kind == L_FAV_MENU) { favm_load(); continue; }
        if (l->kind != L_FAVOURITES && !l->fav) continue;
        library_list_free(&l->items);
        level_load(l);
        if (l->sel >= l->items.n) l->sel = l->items.n ? l->items.n - 1 : 0;
        if (l->top > l->sel) l->top = l->sel;
    }
}

/* ---------- updates (Settings > About > Check for updates) ---------- */

void fmt_mb(char *out, size_t cap, uint64_t bytes) { snprintf(out, cap, "%.1f MB", bytes / 1048576.0); }

/* The running version, short: a development build's "v0.7.0-11-g177904b" as
 * "v0.7.0" (its full name would push the row's text off the screen). */
static void short_version(char *out, size_t cap, const char *v)
{
    size_t n = strcspn(v, "-");
    snprintf(out, cap, "%.*s", (int)n, v);
}

/* Why an update or the uninstall failed, translated: for want of space (how
 * much it needs), or its own message. In a row (row = 1), the number first:
 * the row cut the long form before it ("Not enough space on the card:…") */
static void failure_text(char *out, size_t cap, int need_mb, const char *message, int row)
{
    if (need_mb > 0) tr_num(out, cap, row ? "%s MB more space needed" : "Not enough space on the card: %s MB needed", need_mb);
    else snprintf(out, cap, "%s", tr(message));
}

/* ...and said whole in a toast, where a row cuts it */
void failure_toast(int need_mb, const char *message)
{
    char why[200];
    failure_text(why, sizeof why, need_mb, message, 0);
    ui_toast(why, 3000);
}

static void update_row(int i, char *main, size_t mn, char *meta, size_t tn)
{
    const ui_update_t *u = &S.upd;
    switch (u->state) {
    case UI_UPD_IDLE: snprintf(main, mn, "Check for updates"); break;
    case UI_UPD_CHECKING: snprintf(main, mn, "Checking for updates"); break;
    case UI_UPD_LATEST:
        snprintf(main, mn, "Fathom is up to date");
        short_version(meta, tn, u->current);
        break;
    case UI_UPD_AVAILABLE:
        if (i == 0) { tr_fill(main, mn, "Update to %s", u->latest, NULL); fmt_mb(meta, tn, (uint64_t)u->size); }
        else { snprintf(main, mn, "This version"); short_version(meta, tn, u->current); }
        break;
    case UI_UPD_FAILED:
        if (i == 0) failure_text(main, mn, u->need_mb, u->message, 1);
        else snprintf(main, mn, "Try again");
        break;
    default: tr_fill(main, mn, "Updating to %s", u->latest, NULL); break;   /* (under the progress screen) */
    }
}

/* Why Uninstall can't go on, translated: the text, or the space it needs */

/* The packs the library has names for that aren't there: their places among
 * S.packs into at[] (UI_MAX_PACKS); how many. (packs_offered: the same, less
 * those put off: what Home offers.) */
int packs_needed(int *at)
{
    int n = 0;
    for (int i = 0; i < S.npacks; i++)
        if (S.packs[i].songs > 0 && S.packs[i].state != UI_PACK_THERE) {
            if (at) at[n] = i;
            n++;
        }
    return n;
}

/* ...and the one of them being fetched now (its place among S.packs; the last, were there two), -1 if none */
int packs_getting(void)
{
    int at[UI_MAX_PACKS], k = packs_needed(at), getting = -1;
    for (int j = 0; j < k; j++)
        if (S.packs[at[j]].state == UI_PACK_GETTING) getting = at[j];
    return getting;
}

int packs_rows(pack_row_t *r)
{
    pack_row_t own[PACK_ROWS];
    if (!g_packs_fresh) packs_look();
    return packs_rows_now(r ? r : own);
}

/* ...from the packs as last looked at (not asking the device again) */
int packs_rows_now(pack_row_t *r)
{
    int n = 0;
    if (packs_needed(NULL)) r[n++] = (pack_row_t){PR_NEEDED, -1};
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < S.npacks; i++)
            if ((S.packs[i].songs > 0) == (pass == 0)) r[n++] = (pack_row_t){PR_PACK, i};
    if (packs_first() >= 0) r[n++] = (pack_row_t){PR_SHARED, -1};
    if (packs_offered_now(NULL)) r[n++] = (pack_row_t){PR_HIDE, -1};
    return n;
}

/* How far a pack being fetched is: its percentage once its first bytes are
 * here, "Connecting..." until then (the name looked up, the server reached, a
 * try that failed tried again: seconds, and "0%" all that time read as a
 * download that had stalled) */
static void pack_progress_text(const ui_pack_t *p, char *meta, size_t tn)
{
    if (p->percent < 0) snprintf(meta, tn, "%s", tr("Connecting\xE2\x80\xA6"));
    else snprintf(meta, tn, "%d%%", p->percent);
}

/* A row of the page. A pack's: its name; beside it the download's size, how
 * far it is, or that it is there. */
static void packs_row_text(int i, char *main, size_t mn, char *meta, size_t tn)
{
    pack_row_t r[PACK_ROWS];
    int n = packs_rows_now(r);                 /* (as list_count has just looked: the device isn't asked again for each row) */
    if (i < 0 || i >= n) return;
    switch (r[i].kind) {
    case PR_NEEDED: {
        /* what the library needs: how far the pack being fetched is, or how much there is to fetch */
        int at[UI_MAX_PACKS], k = packs_needed(at), getting = packs_getting();
        uint64_t bytes = 0;
        for (int j = 0; j < k; j++)
            if (S.packs[at[j]].bytes > 0) bytes += (uint64_t)S.packs[at[j]].bytes;
        snprintf(main, mn, "%s", tr("Needed by your library"));
        if (getting >= 0) pack_progress_text(&S.packs[getting], meta, tn);
        else fmt_mb(meta, tn, bytes);
        break;
    }
    case PR_SHARED: {
        const ui_pack_t *f = &S.packs[packs_first()];
        snprintf(main, mn, "%s", tr("Chinese characters as"));
        snprintf(meta, tn, "%s", tr(f->brief[0] ? f->brief : f->name));
        break;
    }
    case PR_HIDE: snprintf(main, mn, "%s", tr("Hide from Home")); break;
    default: {
        const ui_pack_t *p = &S.packs[r[i].pack];
        snprintf(main, mn, "%s", tr(p->name));
        switch (p->state) {
        case UI_PACK_GETTING: pack_progress_text(p, meta, tn); break;
        case UI_PACK_THERE: snprintf(meta, tn, "%s", tr("Installed")); break;
        case UI_PACK_FAILED: snprintf(meta, tn, "%s", tr("<Play> tries again")); break;
        default: fmt_mb(meta, tn, (uint64_t)(p->bytes > 0 ? p->bytes : 0)); break;
        }
        break;
    }
    }
}

static void uninstall_row_text(int i, char *main, size_t mn, char *meta, size_t tn)
{
    const ui_uninstall_t *u = &S.uni;
    switch (uninstall_row(i)) {
    case UR_LOOK: snprintf(main, mn, "%s", u->state == UI_UNI_IDLE ? "Look for HiBy's update file" : "Look again"); break;
    case UR_VERSION:
        snprintf(main, mn, "HiBy's update");
        int y, m, d;                               /* its date as About's are written: "11 Nov 2025" (was 2025-11-11) */
        if (sscanf(u->ver, "%4d-%2d-%2d", &y, &m, &d) == 3 && m >= 1 && m <= 12) snprintf(meta, tn, "%d %s %d", d, ui_month(m), y);
        else snprintf(meta, tn, "%s", u->ver);
        break;
    case UR_GO: snprintf(main, mn, "Uninstall Fathom"); break;
    default:
        if (u->state == UI_UNI_FAILED) { failure_text(main, mn, u->need_mb, u->message, 1); break; }
        snprintf(main, mn, "%s", u->state == UI_UNI_CHECKING ? "Checking the update file"
                                 : u->state == UI_UNI_APPLYING ? "Getting the update ready"
                                 : "Ready to uninstall");
        if (u->total && u->state != UI_UNI_PENDING)
            snprintf(meta, tn, "%d%%", (int)(u->done * 100 / u->total));
        break;
    }
}

/* A graph over the top of the list, if the page has one: the list moves down below it */
static void graphs_place(list_kind_t k)
{
    int on = battery_place(k);
    on |= eq_place(k);
    on |= the_place(k);
    S.list_y0 = (on ? BAT_GRAPH_H : 0) + S.geo.top;    /* (below the graph, and the room the list's layout leaves at its top) */
    rows_win_place(k);
    rows_box_place();
}

/* How many rows show below a graph, or without one */
static int rows_shown(list_kind_t k)
{
    if (!((k == L_BATTERY && S.hooks.battery_report) || k == L_EQ_EDIT || k == L_EQ_BAND || is_theme_page(k))) return ROWS;
    /* below the graph: those that fit (the last one's gap may be past the screen's foot: three of Fathom's own) */
    int rows = (AREA_H - BAT_GRAPH_H - S.geo.top - S.geo.bottom + ROW_PITCH - ROW_H) / ROW_PITCH;
    return rows < 1 ? 1 : rows;
}

void battery_load(void)
{
    if (!S.bat_days) S.bat_days = 1;
    memset(&S.bat, 0, sizeof S.bat);
    if (S.hooks.battery_report) S.hooks.battery_report(&S.bat, S.bat_days);
    S.bat_at = lv_tick_get();
    battery_labels();
    if (S.bat_graph) lv_obj_invalidate(S.bat_graph);
}

/* Where the last row list_item wrote ends its title, when the artist follows it in main
 * ("Title · Artist"); 0 when none does: a row may draw that artist apart, as Search's */
size_t g_row_title_len;

void list_item(const level_t *l, int i, char *main, size_t mn, char *meta, size_t tn, int *playing)
{
    *playing = 0;
    g_row_title_len = 0;
    main[0] = meta[0] = '\0';
    if (library_backed(l->kind)) {
        int64_t id = l->items.ids[i];
        if (l->kind == L_PLAYLISTS && id < 0) {          /* a smart playlist: its name, how many songs */
            snprintf(main, mn, "%s", tr(library_smart_name((int)-id)));
            snprintf(meta, tn, "%d", S.smart_n[-id < LIB_SMART_N ? -id : 0]);
            return;
        }
        if (S.lib) library_row_split(S.lib, lview(l), id, main, mn, meta, tn, &g_row_title_len);
        if (covers_in(l->kind) && is_album_list(l->kind) &&
            !(album_artists_on() && library_row_shows_artist(lview(l))))
            meta[0] = '\0';   /* (an album's cover takes the year's place; a song keeps its length) */
        if (S.moving && l->kind == L_PLAYLIST_TRACKS && i == l->sel) snprintf(meta, tn, "%s", tr("Moving"));
        if (S.now.active) {
            if (is_track_list(l->kind) || l->kind == L_FOLDER) *playing = id == S.now.track.id;
            else if (is_album_list(l->kind)) *playing = id == S.now.track.album_id;
        }
        return;
    }
    switch (l->kind) {
    case L_HOME:
        if (S.home[i] == H_UPDATE) {
            const char *tag = update_offered();
            snprintf(main, mn, "Update available");
            snprintf(meta, tn, "%s", tag ? tag : "");
            break;
        }
        if (S.home[i] == H_PACKS) { snprintf(main, mn, "%s", tr("Get language packs")); break; }
        snprintf(main, mn, "%s", HOME[S.home[i]]);
        if (S.home[i] == H_NOWPLAYING) *playing = S.now.playing;
        break;
    case L_UPD_ASK:
        if (i == 0) {
            const char *tag = update_offered();
            snprintf(main, mn, "Install new version");
            snprintf(meta, tn, "%s", tag ? tag : "");
        } else {
            snprintf(main, mn, "Skip this version");
        }
        break;
    case L_USB_ASK:
        snprintf(main, mn, "%s", i == 0 ? "Use as a USB drive" : i == 1 ? "Use as a USB DAC" : "Keep playing");
        break;
    case L_WIFI_ASK:
        snprintf(main, mn, "%s", i == 0 ? "Turn on Wi-Fi" : "Not now");
        break;
    case L_HOME_EDIT: {
        int h = S.home_order[i];
        /* (Shuffle all albums by a shorter name here, as in Menu: Side B's rows cut
         * the whole one; Home's tile keeps it. Translated with the list, ui_text_list) */
        snprintf(main, mn, "%s", h == H_SHUFFLE_ALBUMS ? "Shuffle albums" : HOME[h]);
        snprintf(meta, tn, "%s", S.moving && i == l->sel ? "Moving" : h == H_SETTINGS ? "Always"
                                 : S.home_hidden[h] ? "Hidden" : "Shown");
        break;
    }
    case L_SETTINGS: snprintf(main, mn, "%s", SETTINGS[i]); break;
    case L_BLUETOOTH:
        if (!S.hooks.bt_state) { snprintf(main, mn, "%s", tr("Not available")); break; }
        if (i == 0) {
            snprintf(main, mn, "%s", tr("Bluetooth"));
            snprintf(meta, tn, "%s", tr(S.bt_busy[0] && strcmp(S.bt_busy, "Searching") ? S.bt_busy : S.bt_on ? "On" : "Off"));
        } else if (i == 1) {
            snprintf(main, mn, "%s", tr("Find headphones"));
            if (!strcmp(S.bt_busy, "Searching")) snprintf(meta, tn, "%s", tr("Searching"));
        } else if (i == 2) {                       /* sound quality or reach: the codec's bitrate */
            snprintf(main, mn, "%s", tr("Audio"));
            snprintf(meta, tn, "%s", tr(settings_get_int("bluetooth.range", UI_BT_RANGE_DEFAULT) ? "Longer range" : "Best sound"));
        } else if (i == 3) {                       /* AirPods: a bud out of an ear pauses, or not */
            snprintf(main, mn, "%s", tr("Ear detection"));
            snprintf(meta, tn, "%s", tr(settings_get_int("bluetooth.ear_pause", 1) ? "On" : "Off"));
        } else if (i - BT_DEV_ROW < S.bt_n) {
            const ui_bt_dev_t *d = &S.bt[i - BT_DEV_ROW];
            snprintf(main, mn, "%s", d->name[0] ? d->name : d->addr);
            if (d->connected && d->battery[0]) snprintf(meta, tn, "%s", d->battery);   /* (AirPods: "L:90% R:90%") */
            else snprintf(meta, tn, "%s", tr(d->connected ? "Connected" : d->paired ? "Paired" : "Pair"));
            *playing = d->connected;
        }
        break;
    case L_WIFI:
        if (!S.hooks.wifi_state) { snprintf(main, mn, "%s", tr("Not available")); break; }
        int net, row = wifi_row(i, &net);
        if (row == WR_TOGGLE) {
            snprintf(main, mn, "%s", tr("Wi-Fi"));
            snprintf(meta, tn, "%s", tr(S.wifi_busy[0] && strcmp(S.wifi_busy, "Searching") ? S.wifi_busy : S.wifi_on ? "On" : "Off"));
        } else if (row == WR_LINK) {
            const ui_wifi_status_t *st = &S.wifi_st;
            if (st->state == UI_WIFI_CONNECTED) {
                snprintf(main, mn, "%s", st->ssid);
                snprintf(meta, tn, "%s", st->ip);
                *playing = 1;
            } else {
                snprintf(main, mn, "%s", tr(st->state == UI_WIFI_CONNECTING ? "Connecting" : "Not connected"));
                if (st->state == UI_WIFI_CONNECTING) snprintf(meta, tn, "%.*s", (int)tn - 1, st->ssid);
            }
        } else if (row == WR_SEARCH) {
            snprintf(main, mn, "%s", tr("Search again"));
            if (!strcmp(S.wifi_busy, "Searching")) snprintf(meta, tn, "%s", tr("Searching"));
        } else if (net < S.wifi_n) {
            const ui_wifi_net_t *w = &S.wifi[net];
            snprintf(main, mn, "%s", w->ssid);
            const char *sig = w->dbm >= -55 ? "Strong" : w->dbm >= -67 ? "Good" : w->dbm >= -78 ? "Fair" : "Weak";
            if (w->connected) snprintf(meta, tn, "%s", tr("Connected"));
            else if (w->saved) snprintf(meta, tn, "%s", tr("Saved"));
            else if (w->secured == UI_WIFI_WPA3_ONLY) snprintf(meta, tn, "%s", tr("WPA3 only"));
            else if (w->secured) snprintf(meta, tn, "%s", tr(sig));
            else tr_fill(meta, tn, "%s, open", tr(sig), NULL);
            *playing = w->connected;
        }
        break;
    case L_WIFI_PASS: { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); break; }
    case L_SHARE: {
        const ui_share_t *st = &S.share;
        if (!S.hooks.share_state) { snprintf(main, mn, "Not available"); break; }
        if (i == 0) {
            snprintf(main, mn, "Network drive");
            snprintf(meta, tn, "%s", S.share_on && st->state == UI_SHARE_STARTING ? "Starting" : S.share_on ? "On" : "Off");
        } else if (st->state != UI_SHARE_ON) {
            snprintf(main, mn, "%s", st->state == UI_SHARE_FAILED ? "Couldn't start it" : "Waiting for Wi-Fi");
        } else if (i == 1) {
            snprintf(main, mn, "Address");
            snprintf(meta, tn, "%s", st->host);
        } else if (i == 2) {
            snprintf(main, mn, "IP address");
            snprintf(meta, tn, "%s", st->ip);
        } else if (i == 3) {
            snprintf(main, mn, "User");
            snprintf(meta, tn, "%s", st->user);
        } else if (i == 4) {
            snprintf(main, mn, "Password");
            snprintf(meta, tn, "%s", st->password);
        } else if (i == 5) {
            snprintf(main, mn, "Certificate");
            snprintf(meta, tn, "%s", st->cert);
        } else {
            snprintf(main, mn, "New password");
        }
        break;
    }
    case L_SSH: {
        const ui_ssh_t *st = &S.ssh;
        if (!S.hooks.ssh_state) { snprintf(main, mn, "Not available"); break; }
        if (i == 0) {
            snprintf(main, mn, "SSH");
            snprintf(meta, tn, "%s", S.ssh_on && st->state == UI_SSH_STARTING ? "Starting" : S.ssh_on ? "On" : "Off");
        } else if (st->state != UI_SSH_ON) {
            snprintf(main, mn, "%s", st->state == UI_SSH_FAILED ? "Couldn't start it" : "Starting");
        } else if (i == 1) {
            snprintf(main, mn, "Over USB");
            snprintf(meta, tn, "%s", st->usb_ip[0] ? st->usb_ip : "Not connected");
        } else if (i == 2) {
            snprintf(main, mn, "Over Wi-Fi");
            snprintf(meta, tn, "%s", st->wifi_ip[0] ? st->wifi_ip : "Not connected");
        } else if (i == 3) {
            snprintf(main, mn, "User");
            snprintf(meta, tn, "root");
        } else if (i == 4) {
            snprintf(main, mn, "Password");
            snprintf(meta, tn, "%s", st->password);
        } else {
            snprintf(main, mn, "New password");
        }
        break;
    }
    case L_HISTORY: snprintf(main, mn, "%s", HISTORY[i]); break;
    case L_RADIO:
        if (i == 0) { snprintf(main, mn, "%s", tr("Find stations")); break; }
        snprintf(main, mn, "%s", S.radio[i - 1].name);
        if (rd_on_air(&S.radio[i - 1])) {
            *playing = 1;
            snprintf(meta, tn, "%s", tr(S.now.connecting ? "Connecting" : "Playing"));
        }
        break;
    case L_RDIR:
        if (i == RD_MENU_RANDOM) {
            rd_random_row(main, mn);
            if (S.rd_job == RD_JOB_RANDOM && S.rd_job_depth == S.depth) snprintf(meta, tn, "Searching");
        } else {
            snprintf(main, mn, "%s", RD_MENU[i]);
        }
        break;
    case L_RDIR_GENRES: snprintf(main, mn, "%s", RDIR_GENRES[i]); break;
    case L_RDIR_COUNTRIES:
        if (i < S.rd_cty_n) {
            snprintf(main, mn, "%s", S.rd_cty[i].name);
            snprintf(meta, tn, "%d", S.rd_cty[i].count);
        }
        break;
    case L_RDIR_RESULTS:
    case L_RDIR_SEARCH: {
        int r = i - 1;
        if (l->kind == L_RDIR_SEARCH && i == 0) { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); break; }
        if (l->kind == L_RDIR_RESULTS && i == 0) {
            rd_random_row(main, mn);
            if (S.rd_job == RD_JOB_RANDOM && S.rd_job_depth == S.depth) snprintf(meta, tn, "%s", tr("Searching"));
            break;
        }
        if (r < 0 || r >= S.rd_n) {   /* Search: how it goes */
            snprintf(main, mn, "%s", tr(S.rd_job == RD_JOB_LIST ? "Searching\xE2\x80\xA6"
                                        : S.rd_state == RD_FAILED ? S.rd_msg : "No stations found"));
            break;
        }
        snprintf(main, mn, "%s", S.rd_st[r].name);
        snprintf(meta, tn, "%s", S.rd_meta[r].detail);
        *playing = rd_on_air(&S.rd_st[r]);
        break;
    }
    case SETTING_PAGES:
        setting_row(setting_at(l, i), S.editing && i == l->sel, main, mn, meta, tn);
        break;
    case L_SIGNAL: if (S.hooks.signal_path) S.hooks.signal_path(i, main, mn, meta, tn); break;
    case L_UNREAD: unread_row(i, main, mn); break;
    case L_ABOUT:
        switch (about_row(i)) {
        case AB_RESET: snprintf(main, mn, "Reset all settings"); break;
        case AB_WHATSNEW:
            snprintf(main, mn, "%s", tr("What's new"));
            snprintf(meta, tn, "%s", S.wn_ver);
            break;
        case AB_TIPS: snprintf(main, mn, "%s", tr("Tips")); break;
        case AB_UNINSTALL: snprintf(main, mn, "Uninstall Fathom"); break;
        case AB_AUTO:
            snprintf(main, mn, "Check automatically");
            snprintf(meta, tn, "%s", on_off(settings_get_int("update.auto", UI_UPDATE_AUTO_DEFAULT)));
            break;
        case AB_CHECK: {
            const char *found = settings_get("update.found", "");   /* (the device's: newer than this one) */
            snprintf(main, mn, "%s", found[0] ? "Update available" : "Check for updates");
            snprintf(meta, tn, "%s", found);
            break;
        }
        default:
            snprintf(main, mn, "%s", S.about_lbl[i]);
            snprintf(meta, tn, "%s", S.about_val[i]);
            break;
        }
        break;
    case L_UPDATE: update_row(i, main, mn, meta, tn); break;
    case L_UNINSTALL: uninstall_row_text(i, main, mn, meta, tn); break;
    case L_PACKS: packs_row_text(i, main, mn, meta, tn); break;
    case L_BATTERY: case L_BAT_SPAN: case L_BAT_HISTORY: battery_row(l->kind, i, main, mn, meta, tn); break;
    case L_CONTEXT:
        snprintf(main, mn, "%s", ctx_label(S.ctx[i]));
        if (S.ctx[i] == CTX_POD_SPEED && S.player) pod_speed_text(player_speed(S.player), meta, tn);
        break;
    case L_INFO: info_row(l->parent, i, main, mn, meta, tn); break;
    case L_SEARCH:
    case L_RENAME:
        if (i == 0) { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); }
        else search_row(i - 1, main, mn, meta, tn);
        break;
    case L_FAV_MENU: {
        int k = S.favm_row[i];
        snprintf(main, mn, "%s", tr(FAVM_NAME[k]));
        snprintf(meta, tn, "%d", S.favm_n[k]);
        break;
    }
    case L_NP_FAVS: {
        int k = S.npf_kind[i];
        int64_t id = S.npf_id[i];
        int on = !S.lib ? 0 : k == NPF_SONG ? library_favourite(S.lib, id) > 0
               : library_fav(S.lib, k == NPF_ALBUM ? LIB_FAV_ALBUM : LIB_FAV_ARTIST, id);
        snprintf(main, mn, "%s", tr(NPF_NAME[k]));
        if (on) snprintf(meta, tn, "%s", tr("Favourite"));
        break;
    }
    case L_PICK_PLAYLIST:
        if (i == 0) snprintf(main, mn, "%s", tr("New playlist"));
        else if (S.lib) library_row(S.lib, LIB_PLAYLISTS, S.pick_pls.ids[i - 1], main, mn, meta, tn);
        break;
    case L_QUEUE: {
        int64_t id = S.player ? player_queue_at(S.player, i) : -1;
        if (S.lib && id >= 0) library_row_split(S.lib, LIB_PLAYLIST_TRACKS, id, main, mn, meta, tn, &g_row_title_len);
        if (S.moving && i == l->sel) snprintf(meta, tn, "%s", tr("Moving"));
        break;
    }
    case L_EQ:
        if (i == 0) {
            snprintf(main, mn, "%s", tr("Off"));
            snprintf(meta, tn, "%s", tr("Bit-perfect"));
            *playing = !S.eq_name[0];
        } else if (i - 1 < S.eq_n) {
            snprintf(main, mn, "%s", S.eq_names[i - 1]);
            *playing = !strcmp(S.eq_names[i - 1], S.eq_name);
        } else {
            snprintf(main, mn, "%s", tr("New EQ"));
        }
        break;
    case L_EQ_EDIT: eqe_row(i, main, mn, meta, tn); break;
    case L_EQ_BAND: eqe_band_row((int)l->parent, i, main, mn, meta, tn); break;
    case L_PODCASTS: pod_shows_row(i, main, mn, meta, tn, playing); break;
    case L_POD_SHOW: pod_episode_row(i, main, mn, meta, tn, playing); break;
    case L_POD_CHAPTERS:
        if (i < S.pod_nch) {
            if (S.pod_ch[i].title[0]) snprintf(main, mn, "%s", S.pod_ch[i].title);
            else tr_num(main, mn, "Chapter %s", i + 1);
            fmt_time(meta, tn, (int)(S.pod_ch[i].start_ms / 1000), 0);
            *playing = i == pod_chapter_at(S.now.pos_ms);
        }
        break;
    case L_POD_SEARCH:
        if (i == 0) { char wheel[3][WHEEL_CAP]; entry_row(l->kind, main, mn, wheel); }
        else pod_found_row(i - 1, main, mn, meta, tn, playing);
        break;
    case L_THEME_EDIT: the_row(i, main, mn, meta, tn); break;
    case L_THEME_COLOURS: the_colour_row(i, main, mn, meta, tn); break;
    case L_THEMES:
        if (i >= S.n_themes) { snprintf(main, mn, "%s", tr("New basic theme")); break; }   /* (the editor: colours, shapes, font; layouts are written by hand) */
        snprintf(main, mn, "%s", S.themes[i].name);
        if (S.themes[i].status == THEME_ERROR) snprintf(meta, tn, "%s", tr("can't load"));
        else if (S.themes[i].status == THEME_WARN) snprintf(meta, tn, "%s", tr("Has warnings"));
        else if (i == 0) snprintf(meta, tn, "%s", tr("Default"));
        *playing = i == S.cur_theme;
        break;
    default: snprintf(main, mn, "%s", tr("-")); break;
    }
}

/* ---------- styling ---------- */

/* A one-line label in a box of height h, its capitals centred: fonts' line
 * heights differ a lot (Ark Pixel's has room above and below the letters), so
 * the box follows the letters, not the line, and fits between the lines
 * around it whatever the font. */
#define NP_ALBUM_Y 98      /* Find cover: the line under the artist, where Now Playing has the album */
/* Where a font's capitals start below the top of its line, and how tall they are. */
const char *ui_test_empty(void)   /* (the open list's message when it has no rows; NULL: none shows) */
{
    return S.empty && !lv_obj_has_flag(S.empty, LV_OBJ_FLAG_HIDDEN) ? lv_label_get_text(S.empty) : NULL;
}

int ui_test_row(const char *text)
{
    const level_t *l = &S.stack[S.depth - 1];
    for (int i = 0, n = list_count(l); i < n; i++) {
        char main[256] = "", meta[128] = "";
        int playing = 0;
        list_item(l, i, main, sizeof main, meta, sizeof meta, &playing);
        if (!strcmp(main, text)) return i;
    }
    return -1;
}

const char *ui_test_row_meta(int i)
{
    static char meta[128];
    const level_t *l = &S.stack[S.depth - 1];
    char main[256] = "";
    int playing = 0;
    meta[0] = '\0';
    if (i >= 0 && i < list_count(l)) list_item(l, i, main, sizeof main, meta, sizeof meta, &playing);
    return meta;
}

void cap_metrics(const lv_font_t *f, int *cap_top, int *cap_h)
{
    lv_font_glyph_dsc_t g;
    int lh = lv_font_get_line_height(f);
    *cap_h = lh * 2 / 3;
    *cap_top = (lh - *cap_h) / 2;
    if (lv_font_get_glyph_dsc(f, &g, 'F', 0) && g.box_h > 0) {
        *cap_h = g.box_h;
        *cap_top = lh - f->base_line - (g.ofs_y + g.box_h);
    }
}

/* The lists' layout (ui/layout.h): how many rows a screen has, and what a
 * row's own parts and the selection look like. The theme's own, if its folder
 * has a list.layout that can be used (and a home.layout, for Home's rows
 * alone; albums.layout ... for a kind of list's: g_kind_layout, made only for
 * a theme that has them); else Fathom's. g_look: the one the rows are made for now. */
layout_t g_list_layout, g_home_layout;
static layout_t *g_kind_layout[LAYOUT_N];   /* [LAYOUT_ALBUMS ...]: NULL, list.layout's */
int g_home_own;
const layout_t *g_look = &g_list_layout;
const lv_font_t *g_row_font, *g_row_vfont;   /* a row's name, and what is at its right */
const lv_font_t *g_row_bfont;                  /* ...a selected row's name ([selection] bold, size; NULL: as the others) */
#define LOOK_RGB(what) layout_rgb(g_look->list.what, T())

/* A screen's layout in the theme in use: its folder's, if it has one that can
 * be used. The folder is checked once for the theme's screens (each was
 * checked whole, every file and picture, for each screen made: five times a
 * theme applied, the contrasts worked out each time in soft floating point). */
static const layout_report_t *theme_report(void)
{
    static layout_report_t rep;
    static const theme_t *rep_theme;
    static int rep_gen = -1;
    static char rep_dir[300];
    const char *dir = theme_folder(T());
    if (!dir) return NULL;
    if (rep_theme != T() || rep_gen != S.theme_gen || strcmp(rep_dir, dir)) {
        layout_check_theme(dir, T(), &rep, NULL, 0);
        rep_theme = T();
        rep_gen = S.theme_gen;
        snprintf(rep_dir, sizeof rep_dir, "%s", dir);
    }
    return &rep;
}

static int theme_layout(layout_screen_t screen, layout_t *l)
{
    const layout_report_t *rep = theme_report();
    return rep ? layout_load_checked(theme_folder(T()), screen, rep, l) : -1;
}

/* The header's place and size, in the theme in use: its header.layout's ([screen] height, place,
 * show), if it has one that is used; else the standard 28 px at the top. Every screen's area is
 * what it leaves (AREA_Y, AREA_H): Fathom's own layouts are read for it too (layout_use_header),
 * and the parts that are always there placed in it. Before the layouts are read (apply_theme). */
static void geo_set(void)
{
    const layout_report_t *rep = theme_report();
    layout_header_t h = rep ? rep->header : LAYOUT_HEADER_STD;
    layout_use_header(h);
    S.hdr_none = h.off;
    S.hdr_h = h.h;
    S.hdr_y = h.bottom ? UI_H - h.h : 0;
    S.area_y = layout_area_y();
    S.area_h = layout_area_h();
    if (!S.header) return;                     /* (the parts below: made at ui_init, placed here again) */
    lv_obj_set_pos(S.header, 0, HDR_Y);
    lv_obj_set_size(S.header, UI_W, HDR_H);
    lv_obj_set_pos(S.list, 0, AREA_Y);
    lv_obj_set_size(S.list, UI_W, AREA_H);
    lv_obj_set_height(S.rows_win, AREA_H);
    lv_obj_set_height(S.flow, AREA_H);
    lv_obj_set_y(S.flow_track, AREA_H - 8);
    lv_obj_set_pos(S.cf, 0, AREA_Y);
    lv_obj_set_size(S.cf, UI_W, AREA_H);
    lv_obj_set_y(S.cf_hint, AREA_H - 30);
}

/* The theme's own layout of this screen, else Fathom's: 1 if it is the theme's. (Fathom's own
 * parse: the tests hold them readable, so a mistake there is said, not passed over.) */
static int screen_layout(layout_screen_t screen, layout_t *l, const char *whose)
{
    char err[512];
    if (theme_layout(screen, l) == 0) return 1;
    if (layout_parse(layout_builtin(screen), screen, l, err, sizeof err)) fprintf(stderr, "%s own layout: %s", whose, err);
    return 0;
}

static void lists_load(void)
{
    screen_layout(LAYOUT_LIST, &g_list_layout, "the lists'");
    g_home_own = theme_layout(LAYOUT_HOME, &g_home_layout) == 0;
    for (int s = LAYOUT_ALBUMS; s < LAYOUT_N; s++) {
        layout_t *l = g_kind_layout[s] ? g_kind_layout[s] : calloc(1, sizeof *l);   /* (zeroed: layout_parse) */
        if (l && theme_layout((layout_screen_t)s, l) == 0) { g_kind_layout[s] = l; continue; }
        if (g_look == l) g_look = &g_list_layout;       /* (made again for the shown list's at once: look_set) */
        if (l) layout_release(l);
        free(l);
        g_kind_layout[s] = NULL;
    }
}

/* Which of a theme's list layouts a kind of list takes (list.layout's, unless the theme has that one):
 * albums.layout every list of albums; songs.layout every list of songs, the queue, a show's episodes and
 * its chapters; artists.layout the lists of names that open more (artists, genres, composers, years,
 * folders, playlists); stations.layout Radio and Podcasts and what their searches find; settings.layout
 * Settings and its pages, the menus, the questions, a song's Info, Search and the typing rows. The rest
 * (History's choices, Find stations' menus, Find cover) list.layout. */
static layout_screen_t kind_screen(list_kind_t k)
{
    if (is_album_list(k)) return LAYOUT_ALBUMS;
    if (is_track_list(k) || k == L_QUEUE || k == L_POD_SHOW || k == L_POD_CHAPTERS) return LAYOUT_SONGS;
    switch (k) {
    case L_ARTISTS: case L_ALBUM_ARTISTS: case L_GENRES: case L_COMPOSERS: case L_YEARS: case L_FOLDER: case L_PLAYLISTS:
        return LAYOUT_ARTISTS;
    case L_RADIO: case L_PODCASTS: case L_RDIR_RESULTS: case L_POD_SEARCH:
        return LAYOUT_STATIONS;
    case L_HOME_EDIT: case L_SETTINGS: case L_INTERFACE: case L_THEMES: case L_QUICK: case L_DISPLAY: case L_SOUND: case L_EQ:
    case L_EQ_EDIT: case L_EQ_BAND: case L_THEME_EDIT: case L_THEME_COLOURS: case L_BLUETOOTH: case L_WIFI: case L_WIFI_PASS:
    case L_SHARE: case L_SSH: case L_USB: case L_PLAYBACK: case L_POD_SETTINGS: case L_POWER: case L_LIBRARY: case L_ABOUT:
    case L_SIGNAL: case L_CONTEXT: case L_INFO: case L_PICK_PLAYLIST: case L_SEARCH: case L_RENAME: case L_USB_ASK:
    case L_WIFI_ASK: case L_UPDATE: case L_BATTERY: case L_BAT_SPAN: case L_BAT_HISTORY: case L_UNINSTALL: case L_PACKS:
    case L_UPD_ASK: case L_UNREAD: case L_DARK_KEYS:
        return LAYOUT_SETTINGS;
    default:
        return LAYOUT_LIST;
    }
}

/* (a tiled Home has no rows: the lists' stay made while it shows; the albums' grid neither) */
const layout_t *look_of(list_kind_t k)
{
    if (k == L_HOME) return g_home_own && !g_home_layout.list.tiles ? &g_home_layout : &g_list_layout;
    layout_screen_t s = kind_screen(k);
    return s >= LAYOUT_ALBUMS && g_kind_layout[s] && !g_kind_layout[s]->list.tiles ? g_kind_layout[s] : &g_list_layout;
}

/* The theme's albums.layout, if it lays the albums out as a grid ([list] tiles = 2, 3 or 4; ui_grid.c) */
const layout_t *grid_layout(void)
{
    const layout_t *l = g_kind_layout[LAYOUT_ALBUMS];
    return l && l->list.tiles ? l : NULL;
}

/* The list's measures from its layout: the rows are then made for them (rows_build) */
/* The pictures in a list's rows (albums' covers, shows', stations'): 34 px,
 * the size the library keeps them at, or the layout's own ([list] cover, 20
 * to 72); in lower rows, shrunk to fit them with a pixel above and below,
 * down to 20 px; none in rows lower still (layout_cover_px). */
int cov_px(void)
{
    return g_look->list.no_covers ? 0 : layout_cover_px(g_look->list.cover, ROW_H);   /* ([list] cover = no: none) */
}

/* Their corners: the layout's own ([list] cover_radius: px, 0 square, a disc at half the
 * picture or more), or -1: the theme's (rounded with round corners, square with square) */
int cov_radius(void)
{
    return g_look->list.cover_radius ? g_look->list.cover_radius - 1 : -1;
}

void look_set(const layout_t *l)
{
    int w, h;
    layout_cell(l, &w, &h);
    g_look = l;
    S.geo.rows = l->list.rows;
    S.geo.pitch = h;
    S.geo.row_h = h - l->list.gap;
    S.geo.margin = l->list.margin_l;
    S.geo.margin_r = l->list.margin_r;
    S.list_y0 += l->list.top - S.geo.top;       /* (the rows start below it; a graph's room, if there is one, kept) */
    S.geo.top = l->list.top;
    S.geo.bottom = l->list.bottom;              /* (the footer's room, under the rows) */
    if (S.cov_size != cov_px()) {
        /* the rows' pictures at another size: given back, made again for the new rows (their
         * memory is for the rows as they were: shaped here for as many rows as there are now,
         * a Home of 6 rows after lists of 4 wrote past it) */
        covers_free();
        S.cov_size = cov_px();
    }
    else if (S.cov_radius != cov_radius()) covers_shape();   /* (as large, with other corners: a list after another's) */
}

/* The typing row's letters: the wheel's own large (the title's size), those
 * beside it small; in rows too low for those, the row's own sizes */
const lv_font_t *wheel_font(int big)
{
    const lv_font_t *f = big ? S.f->title : S.f->meta;
    /* (in rows as high as Fathom's own they are what they always were: a pixel font's line is higher than its letters) */
    return ROW_H >= 38 || lv_font_get_line_height(f) <= ROW_H ? f : big ? ROW_FONT : ROW_VFONT;
}

/* The bar that shows where the selection is in a long list (a list's or a tiled
 * Home's), as its layout's [scrollbar] says */
void posbar_style(lv_obj_t *o, const layout_t *l)
{
    fill(o, layout_rgb(l->list.sb_color, T()));
    lv_obj_set_style_bg_opa(o, (lv_opa_t)(l->list.sb_opacity * 255 / 100), 0);
    lv_obj_set_style_radius(o, lay_radius(l->list.sb_radius), 0);
    if (l->list.sb_across) {                    /* (across: its top and thickness fixed, its left and length placed) */
        lv_obj_set_y(o, l->list.sb_y);
        lv_obj_set_height(o, l->list.sb_w);
        return;
    }
    lv_obj_set_x(o, pane_posbar_x(l));          /* (left of Home's pane, when it is at the right) */
    lv_obj_set_width(o, l->list.sb_w);
}

/* ...and where it is: as long as the part that shows (shown of all, rows of a list
 * or of tiles), as far down as the selection's (at, of all), in the room down to
 * the list's foot (bottom: a footer's room); across, along its track, as long as
 * its thumb or the part that shows. Moved only when it changes: an idle list isn't
 * redrawn. */
void posbar_place(lv_obj_t *o, const layout_t *l, int shown, int all, int at, int bottom)
{
    if (l->list.sb_across) {
        int len = l->list.sb_len, w = l->list.sb_thumb ? l->list.sb_thumb : len * shown / all;
        if (w < POSBAR_MIN && w < len) w = len < POSBAR_MIN ? len : POSBAR_MIN;
        int x = l->list.sb_x + (int)((int64_t)(len - w) * at / (all - 1));
        if (x != lv_obj_get_style_x(o, 0)) lv_obj_set_x(o, x);
        if (w != lv_obj_get_style_width(o, 0)) lv_obj_set_width(o, w);
        return;
    }
    int track = AREA_H - bottom - 2 * POSBAR_PAD, h = track * shown / all;
    if (h < POSBAR_MIN) h = POSBAR_MIN;
    int y = POSBAR_PAD + (int)((int64_t)(track - h) * at / (all - 1));
    if (y != lv_obj_get_style_y(o, 0)) lv_obj_set_y(o, y);
    if (h != lv_obj_get_style_height(o, 0)) lv_obj_set_height(o, h);
}

lay_sliced_t g_sel_sliced, g_tile_sliced;   /* [selection] slice: its picture stretched to the selection's size */

/* A layout's selection (a list's or a tiled Home's): from edge to edge (a bar), or
 * inside the margins (a pill) */
int sel_bar_of(const layout_t *l)
{
    return l->list.sel_style == LSEL_BAR || (l->list.sel_style == LSEL_THEME && T()->selection_bar);
}

static int sel_bar(void) { return sel_bar_of(g_look); }

/* ...its corners: the layout's, or the theme's (square on a bar) */
int sel_radius(const layout_t *l, int bar)
{
    const theme_t *t = T();
    int sr = l->list.sel_radius;
    return sr == LAYOUT_RADIUS_THEME ? (t->corner == THEME_CORNER_ROUND && !bar ? t->radius : 0) : lay_radius(sr);
}

/* ...a line, not a fill: round it (outline), or under it (underline), in the selection's colour */
int sel_line(const layout_t *l)
{
    return l->list.sel_style == LSEL_OUTLINE || l->list.sel_style == LSEL_UNDERLINE || l->list.sel_style == LSEL_LINES ||
           l->list.sel_style == LSEL_NONE;   /* (none: no fill and no line) */
}

void sel_line_style(lv_obj_t *o, const layout_t *l)
{
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(o, C(layout_rgb(l->list.sel_bg, T())), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_side(o, l->list.sel_style == LSEL_OUTLINE ? LV_BORDER_SIDE_FULL
                                    : l->list.sel_style == LSEL_LINES ? LV_BORDER_SIDE_TOP | LV_BORDER_SIDE_BOTTOM
                                    : l->list.sel_style == LSEL_NONE ? LV_BORDER_SIDE_NONE : LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_post(o, true, 0);   /* (over what the row says, inside its edge) */
}

/* The rows' and the selection's look, from the theme and the list's layout: after they are made (rows_build) */

void rows_style(void)
{
    const theme_t *t = T();
    /* the selection: a pill inside the margins, or a bar edge to edge (square) */
    int bar = sel_bar(), bx = 0, pw = bar ? UI_W : ROW_W;
    if (bar) pane_bar_span(g_look, &bx, &pw);   /* (Home's [pane]: the bar beside it, not under it) */
    lv_obj_set_x(S.pill, bar ? bx : ROW_MARGIN);
    lv_obj_set_width(S.pill, pw);
    lv_obj_set_x(S.pill_notch[1], pw - STEP);
    lv_obj_set_x(S.pill_notch[3], pw - STEP);
    lv_obj_set_style_radius(S.pill, sel_radius(g_look, bar), 0);
    fill(S.pill, LOOK_RGB(sel_bg));
    int line = sel_line(g_look);
    fill_to(S.pill, g_look->list.sel_bg_to.set && !line, LOOK_RGB(sel_bg_to), g_look->list.sel_grad_h);   /* ([selection] bg_to) */
    lv_obj_set_style_border_width(S.pill, line && !S.pill_img ? g_look->list.sel_line : 0, 0);
    if (line) sel_line_style(S.pill, g_look);
    if (S.pill_img) {
        lv_obj_set_style_bg_opa(S.pill, LV_OPA_TRANSP, 0);   /* (the selection is a picture) */
        const lv_image_dsc_t *src = lay_picture(g_look, g_look->list.sel_image);
        if (g_look->list.sel_slice && lay_slice(&g_sel_sliced, src, pw, ROW_H, g_look->list.sel_slice) == 0)
            lv_image_set_src(S.pill_img, &g_sel_sliced.dsc);   /* (stretched to the selection, once) */
    }
    for (int k = 0; k < 4; k++) {
        fill(S.pill_notch[k], layout_rgb(g_look->bg, t));
        show(S.pill_notch[k], t->corner == THEME_CORNER_STEPPED && !bar && !S.pill_img && !line);
    }
    /* a line at the selection's edge, and at the playing row's */
    int ew = g_look->list.sel_edge_w;
    lv_obj_set_size(S.pill_edge, ew, ROW_H);
    lv_obj_set_x(S.pill_edge, g_look->list.sel_edge == LEDGE_RIGHT ? pw - ew : 0);
    fill(S.pill_edge, LOOK_RGB(sel_edge_color));
    show(S.pill_edge, g_look->list.sel_edge != LEDGE_NONE);
    int mw = g_look->list.mark_edge_w;
    for (int r = 0; r < SLOTS; r++) {
        lv_obj_set_size(S.row_medge[r], mw, ROW_H);
        lv_obj_set_x(S.row_medge[r], g_look->list.mark_edge == LEDGE_RIGHT ? ROW_W - mw : 0);
    }
    show(S.pill_cursor, t->cursor_arrow);
    style_label(S.pill_cursor, &lv_font_montserrat_14, LOOK_RGB(selected_color));
    posbar_style(S.posbar, g_look);
    S.text_x0 = g_look->list.text_left != LAYOUT_TEXT_LEFT_STD ? g_look->list.text_left : t->cursor_arrow ? 24 : 10;

    for (int r = 0; r < SLOTS; r++) {
        lv_obj_set_style_radius(S.row_dot[r], LV_RADIUS_CIRCLE, 0);
        fill(S.row_dot[r], LOOK_RGB(mark_color));
        style_label(S.row_lbl[r], ROW_FONT, LOOK_RGB(color));
        style_label(S.row_meta[r], ROW_VFONT, LOOK_RGB(value_color));
        style_label(S.row_lt[r], ROW_FONT, LOOK_RGB(color));
        style_label(S.row_la[r], ROW_VFONT, LOOK_RGB(value_color));
        /* one line each (cut with "...", never wrapped), on one baseline */
        int lt = lv_font_get_line_height(ROW_FONT), la = lv_font_get_line_height(ROW_VFONT);
        int yt = (ROW_H - lt) / 2, base = yt + lt - ROW_FONT->base_line;
        lv_obj_set_height(S.row_lt[r], lt);
        lv_obj_set_height(S.row_la[r], la);
        if (two_lines()) {                 /* "detail = below": the two lines together in the row's middle */
            yt = (ROW_H - lt - la) / 2;
            lv_obj_set_y(S.row_lt[r], yt);
            lv_obj_set_y(S.row_la[r], yt + lt);
        } else {
            lv_obj_set_y(S.row_lt[r], yt);
            lv_obj_set_y(S.row_la[r], base - (la - ROW_VFONT->base_line));
        }
        S.line_on[r] = 0;          /* (laid out again with the new fonts) */
        style_label(S.row_icon[r], S.f->icon ? S.f->icon : ROW_FONT, LOOK_RGB(icon_color));
        if (S.row_num[r]) style_label(S.row_num[r], ROW_VFONT, LOOK_RGB(value_color));
        for (int w = 0; w < 3; w++) style_label(S.row_ch[r][w], w == 1 ? wheel_font(1) : wheel_font(0), LOOK_RGB(value_color));
    }
    S.colored_slot = -1;
}

/* The rows and the selection's parts, made for the list's measures now (S.geo):
 * when a theme is applied, and when a list with other measures than the last
 * one's is shown (a theme's Home with rows of its own). What the old rows held
 * goes with them. */

/* A row's box or picture that is not on the selected row (when = !selected: a
 * line between rows, a stripe) is not drawn inside the selection either. The
 * selection is drawn behind the rows, so while it slid between rows, or the
 * rows slid under it, a neighbour's line showed through it. Such a box is drawn
 * a part at a time, in the parts of it outside the selection (up to four). */
int off_when_selected(const layout_elem_t *e)
{
    for (int i = 0; i < e->n_when; i++)
        if (e->when[i].flag == LF_selected && e->when[i].neg) return 1;
    return 0;
}

/* r = where a and b overlap; 0 if they don't (LVGL's own is private) */
static int area_and(lv_area_t *r, const lv_area_t *a, const lv_area_t *b)
{
    lv_area_t o = {LV_MAX(a->x1, b->x1), LV_MAX(a->y1, b->y1), LV_MIN(a->x2, b->x2), LV_MIN(a->y2, b->y2)};
    if (o.x1 > o.x2 || o.y1 > o.y2) return 0;
    *r = o;
    return 1;
}

/* The selection's area where it covers the object o, 0 if it covers none of it */
static int pill_over(lv_obj_t *o, lv_area_t *p)
{
    if (lv_obj_has_flag(S.pill, LV_OBJ_FLAG_HIDDEN)) return 0;
    lv_area_t a;
    lv_obj_get_coords(S.pill, p);
    lv_obj_get_coords(o, &a);
    return area_and(&a, &a, p);
}

void deco_cover_cb(lv_event_t *e)
{
    lv_area_t p;
    if (pill_over(lv_event_get_current_target_obj(e), &p))
        lv_event_set_cover_res(e, LV_COVER_RES_NOT_COVER);   /* (the selection behind it shows) */
}

void deco_draw_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_area_t p, a;
    if (!pill_over(o, &p)) return;                 /* drawn as any box */
    lv_obj_get_coords(o, &a);
    lv_area_t part[4];
    int n = 0;
    if (a.y1 < p.y1) part[n++] = (lv_area_t){a.x1, a.y1, a.x2, p.y1 - 1};            /* above it */
    if (a.y2 > p.y2) part[n++] = (lv_area_t){a.x1, p.y2 + 1, a.x2, a.y2};            /* below it */
    int32_t y1 = LV_MAX(a.y1, p.y1), y2 = LV_MIN(a.y2, p.y2);
    if (a.x1 < p.x1) part[n++] = (lv_area_t){a.x1, y1, p.x1 - 1, y2};                /* beside it */
    if (a.x2 > p.x2) part[n++] = (lv_area_t){p.x2 + 1, y1, a.x2, y2};
    lv_layer_t *layer = lv_event_get_layer(e);
    lv_area_t clip = layer->_clip_area;
    for (int i = 0; i < n; i++)
        if (area_and(&layer->_clip_area, &clip, &part[i])) lv_obj_event_base(NULL, e);
    layer->_clip_area = clip;
    lv_event_stop_processing(e);                   /* (drawn: not again whole) */
}

/* The rows' fonts, and behind the list its colour or a picture of the theme's, for g_look */
void rows_fonts_bg(void)
{
    g_row_font = lay_font(g_look->list.font, g_look->list.font_px, g_look->list.face);
    g_row_vfont = lay_font(g_look->list.value_font, g_look->list.value_font_px, g_look->list.face);
    /* [selection] bold and size: the selected row's name in the font's heavier cut, at its own size
     * (none to be had: as the others) */
    g_row_bfont = NULL;
    if ((g_look->list.sel_bold || g_look->list.sel_size) && S.hooks.font_px) {
        int role = g_look->list.font, px = role == LFONT_PX ? g_look->list.font_px : role < 5 ? S.f->px[role] : S.f->value_px;
        if (g_look->list.sel_size) px = g_look->list.sel_size;
        g_row_bfont = px ? S.hooks.font_px(T(), px, g_look->list.sel_bold ? LFACE_BOLD : g_look->list.face) : NULL;
    }
    fill(S.list, layout_rgb(g_look->bg, T()));
    fill_to(S.list, g_look->bg_to.set, layout_rgb(g_look->bg_to, T()), g_look->grad_h);   /* ([screen] bg_to) */
    const lv_image_dsc_t *back = lay_picture(g_look, g_look->image);
    if (back) lv_image_set_src(S.list_bg, back);
    show(S.list_bg, back != NULL);
}

/* The status icons' places in a row of them: each shows the theme's icon or the built-in symbol */
static void status_slots(lv_obj_t *row, lv_obj_t **img, lv_obj_t **sym)
{
    style_label(row, &lv_font_montserrat_14, T()->mode);
    for (int i = 0; i < HDR_SLOTS; i++) {
        img[i] = lv_image_create(row);
        sym[i] = label(row);
        lv_obj_set_width(sym[i], LV_SIZE_CONTENT);
        style_label(sym[i], &lv_font_montserrat_14, T()->mode);
        show(img[i], 0);
        show(sym[i], 0);
    }
}

/* The header's parts, made from its layout: the theme's own, if its folder
 * has one that can be used; else Fathom's. The status icons' places are made
 * here, in the layout's row for them (unseen, if it has none). */
static layout_t g_hdr_layout;
/* Now Playing's parts, made from its layout: Fathom's own (ui/layout.h), in
 * the theme's colours and with its [shape] switches (np_build) */
layout_t g_np_layout;
static void lay_common(lay_values_t *v);
static void np_fill(lay_values_t *v, int quiet);
static void anim_arm(void);
/* The header's layout names Now Playing's calls or states ({title}, when = active): it is told
 * what plays, as the footer is; one that doesn't is told only every screen's (cheaper) */
static int g_hdr_np;

static void hdr_update(void)
{
    if (S.hdr_off) return;                 /* (hidden: brought up to date when it shows again, hdr_place) */
    lay_values_t v;
    if (g_hdr_np) {
        np_fill(&v, 1);                    /* (every render: the song, playing or paused, its time each second) */
    } else {
        memset(&v, 0, sizeof v);
        v.marker = -1;
        lay_common(&v);
    }
    v.text[LC_screen] = S.hdr_title;
    /* ...and alone, without the back mark ("‹ ") */
    v.text[LC_place] = !strncmp(S.hdr_title, "\xe2\x80\xb9 ", 4) ? S.hdr_title + 4 : S.hdr_title;
    v.icons_w = S.hdr_icons_w;
    int had = S.hdr_view.n_anim_on;
    lay_update(&S.hdr_view, &v);
    if (!had != !S.hdr_view.n_anim_on) anim_arm();   /* (a strip shown or hidden by its state: the timer for it, or none) */
}

/* The header's title */
void hdr_title(const char *s)
{
    if (!strcmp(S.hdr_title, s)) return;
    snprintf(S.hdr_title, sizeof S.hdr_title, "%s", s);
    hdr_update();
}

/* A level's title as the header says it: "‹ Title" below Home */
void level_head(const level_t *l, char *head, size_t n)
{
    const char *title = l->title_ui ? tr(l->title) : l->title;
    if (S.depth > 1) snprintf(head, n, "\xe2\x80\xb9 %s", title);
    else snprintf(head, n, "%s", title);
}

/* The checks' and the screenshots' meter: these bands, not the player's (what
 * the simulator plays depends on the moment: its pictures would) */
static int g_meter_fixed;
static uint8_t g_meter_bands[METER_BANDS];

int ui_test_meter_level(void) { return S.now_playing_view ? lay_meter_level(&S.np_view) : -1; }
int ui_test_meter_on(void) { return S.meter_on; }
int ui_test_dial(void) { return S.now_playing_view ? lay_dial_tenths(&S.np_view) : INT32_MIN; }
int ui_test_spin(void) { return S.spin_at; }

void ui_test_meter(const uint8_t *bands)
{
    g_meter_fixed = bands != NULL;
    if (bands) memcpy(g_meter_bands, bands, sizeof g_meter_bands);
}

/* A layout's strips of frames (an image with frames): moved 25 times a
 * second, each at its own fps, while the header or Now Playing showing has
 * one and the screen is lit; else the timer sleeps. Now Playing's spectrum
 * meters too: the bands of what is heard (the player measures them only then) */
static void meter_step(uint32_t ms)
{
    if (!S.now_playing_view || !S.np_view.n_meter || ui_covered()) return;
    uint8_t b[METER_BANDS];
    int ok = g_meter_fixed ? (S.now.playing && (memcpy(b, g_meter_bands, sizeof b), 1))
                           : S.player && player_meter(S.player, b);
    S.meter_busy = lay_meter(&S.np_view, ok ? b : NULL, METER_BANDS, ms);   /* (still falling, or lit) */
}

/* The music's level ([progress] source = level, level_left, level_right; a dial's, a strip's), as a
 * VU meter's needle moves: towards what is heard, by a first-order lag of 65 ms (99 % of a step in
 * 300 ms, up and down alike), 25 times a second. Paused or between songs, it falls to 0; DSD sent
 * as DoP has none (the engine doesn't measure it) and shows 0. (The pictures' sample: 72, 76, 66.) */
static void level_step(uint32_t ms)
{
    uint32_t dt = S.level_ms ? ms - S.level_ms : 40;
    S.level_ms = ms;
    if (!S.level_on) return;
    if (dt > 500) dt = 500;
    uint8_t raw[3] = {0, 0, 0};
    int ok = g_meter_fixed ? S.now.playing && (raw[0] = 72, raw[1] = 76, raw[2] = 66, 1)
                           : S.player && player_level(S.player, raw);
    int shown[3], moved = 0, busy = 0;
    for (int k = 0; k < 3; k++) {
        int to = ok ? raw[k] << 8 : 0, q = S.level_q[k];
        q += (int)((int64_t)(to - q) * (int)dt / ((int)dt + 65));
        if (abs(to - q) < 128) q = to;             /* (within half a step: there) */
        moved |= (q >> 8) != (S.level_q[k] >> 8);
        S.level_q[k] = q;
        shown[k] = q >> 8;
        busy |= q > 0;
    }
    /* (and while a bar's peak is still falling to its level: peak = yes) */
    int peak = 0;
    if ((moved || S.level_peak) && S.now_playing_view && !ui_covered()) peak = lay_levels(&S.np_view, shown, ms);
    S.level_peak = peak;
    S.level_busy = busy || peak;
}

int ui_test_music_level(int k) { return k >= 0 && k < 3 ? S.level_q[k] >> 8 : -1; }
int ui_test_level_on(void) { return S.level_on; }
const char *ui_test_lyric_line(int next) { return S.ll_timer ? lyric_line(next) : NULL; }
int ui_test_backdrop(void)
{
    if (!S.np_view.bd) return -1;
    return !S.np_view.bd_px ? 0 : lv_obj_has_flag(S.np_view.bd_img, LV_OBJ_FLAG_HIDDEN) ? 1 : 2;
}

/* A spinning cover ([cover] spin = turns a minute): it turns while it plays, as
 * time goes, and is drawn again in steps, at most 8 a second (each a whole
 * frame sent to the panel, and the turned picture drawn: about 8 % of the H2's
 * processor at 12 a second, smoothed): 2 degrees at least, more for a fast spin */
static void spin_step(uint32_t ms)
{
    const lay_cover_t *c = lay_cover(&S.np_view);
    uint32_t dt = S.spin_ms ? ms - S.spin_ms : 0;
    S.spin_ms = ms;
    if (!S.now_playing_view || !c->spin || !c->img || !S.now.playing || dt > 500) return;   /* (paused: still; a gap: no jump) */
    S.spin_acc = (S.spin_acc + (int64_t)c->spin * 3600 * dt) % ((int64_t)3600 * 60000);
    int tenths = (int)(S.spin_acc / 60000), step = c->spin * 15 / 2 < 20 ? 20 : c->spin * 15 / 2;   /* (6 x rpm degrees a second / 8) */
    int at = tenths - tenths % step;
    if (at != S.spin_at) {
        S.spin_at = at;
        lv_image_set_rotation(c->img, at);
    }
}

/* A screen over everything (Lyrics, About > Clock, What's new, the update's, the scan's,
 * the uninstall's): the header and Now Playing under it are unseen, and nothing of
 * theirs moves (Now Playing's strips, meter and cover went on under the lyrics, 25
 * frames a second drawn for nothing; the player measured the music for the meter) */
int ui_covered(void) { return S.lyr_ov || S.clk_ov || S.upd_ov || S.scan_ov || S.wn_ov || S.uni_ov; }

/* ...one opened or put away: what is under it stops, or moves again */
void ui_cover_changed(void)
{
    anim_arm();
    if (!S.asleep) marquee_arm();
}

/* What the timer is for now: strips of frames showing (those their states show: a strip
 * with when = playing, paused, had it wake 25 times a second); a meter while it plays or
 * still falls after; a cover turning while it plays. Paused, with the meter down, it
 * sleeps: 25 wakes a second for nothing to move. Nothing under a screen over everything. */
static int anim_wanted(void)
{
    if (S.asleep) return 0;
    if (S.meter_on && (S.now.playing || S.meter_busy)) return 1;
    if (S.level_on && (S.now.playing || S.level_busy)) return 1;
    if (ui_covered()) return 0;
    return (S.hdr_view.n_anim_on && !S.hdr_off) || (S.np_view.n_anim_on && S.now_playing_view) ||
           (lay_cover(&S.np_view)->spin && S.now_playing_view && S.now.playing);
}

static void anim_tick(lv_timer_t *t)
{
    uint32_t ms = lv_tick_get();
    int seen = !ui_covered();
    if (!S.hdr_off && seen) lay_animate(&S.hdr_view, ms);
    if (S.now_playing_view && seen) lay_animate(&S.np_view, ms);
    meter_step(ms);
    level_step(ms);
    spin_step(ms);
    if (!anim_wanted()) lv_timer_pause(t);       /* (a play, a screen: anim_arm wakes it) */
}

static void anim_arm(void)
{
    int seen = !S.asleep && S.now_playing_view && !ui_covered();
    int meter = seen && S.np_view.n_meter, level = seen && S.np_view.n_level;
    /* (measured only while one shows: the bands, the level, or both; the level alone costs no FFT) */
    if (S.player && (meter != S.meter_on || level != S.level_on))
        player_meter_on(S.player, (meter ? METER_WANT_BANDS : 0) | (level ? METER_WANT_LEVEL : 0));
    S.meter_on = meter;
    if (!level && S.level_on) memset(S.level_q, 0, sizeof S.level_q);   /* (shown again: from 0, rising) */
    S.level_on = level;
    int want = anim_wanted();
    if (want && !S.anim_timer) S.anim_timer = lv_timer_create(anim_tick, 40, NULL);
    if (S.anim_timer) {
        if (want) lv_timer_resume(S.anim_timer);
        else lv_timer_pause(S.anim_timer);
    }
}

static void hdr_build(void)
{
    screen_layout(LAYOUT_HEADER, &g_hdr_layout, "the header's");
    g_hdr_np = layout_names_np(&g_hdr_layout);
    if (S.h_pulse) {                        /* (the icon that pulses is about to go: its pulse goes on, on the new one) */
        S.h_pulse = NULL;
        S.h_pulse_moved = 1;
    }
    lay_build(&S.hdr_view, S.header, &g_hdr_layout);
    S.h_left = lay_text(&S.hdr_view, "{screen}");
    S.h_mode = S.hdr_view.icons;
    if (!S.h_mode) {
        S.h_mode = box(S.header, 0, 0, LAYOUT_ICONS_W, 20);
        show(S.h_mode, 0);
    }
    status_slots(S.h_mode, S.h_slot_img, S.h_slot_sym);
    hdr_update();
}

/* Now Playing on the whole screen (its layout's header = hide): the header is
 * hidden and none of it is kept up to date meanwhile (its status icons go in
 * Now Playing's own row, if it has one). On another screen it is there again,
 * as it is now. While Now Playing slides up over a list, that list's header
 * stays under it. A theme with no header (header.layout's show = no) has it
 * hidden on every screen: each has the whole screen. */
static int np_whole(void) { return g_np_layout.no_header || S.hdr_none; }
static int np_top(void) { return np_whole() ? 0 : AREA_Y; }
static int np_h(void) { return np_whole() ? UI_H : AREA_H; }
static void hdr_place(void)
{
    int off = S.hdr_none || (S.now_playing_view && g_np_layout.no_header);
    show(S.header, !S.hdr_none && (!off || S.tr == TR_NP_IN));
    if (off == S.hdr_off) return;
    S.hdr_off = off;
    if (off) lay_marquee(&S.hdr_view, 0);
    render_header_status();                /* (the icons in the row that shows now; the header's texts as they are now) */
    anim_arm();
}

/* The cover's pixels as Now Playing draws them: art_px as it is at the size the
 * library keeps covers in, or made the size of the layout's cover. After
 * anything new is put in art_px. */
void np_art_fresh(void)
{
    const lay_cover_t *cv = lay_cover(&S.np_view);
    int size = cv->size, round = cv->round;
    S.art_rgb = layout_art_colour(S.art_px, LIB_ART_LARGE, 4);   /* (the cover's colours, for a layout's art, art_dim, art_text) */
    if (size == LIB_ART_LARGE && !round) {
        free(S.art_fit);
        S.art_fit = NULL;
    } else if (!S.art_fit || S.art_fit_size != size || S.art_fit_round != round) {
        free(S.art_fit);
        S.art_fit = malloc((size_t)size * size * (round ? 3 : 2));
        S.art_fit_size = size;
        S.art_fit_round = round;
        if (S.art_fit && round) {
            /* a round cover, turning: after its pixels, how much of each shows (RGB565A8),
             * a circle with soft edges; made once for the size, whatever album it holds
             * (clipping the corners as it was drawn took a layer at every turn) */
            uint8_t *a = (uint8_t *)S.art_fit + (size_t)size * size * 2;
            for (int y = 0; y < size; y++)
                for (int x = 0; x < size; x++) {
                    int in = 0;                    /* of 16 points in the pixel, those inside the circle */
                    for (int sy = 0; sy < 4; sy++)
                        for (int sx = 0; sx < 4; sx++) {
                            int dx = 8 * x + 2 * sx + 1 - 4 * size, dy = 8 * y + 2 * sy + 1 - 4 * size;   /* (eighths of a pixel) */
                            in += dx * dx + dy * dy <= 16 * size * size;
                        }
                    a[y * size + x] = (uint8_t)(in * 255 / 16);
                }
        }
    }
    if (S.art_fit) {
        if (size == LIB_ART_LARGE) memcpy(S.art_fit, S.art_px, (size_t)size * size * 2);
        else lay_scale_565(S.art_px, LIB_ART_LARGE, S.art_fit, size);
        image_dsc(&S.art_dsc, round ? LV_COLOR_FORMAT_RGB565A8 : LV_COLOR_FORMAT_RGB565, size, size, S.art_fit,
                  (size_t)size * size * (round ? 3 : 2));
    } else {                                    /* (or no memory for it: its top left corner, at its own size) */
        image_dsc(&S.art_dsc, LV_COLOR_FORMAT_RGB565, LIB_ART_LARGE, LIB_ART_LARGE, S.art_px, sizeof S.art_px);
    }
    lv_image_cache_drop(&S.art_dsc);            /* same descriptor, new pixels */
    lv_obj_invalidate(S.np_img);
    lay_backdrop(&S.np_view, S.art_px, LIB_ART_LARGE);   /* (a layout's backdrop: the cover blurred, once per cover) */
}

/* The footer: a theme's footer.layout at the foot of every list (Home's too),
 * what plays as Now Playing's calls say it, in the room the lists' rows leave
 * there ([list] bottom: above the header, when that is at the screen's foot).
 * Not on Now Playing, the cover flow or Find cover. */
static layout_t g_foot_layout;
static void np_fill(lay_values_t *v, int quiet);
static void foot_build(void)
{
    S.foot_on = screen_layout(LAYOUT_FOOTER, &g_foot_layout, "the footer's");   /* (Fathom's: an empty one, none) */
    int h = g_foot_layout.footer_h;
    lv_obj_set_pos(S.foot, 0, AREA_Y + AREA_H - h);
    lv_obj_set_size(S.foot, UI_W, h);
    lay_build(&S.foot_view, S.foot, &g_foot_layout);
    show(S.foot, 0);                       /* (shown by render, under a list) */
}

static void foot_update(void)
{
    lay_values_t v;
    np_fill(&v, 1);
    /* the screen's name, as the header says it (a theme with no header may show it here) */
    v.text[LC_screen] = S.hdr_title;
    v.text[LC_place] = !strncmp(S.hdr_title, "\xe2\x80\xb9 ", 4) ? S.hdr_title + 4 : S.hdr_title;
    lay_update(&S.foot_view, &v);
}

/* The footer said again, if it shows (a {volume} in it: the volume turned) */
void foot_refresh(void)
{
    if (S.foot_on && S.foot && !S.now_playing_view && !lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN)) foot_update();
}

static void np_build(void)
{
    /* the theme's own, if its folder has one that can be used; else Fathom's */
    screen_layout(LAYOUT_NOWPLAYING, &g_np_layout, "Now Playing's");
    /* beside the header (under it, or above it at the screen's foot), or the whole screen */
    lv_obj_set_pos(S.np, 0, np_top());
    lv_obj_set_size(S.np, UI_W, np_h());
    for (int i = 0; i < HDR_SLOTS; i++)
        if (S.h_pulse && (S.h_pulse == S.np_slot_img[i] || S.h_pulse == S.np_slot_sym[i])) {
            S.h_pulse = NULL;                 /* (as the header's: the pulse goes on, on the new icon) */
            S.h_pulse_moved = 1;
        }
    memset(S.np_slot_img, 0, sizeof S.np_slot_img);
    memset(S.np_slot_sym, 0, sizeof S.np_slot_sym);
    lay_build(&S.np_view, S.np, &g_np_layout);
    if (S.np_view.icons) status_slots(S.np_view.icons, S.np_slot_img, S.np_slot_sym);   /* (on the whole screen: the status icons) */
    const lay_cover_t *c = lay_cover(&S.np_view);
    S.np_img = c->img;
    S.np_radio = c->icon;
    S.np_radio_px = c->icon_px;
    S.np_pause = c->pause;
    S.np_seq = (uint32_t)-1;                /* (the cover's picture: read into the new parts) */
    np_art_fresh();
}

static void apply_theme(void)
{
    const theme_t *t = T();
    /* (how long each part takes, logged when the whole takes a while: a theme's own fonts and
     * pictures are read here) */
    long tt[8];
    int nt = 0;
    tt[nt++] = (long)clock_us();
    covers_reset(0);                       /* (the no-cover square takes the theme's colour) */
    ui_font_pairs_trim();                  /* (the last theme's fonts' pairs: kept for the session with them, else) */
    covers_shape();                        /* (and the pictures in lists its corners) */
    S.f = &S.fonts[0];
    for (int i = 0; i < S.n_fonts; i++)
        if (!strcmp(S.fonts[i].family, t->font)) S.f = &S.fonts[i];
    if (S.hooks.fonts) {
        const ui_fonts_t *own = S.hooks.fonts(t);
        if (own) S.f = own;
    }
    tt[nt++] = (long)clock_us();           /* (1: the fonts) */

    S.theme_gen++;
    fill(S.scr, t->bg);
    geo_set();                             /* the header's place and size: every screen's area is what it leaves */
    lists_load();                          /* the lists: their layout, in this theme, */
    look_set(look_of(S.stack[S.depth > 0 ? S.depth - 1 : 0].kind));   /* ...the shown list's */
    hdr_build();                           /* the header: its layout, in this theme */
    foot_build();                          /* ...and the footer, if it has one */
    tt[nt++] = (long)clock_us();           /* (2: the lists' layout, the header and footer) */

    rows_build();                          /* the lists' rows, in this theme */
    rows_ahead_arm();                      /* (...and the other layout's, made ahead once nothing is pressed) */
    tiles_build();                         /* ...and Home's tiles, if its layout has them */
    grid_drop();                           /* ...and the albums' grid made again when it shows */
    int radius = t->corner == THEME_CORNER_ROUND && !t->selection_bar ? t->radius : 0;
    tt[nt++] = (long)clock_us();           /* (3: the rows and tiles) */

    np_build();                            /* Now Playing: its layout, in this theme */
    /* (a line of the lyrics, if a layout in use shows one: followed) */
    lyric_line_want(layout_names_lyric(&g_np_layout) || layout_names_lyric(&g_hdr_layout) ||
                    (S.foot_on && layout_names_lyric(&g_foot_layout)));
    tt[nt++] = (long)clock_us();           /* (4: Now Playing) */
    hdr_place();                           /* ...on the whole screen, or under the header */
    style_label(S.empty, S.f->body, t->text_muted);

    /* Albums as cover flow */
    fill(S.flow, t->bg);
    style_label(S.flow_title, S.f->body, t->text);
    style_label(S.flow_by, VALUE_FONT, t->text_muted);
    {
        /* Under the covers: the album's name, who it is by, and the letters
         * (or the line for where in the list). Three lines of a tall font
         * (Pixel Pastel's) are more than the room there is: the first goes up
         * a little, the last may lose the foot of its line (capitals have
         * none), and the lines close up by the rest. */
        int lb = lv_font_get_line_height(S.f->body), lv = lv_font_get_line_height(VALUE_FONT), lm = lv_font_get_line_height(S.f->meta);
        int room = AREA_H - (FLOW_H - 2), over = lb + 1 + lv + lm > room ? lb + 1 + lv + lm - room : 0;
        int up = over > 3 ? 3 : over, spill = over - up > 3 ? 3 : over - up, close = (over - up - spill + 1) / 2;
        int ty = FLOW_H - 2 - up, by = ty + lb + 1 - close, ay = by + lv - close;
        lv_obj_set_y(S.flow_title, ty);
        lv_obj_set_y(S.flow_by, by);
        /* every letter where they fit side by side; every other one in a wide font */
        S.flow_az_every = text_w("#ABCDEFGHIJKLMNOPQRSTUVWXYZ", S.f->meta) + 27 > UI_W - 16 ? 2 : 1;
        for (int i = 0; i < 27; i++) {
            style_label(S.flow_az[i], S.f->meta, t->text_muted);
            lv_obj_set_pos(S.flow_az[i], 8 + i * (UI_W - 16) / 27 - 6, ay);
        }
        S.flow_az_on = -1;
        /* The letter that's on, in a round theme: in a pill of the selection's
         * colours (the signal's colour alone, on a letter 15 pixels tall,
         * was hard to pick out: the owner, on the H2). A pixel theme's
         * letters are big and bright enough lit. */
        fill(S.flow_az_pill, t->select_bg);
        lv_obj_set_size(S.flow_az_pill, (UI_W - 16) / 27 + 4, lm - 1);    /* (no wider: the letters at each side stay whole) */
        lv_obj_set_y(S.flow_az_pill, ay);
        lv_obj_set_style_radius(S.flow_az_pill, (lm - 1) / 2, 0);
    }
    fill(S.flow_track, t->surface);
    fill(S.flow_thumb, t->signal);
    lv_obj_set_style_radius(S.flow_track, t->corner == THEME_CORNER_ROUND ? 2 : 0, 0);
    lv_obj_set_style_radius(S.flow_thumb, t->corner == THEME_CORNER_ROUND ? 2 : 0, 0);

    /* Find cover */
    fill(S.cf, t->bg);
    lv_obj_set_style_radius(S.cf_art, radius, 0);
    fill(S.cf_art, t->surface);
    style_label(S.cf_title, S.f->title, t->text);
    style_label(S.cf_artist, S.f->sub, t->artist);
    style_label(S.cf_meta, S.f->meta, t->album);
    style_label(S.cf_note, S.f->meta, t->info);
    style_label(S.cf_hint, S.f->meta, t->text_muted);
    popups_restyle();                      /* (a toast or the volume's bar up meanwhile: in this theme's fonts) */
    if (S.hooks.theme_applied) S.hooks.theme_applied(t);   /* (the theme before's own pictures and fonts can go) */
    text_w_forget();                       /* (...and the widths measured in them: another font may come where one was) */
    anim_arm();                           /* (its layouts' strips of frames, if any) */
    tt[nt++] = (long)clock_us();           /* (5: the rest) */
    long all = (tt[nt - 1] - tt[0]) / 1000;
    if (all >= 300)
        fprintf(stderr, "theme: %s in %ld ms (fonts %ld, lists %ld, rows %ld, now playing %ld, the rest %ld)\n", t->name, all,
                (tt[1] - tt[0]) / 1000, (tt[2] - tt[1]) / 1000, (tt[3] - tt[2]) / 1000, (tt[4] - tt[3]) / 1000,
                (tt[5] - tt[4]) / 1000);
}

/* Colour every row; `sel_slot` is the row the pill is over (text flips as the pill arrives). */
static void color_slots(int sel_slot)
{
    /* the states every screen has, for the layout's boxes, pictures and colours (and the
     * playing mark's picture while paused: a pause of the player's own, at the queue's end,
     * the headphones out, had the rows' colours kept and the playing picture with them) */
    layout_flags_t common = g_look->n || g_look->list.n_state || g_look->list.mark_paused ? states_now() : 0;
    /* (coloured again when the selection moved, or a state the rows may follow changed: playing, charging ...) */
    if (sel_slot == S.colored_slot && common == S.colored_common) return;
    S.colored_common = common;
    const theme_t *t = T();
    uint32_t ink = LOOK_RGB(color), val = LOOK_RGB(value_color), ico = LOOK_RGB(icon_color), mark = LOOK_RGB(mark_color),
             on = LOOK_RGB(selected_color), art = LOOK_RGB(artist_color);
    /* (the artist after a name: artist_color, unless the layout said value_color and not it: then that, in its states) */
    int art_own = g_look->list.artist_said || !g_look->list.value_said;
    for (int j = 0; j < SLOTS; j++) {
        int sel = j == sel_slot, acc = S.slot_accent[j];
        layout_flags_t flags = common | (sel ? LAYOUT_BIT(LF_selected) : 0) | (S.slot_playing[j] ? LAYOUT_BIT(LF_current) : 0) |
                         ((S.stack[S.depth - 1].top + j - 1) & 1 ? LAYOUT_BIT(LF_odd) : 0) |
                         (S.slot_opens[j] ? LAYOUT_BIT(LF_opens_more) : 0);
        if (g_look->list.n_state) {                  /* the list's colours in this row's states ("color.current = signal") */
            ink = layout_rgb(layout_list_color(g_look, LLC_COLOR, flags), t);
            val = layout_rgb(layout_list_color(g_look, LLC_VALUE, flags), t);
            ico = layout_rgb(layout_list_color(g_look, LLC_ICON, flags), t);
            mark = layout_rgb(layout_list_color(g_look, LLC_MARK, flags), t);
        }
        row_sel_look(j, sel);                        /* ([selection] bold and indent) */
        set_text_color(S.row_lbl[j], C(sel ? on : acc ? t->signal : ink));
        set_text_color(S.row_meta[j], C(sel ? on : acc ? t->signal : val));
        set_text_color(S.row_lt[j], C(sel ? on : ink));
        set_text_color(S.row_la[j], C(sel ? on : S.la_artist[j] && art_own ? art : val));
        if (S.row_num[j]) set_text_color(S.row_num[j], C(sel ? on : val));
        set_text_color(S.row_icon[j], C(sel ? on : acc ? t->signal : ico));
        lv_color_t ic = C(sel ? on : acc ? t->signal : ico);
        if (!lv_color_eq(lv_obj_get_style_image_recolor(S.row_picon[j], 0), ic))
            lv_obj_set_style_image_recolor(S.row_picon[j], ic, 0);
        if (!lv_color_eq(lv_obj_get_style_image_recolor(S.row_mark[j], 0), ic))
            lv_obj_set_style_image_recolor(S.row_mark[j], ic, 0);
        for (int w = 0; w < 3; w++) set_text_color(S.row_ch[j][w], C(sel ? on : w == 1 ? ink : val));
        for (int k = 0; k < 3; k++) fill(S.row_eq[j][k], sel ? on : mark);
        /* the playing dot: on the selection too, in its text colour (hidden there, Home's
         * "Now playing" row was left with neither its icon nor the dot) */
        fill(S.row_dot[j], sel ? on : mark);
        show(S.row_dot[j], S.slot_playing[j] && !g_look->list.no_mark && !t->playing_equalizer && !g_look->list.mark_image);
        /* the layout's own playing mark: its picture (paused, the other if it has one), a line at the row's edge */
        if (g_look->list.mark_image) {
            const lv_image_dsc_t *mi = lay_picture(g_look, !S.now.playing && g_look->list.mark_paused ? g_look->list.mark_paused
                                                                                                        : g_look->list.mark_image);
            if (mi && lv_image_get_src(S.row_mimg[j]) != mi) lv_image_set_src(S.row_mimg[j], mi);
        }
        if (g_look->list.mark_edge) {
            fill(S.row_medge[j], sel ? on : mark);
            show(S.row_medge[j], S.slot_playing[j]);
        }
        /* the layout's boxes and pictures in this row: shown in their states */
        for (int k = 0; k < g_look->n && k < LAYOUT_MAX_DECOR; k++)
            lay_deco_apply(S.row_deco[j][k], g_look, &g_look->el[k], flags, &S.deco_file[j][k], S.slot_shown[j]);
    }
    S.colored_slot = sel_slot;
}

/* ---------- animation callbacks ---------- */

static int floor_div(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* Slot whose row is under the pill's centre right now (slot 0 is the spare row above). */
int slot_under_pill(void)
{
    return floor_div(S.pill_y - S.rows_off + ROW_PITCH / 2, ROW_PITCH) + 1;
}

void rows_box_place(void) { lv_obj_set_y(S.rows_box, -ROW_PITCH + S.rows_off); }

/* The rows' window: from below the graph, if the page has one, as many whole
 * rows down as the list k shows. Rows that don't fill the screen's height to
 * the pixel (a layout's 16 rows of 13 px leave 4) leave the rest empty: the
 * spare row below, there for scrolling, showed its top there. Where what is
 * left is less than the gap between rows (Fathom's own leave 2 px of 4), the
 * window goes to the foot: nothing of a row at rest is there. */
void rows_win_place(list_kind_t k)
{
    int room = AREA_H - S.geo.bottom - S.list_y0, h = rows_shown(k) * ROW_PITCH;
    lv_obj_set_y(S.rows_win, S.list_y0);
    lv_obj_set_height(S.rows_win, room - h < ROW_PITCH - ROW_H ? room : h);
}

static void anim_pill(void *var, int32_t v)
{
    (void)var;
    S.pill_y = quantize(v, S.pill_target);
    lv_obj_set_y(S.pill, S.list_y0 + S.pill_y);
    color_slots(slot_under_pill());
}

static void anim_rows(void *var, int32_t v)
{
    (void)var;
    S.rows_off = quantize(v, 0);
    rows_box_place();
    color_slots(slot_under_pill());  /* text under the pill is always the highlight colour */
}

void anim_run(lv_obj_t *var, lv_anim_exec_xcb_t cb, int from, int to, int ms)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, var);
    lv_anim_set_exec_cb(&a, cb);
    lv_anim_set_values(&a, from, to);
    lv_anim_set_duration(&a, ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

void stop_list_anims(void)
{
    lv_anim_delete(S.pill, anim_pill);
    lv_anim_delete(S.rows_box, anim_rows);
    /* (and the album lines' scrolling: put aside without a key, a set's animation went on
     * moving the shown set's labels by its slot) */
    for (int j = 0; j < SLOTS_MAX; j++)
        if (S.row_line[j]) lv_anim_delete(S.row_line[j], line_scroll_cb);
}

/* ---------- screen transitions ---------- */

/* What the ghost image shows between transitions. LVGL warns on a NULL source,
 * and the image must not keep pointing at a freed snapshot. */
static const uint16_t ghost_empty_px[1];
static const lv_image_dsc_t ghost_empty = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_RGB565, .w = 1, .h = 1, .stride = 2},
    .data = (const uint8_t *)ghost_empty_px,
    .data_size = sizeof ghost_empty_px,
};

static void ghost_free(void)
{
    if (S.ghost_buf) {
        lv_image_set_src(S.ghost, &ghost_empty);
        lv_image_cache_drop(S.ghost_buf);
        lv_draw_buf_destroy(S.ghost_buf);
        S.ghost_buf = NULL;
    }
    show(S.ghost, 0);
}

static void pending_free(void)
{
    if (S.pending) { lv_draw_buf_destroy(S.pending); S.pending = NULL; }
}

/* An object's place and opacity, set only where they differ: LVGL marks it to be drawn
 * again for every set, the same values too. Every OK and Back put the list at rest
 * (finish_transition, with no slide running), and the screen's copy for a slide's
 * picture (capture) first drew the whole list again: ~7 ms of an OK's 8 on the H2. */
static void at_rest(lv_obj_t *o, int y)
{
    if (lv_obj_get_style_x(o, 0) != 0 || lv_obj_get_style_y(o, 0) != y) lv_obj_set_pos(o, 0, y);
    if (lv_obj_get_style_opa(o, 0) != LV_OPA_COVER) lv_obj_set_style_opa(o, LV_OPA_COVER, 0);
}

static void layers_at_rest(void)
{
    at_rest(S.list, AREA_Y);
    at_rest(S.np, np_top());
    hdr_place();                          /* (Now Playing on the whole screen, up: the list's header under it goes) */
}

static void anim_transition(void *var, int32_t p);

/* `touch /tmp/fathom-slides`: each slide between screens (into Now Playing,
 * out of it, forward, back) says in the log how many frames it drew in how
 * long, its longest gap between two frames (and at which frame), and the
 * longest thing the UI's thread did meanwhile (ui_took). For finding what
 * makes a slide jerk on the H2 (the owner's report: Shuffle all with a 24/96
 * song over Bluetooth). Looked for at each slide's start: off, it costs nothing. */
static struct {
    int on, tr, frames, gap_at;
    long t0, last, gap, took_us;
    const char *took_what;
} g_slide;

static void slide_timing_start(trans_t tr)
{
    g_slide.on = access("/tmp/fathom-slides", F_OK) == 0;
    if (!g_slide.on) return;
    g_slide.tr = (int)tr;
    g_slide.frames = 0;
    g_slide.gap = g_slide.gap_at = 0;
    g_slide.t0 = g_slide.last = (long)clock_us();
    g_slide.took_what = NULL;
    g_slide.took_us = 0;
}

static void slide_timing_frame(void)
{
    if (!g_slide.on) return;
    long t = (long)clock_us();
    if (t - g_slide.last > g_slide.gap) { g_slide.gap = t - g_slide.last; g_slide.gap_at = g_slide.frames; }
    g_slide.last = t;
    g_slide.frames++;
}

static void slide_timing_end(const char *how)
{
    if (!g_slide.on) return;
    g_slide.on = 0;
    static const char *const NAME[] = {"none", "forward", "back", "into Now Playing", "out of Now Playing"};
    int k = g_slide.tr >= 0 && g_slide.tr < 5 ? g_slide.tr : 0;
    fprintf(stderr, "slide %s: %d frames in %ld ms (%s), longest gap %ld ms before frame %d; longest on the UI's thread: %s %ld ms\n",
            NAME[k], g_slide.frames, ((long)clock_us() - g_slide.t0) / 1000, how, g_slide.gap / 1000, g_slide.gap_at,
            g_slide.took_what ? g_slide.took_what : "-", g_slide.took_us / 1000);
}

/* Jump any running transition to its end state. */
static void finish_transition(void)
{
    if (S.tr != TR_NONE) {
        lv_anim_delete(S.ghost, anim_transition);
        slide_timing_end("cut short");
    }
    S.tr = TR_NONE;
    ghost_free();
    layers_at_rest();
}

void ui_test_at_rest(void) { finish_transition(); }

static void transition_done(lv_anim_t *a)
{
    (void)a;
    slide_timing_end("to its end");
    S.tr = TR_NONE;
    ghost_free();
    layers_at_rest();
}

static int dim_at(int p)   /* covered layer opacity for progress p (0..1024) towards covered */
{
    int opa = 255 - UNDER_DIM * p / 1024;
    return T()->motion_stepped ? 255 - (255 - opa) / 32 * 32 : opa;
}

/* p goes 0..1024. The "live" layer is the real new screen; the ghost is the old one. */
static void anim_transition(void *var, int32_t p)
{
    (void)var;
    slide_timing_frame();
    switch (S.tr) {
    case TR_FORWARD:   /* new level on top, sliding in from the right */
        lv_obj_set_x(S.list, quantize(UI_W * (1024 - p) / 1024, 0));
        lv_obj_set_x(S.ghost, quantize(-UNDER_SHIFT * p / 1024, -UNDER_SHIFT));
        lv_obj_set_style_opa(S.ghost, dim_at(p), 0);
        break;
    case TR_BACK:      /* old level on top, sliding out to the right */
        lv_obj_set_x(S.ghost, quantize(UI_W * p / 1024, UI_W));
        lv_obj_set_x(S.list, quantize(-UNDER_SHIFT * (1024 - p) / 1024, 0));
        lv_obj_set_style_opa(S.list, dim_at(1024 - p), 0);
        break;
    case TR_NP_IN: {   /* Now Playing slides up over the list (on the whole screen: over its header too; with the
                        * header at the screen's foot, out from behind it) */
        int top = np_top(), h = np_h();
        lv_obj_set_y(S.np, top + quantize(h * (1024 - p) / 1024, 0));
        lv_obj_set_style_opa(S.ghost, dim_at(p), 0);
        break;
    }
    case TR_NP_OUT: {  /* Now Playing slides down, revealing the list (behind the header, when that is at the foot) */
        int top = S.ghost_top, h = S.ghost_buf ? (int)S.ghost_buf->header.h : UI_H - top;
        lv_obj_set_y(S.ghost, top + quantize(h * p / 1024, h));
        lv_obj_set_style_opa(S.list, dim_at(1024 - p), 0);
        break;
    }
    default: break;
    }
}

/* Something over the screen (a toast, the letter of a fast spin, the volume): a
 * copy of the screen would carry it, sliding away under the live one */
static int top_layer_busy(void)
{
    lv_obj_t *layers[2] = {lv_layer_top(), lv_layer_sys()};
    for (int k = 0; k < 2; k++)
        for (uint32_t i = 0; layers[k] && i < lv_obj_get_child_count(layers[k]); i++)
            if (!lv_obj_has_flag(lv_obj_get_child(layers[k], (int32_t)i), LV_OBJ_FLAG_HIDDEN)) return 1;
    return 0;
}

/* `what` as it is on the screen now, copied from what was drawn (the platform's
 * screen_copy): the list or Now Playing at rest, the whole width, nothing over it.
 * NULL where that isn't sure to be what lv_snapshot would draw. */
static lv_draw_buf_t *capture_copy(lv_obj_t *what, int was_moving)
{
    if (!S.hooks.screen_copy || was_moving || top_layer_busy()) return NULL;
    /* (over the list on the screen, not in its picture: Find cover's screen; a footer that
     * lets the list show through it: an opaque one covers its copy as the list slides) */
    if (!lv_obj_has_flag(S.cf, LV_OBJ_FLAG_HIDDEN)) return NULL;
    if (what == S.list && !lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN) && lv_obj_get_style_bg_opa(S.foot, 0) < LV_OPA_COVER)
        return NULL;
    lv_area_t a;
    lv_obj_get_coords(what, &a);
    int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    if (a.x1 != 0 || w != UI_W || a.y1 < 0 || a.y2 >= UI_H || h <= 0 ||
        lv_obj_get_style_opa(what, 0) != LV_OPA_COVER)
        return NULL;
    long t0 = capture_check() ? (long)clock_us() : 0;
    lv_refr_now(NULL);                    /* (what was due drawn first: the screen's buffer is the screen) */
    long t1 = t0 ? (long)clock_us() : 0;
    lv_draw_buf_t *b = lv_draw_buf_create((uint32_t)w, (uint32_t)h, LV_COLOR_FORMAT_RGB565, 0);
    long t2 = t0 ? (long)clock_us() : 0;
    if (b && S.hooks.screen_copy(a.y1, h, (uint16_t *)(void *)b->data, (int)b->header.stride) == 0) {
        if (t0) fprintf(stderr, "capture: drawing what was due %ld us, the buffer %ld us, the copy %ld us\n",
                        t1 - t0, t2 - t1, (long)clock_us() - t2);
        return b;
    }
    if (b) lv_draw_buf_destroy(b);
    return NULL;
}

/* Snapshot what is on screen now, before a key changes it. Copied from the screen
 * where the platform can (a millisecond); drawn again otherwise (lv_snapshot: the
 * list or Now Playing drawn whole, about half of an OK's or Back's own work, for
 * every one, though most don't slide: a letter typed, a setting, Back at Home). */
void capture(void)
{
    int was_moving = S.tr != TR_NONE;
    finish_transition();
    pending_free();
    lv_obj_update_layout(S.scr);
    lv_obj_t *what = S.now_playing_view ? S.np : S.list;
    int check = capture_check();
    long t0 = check ? (long)clock_us() : 0;
    S.pending = capture_copy(what, was_moving);
    long t1 = check ? (long)clock_us() : 0;
    if (S.pending && check) {             /* (both, compared: the copy must be the drawing) */
        long ts = (long)clock_us();
        lv_draw_buf_t *d = lv_snapshot_take(what, LV_COLOR_FORMAT_RGB565);
        int same = d && d->header.w == S.pending->header.w && d->header.h == S.pending->header.h;
        long diff = 0;
        for (uint32_t y = 0; same && y < d->header.h; y++)
            for (uint32_t x = 0; x < d->header.w; x++)
                diff += ((const uint16_t *)(const void *)(d->data + y * d->header.stride))[x] !=
                        ((const uint16_t *)(const void *)(S.pending->data + y * S.pending->header.stride))[x];
        fprintf(stderr, "capture: copied in %ld us, drawn in %ld us; the copy %s the drawing (%ld pixels differ)\n",
                t1 - t0, (long)clock_us() - ts, same && !diff ? "is" : "is NOT", same ? diff : -1L);
        if (d) lv_draw_buf_destroy(d);
    }
    if (!S.pending) {
        S.pending = lv_snapshot_take(what, LV_COLOR_FORMAT_RGB565);
        if (check) fprintf(stderr, "capture: drawn in %ld us (not copied)\n", (long)clock_us() - t1);
    }
    S.pending_top = S.now_playing_view ? np_top() : AREA_Y;
}

void start_transition(trans_t tr)
{
    if (!S.pending) return;               /* no snapshot: just show the new screen */
    S.ghost_buf = S.pending;
    S.pending = NULL;
    lv_image_set_src(S.ghost, S.ghost_buf);
    S.ghost_top = S.pending_top;
    lv_obj_set_pos(S.ghost, 0, S.ghost_top);
    lv_obj_set_style_opa(S.ghost, LV_OPA_COVER, 0);
    show(S.ghost, 1);
    S.tr = tr;

    /* stacking: whichever layer moves over the other goes on top */
    if (tr == TR_FORWARD) { lv_obj_move_background(S.ghost); lv_obj_move_foreground(S.list); }
    else if (tr == TR_NP_IN) { lv_obj_move_background(S.ghost); lv_obj_move_foreground(S.np); }
    else lv_obj_move_foreground(S.ghost);
    /* a theme's footer: over the list and its snapshot as they slide (it stays still), and over the list
     * after (a forward slide brought the list to the front, over it: the footer was left hidden behind it);
     * under Now Playing as it slides in, and under its snapshot as it slides out */
    if (tr != TR_NP_IN) {
        lv_obj_move_foreground(S.foot);
        if (tr == TR_NP_OUT) lv_obj_move_foreground(S.ghost);
    }
    lv_obj_move_foreground(S.header);
    /* Now Playing on the whole screen: over the header, sliding up or down */
    if (tr == TR_NP_IN && np_whole()) lv_obj_move_foreground(S.np);
    if (tr == TR_NP_OUT && (int)S.ghost_buf->header.h == UI_H) lv_obj_move_foreground(S.ghost);
    hdr_place();                          /* (the list's header under it while it slides up) */

    slide_timing_start(tr);
    anim_transition(NULL, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, S.ghost);
    lv_anim_set_exec_cb(&a, anim_transition);
    lv_anim_set_values(&a, 0, 1024);
    lv_anim_set_duration(&a, (tr == TR_NP_IN || tr == TR_NP_OUT) ? DUR_SHEET : DUR_PUSH);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_completed_cb(&a, transition_done);
    lv_anim_start(&a);
}

/* ---------- rendering ---------- */

/* Pixel Pastel's icon k drawn into px, each cell of its grid `cell` screen pixels a side */
static void pixel_icon_draw(uint8_t *px, int k, int cell)
{
    int n = PIXEL_ICON_GRID * cell;
    for (int y = 0; y < n; y++)
        for (int x = 0; x < n; x++)
            px[y * n + x] = (PIXEL_ICONS[k][y / cell] >> (PIXEL_ICON_GRID - 1 - x / cell)) & 1 ? 255 : 0;
}

/* Now Playing's radio sign for pixel themes: the icon drawn at a whole
 * number of pixels per cell, so its edges stay sharp (scaling the small one
 * smears them). */
#define PIXEL_BIG_CELL 8
static const lv_image_dsc_t *pixel_icon_big(int k)
{
    enum { PX = PIXEL_ICON_GRID * PIXEL_BIG_CELL };
    static uint8_t px[PX * PX];
    static lv_image_dsc_t dsc;
    static int made = -1;
    if (k < 0 || k >= PIXEL_ICON_N) return NULL;
    if (made != k) {
        pixel_icon_draw(px, k, PIXEL_BIG_CELL);
        image_dsc(&dsc, LV_COLOR_FORMAT_A8, PX, PX, px, PX * PX);
        made = k;
        lv_image_cache_drop(&dsc);
    }
    return &dsc;
}

/* A podcast episode on the card: an arrow down onto a line, 12 px, tinted
 * like the meta beside it (drawn: the themes' fonts share no such sign) */
const lv_image_dsc_t *on_card_mark(void)
{
    static const char *const MARK_ROWS[MARK_PX] = {
        ".....XX.....", ".....XX.....", ".....XX.....", ".....XX.....",
        ".XX..XX..XX.", "..XX.XX.XX..", "...XXXXXX...", "....XXXX....",
        ".....XX.....", "............", ".XXXXXXXXXX.", ".XXXXXXXXXX.",
    };
    static uint8_t px[MARK_PX * MARK_PX];
    static lv_image_dsc_t dsc;
    if (!dsc.data) {
        for (int y = 0; y < MARK_PX; y++)
            for (int x = 0; x < MARK_PX; x++) px[y * MARK_PX + x] = MARK_ROWS[y][x] == 'X' ? 255 : 0;
        image_dsc(&dsc, LV_COLOR_FORMAT_A8, MARK_PX, MARK_PX, px, sizeof px);
    }
    return &dsc;
}

/* A Home item's icon in Pixel Pastel: its 10 px drawing at 2x, as an alpha
 * image the row tints like text (image recolor). Built on first use. */
const lv_image_dsc_t *pixel_icon(int k)
{
    enum { PX = PIXEL_ICON_GRID * PIXEL_ICON_SCALE };
    static uint8_t px[PIXEL_ICON_N][PX * PX];
    static lv_image_dsc_t dsc[PIXEL_ICON_N];
    if (k < 0 || k >= PIXEL_ICON_N) return NULL;
    if (!dsc[k].data) {
        pixel_icon_draw(px[k], k, PIXEL_ICON_SCALE);
        image_dsc(&dsc[k], LV_COLOR_FORMAT_A8, PX, PX, px[k], PX * PX);
    }
    return &dsc[k];
}

void utf8_of(uint32_t c, char out[5])
{
    out[utf8_encode(c, out)] = 0;
}

/* Lists of the UI's own words (menus, settings), translated; not the music's
 * (albums, artists, songs...), radio stations, devices or networks. */
int ui_text_list(list_kind_t k)
{
    switch (k) {
    case L_HOME: case L_HOME_EDIT: case L_HISTORY: case L_SETTINGS: case L_WIFI_ASK: case L_UPD_ASK:
    case L_EQ_EDIT: case L_EQ_BAND: case L_THEME_EDIT: case L_THEME_COLOURS: case L_PODCASTS: case L_SHARE: case L_SSH: case L_ABOUT: case L_CONTEXT: case L_USB_ASK: case L_UPDATE:
    case L_UNINSTALL: case L_PACKS:
    case L_RDIR: case L_RDIR_GENRES: case L_BATTERY: case L_BAT_SPAN:
        return 1;
    default:
        return 0;
    }
}

/* Settings > Interface > Covers in lists (display.covers: 1 Albums, the default; 2 Songs):
 * in every list of albums (an artist's, a genre's, Recently added...) each
 * album's cover before it, in place of the year; in every list of songs (an
 * album's, playlists, Favourites, History, the play queue...) each song's
 * album's, the length kept */
int covers_in(list_kind_t k)
{
    int v = settings_get_int("display.covers", UI_COVERS_DEFAULT);
    if (!cov_px()) return 0;                       /* (rows too low for one, even shrunk) */
    return (is_album_list(k) && (v & 1)) || ((is_track_list(k) || k == L_QUEUE) && (v & 2));
}

/* A layout's rows' pictures: px, 0 none ([list] cover = no, or rows too low for one); as cov_px for the look in use */
static int look_cov_px(const layout_t *l)
{
    int w, h;
    if (l->list.no_covers) return 0;
    layout_cell(l, &w, &h);
    return layout_cover_px(l->list.cover, h - l->list.gap);
}

/* What Settings > Interface > Covers in lists can change in the theme in use:
 * UI_COVERS_ALBUMS (lists of albums: not when they are a grid, which has its
 * covers always), UI_COVERS_SONGS, UI_COVERS_STATIONS (Radio's and Podcasts'
 * pictures); 0, nothing: the theme's lists have no covers, and the setting
 * says so rather than change what can't be seen */
int covers_theme_parts(void)
{
    return (!grid_layout() && look_cov_px(look_of(L_ALBUMS)) ? UI_COVERS_ALBUMS : 0) |
           (look_cov_px(look_of(L_TRACKS)) ? UI_COVERS_SONGS : 0) | (look_cov_px(look_of(L_RADIO)) ? UI_COVERS_STATIONS : 0);
}

/* Podcasts and Radio: each show's or station's picture before its name, the
 * size of an album's cover in a list (one without: the list's icon in its
 * place). Not with Covers in lists off. */
int thumbs_in(list_kind_t k)
{
    return (k == L_PODCASTS || k == L_RADIO) && cov_px() && settings_get_int("display.covers", UI_COVERS_DEFAULT) != 0;
}

/* A layout's "number = yes": the lists whose rows are numbered, those that are a
 * list of things (the library's, the queue, a show's episodes, chapters); not
 * Home, Settings, menus, Search, nor Radio's and Podcasts' own pages (their
 * first rows are things to do) */
static int numbered_in(const level_t *l)
{
    return library_backed(l->kind) || l->kind == L_QUEUE || l->kind == L_POD_CHAPTERS || (l->kind == L_POD_SHOW && S.pod_ne > 0);
}

/* ...the numbers' column on this page: as wide as n's digits, each the font's widest (0: none) */
int num_col(const level_t *l, int n)
{
    static const lv_font_t *f;
    static int gen = -1, dw;
    if (!S.row_num[0] || n <= 0 || !numbered_in(l)) return 0;
    if (f != ROW_VFONT || gen != S.theme_gen) {
        f = ROW_VFONT;
        gen = S.theme_gen;
        dw = 0;
        for (char d[2] = "0"; d[0] <= '9'; d[0]++)
            if (text_w(d, f) > dw) dw = text_w(d, f);
    }
    int digits = 1;
    for (int v = n; v >= 10; v /= 10) digits++;
    return digits * dw;
}

/* Settings: a row that opens a page or a list of its own (where Play on the
 * others changes them in place): it ends in an arrow. */
int row_opens(const level_t *l, int i)
{
    switch (l->kind) {
    case L_SETTINGS: return 1;
    case SETTING_PAGES:
        switch (setting_at(l, i)) {
        case ST_THEME: case ST_HOME_SCREEN: case ST_EQ: case ST_BT: case ST_WIFI: case ST_N_UNREAD: case ST_PACKS: return 1;
        case ST_BATTERY: return S.hooks.battery_report != NULL;
        case ST_OUTPUT: return S.hooks.signal_path != NULL;
        default: return 0;
        }
    case L_ABOUT: {
        int r = about_row(i);
        return r == AB_WHATSNEW || r == AB_TIPS || r == AB_CHECK || r == AB_UNINSTALL ||
               (r == AB_INFO && !strcmp(S.about_lbl[i], "Clock") && S.hooks.clock_set != NULL);
    }
    /* Wi-Fi: a network that's new and has a password opens the screen to
     * type it (a saved or an open one is joined where it is). Nothing on
     * Bluetooth's, the network drive's or SSH's pages opens anything: their
     * rows act in place (Find headphones lists what it finds on its page). */
    case L_WIFI: {
        int net;
        if (!S.hooks.wifi_do || wifi_row(i, &net) != WR_NET || net >= S.wifi_n) return 0;
        return S.wifi[net].secured && S.wifi[net].secured != UI_WIFI_WPA3_ONLY
               && !S.wifi[net].saved && !S.wifi[net].connected;
    }
    default: return 0;
    }
}

int row_opens_more(const level_t *l, int i)
{
    if (i < 0) return 0;
    int64_t id = library_backed(l->kind) && i < l->items.n ? l->items.ids[i] : -1;
    switch (l->kind) {
    case L_HOME:                       /* all but Now playing and the two shuffles */
        if (i >= S.home_n) return 0;
        return S.home[i] != H_NOWPLAYING && S.home[i] != H_SHUFFLE && S.home[i] != H_SHUFFLE_ALBUMS;
    case L_ALBUMS: case L_ARTIST_ALBUMS: case L_RECENT_ADDED: case L_GENRE_ALBUMS: case L_YEAR_ALBUMS:
    case L_GENRES: case L_COMPOSERS: case L_COMPOSER_ALBUMS: case L_YEARS: case L_ALBUM_ARTISTS: case L_ARTISTS:
    case L_CREDIT_ALBUMS: case L_PLAYLISTS:
        return i < l->items.n;
    case L_FOLDER: return id < 0 && i < l->items.n;   /* a folder (a song plays) */
    case L_HISTORY: case L_FAV_MENU: case L_RDIR_GENRES: return 1;
    case L_RADIO: return i == 0;       /* Find stations (a station plays) */
    case L_RDIR: return i != RD_MENU_RANDOM;   /* (a random station plays) */
    case L_RDIR_COUNTRIES: return i < S.rd_cty_n;
    case L_PODCASTS: return i <= S.pod_n;   /* Find podcasts, and each show its episodes */
    case L_SEARCH: {                   /* an artist found, an album found (a song plays) */
        if (i < 1) return 0;
        int64_t rid;
        return search_kind(i - 1, &rid) < 2 && rid >= 0;
    }
    default: return row_opens(l, i);   /* Settings' pages: what ends in an arrow */
    }
}

/* A page with such rows: the arrow has a column of its own there, kept free
 * on the other rows, so their values end where the arrowed rows' do ("Off"
 * over "Off >", not under its arrow). */
int arrow_page(const level_t *l, int n)
{
    switch (l->kind) {
    case L_SETTINGS: case SETTING_PAGES: case L_ABOUT: case L_WIFI:
        for (int i = 0; i < n; i++)
            if (row_opens(l, i)) return 1;
        return 0;
    default: return 0;
    }
}

/* [icon_images]: the name of each of Fathom's icons (a Home item's number, then the update's, the smart
 * playlist's and the moving item's, as pixel_icons.h numbers them) */
_Static_assert(PIXEL_MOVE + 1 == PIXEL_ICON_N, "an [icon_images] name for each icon");
static const uint8_t ICON_IMAGE_OF[PIXEL_ICON_N] = {
    [H_NOWPLAYING] = LII_now_playing, [H_SHUFFLE] = LII_shuffle, [H_SEARCH] = LII_search, [H_ALBUMS] = LII_albums,
    [H_ARTISTS] = LII_artists, [H_ALBUM_ARTISTS] = LII_album_artists, [H_SONGS] = LII_songs, [H_PLAYLISTS] = LII_playlists,
    [H_FAVOURITES] = LII_favourites, [H_RECENT_ADDED] = LII_recent, [H_HISTORY] = LII_history, [H_RADIO] = LII_radio,
    [H_SETTINGS] = LII_settings, [H_GENRES] = LII_genres, [H_COMPOSERS] = LII_composers, [H_YEARS] = LII_years,
    [H_FOLDERS] = LII_folders, [H_PODCASTS] = LII_podcasts, [H_SHUFFLE_ALBUMS] = LII_shuffle_albums,
    [H_UPDATE] = LII_update, [PIXEL_SMART] = LII_smart_playlist, [PIXEL_MOVE] = LII_moving};

const lv_image_dsc_t *icon_picture(const layout_t *l, int pic)
{
    return pic >= 0 && pic < PIXEL_ICON_N ? lay_picture(l, l->icon_image[ICON_IMAGE_OF[pic]]) : NULL;
}

/* ...a row's: one that fits it (LAYOUT_ICON_IMAGE_W_MAX across, the row's height down), or NULL */
static const lv_image_dsc_t *row_icon_picture(int pic)
{
    const lv_image_dsc_t *d = g_look->list.no_icons ? NULL : icon_picture(g_look, pic);
    return d && (int)d->header.w <= LAYOUT_ICON_IMAGE_W_MAX && (int)d->header.h <= ROW_H ? d : NULL;
}

/* The rows' icons' column: ICON_W, or as wide as the layout's widest picture that fits a row (the names
 * in line, whichever icons have pictures). Worked out once for a layout. */
static int icon_col(void)
{
    static const layout_t *look;
    static int gen = -1, w = ICON_W;
    if (look == g_look && gen == S.theme_gen) return w;
    look = g_look;
    gen = S.theme_gen;
    w = ICON_W;
    for (int k = 0; k < PIXEL_ICON_N; k++) {
        const lv_image_dsc_t *d = row_icon_picture(k);
        if (d && (int)d->header.w > w) w = (int)d->header.w;
    }
    return w;
}

static void recolor_opa_if(lv_obj_t *o, lv_opa_t opa)
{
    if (lv_obj_get_style_image_recolor_opa(o, 0) != opa) lv_obj_set_style_image_recolor_opa(o, opa, 0);
}

/* A row's icon column: Home's items (and Settings > Interface > Home screen items)
 * an icon each, Playlists' smart ones and yours, Search's kinds of result, a show or
 * station without a picture (blank); the playing mark in its place on the row that
 * plays (the equalizer, the dot, the layout's picture), centred in the icons' column.
 * *x moves past it. */
void slot_icon(const level_t *l, int i, int j, int playing, int blank, int *x)
{
    /* the playing mark ([list] mark = no: none, the row's colour in its current state tells it) */
    int marked = playing && !g_look->list.no_mark;
    const lv_image_dsc_t *mimg = marked ? lay_picture(g_look, g_look->list.mark_image) : NULL;   /* (the layout's picture for it) */
    int eq = marked && T()->playing_equalizer && !mimg;
    int hid = l->kind == L_HOME ? S.home[i] : l->kind == L_HOME_EDIT ? S.home_order[i] : -1;
    if (hid == H_PACKS) hid = H_UPDATE;        /* (the offer of packs: the update's icon) */
    uint32_t cp = hid < 0 ? 0 : hid == H_UPDATE ? UPDATE_ICON : HOME_ICON[hid];
    int pic = hid;
    if (l->kind == L_PLAYLISTS && i < l->items.n) {      /* Playlists: smart ones apart from yours */
        int smart = l->items.ids[i] < 0;
        cp = smart ? SMART_ICON : HOME_ICON[H_PLAYLISTS];
        pic = smart ? PIXEL_SMART : H_PLAYLISTS;
    }
    if (l->kind == L_SEARCH) {                 /* Search: Home's icon for what each result is, and its own on the typing row */
        int64_t rid;
        int kind = i > 0 ? search_kind(i - 1, &rid) : -1;
        pic = i == 0 ? H_SEARCH : kind == 0 ? H_ARTISTS : kind == 1 ? H_ALBUMS : H_SONGS;
        cp = HOME_ICON[pic];
    }
    if (l->kind == L_HOME_EDIT && S.moving && i == l->sel) { cp = MOVE_ICON; pic = PIXEL_MOVE; }   /* (being moved: arrows up and down) */
    if (blank) {                               /* Podcasts, Radio: a row without a picture: Search's icon to find some, else the list's own */
        pic = i == 0 ? H_SEARCH : l->kind == L_RADIO ? H_RADIO : H_PODCASTS;
        cp = HOME_ICON[pic];
    }
    /* the layout's own picture for it ([icon_images]), where it fits the row: in place of Fathom's */
    const lv_image_dsc_t *own = row_icon_picture(pic);
    /* (an icon only in a row as high as it is: a layout's low rows go without) */
    /* ([list] icons = no: rows of text alone) */
    int pix = !own && pic >= 0 && !g_look->list.no_icons && T()->icons_pixel && PIXEL_ICON_GRID * PIXEL_ICON_SCALE <= ROW_H;
    int glyph = !own && pic >= 0 && !g_look->list.no_icons && !T()->icons_pixel && S.f->icon && (ROW_H >= 38 || lv_font_get_line_height(S.f->icon) <= ROW_H + 4);
    int col = pix || glyph || blank || own;   /* (a picture's place kept, icon or not: the names in line) */
    int colw = blank ? S.cov_size : icon_col();   /* (the pictures' column: the icon in its middle) */
    for (int k = 0; k < 3; k++) {          /* three bars, 11 px across */
        show(S.row_eq[j][k], eq);
        lv_obj_set_x(S.row_eq[j][k], *x + (col ? (colw - 11) / 2 : 0) + k * 4);
    }
    lv_obj_set_x(S.row_dot[j], *x + (col ? (colw - 8) / 2 : 0));
    show(S.row_mimg[j], mimg != NULL);
    if (mimg) {
        int iw = (int)mimg->header.w, ih = (int)mimg->header.h;
        lv_obj_set_pos(S.row_mimg[j], *x + (col ? (colw - iw) / 2 : 0), (ROW_H - ih) / 2);
    }
    show(S.row_icon[j], glyph && !marked);
    show(S.row_picon[j], (pix || own) && !marked);
    if (own && !marked) {                      /* (tint = no: as it is; yes: in the icons' colour, color_slots) */
        if (lv_image_get_src(S.row_picon[j]) != own) lv_image_set_src(S.row_picon[j], own);
        recolor_opa_if(S.row_picon[j], g_look->icon_tint ? LV_OPA_COVER : LV_OPA_TRANSP);
        set_x_if(S.row_picon[j], *x + (colw - (int)own->header.w) / 2);
    }
    if (glyph && !marked) {
        char u[5];
        utf8_of(cp, u);
        set_text(S.row_icon[j], u);
        set_x_if(S.row_icon[j], *x + (colw - ICON_W) / 2);
    }
    if (pix && !marked) {
        const lv_image_dsc_t *img = pixel_icon(pic);
        if (lv_image_get_src(S.row_picon[j]) != img) lv_image_set_src(S.row_picon[j], img);
        recolor_opa_if(S.row_picon[j], LV_OPA_COVER);
        set_x_if(S.row_picon[j], *x + (colw - PIXEL_ICON_GRID * PIXEL_ICON_SCALE) / 2);
    }
    if (col) *x += colw + ICON_GAP;
    else if (mimg) *x += (int)mimg->header.w + 6;
    else if (eq) *x += 18;
    else if (marked) *x += 14;
    /* a list to pick one from (themes, EQs): the mark's room on every row,
     * so the one marked doesn't stand in from the others */
    else if ((l->kind == L_THEMES || l->kind == L_EQ) && !g_look->list.no_mark) {
        const lv_image_dsc_t *mp = lay_picture(g_look, g_look->list.mark_image);
        *x += mp ? (int)mp->header.w + 6 : T()->playing_equalizer ? 18 : 14;
    }
}

/* Two fills of a list the same, field by field (a memcmp would see the padding
 * too); ignore_place: but for which rows show and which is selected (top, sel) */
static int sig_equal(const struct fill_sig *a, const struct fill_sig *b, int ignore_place)
{
    return a->l == b->l && a->kind == b->kind && a->parent == b->parent && a->parent2 == b->parent2 &&
           a->track == b->track && a->album == b->album && a->ids == b->ids && a->n == b->n &&
           (ignore_place || (a->top == b->top && a->sel == b->sel)) &&
           a->active == b->active && a->moving == b->moving && a->theme_gen == b->theme_gen &&
           a->lib_gen == b->lib_gen;
}

static void render_list(render_mode_t mode)
{
    level_t *l = &S.stack[S.depth - 1];
    int grid = grid_on(l);
    if (!grid) grid_leave();
    if (l->kind != L_THEMES) themes_preview_render(l);   /* (a theme's preview: on the theme list alone) */
    if (l->kind == L_HOME && g_tiles.box) { render_tiles(mode); return; }   /* (a theme's Home as tiles) */
    tiles_leave();
    if (grid) { render_grid(mode); return; }   /* (a theme's albums as a grid) */
    if (look_of(l->kind) != g_look) {      /* a list with rows of its own (a theme's Home): the rows made for it */
        int say = capture_check();
        long tb = ui_timing() || say ? (long)clock_us() : 0;
        look_set(look_of(l->kind));
        rows_build();
        if (tb && ui_timing()) ui_took("the rows made again", (long)clock_us() - tb);
        if (say) fprintf(stderr, "rows: for another layout in %ld us (%d shown again so far)\n", (long)clock_us() - tb, g_rows_reused);
    }
    if (l->kind == L_BLUETOOTH || l->kind == L_QUICK) bt_look();   /* (what these pages show: as it is now) */
    if (l->kind == L_WIFI || l->kind == L_QUICK) wifi_look();
    int n = list_count(l);
    /* Settings > Bluetooth, Audio changed: Bluetooth started again and its
     * rows are back, so the selection goes back to Audio (it was on the one
     * row left meanwhile). Here, where the page is drawn every second: the
     * H2 doesn't always say "changed" at the moment the rows return. */
    if (l->kind != L_BLUETOOTH) S.bt_back_to = S.bt_back_gone = 0;
    else if (S.bt_back_to && n <= S.bt_back_to) S.bt_back_gone = 1;     /* (its rows have gone: only then are they "back") */
    else if (S.bt_back_to && S.bt_back_gone) {
        l->sel = S.bt_back_to;
        S.bt_back_to = S.bt_back_gone = 0;
    }
    queue_move_follow(l);
    /* A list that got shorter by itself (the queue when the song ends, your
     * stations after one is removed from Now Playing, Library without its
     * "Files not read"): the selection comes back onto its last row. Left
     * past the end, <Play> and <Menu> did nothing. */
    if (l->sel >= n) l->sel = n ? n - 1 : 0;
    if (l->sel < l->top) l->top = l->sel;
    int rows = rows_shown(l->kind);
    if (l->sel >= l->top + rows) l->top = l->sel - rows + 1;
    /* never rows left empty below the last (the owner's report: Home at Settings in Tagged's
     * tiles, two a row, then Side B's five rows: three items and two empty rows) */
    if (l->top > n - rows) l->top = n > rows ? n - rows : 0;
    if (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND) eqg_render();   /* the curve and the selected band */
    if (is_theme_page(l->kind)) the_preview();     /* the theme as it is now */

    char head[136];   /* "‹ " and a title of up to 127 bytes */
    level_head(l, head, sizeof head);
    hdr_title(head);

    int new_level = S.depth != S.last_depth || l->kind != S.last_kind || l->parent != S.last_parent;
    int top_delta = l->top - S.last_top;
    int target = (l->sel - l->top) * ROW_PITCH;

    /* Once a second a library list that shows the same rows needs none read
     * again: that's SQLite's code and the card, every second. (What a key or a
     * change asks for is always read.) */
    struct fill_sig sig = {
        .l = l, .kind = l->kind, .parent = l->parent, .parent2 = l->parent2,
        .track = S.now.track.id, .album = S.now.track.album_id, .ids = l->items.ids, .n = n,
        .top = l->top, .sel = l->sel, .active = S.now.active, .moving = S.moving,
        .theme_gen = S.theme_gen, .lib_gen = S.lib_gen,
    };
    int same = S.ticking && library_backed(l->kind) && sig_equal(&sig, &S.fill_sig, 0);
    /* scrolled, and nothing else: the rows still shown moved with what they show, the new ones filled */
    int d = sig.top - S.fill_sig.top;
    /* (a step of the wheel changes nothing a row says: only which rows show, and which is selected) */
    int wheel_only = g_wheel_step && !g_rows_full && library_backed(l->kind) && !S.moving && S.fill_sig.l &&
                     (g_cov || (!covers_in(l->kind) && !thumbs_in(l->kind))) &&   /* (covers' memory not taken: a fill takes it) */
                     sig_equal(&sig, &S.fill_sig, 1);
    g_words_sig = &sig;                        /* (the words its rows are filled with kept under it) */
    if (!same && wheel_only && d == 0) {
        same = 1;                                  /* the selection moved on the page: the rows as they are */
    } else if (!same && wheel_only && rows_move(d)) {
        long tf = g_scroll.on ? (long)clock_us() : 0;
        struct page_ctx c;
        page_ctx_of(l, n, &c);
        int ad = d < 0 ? -d : d;
        for (int k = 0; k < ad; k++) fill_slot(l, n, d > 0 ? SLOTS - ad + k : k, &c);
        S.colored_slot = -1;                       /* (the rows under the pill are others now) */
        g_rows_moved++;
        if (tf) { g_scroll.fill_us += (long)clock_us() - tf; g_scroll.shifts++; }
        if (covers_in(l->kind)) covers_ahead(l, n);
    } else if (!same) {
        long tf = g_scroll.on ? (long)clock_us() : 0;
        fill_slots(l, n);
        if (tf) { g_scroll.fill_us += (long)clock_us() - tf; g_scroll.refills++; }
        if (covers_in(l->kind)) covers_ahead(l, n);
    }
    g_words_sig = NULL;
    S.fill_sig = sig;
    pane_render(l);                            /* (Home's [pane]: what it shows; hidden on the other lists) */
    if (l->kind == L_THEMES) themes_preview_render(l);   /* (the selected theme's own preview, if it has one) */
    show(S.pill, n > 0);
    /* A list longer than the screen: a thin bar in the right margin (every
     * turn of the wheel moves it). Not on the pages with a graph over their rows. */
    int long_list = rows == ROWS && n > rows && !g_look->list.sb_hide;
    show(S.posbar, long_list);
    if (long_list) posbar_place(S.posbar, g_look, rows, n, l->sel, S.geo.bottom);
    /* A typing screen with nothing under its row (nothing typed yet, nothing
     * found, a name or a password being typed): how the wheel types, where
     * the results would be */
    int typing_alone = n == 1 && is_typing_row(l, 0);
    show(S.empty, n == 0 || typing_alone);
    static int empty_dy = -10;                 /* (moved only when it changes: an idle list isn't redrawn) */
    int dy = typing_alone ? ROW_H / 2 : -10;
    if (dy != empty_dy) {
        lv_obj_align(S.empty, LV_ALIGN_CENTER, 0, dy);
        empty_dy = dy;
    }
    if (typing_alone) {
        char help[320];
        /* typed, and nothing has it: how to mend what's typed (the whole of
         * the help under "Nothing found" is taller than the screen in a pixel font) */
        if (l->kind == L_SEARCH && S.entry[0] && S.found.failed)   /* (the library busy or short of memory) */
            snprintf(help, sizeof help, "%s", tr("Couldn't search the library: type or delete a letter to try again"));
        else if (l->kind == L_SEARCH && S.entry[0])
            snprintf(help, sizeof help, "%s\n\n%s", tr("Nothing found"), tr("<Back> deletes, <Prev> and <Next> move the cursor."));
        else
            snprintf(help, sizeof help, "%s",
                     tr(l->kind == L_WIFI_PASS
                            ? "Scroll the wheel, <Play> types, <Menu> skips to a A 0 !, Join is just before a, <Back> deletes."
                        : l->kind == L_SEARCH
                            ? "Scroll the wheel, <Play> types, <Menu> goes to the results, <Back> deletes, <Prev> and <Next> move the cursor."
                        : l->kind == L_RENAME
                            ? "Scroll the wheel, <Play> types, <Menu> when done, <Back> deletes, <Prev> and <Next> move the cursor."
                            : "Scroll the wheel, <Play> types, <Menu> searches, <Back> deletes, <Prev> and <Next> move the cursor."));
        set_text(S.empty, help);
    }
    if (n == 0) {
        /* (a big Shuffle all's order still being made: a few seconds, then its songs) */
        const char *msg = l->kind == L_QUEUE ? (S.player && player_queue_pending(S.player) ? "Shuffling\xE2\x80\xA6" : "Nothing queued after this track")
                        : l->kind == L_PLAYLISTS ? "No playlists in the music folder"
                        /* (a playlist with nothing in it: empty, not missing its songs) */
                        : l->kind == L_PLAYLIST_TRACKS && S.lib && library_playlist_missing(S.lib, l->parent) <= 0
                            ? (library_playlist_writable(S.lib, l->parent) ? "No songs yet: <Menu> on a song, then Add to playlist" : "This playlist is empty")
                        : l->kind == L_PLAYLIST_TRACKS ? "None of these songs are on the card"
                        : l->kind == L_SMART_TRACKS ? "Nothing here now"
                        : l->kind == L_FAVOURITES ? "No favourite songs yet: <Menu> on a song"
                        : l->kind == L_FAV_MENU ? "No favourites yet: <Menu> on a song, an album, an artist or a playlist"
                        : l->kind == L_ALBUMS && l->fav ? "No favourite albums yet: <Menu> on an album"
                        : l->kind == L_ARTISTS && l->fav ? "No favourite artists yet: <Menu> on an artist"
                        : l->kind == L_PLAYLISTS && l->fav ? "No favourite playlists yet: <Menu> on a playlist"
                        : l->kind == L_RECENT_PLAYED || l->kind == L_MOST_PLAYED ? "Nothing played yet"
                        : l->kind == L_BAT_HISTORY ? "No time on battery yet"
                        : l->kind == L_RDIR_RESULTS || l->kind == L_RDIR_COUNTRIES
                            ? (S.rd_job == RD_JOB_LIST ? "Searching\xE2\x80\xA6" : S.rd_state == RD_FAILED ? S.rd_msg
                               : l->kind == L_RDIR_COUNTRIES ? "No countries found" : "No stations found")
                        : !library_backed(l->kind) ? "Nothing here"
                        /* the whole library empty: what to do about it */
                        : g_music_missing ? "No Music folder on the card: make one at the top of the card and copy music into it"
                        : S.lib && library_empty(S.lib) ? "No music yet. Plug the player into a computer, choose Use as a USB drive and copy music into the Music folder"
                        : "No music found";
        set_text(S.empty, tr(msg));
    }

    /* A page that only wanted its contents drawn again, with the selection
     * somewhere else since it was last drawn (its list got shorter under the
     * selection, say): the highlight goes where the selection is. Left where
     * it was, <Play> acted on a row other than the one shown (Bluetooth
     * turned off from its Audio row, 0.17.0). */
    int moved = mode == R_CONTENT && !new_level && (target != S.pill_target || top_delta != 0);
    if (mode == R_CONTENT && !new_level && !moved) {
        color_slots(slot_under_pill());
    } else if (mode == R_SNAP || new_level || moved) {
        stop_list_anims();
        S.pill_y = S.pill_target = target;
        S.rows_off = 0;
        graphs_place(l->kind);
        if (!covers_in(l->kind) && !thumbs_in(l->kind)) covers_free();   /* (a list without covers: their memory back) */
        lv_obj_set_y(S.pill, S.list_y0 + target);
        rows_box_place();
        color_slots(l->sel - l->top + 1);
        if (mode == R_ANIMATE && new_level)
            start_transition(S.depth >= S.last_depth ? TR_FORWARD : TR_BACK);
    } else if (top_delta != 0) {
        /* The list scrolled: the pill stays put and the rows slide under it. */
        lv_anim_delete(S.pill, anim_pill);
        S.pill_y = S.pill_target = target;
        lv_obj_set_y(S.pill, S.list_y0 + target);
        /* At most one row away: there's one spare row above and below (SLOTS),
         * and from further the edge row had nothing behind it, empty for a
         * moment while scrolling fast */
        int from = S.rows_off + top_delta * ROW_PITCH;
        if (from > ROW_PITCH) from = ROW_PITCH;
        if (from < -ROW_PITCH) from = -ROW_PITCH;
        if (S.wrapped) from = S.wrapped * ROW_PITCH;   /* (gone round: on in the way it was turned, not back up the list) */
        lv_anim_delete(S.rows_box, anim_rows);
        S.rows_off = from;
        rows_box_place();
        color_slots(slot_under_pill());
        anim_run(S.rows_box, anim_rows, from, 0, DUR_SCROLL);
    } else if (target != S.pill_target) {
        /* Same page: slide the pill from wherever it is now. */
        lv_anim_delete(S.pill, anim_pill);
        S.pill_target = target;
        anim_run(S.pill, anim_pill, S.pill_y, target, DUR_SELECT);
    } else {
        color_slots(slot_under_pill());
    }

    S.last_depth = S.depth;
    S.last_top = l->top;
    S.last_kind = l->kind;
    S.last_parent = l->parent;
    S.wrapped = 0;
}

static void fmt_rate(char *b, size_t n, uint32_t rate)
{
    if (rate % 1000 == 0) snprintf(b, n, "%u", rate / 1000);
    else snprintf(b, n, "%u.%u", rate / 1000, (rate % 1000) / 100);
}

/* The station's logo is no longer what art_px holds: read again when it's wanted */
void logo_forget(void)
{
    S.radio_logo = 0;
    snprintf(S.logo_url, sizeof S.logo_url, "?");
}

/* On the radio with no cover for the song: the station's own logo, if it's on
 * the card at Now Playing's size (a station of yours whose icon was fetched).
 * Read once for a station, and again when the icons on the card change. 1 if
 * art_px holds it. */
static int radio_logo(void)
{
    const radio_station_t *st = S.player ? player_radio_station(S.player) : NULL;
    unsigned seq = ricon_seq();
    const char *url = st ? st->url : "";
    if (strcmp(url, S.logo_url) || seq != S.logo_seq) {
        char id[13] = "";
        if (st) ricon_station_id(st, id);          /* (its own logo, or its site's icon) */
        snprintf(S.logo_url, sizeof S.logo_url, "%s", url);
        S.logo_seq = seq;
        S.radio_logo = id[0] && ricon_read(id, LIB_ART_LARGE, S.art_px);
        if (S.radio_logo) np_art_fresh();
    }
    return S.radio_logo;
}

/* Cover art for the current track, from the library's RGB565 cache. */
void load_art(void)
{
    S.np_seq = S.player ? player_seq(S.player) : 0;
    if (S.now.radio) return;           /* the radio's cover comes by ui_set_radio_art */
    S.radio_art = 0;
    logo_forget();                     /* (art_px is about to hold something else) */
    if (S.now.podcast) {               /* the show's, kept small on the card */
        const player_episode_t *e = S.player ? player_episode(S.player, NULL, NULL) : NULL;
        char p[800];
        FILE *f = NULL;
        if (e && pod_dir()[0]) {
            pod_cover_path(pod_dir(), e->id, p, sizeof p);
            f = fopen(p, "rbe");
        }
        S.pod_cover = f && fread(S.art_px, 1, sizeof S.art_px, f) == sizeof S.art_px;
        if (f) fclose(f);
        if (S.pod_cover) {
            np_art_fresh();
            lv_image_set_src(S.np_img, &S.art_dsc);
        }
        return;
    }
    int ok = S.lib && S.now.active &&
             library_art(S.lib, S.now.track.album_id, LIB_ART_LARGE, S.art_px) == 0;
    if (ok) {
        np_art_fresh();
        lv_image_set_src(S.np_img, &S.art_dsc);
    }
    show(S.np_img, ok);
}

/* A Home item's icon, big, in the cover's place (the radio's, a podcast's) */
static void np_icon(int h)
{
    int pix = T()->icons_pixel;
    show(S.np_img, 0);
    show(S.np_radio_px, pix);
    show(S.np_radio, !pix && S.f->icon);
    if (pix && lv_image_get_src(S.np_radio_px) != pixel_icon_big(h)) {
        lv_image_set_src(S.np_radio_px, pixel_icon_big(h));
        lv_obj_center(S.np_radio_px);
    }
    if (!pix && S.f->icon) {
        char g[5];
        utf8_of(HOME_ICON[h], g);
        set_text(S.np_radio, g);
        if (lv_obj_get_style_align(S.np_radio, 0) != LV_ALIGN_CENTER) lv_obj_center(S.np_radio);   /* (once: it redraws) */
    }
}

/* What Now Playing's layout is told: the texts are kept here until it has drawn them */
static struct {
    char position[32], remaining[32], length[32], format[48], bits[8], rate[16], output[112], next[300], queue[32],
         index[12], count[12], track[12], disc[12], year[12], clock[24], battery[8], sleep[40], volume[8], volume_db[12],
         clock24[8], clock12[24], date[40], weekday[48], percent[8], bitrate[12];
} NPV;
#define NP_ON(v, name, on) do { if (on) (v)->flags |= LAYOUT_BIT(LF_##name); } while (0)

/* The states every screen has, as a layout's flags: how it plays, the battery,
 * the links, the keys lit, the sleep timer (sleep: its minutes, player_sleep_minutes) */
static layout_flags_t common_flags(int sleep)
{
    layout_flags_t f = 0;
#define ON(name, on) do { if (on) f |= LAYOUT_BIT(LF_##name); } while (0)
    ON(playing, S.now.playing);
    ON(paused, S.now.active && !S.now.playing && !S.now.stopped);
    ON(stopped, !S.now.active || S.now.stopped);
    ON(shuffle, S.now.shuffle);
    ON(repeat, S.now.repeat == REPEAT_ALL);
    ON(repeat_one, S.now.repeat == REPEAT_ONE);
    ON(eq, S.eq_name[0] && !S.pure);
    ON(charging, S.charging);
    ON(bluetooth, S.bt_link == UI_BT_LINK_CONNECTED);
    ON(wifi, S.wifi_link == 2);
    ON(low_battery, S.battery_pct >= 0 && S.battery_pct <= 15 && !S.charging);
    ON(headphones, !strcmp(S.output, "Headphones"));
    ON(line_out, !strcmp(S.output, "Line out"));
    ON(prev_key, S.key_lit[0] != 0);
    ON(next_key, S.key_lit[1] != 0);
    ON(sleep, sleep != 0);
#undef ON
    return f;
}

/* ...as they are now: what the rows, the tiles and the header's icons are coloured
 * in. Asked at every frame of the selection's slide, which had the texts made too
 * (the time of day in the time zone's rules, the sleep timer's minutes) for nothing. */
layout_flags_t states_now(void)
{
    return common_flags(S.player ? player_sleep_minutes(S.player) : 0);
}

/* The calls and states every screen has: the time of day, the battery, how it plays */
static void lay_common(lay_values_t *v)
{
    /* the time of day, and the day: worked out again only in another minute or time zone (the
     * zones' offsets and changes are whole minutes: within a minute it reads the same); said
     * each time, in the language and kind of clock chosen now */
    static int64_t clock_min = -1, clock_local;
    static int clock_zone = -1;
    static dt_t at;
    int64_t now = (int64_t)time(NULL);
    NPV.battery[0] = '\0';
    if (netclock_unset_at(now)) {
        NPV.clock[0] = NPV.clock24[0] = NPV.clock12[0] = NPV.date[0] = NPV.weekday[0] = '\0';
        clock_min = -1;
    } else {
        int z = ui_zone();
        if (now / 60 != clock_min || z != clock_zone) {
            clock_local = tz_to_local(z, now);
            dt_split(clock_local, &at);
            clock_min = now / 60;
            clock_zone = z;
        }
        ui_time_text(at.hour, at.min, 0, NPV.clock24, sizeof NPV.clock24);
        ui_time_text(at.hour, at.min, 1, NPV.clock12, sizeof NPV.clock12);
        snprintf(NPV.clock, sizeof NPV.clock, "%s", ui_clock_12h() ? NPV.clock12 : NPV.clock24);
        char d[8];
        snprintf(d, sizeof d, "%d", at.day % 100);
        snprintf(NPV.date, sizeof NPV.date, "%s %s", d, ui_month(at.mon));   /* (as About's and the battery's days) */
        snprintf(NPV.weekday, sizeof NPV.weekday, "%s", ui_weekday(clock_local));
    }
    if (S.battery_pct >= 0) snprintf(NPV.battery, sizeof NPV.battery, "%d%%", S.battery_pct > 100 ? 100 : S.battery_pct);
    v->text[LC_clock] = NPV.clock;
    v->text[LC_clock24] = NPV.clock24;
    v->text[LC_clock12] = NPV.clock12;
    v->text[LC_date] = NPV.date;
    v->text[LC_weekday] = NPV.weekday;
    v->text[LC_battery] = NPV.battery;
    v->num[LSRC_BATTERY] = S.battery_pct >= 0 ? S.battery_pct : 0;
    v->max[LSRC_BATTERY] = 100;
    /* the volume: 0 to 100 as a text, its own steps for a picture or bar (a knob turned) */
    int vol_known = S.vol_value >= 0 && S.vol_max > 0;
    NPV.volume[0] = '\0';
    if (vol_known) snprintf(NPV.volume, sizeof NPV.volume, "%d", (S.vol_value * 100 + S.vol_max / 2) / S.vol_max);
    v->text[LC_volume] = NPV.volume;
    NPV.volume_db[0] = '\0';                        /* (in dB: -6, -6.5, 0; whole dBs as they step by one) */
    if (vol_known && S.vol_cdb != UI_VOLUME_NO_DB) {
        int a = S.vol_cdb < 0 ? -S.vol_cdb : S.vol_cdb, tenths = (a + 5) / 10;
        if (tenths % 10) snprintf(NPV.volume_db, sizeof NPV.volume_db, "%s%d.%d", S.vol_cdb < 0 ? "-" : "", tenths / 10, tenths % 10);
        else snprintf(NPV.volume_db, sizeof NPV.volume_db, "%s%d", S.vol_cdb < 0 && tenths ? "-" : "", tenths / 10);
    }
    v->text[LC_volume_db] = NPV.volume_db;
    v->num[LSRC_VOLUME] = vol_known ? S.vol_value : 0;
    v->max[LSRC_VOLUME] = vol_known ? S.vol_max : 0;
    /* the sleep timer: minutes left (rounded up: "1 min" until it stops), or the end of the album */
    int sleep = S.player ? player_sleep_minutes(S.player) : 0;
    NPV.sleep[0] = '\0';
    if (sleep == PLAYER_SLEEP_END_ALBUM) snprintf(NPV.sleep, sizeof NPV.sleep, "%s", tr("End of album"));
    else if (sleep > 0) tr_num(NPV.sleep, sizeof NPV.sleep, "%s min", (long)((player_sleep_left_ms(S.player) + 59999) / 60000));
    v->text[LC_sleep] = NPV.sleep;
    v->flags |= common_flags(sleep);
}

/* What kind of file: lossless (by its codec), and more than CD quality */
static int np_lossless(const lib_track_t *t)
{
    static const char *const LOSSLESS[] = {"FLAC", "ALAC", "WAV", "AIFF", "APE", "WavPack"};
    if (!strncmp(t->codec, "DSD", 3)) return 1;
    for (int i = 0; i < COUNT_OF(LOSSLESS); i++)
        if (!strcmp(t->codec, LOSSLESS[i])) return 1;
    return 0;
}

/* Whether the song playing is a favourite: asked of the library once per song
 * (and again after Menu's Add to / Remove from favourites), not every second */
static int np_favourite(int64_t id)
{
    if (!S.lib || id <= 0) return 0;
    if (id != S.np_fav_id || S.np_fav_gen != S.fav_gen) {
        S.np_fav_id = id;
        S.np_fav_gen = S.fav_gen;
        S.np_fav = library_favourite(S.lib, id) > 0;
    }
    return S.np_fav;
}

/* The format as Fathom writes it ("FLAC 16/44.1 · EQ"), and its parts */
static void np_format(lay_values_t *v, const lib_track_t *t)
{
    char *b = NPV.format;
    size_t n = sizeof NPV.format;
    fmt_rate(NPV.rate, sizeof NPV.rate, t->sample_rate);
    if (t->bits == 1) snprintf(b, n, "%s", t->codec);          /* DSD: "DSD64" says it all */
    else if (t->bits) snprintf(b, n, "%s %u/%s", t->codec, t->bits, NPV.rate);
    else snprintf(b, n, "%s %s", t->codec, NPV.rate);
    if (S.eq_name[0] && !S.pure) snprintf(b + strlen(b), n - strlen(b), " \xC2\xB7 EQ");   /* not bit-perfect */
    NPV.bits[0] = '\0';
    if (t->bits > 1) snprintf(NPV.bits, sizeof NPV.bits, "%u", t->bits);
    v->text[LC_format] = b;
    v->text[LC_codec] = t->codec;
    v->text[LC_bits] = NPV.bits;
    v->text[LC_rate] = t->sample_rate ? NPV.rate : "";
}

/* What Now Playing says of a song beyond what the player keeps of it: its album's artist,
 * genre and composer (the library's), its file's name and folder, its average bitrate.
 * Read once per song (again after a rescan, and when its length becomes known), not every
 * second: a query and, for a podcast's file, a stat. */
static struct {
    int64_t id;
    uint32_t seq, len_s;
    unsigned gen;
    int set;
    lib_track_more_t more;
    char file[256], folder[256], bitrate[12];
} NPX;

static void np_more(lay_values_t *v, const lib_track_t *t)
{
    uint32_t seq = S.player ? player_seq(S.player) : 0, len_s = S.now.len_ms / 1000;
    if (!NPX.set || NPX.id != t->id || NPX.seq != seq || NPX.gen != S.lib_gen || NPX.len_s != len_s) {
        NPX.set = 1;
        NPX.id = t->id;
        NPX.seq = seq;
        NPX.gen = S.lib_gen;
        NPX.len_s = len_s;
        memset(&NPX.more, 0, sizeof NPX.more);
        NPX.file[0] = NPX.folder[0] = NPX.bitrate[0] = '\0';
        int64_t size = 0;
        int cue = cue_part_suffix(t->path) != NULL;   /* (a CUE sheet's track: a part of its file) */
        if (!S.now.podcast && S.lib && t->id > 0 && library_track_more(S.lib, t->id, &NPX.more) == 0) size = NPX.more.size;
        else if (S.now.podcast && strncmp(t->path, "http", 4)) {   /* (a downloaded episode: its file, on the card) */
            struct stat st;
            if (!stat(t->path, &st)) size = (int64_t)st.st_size;
        }
        if (!S.now.podcast) {          /* the file's name and its folder's (an episode's are the player's own) */
            char buf[sizeof t->path];
            const char *f = cue ? cue_part_file(t->path, buf, sizeof buf) : t->path;
            const char *slash = f ? strrchr(f, '/') : NULL;
            if (slash) {
                snprintf(NPX.file, sizeof NPX.file, "%s", slash + 1);
                const char *up = slash;
                while (up > f && up[-1] != '/') up--;
                snprintf(NPX.folder, sizeof NPX.folder, "%.*s", (int)(slash - up), up);
            }
        }
        /* its average: the file's bits over its length (a CUE track's file holds others too: none) */
        if (size > 0 && S.now.len_ms >= 1000 && !cue)
            snprintf(NPX.bitrate, sizeof NPX.bitrate, "%lld", (long long)((size * 8 + S.now.len_ms / 2) / S.now.len_ms));
    }
    v->text[LC_album_artist] = NPX.more.album_artist;
    v->text[LC_genre] = NPX.more.genre;
    v->text[LC_composer] = NPX.more.composer;
    v->text[LC_file] = NPX.file;
    v->text[LC_folder] = NPX.folder;
    /* a stream (an episode played from the internet): the bitrate it says it has */
    NPV.bitrate[0] = '\0';
    if (S.now.fmt.kbps && !strncmp(t->path, "http", 4)) snprintf(NPV.bitrate, sizeof NPV.bitrate, "%u", (unsigned)S.now.fmt.kbps);
    v->text[LC_bitrate] = NPV.bitrate[0] ? NPV.bitrate : NPX.bitrate;
}

/* The states that say a call has something to show: an empty tag's line hidden ("Disc
 * {disc}" with when = disc), for what is loaded */
static void np_tags(lay_values_t *v)
{
    static const struct { uint8_t call, flag; } TAGS[] = {
        {LC_artist, LF_artist}, {LC_album, LF_album}, {LC_track, LF_track}, {LC_disc, LF_disc}, {LC_year, LF_year},
        {LC_album_artist, LF_album_artist}, {LC_genre, LF_genre}, {LC_composer, LF_composer}, {LC_bitrate, LF_bitrate},
        {LC_bits, LF_bits}};
    for (int i = 0; i < COUNT_OF(TAGS); i++)
        if (v->text[TAGS[i].call] && v->text[TAGS[i].call][0]) v->flags |= LAYOUT_BIT(TAGS[i].flag);
}

/* Now Playing for a radio station: what it says is playing, the station, the
 * stream's format; time listened and "Live" under the bar, which stays empty. */
static void render_np_radio(lay_values_t *v, int quiet)
{
    const lib_track_t *t = &S.now.track;
    int art = !quiet && (S.radio_art || radio_logo());   /* the song's cover, else the station's logo, else the radio's icon */
    if (quiet) ;
    else if (art) {
        if (lv_image_get_src(S.np_img) != &S.art_dsc) lv_image_set_src(S.np_img, &S.art_dsc);
        show(S.np_img, 1);
        show(S.np_radio_px, 0);
        show(S.np_radio, 0);
    } else {
        np_icon(H_RADIO);
    }
    if (!quiet) hdr_title(tr("Radio"));
    /* The station in the big title (what's on is the question when listening to
     * radio), then the song and its artist, when the station says. (The player
     * gives the station as the album, and as the title when there's no song.) */
    int song = t->title[0] && strcmp(t->title, t->album), live = S.now.playing && !S.now.connecting;
    v->text[LC_title] = t->album;
    v->text[LC_artist] = song ? t->title : "";
    v->text[LC_album] = song ? t->artist : "";
    np_format(v, t);
    if (!(t->sample_rate && t->codec[0] && live)) v->text[LC_format] = "";
    NPV.bitrate[0] = '\0';                 /* (the stream's, as it says, while it plays) */
    if (live && S.now.fmt.kbps) snprintf(NPV.bitrate, sizeof NPV.bitrate, "%u", (unsigned)S.now.fmt.kbps);
    v->text[LC_bitrate] = NPV.bitrate;
    v->text[LC_state] = tr(S.now.radio_failed ? "Can't reach the station"
                           : !S.now.playing ? "Stopped"
                           : S.now.connecting ? "Connecting\xE2\x80\xA6" : "Live");
    NPV.position[0] = '\0';
    if (live) fmt_time(NPV.position, sizeof NPV.position, (int)(S.now.pos_ms / 1000), 0);
    v->text[LC_position] = NPV.position;
    if (!quiet) show(S.np_pause, 0);
    /* (the output's name is in the middle of that line: it gives way to a long
     * state at the right, "Can't reach the station": the layout's gives_way_to) */
    v->text[LC_output] = tr(S.output);
    NPV.next[0] = '\0';
    const radio_station_t *after = S.now.count > 1 && S.player ? player_radio_at(S.player, (S.now.index + 1) % S.now.count) : NULL;
    if (after) snprintf(NPV.next, sizeof NPV.next, "%s %s", tr("Next:"), after->name);
    v->text[LC_next] = NPV.next;
    v->text[LC_next_title] = after ? after->name : "";
    NP_ON(v, next, after != NULL);
    NP_ON(v, live, live);
    NP_ON(v, connecting, S.now.connecting);
    np_tags(v);
}

/* The cover's colours as the cover showing now gives them (none: the
 * theme's); the header drawn again when they change, it may use them too */
static void np_art_colours(void)
{
    if (layout_set_art(S.now.active && !lv_obj_has_flag(S.np_img, LV_OBJ_FLAG_HIDDEN), S.art_rgb)) hdr_update();
}

/* Whether what plays has a picture, asked while Now Playing isn't the screen (a header or a footer over a
 * list): as Now Playing would show it, the cover read at a new song for it. */
static int np_cover_off_screen(void)
{
    if (!S.now.active || !S.np_img) return 0;
    if (S.now.radio) return S.radio_art || radio_logo();     /* (the song's cover, else the station's logo) */
    if (S.player && player_seq(S.player) != S.np_seq) load_art();
    return S.now.podcast ? S.pod_cover : !lv_obj_has_flag(S.np_img, LV_OBJ_FLAG_HIDDEN);
}

/* The `cover` state. Over a list, for a header or a footer that names it: the answer the header's art
 * colours come from. (It was the picture as Now Playing last drew it: a station with a logo started from
 * the Radio list left a header's `bg.cover = art` plain until Now Playing was opened, and a station
 * without one kept the last album's `cover`. Not asked for a layout that doesn't name the state: the
 * cover isn't read from the card for nothing.) */
static int np_cover_state(int quiet)
{
    if (quiet && !S.now_playing_view &&
        (layout_names_flag(&g_hdr_layout, LF_cover) || (S.foot_on && layout_names_flag(&g_foot_layout, LF_cover))))
        return np_cover_off_screen();
    return !lv_obj_has_flag(S.np_img, LV_OBJ_FLAG_HIDDEN);
}

/* A header that takes the cover's colours, over a list: the cover read at a new song there too. (It was read
 * on Now Playing only: such a header kept the theme's own colour after a start, and the last album's colour
 * after a song, until Now Playing was opened.) */
void hdr_art_refresh(void)
{
    if (!g_hdr_layout.names_art || S.now_playing_view || !S.np_img) return;
    if (layout_set_art(np_cover_off_screen(), S.art_rgb)) hdr_update();
}

/* What Now Playing says now, as calls and states: for Now Playing itself, or
 * (quiet) for a footer under the lists, which leaves Now Playing's own parts
 * (its cover, the header's title) as they are */
static void np_fill(lay_values_t *v, int quiet)
{
    memset(v, 0, sizeof *v);
    v->marker = -1;
    lay_common(v);
    v->icons_w = S.hdr_icons_w;             /* (its own row of status icons, on the whole screen) */
    /* (the header's title is set once per render: setting it to one text and
     * then another redraws it, every second) */
    if (!S.now.active || S.now.radio || !(S.now.count > 1 && S.now.index >= 0 && S.now.index < S.now.count))
        if (!quiet) hdr_title(tr(S.now.active && S.now.radio ? "Radio" : S.now.active && S.now.podcast ? "Podcast" : S.now.active && !S.now.playing ? "Paused" : "Playing"));
    if (!S.now.active) {
        v->text[LC_title] = tr("Nothing playing");
        v->text[LC_artist] = tr("Choose an album, or Shuffle all songs");
        v->text[LC_state] = tr("Stopped");
        show(S.np_img, 0);
        show(S.np_radio, 0);
        show(S.np_radio_px, 0);
        show(S.np_pause, 0);
        if (!quiet) np_art_colours();
        return;
    }
    if (!quiet && S.player && player_seq(S.player) != S.np_seq) load_art();
    NP_ON(v, active, 1);
    NP_ON(v, radio, S.now.radio);
    NP_ON(v, podcast, S.now.podcast);
    NP_ON(v, stop_after, S.now.stop_after);
    int queued = S.now.count > 1 && S.now.index >= 0 && S.now.index < S.now.count;   /* where in the queue */
    NPV.queue[0] = NPV.index[0] = NPV.count[0] = '\0';
    if (queued) snprintf(NPV.queue, sizeof NPV.queue, "%d/%d", S.now.index + 1, S.now.count);
    if (S.now.index >= 0) snprintf(NPV.index, sizeof NPV.index, "%d", S.now.index + 1);
    if (S.now.count > 0) snprintf(NPV.count, sizeof NPV.count, "%d", S.now.count);
    v->text[LC_queue] = NPV.queue;
    v->text[LC_index] = NPV.index;
    v->text[LC_count] = NPV.count;
    NP_ON(v, queue, queued);
    if (S.now.radio) {
        render_np_radio(v, quiet);
        NP_ON(v, cover, np_cover_state(quiet));
        if (!quiet) np_art_colours();
        return;
    }
    if (queued && !quiet) {
        char h[48];
        /* "Playing" or "Paused" (it said "Now playing": the status icons need the room) */
        snprintf(h, sizeof h, "%s \xC2\xB7 %d/%d", tr(S.now.playing ? "Playing" : "Paused"), S.now.index + 1, S.now.count);
        /* too wide beside the status icons (a big queue, a wide font, five icons): the numbers alone */
        int room = S.h_left ? lv_obj_get_style_width(S.h_left, 0) : 0;   /* (as the header's status last left it) */
        if (room <= 0 || room > UI_W / 2 + 30) room = UI_W / 2 + 30;
        if (text_w_kept(h, S.f->head) > room) snprintf(h, sizeof h, "%d/%d", S.now.index + 1, S.now.count);
        hdr_title(h);
    }
    const lib_track_t *t = &S.now.track;
    v->text[LC_title] = t->title;
    v->text[LC_artist] = t->artist;
    if (S.now.podcast) {               /* an episode: the show's cover (or the podcast icon), the show under the title */
        if (quiet) ;
        else if (S.pod_cover) {
            if (lv_image_get_src(S.np_img) != &S.art_dsc) lv_image_set_src(S.np_img, &S.art_dsc);
            show(S.np_img, 1);
            show(S.np_radio, 0);
            show(S.np_radio_px, 0);
        } else {
            np_icon(H_PODCASTS);
        }
        int c = S.player && player_episode(S.player, NULL, NULL) &&
                !strcmp(player_episode(S.player, NULL, NULL)->key, S.pod_ch_key) ? pod_chapter_at(S.now.pos_ms) : -1;
        v->text[LC_album] = S.now.podcast_waiting ? tr("Connecting\xE2\x80\xA6")   /* (over the chapter's name too) */
                            : c >= 0 ? S.pod_ch[c].title : S.now.podcast_stream ? tr("Streaming") : "";
    } else {
        if (!quiet) {
            show(S.np_radio, 0);
            show(S.np_radio_px, 0);
        }
        v->text[LC_album] = t->album;
    }
    NPV.track[0] = NPV.disc[0] = NPV.year[0] = '\0';
    if (t->track > 0) snprintf(NPV.track, sizeof NPV.track, "%d", t->track);
    if (t->disc > 0) snprintf(NPV.disc, sizeof NPV.disc, "%d", t->disc);
    if (t->year > 0) snprintf(NPV.year, sizeof NPV.year, "%d", t->year);
    v->text[LC_track] = NPV.track;
    v->text[LC_disc] = NPV.disc;
    v->text[LC_year] = NPV.year;

    np_format(v, t);
    if (S.now.podcast && !t->sample_rate) v->text[LC_format] = "";   /* (an episode not started yet: no format) */
    np_more(v, t);

    int pos = (int)(S.now.pos_ms / 1000), len = (int)(S.now.len_ms / 1000);
    if (len > 0 && pos > len) pos = len;           /* (no length known: the time as it goes) */
    int shown = S.scrubbing ? S.scrub_s : pos;     /* scrubbing: the times are the marker's */
    fmt_time(NPV.position, sizeof NPV.position, shown, 0);
    fmt_time(NPV.remaining, sizeof NPV.remaining, len > shown ? len - shown : 0, 1);
    fmt_time(NPV.length, sizeof NPV.length, len, 0);
    v->text[LC_position] = NPV.position;
    v->text[LC_remaining] = NPV.remaining;
    v->text[LC_length] = NPV.length;
    NPV.percent[0] = '\0';                 /* (of the marker's place while seeking, as the times) */
    if (len > 0) {
        int pc = (int)((int64_t)(shown < 0 ? 0 : shown) * 100 / len);
        snprintf(NPV.percent, sizeof NPV.percent, "%d", pc > 100 ? 100 : pc);
    }
    v->text[LC_percent] = NPV.percent;
    v->text[LC_state] = tr(S.now.playing ? "Playing" : S.now.stopped ? "Stopped" : "Paused");
    NP_ON(v, scrubbing, S.scrubbing);
    if (S.scrubbing && len > 0) v->marker = S.scrub_s;
    v->num[LSRC_POSITION] = pos;
    v->max[LSRC_POSITION] = len;
    for (int k = 0; k < 3; k++) {          /* the music's level, as the timer last moved it (level_step) */
        v->num[LSRC_LEVEL + k] = S.level_q[k] >> 8;
        v->max[LSRC_LEVEL + k] = 100;
    }

    if (!quiet) show(S.np_pause, lay_cover(&S.np_view)->pause_on && !S.now.playing && !S.now.stopped);
    /* Pure mode, and nothing changes the samples: "Bit-perfect" after the output, in the accent colour */
    if (S.bitperfect) snprintf(NPV.output, sizeof NPV.output, "%s%s%s", tr(S.output), S.output[0] ? " \xC2\xB7 " : "", tr("Bit-perfect"));
    else snprintf(NPV.output, sizeof NPV.output, "%s", tr(S.output));
    v->text[LC_output] = NPV.output;
    NP_ON(v, bitperfect, S.bitperfect);
    NP_ON(v, lossless, !S.now.podcast && np_lossless(t));
    NP_ON(v, hires, !strncmp(t->codec, "DSD", 3) || t->bits > 16 || t->sample_rate > 48000);
    NP_ON(v, favourite, !S.now.podcast && np_favourite(t->id));
    NPV.next[0] = '\0';
    const char *after = "";
    if (S.now.podcast) ;               /* (no queue: Next and Previous skip) */
    else if (S.player && player_queue_len(S.player) > 0 && S.lib) {
        char meta[32];
        int64_t id = player_queue_at(S.player, 0);   /* read once per track, not every second */
        if (id != S.next_id || S.next_gen != S.lib_gen) {
            S.next_id = id;
            S.next_gen = S.lib_gen;
            if (library_row(S.lib, LIB_PLAYLIST_TRACKS, id, S.next_text, sizeof S.next_text, meta, sizeof meta))
                S.next_text[0] = '\0';
            static lib_track_t nt;             /* (its artist and album: ~2 KB, not on the stack) */
            S.next_artist[0] = S.next_album[0] = '\0';
            if (S.next_text[0] && library_track(S.lib, id, &nt) == 0) {
                snprintf(S.next_artist, sizeof S.next_artist, "%s", nt.artist);
                snprintf(S.next_album, sizeof S.next_album, "%s", nt.album);
            }
        }
        after = S.next_text;
    }
    int shuffling = !S.now.podcast && !S.now.radio && S.player && !after[0] && player_queue_pending(S.player);   /* (a big Shuffle all's order: a few seconds) */
    if (shuffling) after = tr("Shuffling\xE2\x80\xA6");
    if (S.now.podcast) ;
    else if (S.now.stop_after) snprintf(NPV.next, sizeof NPV.next, "%s", tr("Stops after this track"));
    else if (shuffling) snprintf(NPV.next, sizeof NPV.next, "%s", after);
    else if (after[0]) snprintf(NPV.next, sizeof NPV.next, "%s %s", tr("Next:"), after);
    v->text[LC_next] = NPV.next;
    v->text[LC_next_title] = after;
    v->text[LC_next_artist] = after == S.next_text ? S.next_artist : "";   /* (not "Shuffling…") */
    v->text[LC_next_album] = after == S.next_text ? S.next_album : "";
    NP_ON(v, next, after[0]);
    NP_ON(v, cover, np_cover_state(quiet));
    np_tags(v);
    v->text[LC_lyric] = lyric_line(0);             /* (a line of the lyrics: "" unless a layout names them) */
    v->text[LC_lyric_next] = lyric_line(1);
    NP_ON(v, lyric, v->text[LC_lyric][0]);
    if (!quiet) np_art_colours();
}

/* The line of the lyrics sung changed: what shows it, said again */
void np_lyric_moved(void)
{
    if (S.now_playing_view) render_np();
    hdr_update();
    foot_refresh();
}

void render_np(void)
{
    lay_values_t v;
    np_fill(&v, 0);
    int had = S.np_view.n_anim_on;
    lay_update(&S.np_view, &v);
    if (!had != !S.np_view.n_anim_on) anim_arm();   /* (a strip shown or hidden by its state: the timer for it, or none) */
    meter_step(lv_tick_get());                 /* (its meters at once: not a tick of the timer later) */
}

#include "bt_rune.h"
#include "wifi_icon.h"
/* The header's Bluetooth icon: the plain rune (tools/icons/bt_rune.py), tinted
 * like the symbols; Montserrat's own is the rune cut out of a filled box. */
static const lv_image_dsc_t BT_RUNE_DSC = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = BT_RUNE_W, .h = BT_RUNE_H,
               .stride = BT_RUNE_W},
    .data_size = sizeof BT_RUNE,
    .data = BT_RUNE,
};
/* ...and Wi-Fi's: a dot and three arcs (tools/icons/wifi_icon.py) */
static const lv_image_dsc_t WIFI_ICON_DSC = {
    .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A8, .w = WIFI_ICON_W, .h = WIFI_ICON_H,
               .stride = WIFI_ICON_W},
    .data_size = sizeof WIFI_ICON,
    .data = WIFI_ICON,
};

/* While charging (below 100 %, with the screen lit), the charging icon pulses. */
static void anim_opa(void *o, int32_t v) { lv_obj_set_style_opa(o, (lv_opa_t)v, 0); }

/* (the pulse is the animation of a brightness, put on whichever icon is the
 * charging one now: the icons are made again when a theme is applied, and the
 * pulse goes on where it was) */
static char g_pulse;
static void anim_pulse(void *var, int32_t v)
{
    (void)var;
    /* in steps of 16 (about 11 a second): each step is a whole frame sent to the panel, and
     * LVGL's animation runs at its refresh, near 60 a second, for as long as it charges */
    v = LV_OPA_30 + (v - LV_OPA_30) / 16 * 16;
    if (v == S.h_pulse_opa && S.h_pulse && lv_obj_get_style_opa(S.h_pulse, 0) == (lv_opa_t)v) return;
    S.h_pulse_opa = v;
    if (S.h_pulse) anim_opa(S.h_pulse, v);
}

static void charge_pulse(lv_obj_t *o)
{
    int moved = S.h_pulse_moved;
    S.h_pulse_moved = 0;
    if (o == S.h_pulse && !moved) return;
    if (S.h_pulse) lv_obj_set_style_opa(S.h_pulse, LV_OPA_COVER, 0);
    S.h_pulse = o;
    if (!o) { lv_anim_delete(&g_pulse, anim_pulse); return; }
    if (moved && lv_anim_get(&g_pulse, anim_pulse)) { anim_pulse(NULL, S.h_pulse_opa); return; }
    lv_anim_delete(&g_pulse, anim_pulse);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &g_pulse);
    lv_anim_set_exec_cb(&a, anim_pulse);
    lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_30);
    lv_anim_set_duration(&a, 1100);
    lv_anim_set_playback_duration(&a, 1100);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

/* Right side of the header: [play/pause/stop] [shuffle] [repeat] [Bluetooth] [charging]
 * battery %. The Bluetooth icon is dimmed while Bluetooth is on with no
 * headphones connected. */
#define HDR_DIM_OPA LV_OPA_60   /* a dimmed icon: this much of the muted colour */
typedef struct { int icon; const char *sym; const lv_image_dsc_t *own; int dim; } hdr_want_t;
typedef struct {
    hdr_want_t want[HDR_SLOTS];
    int n, pct, charging, asleep, theme_gen, off;
    uint32_t ink_play, ink_other;
} hdr_state_t;

void render_header_status(void)
{
    hdr_want_t want[HDR_SLOTS];
    memset(want, 0, sizeof want);
    int n = 0;
    /* always one of: playing, paused, stopped (nothing loaded or the queue ended); then
     * those that are on. Each unless the row's layout leaves it out ("hide = play, wifi") */
    const layout_t *rl = S.hdr_off ? &g_np_layout : &g_hdr_layout;
    const layout_elem_t *ie = NULL;
    for (int i = 0; i < rl->n; i++)
        if (rl->el[i].kind == LK_ICONS) ie = &rl->el[i];
    unsigned hide = ie ? ie->hide : 0;
    /* their colours: the row's own (color, play_color, and a state of color), else the
     * theme's text and mode */
    uint32_t ink_play = T()->mode, ink_other = T()->text;
    if (ie) {
        layout_color_t c = ie->color;
        if (ie->n_state) c = layout_color_in(ie, LP_COLOR, states_now(), c);
        if (c.set) ink_other = layout_rgb(c, T());
        if (ie->marker_color.set) ink_play = layout_rgb(ie->marker_color, T());
    }
#define SHOWS(icon) (!(hide & (1u << LAYOUT_ICON_##icon)))
    int no_play = !SHOWS(PLAY);
    if (no_play) {}
    else if (S.now.playing) { want[n].icon = THEME_ICON_PLAY; want[n++].sym = LV_SYMBOL_PLAY; }
    else if (S.now.active && !S.now.stopped) { want[n].icon = THEME_ICON_PAUSE; want[n++].sym = LV_SYMBOL_PAUSE; }
    else { want[n].icon = THEME_ICON_STOP; want[n++].sym = LV_SYMBOL_STOP; }
    if (S.now.shuffle && SHOWS(SHUFFLE)) { want[n].icon = THEME_ICON_SHUFFLE; want[n++].sym = LV_SYMBOL_SHUFFLE; }
    if (!SHOWS(REPEAT)) {}
    else if (S.now.repeat == REPEAT_ALL) { want[n].icon = THEME_ICON_REPEAT; want[n++].sym = LV_SYMBOL_LOOP; }
    else if (S.now.repeat == REPEAT_ONE) { want[n].icon = THEME_ICON_REPEAT_ONE; want[n++].sym = LV_SYMBOL_LOOP "1"; }
    if (S.bt_link && SHOWS(BLUETOOTH)) {
        want[n].icon = THEME_ICON_BLUETOOTH;
        want[n].dim = S.bt_link == UI_BT_LINK_CONNECTING;
        want[n].own = &BT_RUNE_DSC;
        want[n++].sym = LV_SYMBOL_BLUETOOTH;
    }
    if (S.wifi_link && SHOWS(WIFI)) {
        want[n].icon = THEME_ICON_WIFI;
        want[n].dim = S.wifi_link == 1;
        want[n].own = &WIFI_ICON_DSC;
        want[n++].sym = LV_SYMBOL_WIFI;
    }
    if (S.charging && SHOWS(CHARGING)) { want[n].icon = THEME_ICON_CHARGE; want[n++].sym = LV_SYMBOL_CHARGE; }
#undef SHOWS

    /* As it was: nothing to do (every render comes here, once a second at
     * least; laying the header out again redraws it). A theme counts as a change. */
    static hdr_state_t last;
    static int drawn;
    hdr_state_t now;
    memset(&now, 0, sizeof now);
    memcpy(now.want, want, sizeof want);
    now.n = n;
    now.pct = S.battery_pct;
    now.charging = S.charging;
    now.asleep = S.asleep;
    now.theme_gen = S.theme_gen;
    now.off = S.hdr_off;
    now.ink_play = ink_play;
    now.ink_other = ink_other;
    if (drawn && !memcmp(&now, &last, sizeof now)) {
        hdr_update();                          /* (its texts all the same: the time of day, if it shows it) */
        return;
    }
    last = now;
    drawn = 1;

    /* the header's row, or Now Playing's own while it has the whole screen (none: nothing to draw) */
    lv_obj_t *row = S.hdr_off ? S.np_view.icons : S.h_mode;
    lv_obj_t **slot_img = S.hdr_off ? S.np_slot_img : S.h_slot_img, **slot_sym = S.hdr_off ? S.np_slot_sym : S.h_slot_sym;
    if (!row) {
        charge_pulse(NULL);
        S.hdr_icons_w = 0;
        return;
    }
    for (int i = 0; i < HDR_SLOTS; i++) {
        const lv_image_dsc_t *img = i < n && S.hooks.icon ? S.hooks.icon(T(), want[i].icon) : NULL;
        int tint = 0;                          /* our own A8 icon, in the symbols' colour */
        if (!img && i < n && want[i].own) { img = want[i].own; tint = 1; }
        if (img) lv_image_set_src(slot_img[i], img);
        show(slot_img[i], i < n && img);
        int dim = i < n && want[i].dim;
        lv_obj_set_style_image_recolor_opa(slot_img[i], tint ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        /* the accent for the first, what's playing; the others (shuffle,
         * repeat, Bluetooth, Wi-Fi, charging) in the text's colour: all in
         * the accent, none stood out */
        uint32_t ink = dim ? T()->text_muted : i == 0 && !no_play ? ink_play : ink_other;   /* (hide = play: no first) */
        lv_obj_set_style_image_recolor(slot_img[i], C(ink), 0);
        /* dimmed (Bluetooth or Wi-Fi on, with nothing connected): the muted
         * colour, and fainter still, so it's plainly not the connected one */
        lv_obj_set_style_image_opa(slot_img[i], !dim ? LV_OPA_COVER : tint ? HDR_DIM_OPA : LV_OPA_30, 0);
        lv_obj_set_style_text_color(slot_sym[i], C(ink), 0);
        lv_obj_set_style_text_opa(slot_sym[i], dim ? HDR_DIM_OPA : LV_OPA_COVER, 0);
        if (i < n && !img) lv_label_set_text(slot_sym[i], want[i].sym);
        show(slot_sym[i], i < n && !img);
    }
    lv_obj_t *pulse = NULL;                /* the charging icon is the last one */
    if (S.charging && S.battery_pct >= 0 && S.battery_pct < 100 && !S.asleep && n > 0)
        pulse = lv_obj_has_flag(slot_img[n - 1], LV_OBJ_FLAG_HIDDEN) ? slot_sym[n - 1] : slot_img[n - 1];
    charge_pulse(pulse);
    /* How wide the icons that are on are together: the layout places its texts by
     * it (the battery beside them, the title ending before them: a long one
     * scrolls until its end is clear of them) */
    int iw = n > 1 ? (n - 1) * lv_obj_get_style_pad_column(row, 0) : 0;
    for (int i = 0; i < n; i++) {
        const lv_image_dsc_t *img = S.hooks.icon ? S.hooks.icon(T(), want[i].icon) : NULL;
        if (!img) img = want[i].own;
        iw += img ? (int)img->header.w : text_w(want[i].sym, &lv_font_montserrat_14);
    }
    int moved = iw != S.hdr_icons_w;
    S.hdr_icons_w = iw;
    hdr_update();
    if (S.hdr_off && moved && S.now_playing_view && !S.asleep) render_np();   /* (its texts placed by the icons: by these now) */
}

int ui_test_np_text(const char *text)
{
    for (int i = 0; i < LAYOUT_MAX_ELEMS; i++) {
        lv_obj_t *o = S.np_view.part[i].obj;
        if (o && lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), text)) return 1;
    }
    return 0;
}

/* Now Playing's part i (in its layout's order): -1 none, 0 hidden, 1 shown; where it is and how wide */
int ui_test_np_part(int i, int *x, int *w)
{
    if (i < 0 || i >= LAYOUT_MAX_ELEMS || !S.np_view.part[i].obj) return -1;
    lv_obj_t *o = S.np_view.part[i].obj;
    if (x) *x = lv_obj_get_style_x(o, 0);
    if (w) *w = lv_obj_get_style_width(o, 0);
    return !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN);
}

int ui_test_np_y(int i)
{
    return i >= 0 && i < LAYOUT_MAX_ELEMS && S.np_view.part[i].obj ? lv_obj_get_style_y(S.np_view.part[i].obj, 0) : -1;
}

int ui_test_foot_text(const char *text)
{
    if (!S.foot || lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN)) return 0;
    for (int i = 0; i < LAYOUT_MAX_ELEMS; i++) {
        lv_obj_t *o = S.foot_view.part[i].obj;
        if (o && lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), text)) return 1;
    }
    return 0;
}

int ui_test_hdr_text(const char *text)
{
    if (S.hdr_off) return 0;
    for (int i = 0; i < LAYOUT_MAX_ELEMS; i++) {
        lv_obj_t *o = S.hdr_view.part[i].obj;
        if (o && lv_obj_check_type(o, &lv_label_class) && !lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) &&
            !strcmp(lv_label_get_text(o), text)) return 1;
    }
    return 0;
}

int ui_test_anim(void) { return S.anim_timer && !lv_timer_get_paused(S.anim_timer); }

/* The playing mark, on the playing row or tile shown: bits 1 the dot, 2 the layout's picture,
 * 4 its paused one, 8 the line at its edge; -1 none plays there */
int ui_test_mark(void)
{
    const layout_t *l = g_tiles.on ? &g_home_layout : g_look;
    const void *play = lay_picture(l, l->list.mark_image), *paused = lay_picture(l, l->list.mark_paused);
    lv_obj_t *dot = NULL, *img = NULL, *edge = NULL;
    if (g_tiles.on) {
        int k = 0;
        while (k < g_tiles.n && !(g_tiles.shown[k] && g_tiles.playing[k])) k++;
        if (k == g_tiles.n) return -1;
        dot = g_tiles.dot, img = g_tiles.mimg, edge = g_tiles.medge;
    } else {
        int j = 0;
        while (j < SLOTS && !(S.slot_shown[j] && S.slot_playing[j])) j++;
        if (j == SLOTS) return -1;
        dot = S.row_dot[j], img = S.row_mimg[j], edge = l->list.mark_edge ? S.row_medge[j] : NULL;
    }
#define UT_ON(o) ((o) && !lv_obj_has_flag((o), LV_OBJ_FLAG_HIDDEN))
    const void *src = UT_ON(img) ? lv_image_get_src(img) : NULL;
    int m = (UT_ON(dot) ? 1 : 0) | (src && src == play ? 2 : 0) | (src && src == paused ? 4 : 0) | (UT_ON(edge) ? 8 : 0);
#undef UT_ON
    return m;
}

/* The graph over the top of the Battery screen or the EQ editor: -1 none shows, 0 nothing
 * behind it (the list's picture shows through), 1 its ground, in *rgb */
int ui_test_graph_ground(uint32_t *rgb)
{
    lv_obj_t *g = S.bat_graph && !lv_obj_has_flag(S.bat_graph, LV_OBJ_FLAG_HIDDEN) ? S.bat_graph
                : S.eq_graph && !lv_obj_has_flag(S.eq_graph, LV_OBJ_FLAG_HIDDEN) ? S.eq_graph : NULL;
    if (!g) return -1;
    if (lv_obj_get_style_bg_opa(g, 0) == LV_OPA_TRANSP) return 0;
    if (rgb) *rgb = lv_color_to_u32(lv_obj_get_style_bg_color(g, 0)) & 0xFFFFFF;
    return 1;
}

void ui_set_bt_link(int state)
{
    if (state == S.bt_link) return;
    S.bt_link = state;
    if (S.header) render_header_status();
}

void ui_set_battery(int percent, int charging)
{
    if (percent == S.battery_pct && !!charging == S.charging) return;
    S.battery_pct = percent > 100 ? 100 : percent;
    S.charging = !!charging;
    if (S.header) render_header_status();
}

/* A song the player couldn't play and passed over: said (once the screen is
 * on, if it was off), with why when it's the output, or when none could play */
static unsigned g_fail_seen;
static void say_failed(void)
{
    if (S.now.fail_seq == g_fail_seen || S.asleep) return;
    g_fail_seen = S.now.fail_seq;
    int bt = S.bt_link == UI_BT_LINK_CONNECTED;   /* (the music goes to the headphones) */
    char msg[192], title[96] = "";
    lib_track_t t;
    if (S.lib && library_track(S.lib, S.now.fail_track, &t) == 0) snprintf(title, sizeof title, "%s", t.title);
    if (S.now.fail_all && S.now.fail_output)
        snprintf(msg, sizeof msg, "%s", tr(bt ? "Bluetooth can't play these songs' format" : "This output can't play these songs' format"));
    else if (S.now.fail_all)
        snprintf(msg, sizeof msg, "%s", tr("None of these songs could be played"));
    else if (S.now.fail_cover)                      /* an Ogg Vorbis file with a cover of megabytes in its tags */
        tr_fill(msg, sizeof msg, S.now.fail_end ? "Not enough memory to open \u201C%s\u201D (its cover picture is very large)"
                                                : "Not enough memory to open \u201C%s\u201D (its cover picture is very large): skipped",
                title, NULL);
    else if (S.now.fail_memory)                     /* hours of AAC in one file: its table of frames won't fit */
        tr_fill(msg, sizeof msg, S.now.fail_end ? "\u201C%s\u201D is too long for the player's memory"
                                                : "\u201C%s\u201D is too long for the player's memory: skipped", title, NULL);
    else if (S.now.fail_output && S.now.fail_end)   /* (the last: nothing after it to skip to) */
        tr_fill(msg, sizeof msg, bt ? "Bluetooth can't play \u201C%s\u201D" : "This output can't play \u201C%s\u201D", title, NULL);
    else if (S.now.fail_output)
        tr_fill(msg, sizeof msg, bt ? "Bluetooth can't play \u201C%s\u201D: skipped" : "This output can't play \u201C%s\u201D: skipped", title, NULL);
    else if (S.now.fail_end)
        tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D", title, NULL);
    else
        tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: skipped", title, NULL);
    ui_toast(msg, 3000);
}

/* A streamed episode that couldn't be started: said once, with why (it
 * showed as stopped, nothing more: the layouts show Now Playing's state,
 * where the radio says it can't reach the station, for the radio only) */
static unsigned g_pod_fail_seen;
static void say_pod_failed(void)
{
    if (!S.now.podcast_failed || S.now.podcast_fail_seq == g_pod_fail_seen || S.asleep) return;
    g_pod_fail_seen = S.now.podcast_fail_seq;
    char msg[192];
    const char *t = S.now.track.title;
    switch (S.now.podcast_failed) {
    case PLAYER_STREAM_NO_NET: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: no Wi-Fi", t, NULL); break;
    case PLAYER_STREAM_UNREACHABLE: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: can't reach the server", t, NULL); break;
    case PLAYER_STREAM_REFUSED: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D: the server refused it", t, NULL); break;
    default: tr_fill(msg, sizeof msg, "Couldn't play \u201C%s\u201D", t, NULL); break;
    }
    ui_toast(msg, 3000);
}

long g_render_head_us;      /* (timed: what a render does before the screen's own part) */

/* While slides are timed: something on the UI's thread took this long (the
 * platform says its own: the queue's place saved, its polls). A slide's frame
 * that comes late names the longest since the frame before. */
int ui_timing(void) { return (g_flow && g_flow->timed) || g_slide.on || g_scroll.on; }

void ui_took(const char *what, long us)
{
    if (g_scroll.on && us > g_scroll.took_us) {
        g_scroll.took_what = what;
        g_scroll.took_us = us;
    }
    if (g_slide.on && us > g_slide.took_us) {
        g_slide.took_what = what;
        g_slide.took_us = us;
    }
    if (!g_flow || !g_flow->timed || us <= g_flow->took_us) return;
    g_flow->took_what = what;
    g_flow->took_us = us;
}

void render(render_mode_t mode)
{
    int np_changed = S.now_playing_view != S.last_np;
    long th0 = ui_timing() ? (long)clock_us() : 0;
    if (S.player) player_now(S.player, &S.now);
    if (S.player) say_failed();
    if (S.player) say_pod_failed();
    if (S.asleep) {                 /* drawn when the screen comes on (no animations meanwhile) */
        if (mode != R_CONTENT) S.wake_mode = R_SNAP;
        pending_free();
        return;
    }
    int cfv = !S.now_playing_view && S.stack[S.depth - 1].kind == L_COVER_FIND;
    show(S.list, !S.now_playing_view && !cfv);
    show(S.np, S.now_playing_view);
    hdr_art_refresh();
    /* Now Playing put away without a key (the cable's question over it): its lines
     * stop scrolling, as a key has them (hidden, they scrolled on unseen: woken 50
     * times a second, nothing drawn, till their passes ended) */
    if (np_changed && !S.now_playing_view) lay_marquee(&S.np_view, 0);
    show(S.cf, cfv);
    hdr_place();
    render_header_status();
    if (th0) g_render_head_us = (long)clock_us() - th0;
    if (cfv) {
        render_cf();
    } else if (S.now_playing_view) {
        if (g_flow) flow_free();    /* (a cover flow under it: its pictures given back meanwhile, read again when it shows) */
        render_np();
        if (np_changed && mode == R_ANIMATE) start_transition(TR_NP_IN);
    } else if (np_changed && mode == R_ANIMATE) {
        if (!render_flow(R_SNAP)) render_list(R_SNAP);
        start_transition(TR_NP_OUT);
    } else {
        if (!render_flow(mode)) render_list(mode);
    }
    /* the footer, under a list (as Now Playing slides in over one, too; not updated under it) */
    int foot = S.foot_on && !cfv && !g_flow;
    show(S.foot, foot && (!S.now_playing_view || S.tr == TR_NP_IN));
    if (foot && !S.now_playing_view) foot_update();
    S.last_np = S.now_playing_view;
    S.wrapped = 0;                         /* (Home's tiles and the cover flow: theirs said, or not wanted) */
    if (np_changed || S.anim_timer || S.hdr_view.n_anim || S.np_view.n_anim || S.np_view.n_meter || S.np_view.n_level ||
        lay_cover(&S.np_view)->spin)
        anim_arm();   /* (Now Playing's strips move only while it shows) */
    pending_free();   /* the key did not change screens: drop the unused snapshot */
}

/* ---------- navigation ---------- */

/* Playlists: the smart ones that have songs (as -LIB_SMART_*), then yours */
void playlists_load(level_t *l)
{
    library_list_free(&l->items);
    if (!S.lib) return;
    lib_list_t yours;
    if (library_list(S.lib, LIB_PLAYLISTS, 0, &yours) < 0) memset(&yours, 0, sizeof yours);
    int64_t *ids = malloc((size_t)(yours.n + LIB_SMART_N) * sizeof *ids);
    if (!ids) { l->items = yours; return; }
    int n = 0;
    /* (counted, not listed: Never played listed 49,341 songs on the 50,000-song
     * test library only to count them; Playlists took 1.1 s to open, 2026-12-06) */
    for (int k = 1; k < LIB_SMART_N; k++) {
        S.smart_n[k] = library_smart_count(S.lib, k);
        if (S.smart_n[k] > 0) ids[n++] = -k;
    }
    if (yours.n) memcpy(ids + n, yours.ids, (size_t)yours.n * sizeof *ids);
    n += yours.n;
    library_list_free(&yours);
    l->items.view = LIB_PLAYLISTS;
    l->items.ids = ids;
    l->items.n = n;
}

/* A playlist made, added to, taken from, renamed or deleted: every open list of
 * playlists (Playlists, Favourites' playlists) and every open playlist's songs read
 * again, each keeping its place (a list of playlists by the one selected). Those under
 * the menu kept what they had read: a playlist made from Add to playlist, inside
 * another playlist, wasn't in Playlists back there, nor a count changed. */
void playlists_changed(void)
{
    if (!S.lib) return;
    for (int d = 0; d < S.depth; d++) {
        level_t *l = &S.stack[d];
        if (l->kind != L_PLAYLISTS && l->kind != L_PLAYLIST_TRACKS) continue;
        int64_t was = l->kind == L_PLAYLISTS && l->sel < l->items.n ? l->items.ids[l->sel] : 0;
        library_list_free(&l->items);
        level_load(l);
        int sel = l->sel < l->items.n ? l->sel : (l->items.n ? l->items.n - 1 : 0);
        for (int i = 0; was && i < l->items.n; i++)
            if (l->items.ids[i] == was) { sel = i; break; }
        l->sel = sel;
        if (l->top > sel) l->top = sel;
    }
}

/* A library level's rows read into it (its items empty before: a new level,
 * or freed by the caller); what it lists is its kind and its parents */
void level_load(level_t *l)
{
    if (!library_backed(l->kind) || !S.lib) return;
    if (l->kind == L_CREDIT_TRACKS) library_list_credit_tracks(S.lib, l->parent, l->parent2, &l->items);
    else if (l->kind == L_COMPOSER_TRACKS) library_list_composer_tracks(S.lib, l->parent, l->parent2, &l->items);
    else if (l->kind == L_PLAYLISTS && !l->fav) playlists_load(l);
    else library_list(S.lib, lview(l), l->parent, &l->items);
}

/* Every level is in use (pages opened one from another, ten deep): said,
 * and nothing more opens until <Back> closes one. (Nothing was said, and
 * what followed a push wrote to the level on top as if it were the new one:
 * from Now Playing, <Menu> showed the list under it.) */
int stack_full(void)
{
    if (S.depth < (int)(sizeof S.stack / sizeof S.stack[0])) return 0;
    ui_toast("Too many screens open: <Back> closes one", 2500);
    return 1;
}

/* A level opened: its title the UI's own words (ui) or a name; a list of favourites alone (fav) */
int push_as(list_kind_t kind, const char *title, int64_t parent, int ui, int fav)
{
    if (stack_full()) return 0;
    /* A screen over a value being changed (quick settings, the USB question):
     * the change ends as OK would end it, an EQ's saved. Left on, the wheel
     * went on changing it from the new screen, and backing out of that
     * dropped an EQ change. */
    if (S.editing && S.depth > 0) {
        list_kind_t under = S.stack[S.depth - 1].kind;
        if (under == L_EQ_EDIT || under == L_EQ_BAND) eqe_changed(1);
        S.editing = 0;
    }
    level_t *l = &S.stack[S.depth++];
    memset(l, 0, sizeof *l);
    l->kind = kind;
    snprintf(l->title, sizeof l->title, "%s", title);
    l->title_ui = ui;
    l->parent = parent;
    l->fav = fav;
    if (kind == L_CREDIT_TRACKS || kind == L_COMPOSER_TRACKS) return 1;   /* push_*_tracks() fills it: the album isn't known here */
    if (kind == L_FAV_MENU) favm_load();
    if (kind == L_THEMES) themes_rescan();        /* (a theme copied to the card meanwhile: there without a restart) */
    level_load(l);
    if (kind == L_THEMES) l->sel = S.cur_theme >= 0 ? S.cur_theme : 0;
    if (kind == L_EQ) {                    /* the profiles on the card, now; the current one selected */
        S.eq_n = S.hooks.eq_list ? S.hooks.eq_list(S.eq_names, 64) : 0;
        for (int i = 0; i < S.eq_n; i++)
            if (!strcmp(S.eq_names[i], S.eq_name)) l->sel = i + 1;
        ui_toast(S.eq_n ? "<Menu> on an EQ: edit it" : "AutoEQ files go in fathom/eq. Or: New EQ", 2500);
    }
    if (kind == L_LIBRARY) lib_counts_load();
    return 1;
}

/* An artist's songs on one album (Artists > artist > album). */
static void push_credit_tracks(const char *title, int64_t artist, int64_t album)
{
    if (!push(L_CREDIT_TRACKS, title, artist)) return;
    level_t *l = &S.stack[S.depth - 1];
    l->parent2 = album;
    level_load(l);
}

static void push_composer_tracks(const char *title, int64_t composer, int64_t album)
{
    if (!push(L_COMPOSER_TRACKS, title, composer)) return;
    level_t *l = &S.stack[S.depth - 1];
    l->parent2 = album;
    level_load(l);
}

/* Open an artist found in Search: their Artists page if they're credited on
 * songs, else (an album artist only, like "Various Artists") their albums. */
static void push_artist(int64_t id, const char *name)
{
    int nalbums = 0, ncredited = 0;
    if (S.lib) library_artist_counts(S.lib, id, &nalbums, &ncredited);
    push(ncredited > 0 ? L_CREDIT_ALBUMS : L_ARTIST_ALBUMS, name, id);
}

/* The network can be used now (1). Else (0) Wi-Fi is asked for, or waited
 * for (then: what to do once it has connected, WT_*); or, with neither, why
 * not is said: the device's reason, or `need` where it gives none. */
int net_or_ask(int then, const char *need)
{
    char why[96] = "";
    if (!S.hooks.radio_ready || S.hooks.radio_ready(why, sizeof why) == 0) return 1;
    if (!wifi_ask_if_off(then)) ui_toast(why[0] ? why : need, 2500);
    return 0;
}

/* The same for the Lyrics screen (ui_lyrics.c), which has just put itself
 * away: the question, if one is asked, is drawn where it was opened from. */
int ui_net_or_ask(const char *need)
{
    int r = net_or_ask(WT_NONE, need);
    render(R_SNAP);
    return r;
}

/* Close the top level. If it was opened from Now Playing, go back there
 * (unless `stay` asks to remain in the lists, e.g. after "Go to album"). */
void pop_level(int stay)
{
    if (S.depth <= 1) return;
    level_t *l = &S.stack[S.depth - 1];
    int to_np = l->back_to_np && !stay;
    if (S.editing && (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND)) eqe_changed(1);   /* mid-edit: keep it */
    if (l->kind == L_EQ_BAND) qsort(S.eqe.band, (size_t)S.eqe.n, sizeof S.eqe.band[0], band_by_freq);
    if (l->kind == L_EQ_EDIT && S.hooks.eq_preview) S.hooks.eq_preview(NULL);         /* the output's own choice */
    if (l->kind == L_UNINSTALL) uninstall_overlay_close();
    if (l->kind == L_POD_SHOW) { S.pod_ci = -1; S.pod_cur[0] = '\0'; S.pod_ne = 0; }
    if (l->kind == L_PODCASTS) pod_free();
    if (l->kind == L_COVER_FIND) { cf_find_close(); cf_px_free(); }   /* (however it is closed: its search ends) */
    if (S.moving && l->kind == L_PLAYLIST_TRACKS) library_playlist_save(S.lib);   /* (a song moved: its file) */
    library_list_free(&l->items);
    S.depth--;
    if (l->kind == L_WIFI_PASS) entry_unkeep();
    S.editing = 0;
    S.moving = 0;
    /* the directory: a request for a level that's gone is dropped, and a list's stations go with it */
    if (S.rd_job && S.rd_job_depth > S.depth) rd_stop();
    if (l->kind == L_RDIR_RESULTS || l->kind == L_RDIR_SEARCH) rd_free_list();
    if (l->kind == L_RDIR_COUNTRIES) rd_free_countries();
    if (to_np) S.now_playing_view = 1;
    if (S.stack[S.depth - 1].kind == L_FAV_MENU) favm_load();   /* (one removed in a list under it: its count) */
    if (S.stack[S.depth - 1].kind == L_UNINSTALL) uninstall_overlay_again();   /* (the USB question closed over it) */
}

void pop(void) { pop_level(0); }

/* Open an overlay-like level (quick settings, context menu) from wherever we
 * are; 0 if it couldn't be (every level in use: Now Playing stays). */
int push_from_here(list_kind_t kind, const char *title, int64_t parent, int ui)
{
    if (!push_as(kind, title, parent, ui, 0)) return 0;
    S.stack[S.depth - 1].back_to_np = S.now_playing_view;
    S.now_playing_view = 0;
    return 1;
}

/* A menu opened from Now Playing (its own, or quick settings): what was
 * opened from it before goes first, with anything opened from that: the
 * queue, a song's info, the artist's page, quick settings and Bluetooth's
 * page from them, left under Now Playing by a long <Back>. Kept, each visit
 * left a level or two more, until all of them were in use. */
void np_levels_close(void)
{
    int d = 1;
    while (d < S.depth && !S.stack[d].back_to_np && !S.stack[d].from_np) d++;
    while (S.depth > d) pop_level(1);
}

/* Something that needs Wi-Fi, with Wi-Fi off: ask to turn it on (1), and
 * once it has connected do `then` (WT_*) where it was asked. On or starting
 * but not connected yet (the 10-20 s after a start, mostly): `then` is kept
 * for when it connects, as after "Turn on", and Wi-Fi is told to look for a
 * network now (2): what was pressed isn't thrown away. With nothing to do
 * then, from Now Playing (wifi_then_run does nothing there), or with no Wi-Fi
 * at all, the caller says why as before (0). */
int wifi_ask_if_off(int then)
{
    if (!S.hooks.wifi_state || !S.hooks.wifi_do) return 0;
    char busy[32] = "";
    ui_wifi_status_t st = {0};
    if (S.hooks.wifi_state(busy, sizeof busy, &st) || busy[0]) {
        char why[96];
        if (then == WT_NONE || S.now_playing_view || st.state == UI_WIFI_CONNECTED || !strcmp(busy, "Stopping")) return 0;
        if (S.hooks.radio_ready && S.hooks.radio_ready(why, sizeof why) == 0) return 0;   /* (usable as it is: a proxy) */
        level_t *l = &S.stack[S.depth - 1];
        S.wifi_then.what = then;
        S.wifi_then.armed = 1;
        S.wifi_then.depth = S.depth;
        S.wifi_then.kind = l->kind;
        S.wifi_then.sel = l->sel;
        S.wifi_then.at = lv_tick_get();
        if (S.hooks.wifi_wake) S.hooks.wifi_wake();
        if (then != WT_RDIR) ui_toast("Waiting for Wi-Fi", 2500);   /* (the directory's lists say it on a line) */
        return 2;
    }
    if (S.stack[S.depth - 1].kind == L_WIFI_ASK) return 1;
    S.wifi_then.what = then;
    S.wifi_then.armed = 0;
    return push_from_here(L_WIFI_ASK, "Turn on Wi-Fi?", 0, 1);
}

/* Wi-Fi connected (or gave up): what "Turn on Wi-Fi" was for. */
static void wifi_then_run(int connected)
{
    if (!S.wifi_then.armed) return;
    S.wifi_then.armed = 0;
    level_t *l = &S.stack[S.depth - 1];
    /* A list of the directory that says "Waiting for Wi-Fi", still open with
     * another screen over it by now (Now Playing, or quick settings and
     * Wi-Fi's page: where one goes to join a network): it is asked for, or
     * says it couldn't connect, all the same. Passed over as moved on from,
     * it said Waiting until <Play> was pressed on it. */
    int d = S.wifi_then.depth;
    if (S.wifi_then.what == WT_RDIR && d >= 1 && d <= S.depth && S.stack[d - 1].kind == S.wifi_then.kind &&
        (d < S.depth || (connected && S.now_playing_view)) && S.rd_state == RD_FAILED && !S.rd_job) {
        char why[96];
        if (!connected) snprintf(S.rd_msg, sizeof S.rd_msg, "%s", "Couldn't connect: Settings > Wi-Fi");
        else if (rd_ready(why, sizeof why)) {
            rd_ask(S.wifi_then.q_null ? NULL : &S.wifi_then.q);
            if (S.rd_job == RD_JOB_LIST) S.rd_job_depth = d;     /* (the answer is for its level, not the one on top) */
        }
        return;
    }
    if (!connected) {
        if (S.depth == S.wifi_then.depth && l->kind == S.wifi_then.kind) {
            if (S.wifi_then.what == WT_RDIR && S.rd_state == RD_FAILED && !S.rd_job) {   /* (its line said Waiting) */
                snprintf(S.rd_msg, sizeof S.rd_msg, "%s", "Couldn't connect: Settings > Wi-Fi");
                render(R_CONTENT);
            }
            ui_toast("Couldn't connect: Settings > Wi-Fi", 2500);
        }
        return;
    }
    if (S.now_playing_view || S.depth != S.wifi_then.depth || l->kind != S.wifi_then.kind) return;   /* moved on */
    if (S.wifi_then.what == WT_RDIR) rd_ask(S.wifi_then.q_null ? NULL : &S.wifi_then.q);
    else if (S.wifi_then.what == WT_POD_SEARCH) pod_search_run();
    else if (S.wifi_then.what == WT_OK && l->sel == S.wifi_then.sel) open_selected();
    render(R_ANIMATE);
}

void ui_usb_prompt(void)
{
    for (int d = 1; d < S.depth; d++)             /* (asked already: under quick settings too, not a second one) */
        if (S.stack[d].kind == L_USB_ASK) return;
    if (S.stack[S.depth - 1].kind == L_CONTEXT) pop_level(1);
    if (S.depth >= (int)(sizeof S.stack / sizeof S.stack[0])) pop_level(1);   /* (every level in use: the top one makes way for the question) */
    uninstall_overlay_close();   /* (Uninstall's screen is over everything: the question would be under it, and its Back took the question) */
    push_from_here(L_USB_ASK, "Connected to a computer", 0, 1);
    render(R_ANIMATE);
}

void ui_usb_prompt_close(void)
{
    int d = S.depth - 1;
    while (d > 0 && S.stack[d].kind != L_USB_ASK) d--;
    if (d <= 0) return;
    if (d == S.depth - 1) {
        pop();
        render(R_ANIMATE);
        return;
    }
    /* Under something opened over it (quick settings, a page of theirs): taken
     * out from between the levels, which stay as they are; the one that was
     * on it closes to where the question would have. (Left there, it showed
     * again with no cable, and the next cable put a second one on top.) */
    int to_np = S.stack[d].back_to_np;
    memmove(&S.stack[d], &S.stack[d + 1], (size_t)(S.depth - 1 - d) * sizeof S.stack[0]);
    S.depth--;
    if (to_np) S.stack[d].back_to_np = 1;
    /* (what is kept by a level's depth, for the levels that came down one) */
    if (S.rd_job && S.rd_job_depth > d + 1) S.rd_job_depth--;
    if (S.radio_from > d + 1) S.radio_from--;
    if (S.wifi_then.depth > d + 1) S.wifi_then.depth--;
    render(R_CONTENT);
}

static void reset_restart(lv_timer_t *t)
{
    (void)t;
    if (S.hooks.restart) S.hooks.restart();
}

static void open_quick(void)
{
    /* Open already (left under Now Playing, or under a page opened from it:
     * Bluetooth, Wi-Fi): shown, that page closed. A second one over it, each
     * time, used the levels up. */
    for (int d = S.depth - 1; d > 0; d--)
        if (S.stack[d].kind == L_QUICK) {
            while (S.depth > d + 1) pop_level(1);
            S.now_playing_view = 0;
            return;
        }
    if (S.now_playing_view) np_levels_close();
    if (S.stack[S.depth - 1].kind == L_CONTEXT) pop_level(1);
    push_from_here(L_QUICK, "Quick settings", 0, 1);
}

/* Shuffle all songs, or all albums (each played in order): Home's two items, and Menu on Home's
 * Songs and Albums. (Nothing to shuffle: said so, not an empty Now Playing.) */
void shuffle_library(int albums)
{
    if (S.lib && library_empty(S.lib)) toast_show(tr("No music found"), 2000, S.f->body);
    else if (S.player) { player_shuffle_all(S.player, albums); S.now_playing_view = 1; }
}

void home_edit_open(void)
{
    while (S.depth > 1) pop();
    S.stack[0].sel = home_index(H_SETTINGS);     /* (as Check for updates goes to About: Back walks out through each) */
    push_ui(L_SETTINGS, "Settings", 0);
    S.stack[S.depth - 1].sel = SET_INTERFACE;
    push_ui(L_INTERFACE, "Interface", 0);
    level_t *l = &S.stack[S.depth - 1];
    for (int r = 0, n = list_count(l); r < n; r++)
        if (setting_at(l, r) == ST_HOME_SCREEN) { l->sel = r; break; }
    open_selected();
}

static void open_selected(void)
{
    level_t *l = &S.stack[S.depth - 1];
    int64_t id = (library_backed(l->kind) && l->sel < l->items.n) ? l->items.ids[l->sel] : -1;
    char name[128];
    switch (l->kind) {
    case L_HOME:
        switch (l->sel < S.home_n ? S.home[l->sel] : -1) {
        case H_UPDATE: push_ui(L_UPD_ASK, "Update available", 0); break;
        case H_PACKS: push_ui(L_PACKS, "Language packs", 0); break;   /* (its first row: what the library needs) */
        case H_NOWPLAYING: S.now_playing_view = 1; break;
        case H_SHUFFLE:
        case H_SHUFFLE_ALBUMS:
            shuffle_library(S.home[l->sel] == H_SHUFFLE_ALBUMS);
            break;
        case H_ALBUMS: push_ui(L_ALBUMS, "Albums", 0); break;
        case H_ARTISTS: push_ui(L_ARTISTS, "Artists", 0); break;
        case H_ALBUM_ARTISTS: push_ui(L_ALBUM_ARTISTS, "Album artists", 0); break;
        case H_SONGS: push_ui(L_SONGS, "Songs", 0); break;
        case H_PLAYLISTS: push_ui(L_PLAYLISTS, "Playlists", 0); break;
        case H_GENRES: push_ui(L_GENRES, "Genres", 0); break;
        case H_COMPOSERS: push_ui(L_COMPOSERS, "Composers", 0); break;
        case H_YEARS: push_ui(L_YEARS, "Years", 0); break;
        case H_FOLDERS: push_ui(L_FOLDER, "Folders", 0); break;
        case H_SEARCH:
            entry_empty();
            search_run();
            push_ui(L_SEARCH, "Search", 0);
            break;
        case H_FAVOURITES: push_ui(L_FAV_MENU, "Favourites", 0); break;
        case H_RECENT_ADDED: push_ui(L_RECENT_ADDED, "Recently added", 0); break;
        case H_HISTORY: push_ui(L_HISTORY, "History", 0); break;
        case H_RADIO:   /* the station playing selected, else your first */
            radio_read();
            push_ui(L_RADIO, "Radio", 0);
            S.stack[S.depth - 1].sel = S.radio_n > 0 ? 1 : 0;
            for (int i = 0; i < S.radio_n; i++)
                if (rd_on_air(&S.radio[i])) { S.stack[S.depth - 1].sel = i + 1; break; }
            break;
        case H_SETTINGS: push_ui(L_SETTINGS, "Settings", 0); break;
        case H_PODCASTS: pod_open(); break;
        }
        break;
    case L_ALBUMS:
    case L_ARTIST_ALBUMS:
    case L_RECENT_ADDED:
    case L_GENRE_ALBUMS:
    case L_YEAR_ALBUMS:
        if (id >= 0 && library_album_name(S.lib, id, name, sizeof name) == 0) push(L_TRACKS, name, id);
        break;
    case L_GENRES:
        if (id >= 0 && library_genre_name(S.lib, id, name, sizeof name) == 0) push(L_GENRE_ALBUMS, name, id);
        break;
    case L_COMPOSERS:
        if (id >= 0 && library_composer_name(S.lib, id, name, sizeof name) == 0) push(L_COMPOSER_ALBUMS, name, id);
        break;
    case L_COMPOSER_ALBUMS:   /* their works on this album */
        if (id >= 0 && library_album_name(S.lib, id, name, sizeof name) == 0) push_composer_tracks(name, l->parent, id);
        break;
    case L_YEARS:
        if (id > 0) { snprintf(name, sizeof name, "%lld", (long long)id); push(L_YEAR_ALBUMS, name, id); }
        break;
    case L_FOLDER:
        if (l->sel >= l->items.n) break;
        if (id < 0) {                        /* a folder: open it */
            if (library_folder_name(S.lib, -id, name, sizeof name) == 0) push(L_FOLDER, name, -id);
        } else if (S.player) {               /* a song: the folder's songs, from this one */
            int64_t *songs = malloc((size_t)l->items.n * sizeof *songs);
            int ns = 0, at = 0;
            for (int i = 0; songs && i < l->items.n; i++)
                if (l->items.ids[i] > 0) { if (i == l->sel) at = ns; songs[ns++] = l->items.ids[i]; }
            if (ns) { player_play(S.player, songs, ns, at); S.now_playing_view = 1; }
            free(songs);
        }
        break;
    case L_HISTORY: push_ui(l->sel == 0 ? L_RECENT_PLAYED : L_MOST_PLAYED, HISTORY[l->sel], 0); break;
    case L_RADIO: {
        if (l->sel == 0) {                       /* Find stations */
            push_ui(L_RDIR, "Find stations", 0);
            break;
        }
        int i = l->sel - 1;
        if (!S.player || i >= S.radio_n) break;
        if (!net_or_ask(WT_OK, "")) break;   /* (one of your stations: only the device's own reason is said) */
        if (rd_on_air(&S.radio[i])) { S.now_playing_view = 1; break; }
        player_radio_play(S.player, S.radio, S.radio_n, i);
        S.radio_from = 0;
        S.now_playing_view = 1;
        break;
    }
    case L_RDIR:
        switch (l->sel) {
        case RD_MENU_SEARCH:
            if (stack_full()) break;
            entry_empty();
            S.find_jump = 0;
            push_ui(L_RDIR_SEARCH, "Search by name", 0);
            rd_free_list();
            break;
        case RD_MENU_RANDOM: {
            rdir_query_t q;
            rd_random_filter(&q, name, sizeof name);
            rd_random(&q);
            break;
        }
        case RD_MENU_POPULAR: {
            rdir_query_t q = {.by = RDIR_POPULAR};
            rd_open_results("Popular", 1, &q, NULL);
            break;
        }
        case RD_MENU_GENRES: push_ui(L_RDIR_GENRES, "Genres", 0); break;
        case RD_MENU_COUNTRIES:
            if (push_ui(L_RDIR_COUNTRIES, "Countries", 0)) rd_ask(NULL);
            break;
        }
        break;
    case L_RDIR_GENRES:
        if (l->sel < RDIR_N_GENRES) {
            rdir_query_t q = {.by = RDIR_TAG};
            rdir_genre_tag(l->sel, q.arg, sizeof q.arg);
            rd_open_results(RDIR_GENRES[l->sel], 1, &q, "tag");
        }
        break;
    case L_RDIR_COUNTRIES:
        if (l->sel < S.rd_cty_n) {
            rdir_query_t q = {.by = RDIR_COUNTRY};
            snprintf(q.arg, sizeof q.arg, "%s", S.rd_cty[l->sel].code);
            snprintf(name, sizeof name, "%s", S.rd_cty[l->sel].name);
            rd_open_results(name, 0, &q, "country");
        } else if (!S.rd_job && S.rd_state == RD_FAILED) {
            rd_ask(NULL);                        /* try again */
        }
        break;
    case L_RDIR_RESULTS:
        if (S.rd_n <= 0) { if (!S.rd_job && S.rd_state == RD_FAILED) rd_ask(&S.rd_q); }
        else if (l->sel == 0) rd_random(&S.rd_q);
        else rd_play(S.rd_st, S.rd_meta, S.rd_n, l->sel - 1);
        break;
    case L_RDIR_SEARCH:   /* (the letters: ui_key) */
        if (S.rd_n > 0) rd_play(S.rd_st, S.rd_meta, S.rd_n, l->sel - 1);
        else if (!S.rd_job && S.rd_state == RD_FAILED) rd_ask(&S.rd_q);
        break;
    case L_ALBUM_ARTISTS:
        if (id >= 0 && library_artist_name(S.lib, id, name, sizeof name) == 0) push(L_ARTIST_ALBUMS, name, id);
        break;
    case L_ARTISTS:
        if (id >= 0 && library_artist_name(S.lib, id, name, sizeof name) == 0) push(L_CREDIT_ALBUMS, name, id);
        break;
    case L_CREDIT_ALBUMS:   /* their songs on this album */
        if (id >= 0 && library_album_name(S.lib, id, name, sizeof name) == 0) push_credit_tracks(name, l->parent, id);
        break;
    case L_WIFI_ASK:
        pop();
        if (l->sel == 0 && S.hooks.wifi_do) {
            S.hooks.wifi_do(UI_WIFI_TOGGLE, NULL, NULL);
            settings_set_int("wifi.on", 1);
            level_t *b = &S.stack[S.depth - 1];
            S.wifi_then.armed = S.wifi_then.what != WT_NONE;
            S.wifi_then.depth = S.depth;
            S.wifi_then.kind = b->kind;
            S.wifi_then.sel = b->sel;
            S.wifi_then.at = lv_tick_get();
            ui_toast("Turning on Wi-Fi", 1500);
        }
        break;
    case L_UPD_ASK:
        if (l->sel == 0) {
            /* Settings > About > Check for updates, as if chosen there (it
             * offers to turn on Wi-Fi first if it's off) */
            while (S.depth > 1) pop();
            S.stack[0].sel = home_index(H_SETTINGS);
            push_ui(L_SETTINGS, "Settings", 0);
            S.stack[S.depth - 1].sel = SET_ABOUT;
            push_ui(L_ABOUT, "About", 0);
            level_t *a = &S.stack[S.depth - 1];
            int rows = list_count(a);               /* (the device's rows: about_n) */
            for (int r = 0; r < rows; r++)          /* Check for updates (What's new may come first) */
                if (about_row(r) == AB_CHECK) { a->sel = r; break; }
            open_selected();
        } else {
            const char *tag = update_offered();
            if (tag) {
                settings_set("update.ignored", tag);
                settings_save();
            }
            pop();
            home_sync();
            ui_toast("Hidden until a newer version", 2000);
        }
        break;
    case L_USB_ASK:
        pop();
        if (l->sel == 0 && S.hooks.usb_drive) S.hooks.usb_drive();
        if (l->sel == 1 && S.hooks.usb_dac) S.hooks.usb_dac();
        break;
    case L_HOME_EDIT: {
        int h = S.home_order[l->sel];
        if (h == H_SETTINGS) { ui_toast("Settings always stays on Home", 1500); break; }
        S.home_hidden[h] = !S.home_hidden[h];
        home_changed();
        break;
    }
    case L_PLAYLISTS:
        if (l->sel >= l->items.n) break;       /* (no row: -1 is that, and a smart playlist's number) */
        if (id < 0 && -id < LIB_SMART_N) push(L_SMART_TRACKS, tr(library_smart_name((int)-id)), -id);
        else if (id >= 0 && library_playlist_name(S.lib, id, name, sizeof name) == 0) push(L_PLAYLIST_TRACKS, name, id);
        break;
    case L_TRACKS:
    case L_CREDIT_TRACKS:
    case L_COMPOSER_TRACKS:
    case L_SONGS:
    case L_PLAYLIST_TRACKS:
    case L_SMART_TRACKS:
    case L_FAVOURITES:
    case L_RECENT_PLAYED:
    case L_MOST_PLAYED:
        if (id >= 0 && S.player) {
            player_play(S.player, l->items.ids, l->items.n, l->sel);
            S.now_playing_view = 1;
        }
        break;
    case L_WIFI:
        if (!S.hooks.wifi_do) break;
        int net, row = wifi_row(l->sel, &net);
        if (row == WR_TOGGLE) {
            /* (what it is now, as the toggle will find it: the list's copy is from its last
             * refresh, and a start that ended since saved the opposite of what was pressed) */
            char busy[sizeof S.wifi_busy] = "";
            int on = S.hooks.wifi_state ? S.hooks.wifi_state(busy, sizeof busy, NULL) : S.wifi_on;
            S.hooks.wifi_do(UI_WIFI_TOGGLE, NULL, NULL);   /* (while it says Starting: off) */
            settings_set_int("wifi.on", !on && strcmp(busy, "Starting"));
        } else if (row == WR_LINK) {
            if (S.wifi_st.state == UI_WIFI_CONNECTED) {
                char t[80];
                char dbm[16];
                snprintf(dbm, sizeof dbm, "%d", S.wifi_st.dbm);
                tr_fill(t, sizeof t, "%s, signal %s dBm", S.wifi_st.ip, dbm);
                ui_toast(t, 2500);
            }
        } else if (row == WR_SEARCH) {
            S.hooks.wifi_do(UI_WIFI_SCAN, NULL, NULL);
        } else if (net < S.wifi_n) {
            const ui_wifi_net_t *w = &S.wifi[net];
            if (w->connected) ui_toast("Connected", 1000);
            else if (w->secured == UI_WIFI_WPA3_ONLY && !w->saved) ui_toast("WPA3 only: the H2 can't join it", 2500);
            else if (w->saved || !w->secured) S.hooks.wifi_do(UI_WIFI_CONNECT, w->ssid, "");
            else if (!stack_full()) {                      /* a new network: its password */
                snprintf(S.wifi_pass_ssid, sizeof S.wifi_pass_ssid, "%s", w->ssid);
                entry_keep();
                char t[80];
                tr_fill(t, sizeof t, "Password for %s", w->ssid, NULL);
                push(L_WIFI_PASS, t, 0);
                ui_toast("<Play> adds a letter, <Menu>: a A 0 !", 2500);
            }
        }
        break;
    case L_SHARE:
        if (!S.hooks.share_do) break;
        if (l->sel == 0) {
            S.hooks.share_do(UI_SHARE_TOGGLE);
            if (!S.share_on && !wifi_ask_if_off(WT_NONE)) ui_toast("On while Wi-Fi is connected", 2000);
        } else if (S.share.state != UI_SHARE_ON) {
            if (S.share.state == UI_SHARE_WAITING) ui_toast("Settings > Wi-Fi: join a network", 2000);
        } else if (l->sel == 1) {
            ui_toast("Finder: https://fathom-h2.local", 3500);
        } else if (l->sel == 2) {
            ui_toast("Windows: Map network drive", 3000);
        } else if (l->sel == 5) {
            ui_toast("Compare it when the computer asks", 3000);
        } else if (l->sel == 6) {
            S.hooks.share_do(UI_SHARE_NEW_PASSWORD);
            ui_toast("New password: computers ask for it again", 2500);
        }
        share_look();
        render(R_CONTENT);
        break;
    case L_SSH:
        if (!S.hooks.ssh_do) break;
        if (l->sel == 0) {
            S.hooks.ssh_do(UI_SSH_TOGGLE);
            if (!S.ssh_on) ui_toast("On, over USB and Wi-Fi", 2500);
        } else if (S.ssh.state != UI_SSH_ON) {
        } else if (l->sel == 1 || l->sel == 2) {
            ui_toast("SFTP too: the music is in /mnt/sd/Music", 3000);
        } else if (l->sel == 5) {
            S.hooks.ssh_do(UI_SSH_NEW_PASSWORD);
            ui_toast("New password: the old one stops working", 2500);
        }
        ssh_look();
        render(R_CONTENT);
        break;
    case L_BLUETOOTH:
        if (!S.hooks.bt_do) break;
        S.bt_back_to = S.bt_back_gone = 0;
        if (l->sel == 0) S.hooks.bt_do(UI_BT_TOGGLE, NULL);
        else if (l->sel == 1) S.hooks.bt_do(UI_BT_SCAN, NULL);
        else if (l->sel == 2) {
            S.hooks.bt_do(UI_BT_RANGE, NULL);
            S.bt_back_to = l->sel;                 /* Bluetooth starts again: its rows go, and come back */
            ui_toast(settings_get_int("bluetooth.range", UI_BT_RANGE_DEFAULT) ? "Longer range: lower bitrate, no aptX. Reconnecting"
                                                            : "Best sound. Reconnecting", 2500);
        }
        else if (l->sel == 3) {
            settings_set_int("bluetooth.ear_pause", !settings_get_int("bluetooth.ear_pause", 1));
            render(R_CONTENT);
        }
        else if (l->sel - BT_DEV_ROW < S.bt_n) S.hooks.bt_do(UI_BT_PRESS, S.bt[l->sel - BT_DEV_ROW].addr);
        break;
    case L_SETTINGS: {
        static const list_kind_t sub[] = {L_SOUND, L_PLAYBACK, L_INTERFACE, L_WIFI, L_BLUETOOTH, L_POD_SETTINGS, L_DISPLAY,
                                          L_LIBRARY, L_USB, L_SHARE, L_POWER, L_SSH, L_ABOUT};   /* (as SETTINGS) */
        push_ui(sub[l->sel], SETTINGS[l->sel], 0);
        if (sub[l->sel] == L_WIFI && S.hooks.wifi_do) S.hooks.wifi_do(UI_WIFI_SCAN, NULL, NULL);   /* fresh networks */
        break;
    }
    case L_ABOUT:
        if (about_row(l->sel) == AB_INFO && !strcmp(S.about_lbl[l->sel], "Clock") && S.hooks.clock_set) {
            clock_open();
        } else if (about_row(l->sel) == AB_WHATSNEW) {
            whats_new_open();
        } else if (about_row(l->sel) == AB_TIPS) {
            points_open(1);
        } else if (about_row(l->sel) == AB_CHECK) {    /* Check for updates: from here, or */
            if (stack_full() || wifi_ask_if_off(WT_OK)) break;
            S.hooks.update_do(UI_UPD_CHECK);
            push_ui(L_UPDATE, "Updates", 0);
        } else if (about_row(l->sel) == AB_AUTO) {     /* by itself (on by default) */
            int on = !settings_get_int("update.auto", UI_UPDATE_AUTO_DEFAULT);
            settings_set_int("update.auto", on);
            settings_save();
            if (on) ui_toast("Three times a day, while the player rests on Wi-Fi", 3000);
        } else if (about_row(l->sel) == AB_UNINSTALL) {
            if (stack_full()) break;
            uninstall_look();
            if (S.uni.state != UI_UNI_PENDING) S.hooks.uninstall_do(UI_UNI_CHECK);
            S.uni_armed = 0;
            push_ui(L_UNINSTALL, "Uninstall Fathom", 0);
            ui_uninstall_changed();
        } else if (about_row(l->sel) == AB_RESET) {   /* Reset all settings: press twice */
            uint32_t now = lv_tick_get();
            if (pressed_again(&S.reset_armed, now)) {
                int used = settings_get_int("battery.used", 0);   /* (the battery's wear: not a setting) */
                settings_reset();
                if (used) settings_set_int("battery.used", used);
                library_set_album_artists(S.lib, album_artists_on());
                home_load();
                S.stack[0].sel = home_index(H_SETTINGS);
                if (S.hooks.brightness) S.hooks.brightness(brightness());
                if (S.hooks.screen_timeout) S.hooks.screen_timeout(screen_timeout());
                ui_set_theme(0);
                if (S.hooks.restart) {
                    /* the rest (language, sound, levelling, shuffle, Wi-Fi...) is
                     * set at start: start again, once the message has been seen */
                    ui_toast("Settings reset. Starting again", 2000);
                    lv_timer_t *rt = lv_timer_create(reset_restart, 1500, NULL);
                    if (rt) lv_timer_set_repeat_count(rt, 1);
                } else {
                    ui_toast("Settings reset", 1500);
                }
            } else {
                press_arm(&S.reset_armed, now, "Press again to reset all settings");
            }
        }
        break;
    case L_UPDATE: update_ok(l->sel); break;
    case L_UNINSTALL: uninstall_ok(l->sel); break;
    case L_PACKS: packs_ok(l->sel); break;
    case L_BATTERY:
        if (l->sel == 0) {                         /* the range: 24 hours or 7 days */
            S.bat_days = S.bat_days == 7 ? 1 : 7;
            battery_load();
        } else if (l->sel == 1) {
            if (!S.bat.have_since) { ui_toast("Not since a full charge yet", 2000); break; }
            S.bat_span = -1;
            push_ui(L_BAT_SPAN, "Since full charge", 0);
        } else if (S.bat.nspans) {
            push_ui(L_BAT_HISTORY, "History", 0);
        }
        break;
    case L_UNREAD: {                               /* where the file is, in full */
        char path[1024];
        if (S.lib && S.lib_unread > 0 && library_unread(S.lib, l->sel, path, sizeof path) == 0)
            toast_show(!strncmp(path, "/mnt/sd/", 8) ? path + 8 : path, 6000, S.f->body);
        break;
    }
    case L_BAT_HISTORY:
        if (l->sel < S.bat.nspans) {
            char day[32];
            S.bat_span = l->sel;
            bat_day(day, sizeof day, S.bat.span[l->sel].start);
            push(L_BAT_SPAN, day, 0);
        }
        break;
    case L_EQ:
        if (!S.hooks.eq_set) break;
        if (l->sel == 0) S.hooks.eq_set("");
        else if (l->sel - 1 < S.eq_n) S.hooks.eq_set(S.eq_names[l->sel - 1]);
        else eqe_new();
        break;
    case L_EQ_EDIT: {
        int n = S.eqe.n, r = l->sel - 1;                         /* (r: the row after the name's) */
        if (l->sel == 0) {                                       /* its name: typed again */
            if (stack_full()) break;
            snprintf(S.rename_eq_from, sizeof S.rename_eq_from, "%s", S.eqe_name);
            snprintf(S.entry, sizeof S.entry, "%s", S.eqe_name);
            S.rename_theme = 0;
            S.rename_eq = 2;
            S.entry_back = 0;
            S.entry_ch = 0;
            push_ui(L_RENAME, "EQ name", 0);
        } else if (r == 0) S.editing = 1;                        /* the preamp, with the wheel */
        else if (r <= n) {
            char t[80], hz[24];
            fmt_hz(hz, sizeof hz, S.eqe.band[r - 1].fc);
            snprintf(t, sizeof t, "%s %s", tr(EQ_TYPE_NAME[S.eqe.band[r - 1].type]), hz);
            push(L_EQ_BAND, t, r - 1);
        } else if (r == n + 1 && n < EQ_MAX_BANDS) {             /* a flat peak at 1 kHz, to shape */
            if (stack_full()) break;
            S.eqe.band[n] = (eq_band_t){EQ_PEAK, 1000, 0, 1};
            S.eqe.n++;
            eqe_changed(1);
            char t[80], hz[24];
            fmt_hz(hz, sizeof hz, 1000);
            snprintf(t, sizeof t, "%s %s", tr(EQ_TYPE_NAME[EQ_PEAK]), hz);
            push(L_EQ_BAND, t, n);
        } else {                                                 /* delete: press twice */
            uint32_t now = lv_tick_get();
            if (pressed_again(&S.eqe_del_armed, now)) {
                if (S.hooks.eq_remove && S.hooks.eq_remove(S.eqe_name) == 0) {
                    pop();                                       /* back to the list, without it */
                    S.eq_n = S.hooks.eq_list ? S.hooks.eq_list(S.eq_names, 64) : 0;
                    level_t *up = &S.stack[S.depth - 1];
                    if (up->sel > S.eq_n + 1) up->sel = S.eq_n + 1;
                    ui_toast("EQ deleted", 1500);
                } else {
                    ui_toast("Couldn't delete it", 2000);
                }
            } else {
                press_arm(&S.eqe_del_armed, now, "Press again to delete this EQ");
            }
        }
        break;
    }
    case L_EQ_BAND: {
        int b = (int)l->parent;
        if (b < 0 || b >= S.eqe.n) break;
        if (l->sel == 0) {                                       /* the type: the next one */
            S.eqe.band[b].type = (eq_type_t)((S.eqe.band[b].type + 1) % 3);
            eqe_changed(1);
        } else if (l->sel <= 3) {
            S.editing = 1;
        } else {                                                 /* remove */
            memmove(&S.eqe.band[b], &S.eqe.band[b + 1], (size_t)(S.eqe.n - b - 1) * sizeof S.eqe.band[0]);
            S.eqe.n--;
            eqe_changed(1);
            pop();
        }
        break;
    }
    case L_THEME_EDIT: case L_THEME_COLOURS: the_ok(l); break;
    case L_PODCASTS:
        if (l->sel == 0) {                        /* Find podcasts */
            if (stack_full()) break;
            entry_empty();
            S.find_jump = 0;                      /* (one still under way: its answer doesn't move the selection) */
            if (S.pod_search != 0) { S.pod_search = -1; S.pod_nf = 0; }
            push_ui(L_POD_SEARCH, "Find podcasts", 0);
        } else if (l->sel - 1 < S.pod_n) {
            pod_open_show(l->sel - 1);
        } else if (S.pod_opml[0] && podsync_import_opml(S.pod_opml) == 0) {
            ui_toast("Adding its shows\xE2\x80\xA6", 2000);
        }
        break;
    case L_POD_SHOW: pod_play_episode(l->sel); break;
    case L_POD_CHAPTERS:
        if (S.player && l->sel < S.pod_nch && S.now.podcast) {
            player_seek_by(S.player, (int)S.pod_ch[l->sel].start_ms - (int)S.now.pos_ms);
            if (!S.now.playing) player_pause(S.player, 0);
            pop();
            S.now_playing_view = 1;
        }
        break;
    case L_POD_SEARCH:                            /* a show found: add it */
        if (l->sel >= 1 && l->sel - 1 < S.pod_nf) {
            const pod_show_t *f = &S.pod_found[l->sel - 1];
            if (pod_subscribed(f->url)) ui_toast("Already in your podcasts", 1500);
            else if (podsync_subscribe(f) == 0) {
                if (S.pod_n < POD_MAX_SHOWS) S.pod_shows[S.pod_n++] = *f;   /* (marked Added now; read again later) */
                ui_toast("Added: reading its episodes", 2000);
            }
        }
        break;
    case L_THEMES: {
        if (l->sel >= S.n_themes) { the_open(-1); break; }   /* New basic theme */
        const theme_t *th = &S.themes[l->sel];
        if (th->status == THEME_ERROR) { ui_toast(th->note, 4000); break; }
        /* (a theme with pictures and fonts of its own takes a moment to set up: said while it does,
         * the toast drawn now, before the work holds up the screen) */
        int other = l->sel != S.cur_theme;
        long t0 = (long)clock_us(), t1 = t0;
        if (other) { ui_toast("Setting theme\xE2\x80\xA6", 60000); lv_refr_now(NULL); t1 = (long)clock_us(); }
        ui_set_theme(l->sel);
        if (other) {
            /* the new theme's first picture drawn now, with the toast still over it: its fonts'
             * letters and its pictures are made the first time they're drawn, and that, not
             * setting it up, is most of the wait */
            long t2 = (long)clock_us();
            lv_refr_now(NULL);
            long t3 = (long)clock_us();
            toast_hide(NULL);
            fprintf(stderr, "theme: %s chosen: %ld ms (the toast %ld, setting up %ld, the first picture %ld)\n", th->name,
                    (t3 - t0) / 1000, (t1 - t0) / 1000, (t2 - t1) / 1000, (t3 - t2) / 1000);
        }
        if (th->status == THEME_WARN) ui_toast(th->note, 4000);
        break;
    }
    case SETTING_PAGES:
        setting_ok(setting_at(l, l->sel));
        break;
    case L_CONTEXT: if (l->sel < S.ctx_n) run_context(S.ctx[l->sel]); break;
    case L_SEARCH:
        if (l->sel >= 1) {
            int64_t rid;
            int kind = search_kind(l->sel - 1, &rid);
            if (rid < 0) break;
            if (kind == 0 && library_artist_name(S.lib, rid, name, sizeof name) == 0) push_artist(rid, name);
            else if (kind == 1 && library_album_name(S.lib, rid, name, sizeof name) == 0) push(L_TRACKS, name, rid);
            else if (kind == 2 && S.player) {    /* the songs found, from this one */
                int at = 0;
                for (int i = 0; i < S.found.n_songs; i++)
                    if (S.found.songs[i] == rid) { at = i; break; }
                player_play(S.player, S.found.songs, S.found.n_songs, at);
                S.now_playing_view = 1;
            }
        }
        break;
    case L_FAV_MENU:
        if (l->sel >= S.favm_rows) break;
        switch (S.favm_row[l->sel]) {
        case FAVM_SONGS: push_ui(L_FAVOURITES, "Favourite songs", 0); break;
        case FAVM_ALBUMS: push_fav(L_ALBUMS, "Favourite albums"); break;
        case FAVM_ARTISTS: push_fav(L_ARTISTS, "Favourite artists"); break;
        case FAVM_PLAYLISTS: push_fav(L_PLAYLISTS, "Favourite playlists"); break;
        case FAVM_RADIO:                       /* your stations: Radio, as Home opens it */
            radio_read();
            if (!push_ui(L_RADIO, "Radio", 0)) break;
            S.stack[S.depth - 1].sel = S.radio_n > 0 ? 1 : 0;
            for (int i = 0; i < S.radio_n; i++)
                if (rd_on_air(&S.radio[i])) { S.stack[S.depth - 1].sel = i + 1; break; }
            break;
        }
        break;
    case L_NP_FAVS: {                          /* this song, album or artist: a favourite or not */
        if (l->sel >= S.npf_n || !S.lib) break;
        int k = S.npf_kind[l->sel], on;
        int64_t fid = S.npf_id[l->sel];
        if (k == NPF_SONG) {
            on = library_favourite(S.lib, fid) <= 0;
            library_set_favourite(S.lib, fid, on);
            S.fav_gen++;                       /* (Now Playing's mark asks again) */
        } else {
            lib_fav_t f = k == NPF_ALBUM ? LIB_FAV_ALBUM : LIB_FAV_ARTIST;
            on = !library_fav(S.lib, f, fid);
            library_set_fav(S.lib, f, fid, on);
        }
        ui_toast(on ? "Added to favourites" : "Removed from favourites", 1500);
        favs_changed();
        render(R_CONTENT);
        break;
    }
    case L_PICK_PLAYLIST: {
        int64_t pl;
        if (l->parent != S.pick_gen) {         /* left open while another was used: its songs are gone */
            pop();
            ui_toast("Choose Add to playlist again", 2000);
            break;
        }
        if (l->sel == 0) {                     /* a new one: "Playlist N" (renamed from its menu) */
            char nm[48];
            library_playlist_new_name(S.lib, nm, sizeof nm);
            pl = library_playlist_create(S.lib, nm);
        } else {
            pl = S.pick_pls.ids[l->sel - 1];
        }
        char msg[192] = "Can't write the playlist";
        if (pl > 0 && library_playlist_add(S.lib, pl, S.pick_ids.ids, S.pick_ids.n) == 0) {
            char nm[128] = "";
            library_playlist_name(S.lib, pl, nm, sizeof nm);
            tr_fill(msg, sizeof msg, "Added to %s", nm, NULL);
        }
        pop();
        playlists_changed();                   /* (the new one, the count, in the lists under the menu) */
        ui_toast(msg, 1500);
        break;
    }
    case L_QUEUE:
        if (S.player && l->sel < list_count(l)) { player_queue_jump(S.player, l->sel); S.now_playing_view = 1; l->sel = 0; }
        break;
    default: break;
    }
}

void ui_covers_changed(void)
{
    /* covers made since they were asked for (a scan finding them in the
     * background): the lists' thumbnails forgotten and drawn again, and Now
     * Playing's cover, if it had none */
    covers_reset(1);
    if (S.now_playing_view && S.player && !S.now.radio && !S.now.podcast) load_art();
    render(R_CONTENT);
}

void ui_library_changed(void)
{
    /* Refreshed in place (a background scan may finish while you listen or
     * browse): every open list is read again, keeping its place where it can. */
    S.lib_gen++;
    covers_reset(1);
    finish_transition();
    pending_free();
    for (int d = 0; d < S.depth; d++) {
        level_t *l = &S.stack[d];
        if (!library_backed(l->kind) || !S.lib) continue;
        int64_t was = l->sel < l->items.n ? l->items.ids[l->sel] : -1;
        library_list_free(&l->items);
        level_load(l);
        int sel = l->sel < l->items.n ? l->sel : (l->items.n ? l->items.n - 1 : 0);
        for (int i = 0; i < l->items.n; i++)
            if (l->items.ids[i] == was) { sel = i; break; }
        l->sel = sel;
        if (l->top > sel) l->top = sel;
    }
    if (level_find(L_SEARCH) >= 0) {   /* (Search wherever it is: under a menu or an album it found, too) */
        search_run();
        search_settle();   /* (the answer waited for: the results before the change name songs that may be gone) */
    }
    if (level_find(L_LIBRARY) >= 0) lib_counts_load();
    render(R_SNAP);
}

void ui_wifi_changed(void)
{
    ui_wifi_status_t st = {0};
    char busy[32];
    int on = S.hooks.wifi_state ? S.hooks.wifi_state(busy, sizeof busy, &st) : 0;
    /* the header's icon: hidden with Wi-Fi off, dimmed while it's on with no
     * network (it showed only while one was being joined: Wi-Fi on and out of
     * range looked off), full once connected */
    int link = !on ? 0 : st.state == UI_WIFI_CONNECTED ? 2 : 1;
    if (link != S.wifi_link) {
        S.wifi_link = link;
        if (S.header) render_header_status();
    }
    if (link == 2) wifi_then_run(1);
    page_changed(L_WIFI, PC_QUICK);
}

void ui_share_changed(void) { page_changed(L_SHARE, 0); }

void ui_ssh_changed(void) { page_changed(L_SSH, 0); }

void ui_bt_changed(void) { page_changed(L_BLUETOOTH, PC_QUICK); }

void ui_set_eq(const char *profile, const char *output)
{
    snprintf(S.eq_name, sizeof S.eq_name, "%s", profile ? profile : "");
    snprintf(S.eq_out, sizeof S.eq_out, "%s", output ? output : "");
    if (S.depth > 0) render(R_CONTENT);
}

/* With the screen off nothing is drawn or sent to the panel (LVGL takes no
 * invalidations, renders are put off, scrolling text stops): keys and the
 * player carry on as usual. Woken, the screen is drawn whole, as it is now. */
void ui_set_awake(int on)
{
    if (S.asleep == !on) return;
    S.asleep = !on;
    if (!S.header) return;
    if (!on) {
        /* Nothing more is drawn from here: what the panel holds is the screen
         * as it was. (The covers given back first, their pictures hidden, were
         * drawn so once more: a cover flow's panel gone, the rows under it,
         * which are another list's, were what the panel held, and what showed
         * for a moment when the screen came back on. Seen in a screenshot of
         * the owner's H2, its screen off in Albums: Home's rows under
         * "Albums", 2026-11-25.) */
        lv_display_enable_invalidation(NULL, false);
        covers_free();                        /* (read again when the screen's back) */
        flow_free();
        render_header_status();               /* (the charging pulse stops) */
        marquee_set(0);
        if (S.marquee_timer) lv_timer_pause(S.marquee_timer);
        anim_arm();                           /* (a strip of frames stops) */
        lyrics_awake(0);
        return;
    }
    lv_display_enable_invalidation(NULL, true);
    render_mode_t m = S.wake_mode;
    S.wake_mode = R_CONTENT;
    render(m);
    lyrics_awake(1);
    lv_obj_invalidate(lv_screen_active());
    lv_obj_invalidate(lv_layer_top());
    marquee_arm();
    anim_arm();
    rows_ahead_awake();
}

void ui_set_pure(int pure, int bitperfect)
{
    if (S.pure == !!pure && S.bitperfect == !!bitperfect) return;
    S.pure = !!pure;
    S.bitperfect = !!bitperfect;
    if (S.depth > 0) render(R_CONTENT);
}

void ui_set_output(const char *name)
{
    snprintf(S.output, sizeof S.output, "%s", name ? name : "");
    if (S.now_playing_view) render(R_CONTENT);
}

static void key_do(ui_key_t k);

void ui_key(ui_key_t k)
{
    int wheel = (k == UI_KEY_UP || k == UI_KEY_DOWN) && !S.now_playing_view && !S.asleep;
    long t0 = ui_timing() || wheel ? (long)clock_us() : 0;
    g_last_key_ms = lv_tick_get();
    if (wheel) {
        g_spinning = lv_tick_elaps(g_last_step_ms) < SPIN_MS;
        g_last_step_ms = lv_tick_get();
    }
    g_wheel_step = wheel;
    key_do(k);
    g_spinning = g_wheel_step = 0;
    if (t0) {
        long us = (long)clock_us() - t0;
        if (wheel) scroll_timing_key(us);
        if (!ui_timing()) return;
        ui_took("a key", us);
        if (us > 15000) fprintf(stderr, "flow: a key took %ld ms\n", us / 1000);
    }
}

void ui_media_key(ui_key_t k)
{
    S.media_key = 1;
    ui_key(k);
    S.media_key = 0;
}

/* Prev's (0) or Next's (1) light, a layout's prev_key and next_key states: on
 * for ms (a skip: half a second; winding: a little longer than its repeat, so it
 * stays on while the key is held), then off by itself */
static lv_timer_t *g_key_lit_timer;

static void key_lit_tick(lv_timer_t *t)
{
    uint32_t now = lv_tick_get();
    int changed = 0;
    for (int i = 0; i < 2; i++)
        if (S.key_lit[i] && (int32_t)(now - S.key_lit[i]) >= 0) { S.key_lit[i] = 0; changed = 1; }
    if (!S.key_lit[0] && !S.key_lit[1]) lv_timer_pause(t);
    if (changed) render(R_CONTENT);
}

static void key_light(int which, uint32_t ms)
{
    S.key_lit[which] = lv_tick_get() + ms;
    if (!S.key_lit[which]) S.key_lit[which] = 1;      /* (0 means off) */
    if (!g_key_lit_timer) g_key_lit_timer = lv_timer_create(key_lit_tick, 50, NULL);
    if (g_key_lit_timer) lv_timer_resume(g_key_lit_timer);
}

static void key_do(ui_key_t k)
{
    /* a toast held until <Back>: <Back> puts it away, and does nothing else */
    if (S.toast_held && k == UI_KEY_BACK) {
        toast_hide(NULL);
        return;
    }
    /* the screen as it is, before this key changes any of it: the texts put back from
     * scrolling (marquee_arm) marked the title and the rows to be drawn again, and a
     * copy of the screen (capture_copy) then drew them first, every OK and Back */
    if (k == UI_KEY_OK || k == UI_KEY_BACK || k == UI_KEY_BACK_LONG) capture();
    int had_help = S.help_shown;
    help_hide();
    /* (a media key with the screen off: no text set scrolling, which went on
     * 60 times a second until the screen came on; waking arms it) */
    if (!S.asleep) marquee_arm();
    level_t *l = &S.stack[S.depth - 1];
    player_t *pl = S.player;
    if (S.upd_ov && update_overlay_key(k)) return;
    if (S.scan_ov && scan_overlay_key(k)) return;
    if (S.wn_ov && whats_new_key(k)) return;
    if (S.lyr_ov && (k == UI_KEY_BACK_LONG || k == UI_KEY_MENU_LONG)) {
        /* a long Back: Now playing, as anywhere; a long Menu: quick settings (over
         * the lyrics they'd open unseen: these go first) */
        lyrics_close();
        if (k == UI_KEY_BACK_LONG) {
            S.now_playing_view = 1;
            render(R_ANIMATE);
            return;
        }
    }
    if (S.lyr_ov && lyrics_key(k)) return;
    if (S.uni_ov && uninstall_overlay_key(k)) return;
    if (S.clk_ov && clock_key(k)) return;
    /* Typing: <Prev> and <Next> move the cursor through what's typed (not the
     * track: a letter wrong at the start no longer means deleting the rest).
     * With the screen off, and from the headphones' buttons, they are the
     * track's as everywhere: nobody is typing with those. */
    if (!S.asleep && !S.media_key && !S.now_playing_view && typing_on(l) && (k == UI_KEY_PREV || k == UI_KEY_NEXT)) {
        int cur = entry_cur();
        int len = (int)strlen(S.entry);
        if (k == UI_KEY_PREV && cur > 0) S.entry_back = len - entry_before(S.entry, cur);
        if (k == UI_KEY_NEXT && S.entry_back > 0) S.entry_back = len - entry_after(S.entry, cur);
        render(R_CONTENT);
        return;
    }
    /* keys that do the same thing everywhere */
    switch (k) {
    case UI_KEY_PLAY: if (pl) player_toggle_pause(pl); render(R_CONTENT); return;
    case UI_KEY_PREV: if (pl) player_prev(pl); key_light(0, 500); render(R_CONTENT); return;
    case UI_KEY_NEXT:
        if (pl && !player_next(pl)) ui_toast("End of queue", 1500);   /* (the song plays on) */
        key_light(1, 500);
        render(R_CONTENT);
        return;
    case UI_KEY_MENU:   /* context menu; pressing again closes it (or quick settings) */
        if (!S.now_playing_view && l->kind == L_WIFI_PASS) {   /* a password: the next group (a, A, 0, !) */
            int g = 0, ng = (int)(sizeof PASS_GROUPS / sizeof PASS_GROUPS[0]);
            while (g < ng && PASS_GROUPS[g] <= S.entry_ch) g++;
            S.entry_ch = PASS_GROUPS[g % ng];
            render(R_CONTENT);
            return;
        }
        if (!S.now_playing_view && typing_on(l)) {      /* typing: finished (Results, Search, Done) */
            entry_finish(l);
            render(R_ANIMATE);
            return;
        }
        if (!S.now_playing_view && l->kind == L_HOME_EDIT && !had_help) {   /* Home screen items: the item moves with the wheel, */
            S.moving = !S.moving;                  /* or is put down (as Play and Back put it down) */
            render(R_ANIMATE);
            return;
        }
        if (!S.now_playing_view && (l->kind == L_CONTEXT || l->kind == L_QUICK)) pop();
        else if (had_help) ;                       /* (Menu again: just put it away) */
        else if (show_help(l)) ;
        else if (open_context()) ui_toast("No actions here", 1000);
        render(R_ANIMATE);
        return;
    case UI_KEY_MENU_LONG: open_quick(); render(R_ANIMATE); return;
    case UI_KEY_SEEK_BACK:
    case UI_KEY_SEEK_FWD: {
        /* held: 2 s steps, then 5 s after ~2 s, then 15 s after ~5 s (repeats every ~200 ms) */
        uint32_t now = lv_tick_get();
        S.seek_streak = now - S.seek_last < 400 ? S.seek_streak + 1 : 0;
        S.seek_last = now;
        int step = S.seek_streak < 10 ? 2000 : S.seek_streak < 25 ? 5000 : 15000;
        if (pl) player_seek_by(pl, k == UI_KEY_SEEK_FWD ? step : -step);
        key_light(k == UI_KEY_SEEK_FWD, 450);         /* (repeated every ~200 ms while held: lit throughout) */
        if (pl && !S.now_playing_view) {
            player_now_t n;
            player_now(pl, &n);
            char a[16], b[16], t[48];
            fmt_time(a, sizeof a, (int)(n.pos_ms / 1000), 0);
            fmt_time(b, sizeof b, (int)(n.len_ms / 1000), 0);
            snprintf(t, sizeof t, "%s / %s", a, b);
            ui_toast(t, 800);
        }
        render(R_CONTENT);
        return;
    }
    case UI_KEY_BRIGHTER: set_brightness(brightness() + 1); render(R_CONTENT); return;
    case UI_KEY_DIMMER: set_brightness(brightness() - 1); render(R_CONTENT); return;
    default: break;
    }
    if (!S.now_playing_view && l->kind == L_COVER_FIND) {   /* Find cover: turn through the matches */
        if (k == UI_KEY_UP || k == UI_KEY_DOWN || k == UI_KEY_OK) {
            cover_find_key(k);
            render(R_ANIMATE);
            return;
        }
        if (k == UI_KEY_BACK || k == UI_KEY_BACK_LONG) {
            cf_find_close();
            pop_level(k == UI_KEY_BACK_LONG);
            if (k == UI_KEY_BACK_LONG) S.now_playing_view = 1;
            render(R_ANIMATE);
            return;
        }
    }
    /* A long Back: Now playing, whatever is under way. A queue item or a song
     * being moved stays where it is; a value being changed keeps its change
     * (an EQ's saved, as <Back> saves it). Typing goes there by itself. */
    if (k == UI_KEY_BACK_LONG && !S.now_playing_view && !typing_on(l)) {
        if (S.editing && (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND)) eqe_changed(1);
        if (S.moving && l->kind == L_PLAYLIST_TRACKS) library_playlist_save(S.lib);   /* (a song moved: its file) */
        S.moving = 0;
        S.editing = 0;
        S.now_playing_view = 1;
        render(R_ANIMATE);
        return;
    }
    if (S.now_playing_view) {
        int len = (int)(S.now.len_ms / 1000);
        switch (k) {
        case UI_KEY_UP: case UI_KEY_DOWN:      /* scrub: move the marker; faster the faster you turn */
            if (!pl || !S.now.active || len <= 0) break;
            if (!S.scrubbing) {
                S.scrubbing = 1;
                S.scrub_s = (int)(S.now.pos_ms / 1000);
                S.scrub_seq = player_seq(pl);
            }
            S.scrub_s += (k == UI_KEY_UP ? -5 : 5) * wheel_step(1000);
            if (S.scrub_s < 0) S.scrub_s = 0;
            if (S.scrub_s > len - 1) S.scrub_s = len - 1;
            S.scrub_last = lv_tick_get();
            break;
        case UI_KEY_OK:
            if (S.scrubbing && pl) {
                S.scrubbing = 0;
                player_now_t at;        /* (where the song is now: S.now is as last drawn, up to a second ago) */
                player_now(pl, &at);
                player_seek_by(pl, S.scrub_s * 1000 - (int)at.pos_ms);
            } else if (pl) {
                player_toggle_pause(pl);
            }
            break;
        case UI_KEY_BACK: case UI_KEY_BACK_LONG:
            if (S.scrubbing && k == UI_KEY_BACK) S.scrubbing = 0;   /* cancel */
            else { S.scrubbing = 0; S.now_playing_view = 0; }
            break;
        default: break;
        }
        render(R_ANIMATE);
        return;
    }
    int n = list_count(l);
    if (typing_on(l)) {                               /* typing with the wheel */
        const char *letters = entry_letters(l->kind);
        int nl = (int)strlen(letters);
        if (S.entry_ch < 0 || S.entry_ch > nl) S.entry_ch = nl;   /* (never a letter this screen hasn't) */
        size_t len = strlen(S.entry);
        size_t cur = (size_t)entry_cur();          /* letters go in, and Back takes one out, here */
        switch (k) {
        case UI_KEY_UP: S.entry_ch = (S.entry_ch + nl) % (nl + 1); break;
        case UI_KEY_DOWN: S.entry_ch = (S.entry_ch + 1) % (nl + 1); break;
        case UI_KEY_OK:
            if (S.entry_ch == nl) {                       /* the wheel's end: Results / Search / Join / Done */
                entry_finish(l);
            } else if (len + 1 < (l->kind == L_WIFI_PASS ? sizeof S.entry : ENTRY_CAP)) {
                char c = letters[S.entry_ch];
                /* names: a capital at the start of each word */
                if (l->kind == L_RENAME && c >= 'a' && c <= 'z' && (cur == 0 || S.entry[cur - 1] == ' ')) c -= 32;
                if (l->kind == L_WIFI_PASS && len + 1 > 63) {   /* (64: only a router's key, all hexadecimal digits) */
                    char key[64];
                    memcpy(key, S.entry, 63);
                    key[63] = c;
                    if (wifitxt_pass_ok(key, sizeof key) != 2) { ui_toast("63 characters at most", 1500); break; }
                }
                memmove(S.entry + cur + 1, S.entry + cur, len - cur + 1);
                S.entry[cur] = c;
                if (l->kind == L_SEARCH) search_run();
                find_soon(l);
            }
            break;
        case UI_KEY_BACK:                                  /* delete the letter before the cursor; nothing typed: leave */
            if (cur > 0) {
                memmove(S.entry + entry_before(S.entry, (int)cur), S.entry + cur, len - cur + 1);
                if (l->kind == L_SEARCH) search_run();
                find_soon(l);
            } else if (!len) {
                pop();
            }                                              /* (at the start of something typed: nothing to delete) */
            break;
        case UI_KEY_BACK_LONG: S.now_playing_view = 1; break;
        default: break;
        }
        render(R_ANIMATE);
        return;
    }
    /* The typing left for the results. <Back> in them: up to the typing row
     * (a row still: what's typed is kept, and nothing is deleted); <Back>
     * there: out of the screen (two presses however much is typed, where it
     * took one a letter); <Play> there: the letters again. */
    if (is_typing_row(l, 0) && (k == UI_KEY_BACK || (k == UI_KEY_OK && l->sel == 0))) {
        if (k == UI_KEY_OK) {
            l->typed = 0;
        } else if (l->sel > 0) {
            l->sel = 0;
        } else {
            pop();
        }
        render(R_ANIMATE);
        return;
    }
    if (S.moving && l->kind == L_PLAYLIST_TRACKS) {   /* moving a song in your playlist */
        int d = k == UI_KEY_UP ? -1 : k == UI_KEY_DOWN ? 1 : 0;
        if (d && library_playlist_move_rows(S.lib, l->parent, l->sel, d) == 0) {   /* (the rows: the file when the move ends) */
            int64_t t = l->items.ids[l->sel];
            l->items.ids[l->sel] = l->items.ids[l->sel + d];
            l->items.ids[l->sel + d] = t;
            l->sel += d;
        } else if (k == UI_KEY_OK || k == UI_KEY_BACK) {
            S.moving = 0;
            library_playlist_save(S.lib);
        }
        render(R_ANIMATE);                 /* (the pill goes with the item) */
        return;
    }
    if (S.moving && l->kind == L_HOME_EDIT) {   /* moving a Home item with the wheel */
        int d = k == UI_KEY_UP ? -1 : k == UI_KEY_DOWN ? 1 : 0;
        if (d && l->sel + d >= 0 && l->sel + d < H_N) {
            int t = S.home_order[l->sel];
            S.home_order[l->sel] = S.home_order[l->sel + d];
            S.home_order[l->sel + d] = t;
            l->sel += d;
            home_changed();
        } else if (k == UI_KEY_OK || k == UI_KEY_BACK) {
            S.moving = 0;
        }
        render(R_ANIMATE);                 /* (the pill goes with the item) */
        return;
    }
    queue_move_follow(l);
    if (S.moving && l->kind == L_QUEUE) {   /* moving a queued track with the wheel */
        switch (k) {
        case UI_KEY_UP: if (l->sel > 0) { player_queue_move(pl, l->sel, -1); l->sel--; } break;
        case UI_KEY_DOWN: if (l->sel < n - 1) { player_queue_move(pl, l->sel, +1); l->sel++; } break;
        case UI_KEY_OK: case UI_KEY_BACK: S.moving = 0; break;
        default: break;
        }
        render(R_ANIMATE);                 /* (the pill goes with the item) */
        return;
    }
    if (S.editing && (l->kind == L_THEME_EDIT || l->kind == L_THEME_COLOURS)) {   /* a theme's value, with the wheel */
        switch (k) {
        case UI_KEY_UP: the_adjust(l, -1); break;
        case UI_KEY_DOWN: the_adjust(l, +1); break;
        case UI_KEY_OK: case UI_KEY_BACK: S.editing = 0; break;
        default: break;
        }
        render(R_CONTENT);
        return;
    }
    if (l->kind == L_THEME_EDIT && k == UI_KEY_BACK && the_changed()) {   /* leaving it unsaved: press twice */
        if (!press_twice(&S.the_back_armed, "Not saved: press <Back> again to leave it")) {
            render(R_CONTENT);
            return;
        }
    }
    if (S.editing && (l->kind == L_EQ_EDIT || l->kind == L_EQ_BAND)) {   /* an EQ value, with the wheel */
        switch (k) {
        case UI_KEY_UP: eqe_adjust(l, -1); break;
        case UI_KEY_DOWN: eqe_adjust(l, +1); break;
        case UI_KEY_OK: case UI_KEY_BACK: S.editing = 0; eqe_changed(1); break;   /* done: saved */
        default: break;
        }
        render(R_CONTENT);
        return;
    }
    if (S.editing && is_setting_level(l->kind)) {   /* changing a value */
        setting_t st = setting_at(l, l->sel);
        int dir = k == UI_KEY_UP ? -1 : k == UI_KEY_DOWN ? 1 : 0;
        switch (k) {
        case UI_KEY_UP:
        case UI_KEY_DOWN:
            if (st == ST_BRIGHTNESS) set_brightness(brightness() + dir);
            else if (S.hooks.sound_adjust)
                S.hooks.sound_adjust(sound_of(st), dir);
            break;
        case UI_KEY_OK: case UI_KEY_BACK: S.editing = 0; break;
        default: break;
        }
        render(R_CONTENT);
        return;
    }
    switch (k) {
    case UI_KEY_UP:
    case UI_KEY_DOWN: {
        int step = wheel_step(n);
        if (flow_on(l)) {
            /* A cover flow: a quick turn goes a letter at a time (the next
             * one's first album; back, this letter's first, then the one
             * before's), where the list's leaps of 8 and 20 albums passed
             * whole letters by; the letters are along the foot, so none is
             * shown over the covers. Not by name: three albums at most. */
            if (step > 1 && flow_lettered(l) && n > 0) {
                if (k == UI_KEY_DOWN) l->sel = letter_next(l, l->sel);
                else {
                    int first = letter_first(l, l->sel);
                    l->sel = first < l->sel || first == 0 ? first : letter_first(l, first - 1);
                }
                break;
            }
            if (step > 3) step = 3;
        }
        int sel = l->sel + (k == UI_KEY_DOWN ? step : -step);
        /* The library's lists go round (display.wrap): a turn past the last row to the first,
         * and back. Only those Home opens (Albums, Artists, Songs ...), not what they open (an
         * artist's albums, an album's songs), nor Home, Settings and the menus. Only a step from
         * the end itself, and only turning slowly: a fast turn (the clicks close together, or
         * the letter showing) stops at the end, and a slow click after it goes on round. */
        if (n > 1 && wraps(l) && S.wheel_streak == 0 && !(S.letter && !lv_obj_has_flag(S.letter, LV_OBJ_FLAG_HIDDEN)) &&
            ((k == UI_KEY_DOWN && l->sel == n - 1) || (k == UI_KEY_UP && l->sel == 0))) {
            l->sel = k == UI_KEY_DOWN ? 0 : n - 1;
            S.wrapped = k == UI_KEY_DOWN ? 1 : -1;
            break;
        }
        l->sel = sel < 0 ? 0 : sel > n - 1 ? (n ? n - 1 : 0) : sel;
        if (step > 1 && !flow_on(l)) show_initial(l);
        break;
    }
    case UI_KEY_OK: open_selected(); break;
    case UI_KEY_BACK: pop(); break;
    case UI_KEY_BACK_LONG: S.now_playing_view = 1; break;
    default: break;
    }
    render(R_ANIMATE);
}

#define SCRUB_IDLE_MS 3000

static int tick_do(void);

int ui_tick(void)
{
    long t0 = ui_timing() ? (long)clock_us() : 0;
    int r = tick_do();
    if (t0) ui_took("following the player", (long)clock_us() - t0);
    return r;
}

static int tick_do(void)
{
    int asking = rd_poll();      /* the station directory's answer */
    asking |= pod_poll();        /* ...and the podcast directory's */
    asking |= cf_poll();         /* ...and covers' */
    if (!S.player) return asking;
    uint32_t seq = player_seq(S.player);
    long t0 = ui_timing() ? (long)clock_us() : 0;
    player_tick(S.player);
    if (t0) ui_took("the player's tick", (long)clock_us() - t0);
    /* scrubbing: cancelled after a pause in turning, or when the track changes */
    if (S.scrubbing && (lv_tick_elaps(S.scrub_last) > SCRUB_IDLE_MS || player_seq(S.player) != S.scrub_seq)) {
        S.scrubbing = 0;
        render(R_CONTENT);
    }
    if (player_seq(S.player) != seq) {                    /* gapless track change */
        t0 = ui_timing() ? (long)clock_us() : 0;
        render(R_CONTENT);
        if (t0) ui_took("drawing the next track", (long)clock_us() - t0);
    }
    return asking || S.scrubbing || !player_idle(S.player);
}

/* (Not in S: the device says this as it starts, before ui_init, which clears
 * S. Kept there, it was lost, and the toast didn't wait: seen on the H2.) */
static int g_packs_uncounted;       /* the library's names aren't counted yet... */
static uint32_t g_packs_uncounted_at;   /* ...said when */

void ui_packs_counted(int counted)
{
    g_packs_uncounted = !counted;
    g_packs_uncounted_at = lv_tick_get();
}

/* Names drawn as boxes for want of a character pack: said once for a card
 * (packs.told), with where the packs are, when the screen is on to read it */
static void packs_tell(void)
{
    if (!S.hooks.packs_state || S.asleep || !ui_packs_wanted(0)) return;
    /* The library's names not counted yet (the scan of a first start after the
     * update is still at it): Home may be about to offer the packs. It waits,
     * and what it had to say is kept; a minute at most. */
    if (g_packs_uncounted && lv_tick_elaps(g_packs_uncounted_at) < 60000) return;
    ui_packs_wanted(1);
    if (settings_get_int("packs.told", 0)) return;
    if (packs_offered(NULL)) return;              /* (Home says it already, and better) */
    packs_look();
    int absent = 0;
    for (int i = 0; i < S.npacks; i++) absent += S.packs[i].state == UI_PACK_ABSENT;
    if (!absent) return;
    settings_set_int("packs.told", 1);
    /* (any screen's: a search's results, a station, lyrics, not only the
     * library's names. Held until <Back>: it's long, and was gone before it
     * was read: the owner's report) */
    ui_toast("Some names on this screen need a language pack: Settings > Interface > Language packs. <Back> closes this.", 0);
}

void ui_tick_1s(void)
{
    packs_tell();
    tz_ask_now();
    if (S.wifi_then.armed && lv_tick_elaps(S.wifi_then.at) >= 45000) wifi_then_run(0);   /* (no network joined, say) */
    if (level_find(L_SEARCH) < 0) search_idle();   /* (Search gone: its reader's memory back) */
    list_kind_t k = S.stack[S.depth - 1].kind;
    if ((k == L_BATTERY || k == L_BAT_SPAN || k == L_BAT_HISTORY) && lv_tick_elaps(S.bat_at) >= 60000) battery_load();
    pod_second();
    unsigned icons = ricon_seq();          /* a station's icon arrived: Radio's list reads its pictures again */
    if (icons != S.ricon_seq) {
        S.ricon_seq = icons;
        radio_keys();
        thumbs_reset(COV_RADIO);
    }
    S.ticking = 1;
    render(R_CONTENT);
    S.ticking = 0;
    settings_autosave(lv_tick_get(), 1500);
}

void ui_save_state(void)
{
    if (!pod_dir()[0]) return;
    if (!pod_track() && S.pod_play.key[0]) pod_save_play(0);   /* (one that just ended stays played) */
}

void ui_set_hooks(const ui_hooks_t *h)
{
    if (h) S.hooks = *h;
    else memset(&S.hooks, 0, sizeof S.hooks);
}

void ui_set_theme(int index)
{
    if (index < 0 || index >= S.n_themes || S.themes[index].status == THEME_ERROR) return;
    finish_transition();
    S.cur_theme = index;
    S.live_at = !S.live_at;                        /* (the other copy: the one before's sizes given back) */
    S.live[S.live_at] = S.themes[index];
    settings_set("ui.theme", S.themes[index].name);
    apply_theme();
    render(R_SNAP);
}

int ui_theme_count(void) { return S.n_themes; }

const char *ui_test_theme(int *index)
{
    if (index) *index = S.cur_theme;
    return T()->name;
}

int ui_list_state(int *sel, int *n, int *home_edit)
{
    const level_t *l = &S.stack[S.depth - 1];
    if (sel) *sel = l->sel;
    if (n) *n = list_count(l);
    if (home_edit) *home_edit = l->kind == L_HOME_EDIT;
    return S.now_playing_view ? 0 : S.depth;
}

int ui_test_tiles(int *x, int *y, const char **name)
{
    if (!g_tiles.on || S.now_playing_view) return 0;
    int sx = lv_obj_get_style_x(g_tiles.sel, 0), sy = lv_obj_get_style_y(g_tiles.sel, 0);
    int k = (sy - g_tiles.y0) / g_tiles.pitch_y * g_tiles.cols + (sx - g_tiles.x0) / g_tiles.pitch_x;
    if (x) *x = sx;
    if (y) *y = sy;
    if (name) *name = k >= 0 && k < g_tiles.n && g_tiles.shown[k] ? lv_obj_get_user_data(g_tiles.name[k]) : NULL;   /* (set_text's copy) */
    return g_tiles.cols;
}

/* The footer: -1 not shown, 0 shown behind the list (or its sliding snapshot, while that shows), 1 in
 * front of them, 2 in front of them but under Now Playing (showing) */
int ui_test_footer(void)
{
    if (!S.foot || lv_obj_has_flag(S.foot, LV_OBJ_FLAG_HIDDEN)) return -1;
    int32_t f = lv_obj_get_index(S.foot);
    if (f < lv_obj_get_index(S.list) || (!lv_obj_has_flag(S.ghost, LV_OBJ_FLAG_HIDDEN) && f < lv_obj_get_index(S.ghost))) return 0;
    return !lv_obj_has_flag(S.np, LV_OBJ_FLAG_HIDDEN) && f < lv_obj_get_index(S.np) ? 2 : 1;
}

int ui_test_rows(int *pitch, int *cover)
{
    if (pitch) *pitch = S.geo.pitch;
    if (cover) *cover = S.cov_size;
    return S.geo.rows;
}

const char *ui_test_title(void) { return S.hdr_title; }

/* A screen by its name, from Home with nothing open. The player asks for one,
 * "nowplaying", when it starts where it was (device/main.c); the simulator
 * for every screen it takes a picture of or checks (ui_show.inc, built into
 * it alone). */
#ifdef FATHOM_UI_SHOW
#include "ui/ui_show.inc"
#endif

void ui_show(const char *what)
{
    clock_close();
    lyrics_close();
    S.scrubbing = 0;
    finish_transition();
    pending_free();
    while (S.depth > 1) pop();
    S.stack[0].sel = home_index(H_ALBUMS);
    S.now_playing_view = 0;
    if (!strcmp(what, "nowplaying")) S.now_playing_view = 1;
#ifdef FATHOM_UI_SHOW
    else show_named(what);
#endif
    render(R_SNAP);
}

/* ---------- construction ---------- */

void ui_init(lv_obj_t *screen, const theme_t *themes, int n_themes,
             const ui_fonts_t *fonts, int n_fonts, library_t *lib, player_t *player)
{
    free(S.radio);                                 /* (made again: the simulator starts the UI more than once) */
    free(S.cf_px);
    memset(&S, 0, sizeof S);
    S.lib = lib;
    library_set_album_artists(lib, album_artists_on());
    S.player = player;
    shuffle_prefs_apply();
    S.np_seq = (uint32_t)-1;
    image_dsc(&S.art_dsc, LV_COLOR_FORMAT_RGB565, LIB_ART_LARGE, LIB_ART_LARGE, S.art_px, sizeof S.art_px);
    S.cf_dsc = S.art_dsc;
    S.cf_dsc.data = NULL;                          /* (S.cf_px: made when a picture shows) */
    S.cf_dsc.data_size = (uint32_t)LIB_ART_LARGE * LIB_ART_LARGE * sizeof *S.cf_px;
    S.themes = themes; S.n_themes = n_themes;
    if (n_themes > 0) S.live[0] = themes[0];      /* (in use until ui_set_theme) */
    S.fonts = fonts; S.n_fonts = n_fonts;
    S.battery_pct = -1;
    S.vol_value = -1;
    S.vol_cdb = UI_VOLUME_NO_DB;
    S.pod_ci = -1;
    S.pod_search = -1;
    if (player) player_set_speed(player, settings_get_int("podcasts.speed", 100));
    S.scr = screen;
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    geo_set();                                  /* (the standard header until a theme says other: placed again then) */
    S.header = box(screen, 0, HDR_Y, UI_W, HDR_H);
    /* (its parts: made from its layout when the theme is applied, hdr_build) */

    /* The list clips its children, so the spare rows and sliding content stay inside. */
    S.list = box(screen, 0, AREA_Y, UI_W, AREA_H);

    /* the selection, the place bar and the rows' box: the rows themselves and
     * the selection's parts are made when the theme is applied (rows_build) */
    S.geo.rows = 5;
    S.geo.pitch = 42;
    S.geo.row_h = 38;
    S.geo.margin = S.geo.margin_r = 6;
    S.list_bg = lv_image_create(S.list);        /* a theme's picture behind the list (made first: behind everything) */
    lv_obj_remove_flag(S.list_bg, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(S.list_bg, 0, 0);
    show(S.list_bg, 0);
    S.pill = box(S.list, ROW_MARGIN, 0, ROW_W, ROW_H);   /* created first: drawn behind the rows */
    S.posbar = box(S.list, UI_W - POSBAR_W - 1, POSBAR_PAD, POSBAR_W, POSBAR_MIN);
    show(S.posbar, 0);
    S.rows_win = box(S.list, 0, 0, UI_W, AREA_H);
    S.rows_box = box(S.rows_win, 0, -ROW_PITCH, UI_W, SLOTS * ROW_PITCH);

    S.ghost = lv_image_create(screen);
    lv_obj_remove_flag(S.ghost, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    show(S.ghost, 0);
    /* a theme's footer: over the list and its sliding snapshot (it stays still as lists slide), under Now Playing */
    S.foot = box(screen, 0, UI_H - LAYOUT_FOOTER_H, UI_W, LAYOUT_FOOTER_H);
    show(S.foot, 0);

    /* Find cover: a match's picture, as Now Playing's, and what it is */
    /* Albums as cover flow: over the list's rows, in the list's own box (it
     * slides with it when a level opens or closes) */
    S.flow = box(S.list, 0, 0, UI_W, AREA_H);
    S.flow_img = lv_image_create(S.flow);
    lv_obj_set_pos(S.flow_img, 0, 0);
    S.flow_title = label(S.flow);
    lv_obj_set_pos(S.flow_title, 12, FLOW_H - 2);
    lv_obj_set_width(S.flow_title, UI_W - 24);
    lv_obj_set_style_text_align(S.flow_title, LV_TEXT_ALIGN_CENTER, 0);
    S.flow_by = label(S.flow);
    lv_obj_set_pos(S.flow_by, 12, FLOW_H + 24);
    lv_obj_set_width(S.flow_by, UI_W - 24);
    lv_obj_set_style_text_align(S.flow_by, LV_TEXT_ALIGN_CENTER, 0);
    S.flow_az_pill = box(S.flow, 0, 0, 19, 18);     /* (made first: behind the letters) */
    show(S.flow_az_pill, 0);
    for (int i = 0; i < 27; i++) {
        char one[2] = {i ? (char)('A' + i - 1) : '#', 0};
        S.flow_az[i] = label(S.flow);
        lv_obj_set_width(S.flow_az[i], (UI_W - 16) / 27 + 12);     /* (its place and 6 px each side: a W is wider than a place) */
        lv_obj_set_style_text_align(S.flow_az[i], LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(S.flow_az[i], LV_LABEL_LONG_CLIP);
        lv_label_set_text(S.flow_az[i], one);
        show(S.flow_az[i], 0);
    }
    S.flow_az_on = -1;
    S.flow_track = box(S.flow, 12, AREA_H - 8, UI_W - 24, 3);
    S.flow_thumb = box(S.flow_track, 0, 0, 16, 3);
    S.flow_sel = -1;
    show(S.flow, 0);

    S.cf = box(screen, 0, AREA_Y, UI_W, AREA_H);
    S.cf_art = box(S.cf, 12, 6, LIB_ART_LARGE, LIB_ART_LARGE);
    lv_obj_set_style_clip_corner(S.cf_art, true, 0);
    S.cf_img = lv_image_create(S.cf_art);
    lv_obj_set_pos(S.cf_img, 0, 0);
    show(S.cf_img, 0);
    S.cf_title = label(S.cf);
    lv_obj_set_pos(S.cf_title, 160, 8);
    lv_obj_set_size(S.cf_title, 150, 64);
    lv_label_set_long_mode(S.cf_title, LV_LABEL_LONG_DOT);
    S.cf_artist = label(S.cf);
    lv_obj_set_pos(S.cf_artist, 160, 74);
    lv_obj_set_width(S.cf_artist, 150);
    lv_label_set_long_mode(S.cf_artist, LV_LABEL_LONG_DOT);
    S.cf_meta = label(S.cf);
    lv_obj_set_pos(S.cf_meta, 160, NP_ALBUM_Y);
    lv_obj_set_width(S.cf_meta, 150);
    lv_label_set_long_mode(S.cf_meta, LV_LABEL_LONG_DOT);
    S.cf_note = label(S.cf);                /* "Source: MusicBrainz": two lines where the font is wide */
    lv_obj_set_pos(S.cf_note, 160, 122);
    lv_obj_set_width(S.cf_note, 150);
    lv_label_set_long_mode(S.cf_note, LV_LABEL_LONG_WRAP);
    S.cf_hint = label(S.cf);
    lv_obj_set_pos(S.cf_hint, 12, AREA_H - 30);
    lv_obj_set_width(S.cf_hint, UI_W - 24);
    lv_label_set_long_mode(S.cf_hint, LV_LABEL_LONG_DOT);
    show(S.cf, 0);

    S.np = box(screen, 0, AREA_Y, UI_W, AREA_H);
    /* (its parts: made from its layout when the theme is applied, np_build) */
    /* empty lists: one centred line */
    S.empty = label(S.list);
    lv_label_set_long_mode(S.empty, LV_LABEL_LONG_WRAP);   /* a message on two lines rather than cut */
    lv_obj_set_width(S.empty, UI_W - 40);
    lv_obj_set_style_text_align(S.empty, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(S.empty, LV_ALIGN_CENTER, 0, -10);
    show(S.empty, 0);

    S.stack[0].kind = L_HOME;
    home_load();
    snprintf(S.stack[0].title, sizeof S.stack[0].title, "Fathom");
    S.stack[0].title_ui = 1;
    S.depth = 1;
    S.last_depth = -1;          /* first render is a "new level" (snapped) */

    apply_theme();
    render(R_SNAP);
    marquee_arm();
}
