/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Settings: the pages' rows and their values, what OK and the wheel do on them, and the help Menu shows. */
#include "ui/ui_internal.h"

/* Quick settings (quick_rows(): Bluetooth's and Wi-Fi's rows where they are) */
static const setting_t QUICK[] = {ST_BRIGHTNESS, ST_SHUFFLE, ST_REPEAT, ST_EQ, ST_WIDTH, ST_BT, ST_WIFI,
                                  ST_SLEEP, ST_STOP_AFTER};
/* (the two modes for the cleanest sound, then the tone, then the level; USB
 * DAC mode is USB connection's) */
static const setting_t SOUND_ROWS[] = {ST_OUTPUT, ST_PURE, ST_TRANSPORT, ST_EQ, ST_CROSSFEED, ST_WIDTH, ST_BALANCE,
                                       ST_LEVELLING, ST_VOL_LIMIT, ST_DAC_FILTER};
/* The sound hook's name for a setting changed with the wheel. */
int sound_of(setting_t st)
{
    return st == ST_BALANCE ? UI_SOUND_BALANCE : st == ST_WIDTH ? UI_SOUND_WIDTH : UI_SOUND_LIMIT;
}   /* sound_rows(): those with their hooks */
static const setting_t PLAYBACK_ROWS[] = {ST_SHUFFLE, ST_SHUF_FRESH, ST_SHUF_INTERLUDES, ST_SHUF_WORKS,
                                         ST_SHUF_SPOKEN, ST_REPEAT, ST_SLEEP, ST_PAUSE_UNPLUG};
static const setting_t POWER_ROWS[] = {ST_BATTERY, ST_AUTO_OFF};
static const setting_t POD_ROWS[] = {ST_POD_AUTO, ST_POD_KEEP, ST_POD_CLEAN, ST_POD_SPEED};
static const int POD_KEEPS[] = {1, 2, 3, 5};
static const int POD_CLEANS[] = {1, 3, 7, 30, 0};            /* days; 0 = never */
static const int POD_SPEEDS[] = {100, 125, 150, 175, 200};   /* percent */
/* (the last, Files not read, only while there are any: library_rows()) */
static const setting_t LIBRARY_ROWS[] = {ST_RESCAN, ST_FIND_COVERS, ST_N_SONGS, ST_N_ALBUMS, ST_N_ARTISTS, ST_N_PLAYLISTS, ST_N_UNREAD};
static const setting_t USB_ROWS[] = {ST_USB_COMPUTER, ST_USB_DRIVE, ST_USB_DAC};
static const int AUTO_OFFS[] = {5, 15, 30, 0};               /* minutes; 0 = never */
static const int SLEEPS[] = {0, 15, 30, 45, 60, 90, PLAYER_SLEEP_END_ALBUM};   /* minutes; 0 = off */
static const setting_t DISPLAY_ROWS[] = {ST_BRIGHTNESS, ST_TIMEOUT, ST_DIM, ST_ON_CHARGING, ST_DARK_KEYS};
/* Display > Keys with screen off: in the order of UI_DARK_PLAY, _TRACK, _VOLUME's bits */
static const setting_t DARK_ROWS[] = {ST_DARK_PLAY, ST_DARK_TRACK, ST_DARK_VOLUME};
static const char *const DARK_SETTINGS[] = {"display.dark_play", "display.dark_track", "display.dark_volume"};
/* (Language packs last: it isn't there without the packs' hooks) */
static const setting_t INTERFACE_ROWS[] = {ST_THEME, ST_HOME_SCREEN, ST_COVERS, ST_ALBUM_FLOW, ST_ALBUM_ARTISTS, ST_WRAP, ST_LANGUAGE,
                                           ST_CLOCK_HOURS, ST_PACKS};
static const int TIMEOUTS[] = {15, 30, 60, 120, 300, 0};   /* seconds; 0 = never */

/* ---------- settings the UI owns ---------- */

int brightness(void)
{
    int v = settings_get_int("display.brightness", UI_BRIGHTNESS_DEFAULT);
    return v < 1 ? 1 : v > UI_BRIGHTNESS_LEVELS ? UI_BRIGHTNESS_LEVELS : v;
}

static void level_bar(const char *text, int value, int max) { ui_level(text, value, max, NULL); }

void set_brightness(int v)
{
    v = v < 1 ? 1 : v > UI_BRIGHTNESS_LEVELS ? UI_BRIGHTNESS_LEVELS : v;
    settings_set_int("display.brightness", v);
    if (S.hooks.brightness) S.hooks.brightness(v);
    level_bar("Brightness", v, UI_BRIGHTNESS_LEVELS);
}

int screen_timeout(void) { return settings_get_int("display.timeout", UI_TIMEOUT_DEFAULT); }

unsigned ui_dark_keys(void)
{
    unsigned on = 0;
    for (int i = 0; i < (int)COUNT_OF(DARK_SETTINGS); i++)
        if (settings_get_int(DARK_SETTINGS[i], 1)) on |= 1u << i;
    return on;
}

/* The value after cur in a table of n, round; tab[miss] where cur isn't one of them */
static int next_of(const int *tab, int n, int cur, int miss)
{
    int i = 0;
    while (i < n && tab[i] != cur) i++;
    return tab[i < n ? (i + 1) % n : miss];
}

/* An on/off setting, turned the other way */
static void setting_flip(const char *key, int def)
{
    settings_set_int(key, !settings_get_int(key, def));
}

/* Podcasts' speed: the next one, for what plays now and kept for the next */
void pod_speed_next(void)
{
    int to = next_of(POD_SPEEDS, COUNT_OF(POD_SPEEDS), S.player ? player_speed(S.player) : 100, 1);
    if (S.player) player_set_speed(S.player, to);
    settings_set_int("podcasts.speed", to);
}

static void next_timeout(void)
{
    int v = next_of(TIMEOUTS, COUNT_OF(TIMEOUTS), screen_timeout(), 1);
    settings_set_int("display.timeout", v);
    if (S.hooks.screen_timeout) S.hooks.screen_timeout(v);
}

/* Quick settings' rows: Bluetooth's, Wi-Fi's and the stereo width's only where there are. */
static int quick_rows(setting_t *out)
{
    int n = 0;
    for (size_t i = 0; i < sizeof QUICK / sizeof QUICK[0]; i++) {
        if (QUICK[i] == ST_BT && !S.hooks.bt_state) continue;
        if (QUICK[i] == ST_WIFI && !S.hooks.wifi_state) continue;
        if (QUICK[i] == ST_WIDTH && !S.hooks.sound_value) continue;
        out[n++] = QUICK[i];
    }
    return n;
}

int quick_n(void)
{
    setting_t r[sizeof QUICK / sizeof QUICK[0]];
    return quick_rows(r);
}

/* Settings > Sound's rows: those whose hooks are there. */
int sound_rows(setting_t *r)
{
    int n = 0;
    for (size_t i = 0; i < sizeof SOUND_ROWS / sizeof SOUND_ROWS[0]; i++) {
        setting_t st = SOUND_ROWS[i];
        if (st == ST_DAC_FILTER && !S.hooks.dac_filter_name) continue;
        if ((st == ST_BALANCE || st == ST_VOL_LIMIT || st == ST_CROSSFEED || st == ST_WIDTH) && !S.hooks.sound_value) continue;
        if (st == ST_PURE && !S.hooks.pure_toggle) continue;
        if (st == ST_TRANSPORT && !S.hooks.transport_toggle) continue;
        r[n++] = st;
    }
    return n;
}

setting_t setting_at(const level_t *l, int i)
{
    switch (l->kind) {
    case L_QUICK: {
        setting_t r[sizeof QUICK / sizeof QUICK[0]];
        int n = quick_rows(r);
        return i < n ? r[i] : QUICK[0];
    }
    case L_USB: return USB_ROWS[i];
    case L_SOUND: {
        setting_t r[sizeof SOUND_ROWS / sizeof SOUND_ROWS[0]];
        int n = sound_rows(r);
        return i < n ? r[i] : SOUND_ROWS[0];
    }
    case L_PLAYBACK: return PLAYBACK_ROWS[i];
    case L_POWER: return POWER_ROWS[i];
    case L_POD_SETTINGS: return POD_ROWS[i];
    case L_LIBRARY: return LIBRARY_ROWS[i];
    case L_INTERFACE: return INTERFACE_ROWS[i];
    case L_DARK_KEYS: return DARK_ROWS[i];
    default: return DISPLAY_ROWS[i];
    }
}

/* How many rows a page of settings has (list_count): its table's, those there are */
int setting_rows(list_kind_t k)
{
    switch (k) {
    case L_USB: return (int)(sizeof USB_ROWS / sizeof USB_ROWS[0]);
    case L_DISPLAY: return (int)(sizeof DISPLAY_ROWS / sizeof DISPLAY_ROWS[0]);
    case L_DARK_KEYS: return (int)COUNT_OF(DARK_ROWS);
    case L_INTERFACE: return (int)(sizeof INTERFACE_ROWS / sizeof INTERFACE_ROWS[0]) - (S.hooks.packs_state == NULL);
    case L_SOUND: {
        setting_t r[sizeof SOUND_ROWS / sizeof SOUND_ROWS[0]];
        return sound_rows(r);
    }
    case L_PLAYBACK: return (int)(sizeof PLAYBACK_ROWS / sizeof PLAYBACK_ROWS[0]);
    case L_POWER: return (int)(sizeof POWER_ROWS / sizeof POWER_ROWS[0]);
    case L_POD_SETTINGS: return (int)(sizeof POD_ROWS / sizeof POD_ROWS[0]);
    case L_LIBRARY: return (int)(sizeof LIBRARY_ROWS / sizeof LIBRARY_ROWS[0]) - (S.lib_unread <= 0);
    default: return 0;
    }
}

int is_setting_level(list_kind_t k)
{
    switch (k) {
    case SETTING_PAGES: return 1;
    default: return 0;
    }
}

const char *on_off(int v) { return tr(v ? "On" : "Off"); }

/* Settings > Interface > Artist names in Albums: each album's artist after its
 * name (on), or its year on the right (off). */
int album_artists_on(void) { return settings_get_int("display.album_artists", 1) != 0; }

/* Settings > Library's counts: read as it opens, and again when the library
 * changes under it (a rescan's end shows it) */
void lib_counts_load(void)
{
    static const lib_view_t v[4] = {LIB_SONGS, LIB_ALBUMS, LIB_ARTISTS, LIB_PLAYLISTS};
    /* (counted by the library: each was a whole sorted list made and thrown away, seconds for a big library) */
    for (int i = 0; S.lib && i < 4; i++) S.lib_counts[i] = library_count(S.lib, v[i], 0);
    S.lib_unread = S.lib ? library_unread_count(S.lib) : 0;
}

/* Files not read: a file's name, the whole row for it (<Play> says where it is) */
void unread_row(int i, char *main, size_t mn)
{
    char path[1024];
    if (!S.lib || S.lib_unread <= 0 || library_unread(S.lib, i, path, sizeof path)) {
        snprintf(main, mn, "%s", tr("None"));
        return;
    }
    const char *name = strrchr(path, '/');
    snprintf(main, mn, "%s", name ? name + 1 : path);
}

/* Volume levelling's measuring: songs ready (gains from tags, or measured)
 * of all; looked up again at most every 5 s (the rows are drawn each
 * second). The percent ready, or -1: levelling off, or nothing left. */
static int levelling_left(int *done, int *total)
{
    static int d, n;
    static uint32_t at;
    static int looked;
    if (!looked || lv_tick_elaps(at) >= 5000) {
        d = n = 0;
        if (S.lib) library_rg_progress(S.lib, &d, &n);
        at = lv_tick_get();
        looked = 1;
    }
    if (done) *done = d;
    if (total) *total = n;
    if (settings_get_int("sound.levelling", LEVEL_OFF) == LEVEL_OFF || n <= 0 || d >= n) return -1;
    return (int)((int64_t)d * 100 / n);   /* (99 till the last one) */
}

void setting_row(setting_t st, int editing, char *main, size_t mn, char *meta, size_t tn)
{
    switch (st) {
    case ST_BRIGHTNESS:
        snprintf(main, mn, "%s", tr("Brightness"));
        snprintf(meta, tn, editing ? "< %d / %d >" : "%d / %d", brightness(), UI_BRIGHTNESS_LEVELS);
        break;
    case ST_SHUFFLE:
        snprintf(main, mn, "%s", tr("Shuffle"));
        snprintf(meta, tn, "%s", on_off(S.player && player_shuffle(S.player)));
        break;
    case ST_REPEAT: {
        static const char *const R[] = {"Off", "All", "One"};
        snprintf(main, mn, "%s", tr("Repeat"));
        snprintf(meta, tn, "%s", tr(R[S.player ? player_repeat(S.player) : 0]));
        break;
    }
    case ST_SLEEP:
        snprintf(main, mn, "%s", tr("Sleep timer"));
        if (S.player && player_sleep_minutes(S.player) == PLAYER_SLEEP_END_ALBUM) snprintf(meta, tn, "%s", tr("End of album"));
        else if (S.now.sleep_s > 0) tr_num(meta, tn, "%s min left", (S.now.sleep_s + 59) / 60);
        else snprintf(meta, tn, "%s", tr("Off"));
        break;
    case ST_STOP_AFTER:
        snprintf(main, mn, "%s", tr("Stop after this track"));
        snprintf(meta, tn, "%s", on_off(S.player && player_stop_after(S.player)));
        break;
    case ST_DIM:
        snprintf(main, mn, "%s", tr("Dim before turning off"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("display.dim", UI_DIM_DEFAULT)));
        break;
    case ST_ON_CHARGING:
        snprintf(main, mn, "%s", tr("Stay on while charging"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("display.on_charging", UI_ON_CHARGING_DEFAULT)));
        break;
    case ST_DARK_KEYS: {                   /* All, None, or how many of the three */
        unsigned on = ui_dark_keys();
        int n = !!(on & UI_DARK_PLAY) + !!(on & UI_DARK_TRACK) + !!(on & UI_DARK_VOLUME);
        snprintf(main, mn, "%s", tr("Keys with screen off"));
        if (on == UI_DARK_ALL) snprintf(meta, tn, "%s", tr("All"));
        else if (!n) snprintf(meta, tn, "%s", tr("None"));
        else tr_num(meta, tn, "%s of 3", n);
        break;
    }
    case ST_DARK_PLAY: case ST_DARK_TRACK: case ST_DARK_VOLUME: {
        static const char *const NAMES[] = {"Play", "Prev and Next", "Volume keys"};
        snprintf(main, mn, "%s", tr(NAMES[st - ST_DARK_PLAY]));
        snprintf(meta, tn, "%s", on_off(ui_dark_keys() & (1u << (st - ST_DARK_PLAY))));
        break;
    }
    case ST_THEME:
        snprintf(main, mn, "%s", tr("Theme"));
        snprintf(meta, tn, "%.*s", (int)tn - 1, T()->name);   /* (the one in use: gone from the folder, still it) */
        break;
    case ST_HOME_SCREEN: snprintf(main, mn, "%s", tr("Home screen items")); break;
    case ST_PACKS: snprintf(main, mn, "%s", tr("Language packs")); break;
    case ST_ALBUM_ARTISTS:
        snprintf(main, mn, "%s", tr("Artist names in Albums"));
        snprintf(meta, tn, "%s", on_off(album_artists_on()));
        break;
    case ST_WRAP:
        snprintf(main, mn, "%s", tr("Library lists go round"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("display.wrap", UI_WRAP_DEFAULT)));
        break;
    case ST_COVERS: {
        static const char *const W[] = {"Off", "Albums", "Songs", "Albums, songs"};
        snprintf(main, mn, "%s", tr("Covers in lists"));
        int parts = covers_theme_parts() & (UI_COVERS_ALBUMS | UI_COVERS_SONGS), v = settings_get_int("display.covers", UI_COVERS_DEFAULT) & 3;
        if (!covers_theme_parts()) snprintf(meta, tn, "%s", tr("Not in theme"));   /* (the choice kept, for other themes) */
        else if (parts == UI_COVERS_ALBUMS || parts == UI_COVERS_SONGS) snprintf(meta, tn, "%s", tr(W[v & parts]));   /* (the part it can change) */
        else snprintf(meta, tn, "%s", tr(W[v]));
        break;
    }
    case ST_ALBUM_FLOW: {
        static const char *const W[] = {"Off", "Everywhere", "Inside artists"};
        int v = settings_get_int("display.album_flow", UI_ALBUM_FLOW_DEFAULT);
        snprintf(main, mn, "%s", tr("Cover flow"));
        snprintf(meta, tn, "%s", tr(W[v >= 0 && v <= 2 ? v : 0]));
        break;
    }
    case ST_OUTPUT:
        snprintf(main, mn, "%s", tr("Output"));
        snprintf(meta, tn, "%.*s", (int)tn - 1, S.output[0] ? tr(S.output) : "-");   /* long names are cut; (Headphones, Line out: translated) */
        break;
    case ST_LEVELLING: {
        static const char *const how[] = {"Off", "Track", "Album"};
        int v = settings_get_int("sound.levelling", LEVEL_OFF);
        snprintf(main, mn, "%s", tr("Volume levelling"));
        int pc = S.pure ? -1 : levelling_left(NULL, NULL);
        if (pc >= 0) snprintf(meta, tn, "%s, %d%%", tr(how[v >= 0 && v <= 2 ? v : 0]), pc);   /* (measuring) */
        else snprintf(meta, tn, "%s", tr(S.pure ? "Bypassed" : how[v >= 0 && v <= 2 ? v : 0]));
        break;
    }
    case ST_EQ:
        snprintf(main, mn, "%s", tr("EQ"));
        snprintf(meta, tn, "%.*s", (int)tn - 1, S.pure ? tr("Bypassed") : S.eq_name[0] ? S.eq_name : tr("Off"));
        break;
    case ST_CLOCK_HOURS:
        snprintf(main, mn, "%s", tr("Clock"));
        snprintf(meta, tn, "%s", tr(ui_clock_12h() ? "12-hour" : "24-hour"));
        break;
    case ST_LANGUAGE: {
        const char *lang = settings_get("display.language", "");
        snprintf(main, mn, "%s", tr("Language"));
        snprintf(meta, tn, "%.*s", (int)tn - 1, lang[0] ? lang : "English");
        break;
    }
    case ST_BATTERY:
        snprintf(main, mn, "%s", tr("Battery"));
        if (S.hooks.battery_info) S.hooks.battery_info(meta, tn);
        else snprintf(meta, tn, "-");
        break;
    case ST_PURE:
        snprintf(main, mn, "%s", tr("Pure mode"));
        snprintf(meta, tn, "%s", on_off(S.pure));
        break;
    case ST_TRANSPORT:
        snprintf(main, mn, "%s", tr("Transport mode"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("sound.transport", UI_TRANSPORT_DEFAULT)));
        break;
    case ST_CROSSFEED: {
        char v[48] = "";
        snprintf(main, mn, "%s", tr("Crossfeed"));
        if (S.pure) { snprintf(meta, tn, "%s", tr("Bypassed")); break; }
        if (S.hooks.sound_value) S.hooks.sound_value(UI_SOUND_CROSSFEED, v, sizeof v);
        snprintf(meta, tn, "%s", v);
        break;
    }
    case ST_BALANCE:
    case ST_WIDTH:
    case ST_VOL_LIMIT: {
        char v[48] = "";
        snprintf(main, mn, "%s", tr(st == ST_BALANCE ? "Balance" : st == ST_WIDTH ? "Stereo width" : "Volume limit"));
        if (st != ST_VOL_LIMIT && S.pure) { snprintf(meta, tn, "%s", tr("Bypassed")); break; }
        if (S.hooks.sound_value) S.hooks.sound_value(sound_of(st), v, sizeof v);
        snprintf(meta, tn, editing ? "< %s >" : "%s", v);
        break;
    }
    case ST_DAC_FILTER:
        snprintf(main, mn, "%s", tr("DAC filter"));
        if (S.hooks.dac_filter_name) S.hooks.dac_filter_name(meta, tn);
        break;
    case ST_SHUF_FRESH:
        snprintf(main, mn, "%s", tr("Favour unheard songs"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("shuffle.freshness", UI_SHUF_FRESH_DEFAULT)));
        break;
    case ST_SHUF_INTERLUDES:
        snprintf(main, mn, "%s", tr("Skip short interludes"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("shuffle.skip_interludes", UI_SHUF_INTERLUDES_DEFAULT)));
        break;
    case ST_SHUF_WORKS:
        snprintf(main, mn, "%s", tr("Keep works together"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("shuffle.keep_works", UI_SHUF_WORKS_DEFAULT)));
        break;
    case ST_SHUF_SPOKEN:
        snprintf(main, mn, "%s", tr("Leave out audiobooks"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("shuffle.exclude_spoken", UI_EXCLUDE_SPOKEN_DEFAULT)));
        break;
    case ST_PAUSE_UNPLUG:
        snprintf(main, mn, "%s", tr("Pause on unplug"));
        snprintf(meta, tn, "%s", on_off(settings_get_int("playback.pause_on_unplug", UI_PAUSE_ON_UNPLUG_DEFAULT)));
        break;
    case ST_AUTO_OFF: {
        int m = settings_get_int("power.auto_off", UI_AUTO_OFF_DEFAULT);
        snprintf(main, mn, "%s", tr("Power off when idle"));
        if (m <= 0) snprintf(meta, tn, "%s", tr("Never"));
        else tr_num(meta, tn, "%s min", m);
        break;
    }
    case ST_POD_AUTO:
        snprintf(main, mn, "%s", tr("New episodes"));
        snprintf(meta, tn, "%s", tr(settings_get_int("podcasts.auto", 1) ? "When charging" : "Off"));
        break;
    case ST_POD_KEEP:
        snprintf(main, mn, "%s", tr("Keep per show"));
        snprintf(meta, tn, "%d", settings_get_int("podcasts.keep", 2));
        break;
    case ST_POD_CLEAN: {
        int d = settings_get_int("podcasts.clean_days", 7);
        snprintf(main, mn, "%s", tr("Delete played"));
        if (d <= 0) snprintf(meta, tn, "%s", tr("Never"));
        else if (d == 1) snprintf(meta, tn, "%s", tr("After a day"));
        else tr_num(meta, tn, "After %s days", d);
        break;
    }
    case ST_POD_SPEED:
        snprintf(main, mn, "%s", tr("Speed"));
        pod_speed_text(S.player ? player_speed(S.player) : settings_get_int("podcasts.speed", 100), meta, tn);
        break;
    case ST_RESCAN: {
        snprintf(main, mn, "%s", tr("Rescan the music folder"));
        ui_scan_t p;   /* (one running: how far, every second) */
        if (S.hooks.scan_progress && S.hooks.scan_progress(&p)) {
            char d[16], t[16];
            snprintf(d, sizeof d, "%d", p.done);
            snprintf(t, sizeof t, "%d", p.total);
            int covers = p.step == UI_SCAN_COVERS;
            if (covers && p.total > 0 && p.done <= p.total) tr_fill(meta, tn, "Covers %s of %s", d, t);
            else if (covers) snprintf(meta, tn, "%s", tr("Covers"));
            else if (p.step == UI_SCAN_SONGS && p.total > 0 && p.done < p.total) tr_fill(meta, tn, "%s of %s", d, t);
            else snprintf(meta, tn, "%s", tr("Working"));
        }
        break;
    }
    case ST_FIND_COVERS: {
        cf_batch_t b;
        cf_batch_status(&b);
        snprintf(main, mn, "%s", tr(b.running ? "Stop finding covers" : "Find missing covers"));
        if (b.running) snprintf(meta, tn, "%d / %d", b.done, b.total);
        break;
    }
    case ST_USB_DRIVE: snprintf(main, mn, "%s", tr("USB drive mode")); break;
    case ST_USB_COMPUTER: {
        static const char *const what[] = {"Ask", "USB drive", "Just charge", "USB DAC"};
        int v = settings_get_int("usb.computer", UI_USB_ASK);
        snprintf(main, mn, "%s", tr("On a computer"));
        snprintf(meta, tn, "%s", tr(what[v >= 0 && v <= 3 ? v : 0]));
        break;
    }
    case ST_USB_DAC: snprintf(main, mn, "%s", tr("USB DAC mode")); break;
    case ST_BT: {               /* quick settings: what's connected, or on/off; opens the page */
        snprintf(main, mn, "%s", tr("Bluetooth"));
        const char *c = NULL;
        for (int d = 0; d < S.bt_n; d++)
            if (S.bt[d].connected) c = S.bt[d].name[0] ? S.bt[d].name : S.bt[d].addr;
        snprintf(meta, tn, "%s", S.bt_busy[0] && strcmp(S.bt_busy, "Searching") ? tr(S.bt_busy)
                                 : c && S.bt_on ? c : on_off(S.bt_on));
        break;
    }
    case ST_WIFI:               /* the same for Wi-Fi: the network joined, or on/off */
        snprintf(main, mn, "%s", tr("Wi-Fi"));
        if (S.wifi_busy[0] && strcmp(S.wifi_busy, "Searching")) snprintf(meta, tn, "%s", tr(S.wifi_busy));
        else if (S.wifi_on && S.wifi_st.state == UI_WIFI_CONNECTED) snprintf(meta, tn, "%.*s", (int)tn - 1, S.wifi_st.ssid);
        else snprintf(meta, tn, "%s", on_off(S.wifi_on));
        break;
    case ST_N_SONGS: snprintf(main, mn, "%s", tr("Songs")); snprintf(meta, tn, "%d", S.lib_counts[0]); break;
    case ST_N_ALBUMS: snprintf(main, mn, "%s", tr("Albums")); snprintf(meta, tn, "%d", S.lib_counts[1]); break;
    case ST_N_ARTISTS: snprintf(main, mn, "%s", tr("Artists")); snprintf(meta, tn, "%d", S.lib_counts[2]); break;
    case ST_N_PLAYLISTS: snprintf(main, mn, "%s", tr("Playlists")); snprintf(meta, tn, "%d", S.lib_counts[3]); break;
    case ST_N_UNREAD: snprintf(main, mn, "%s", tr("Files not read")); snprintf(meta, tn, "%d", S.lib_unread); break;
    case ST_TIMEOUT: {
        int t = screen_timeout();
        snprintf(main, mn, "%s", tr("Screen off after"));
        if (t <= 0) snprintf(meta, tn, "%s", tr("Never"));
        else if (t < 60) tr_num(meta, tn, "%s s", t);
        else tr_num(meta, tn, "%s min", t / 60);
        break;
    }
    }
}

/* ---------- Menu in Settings: what the row is for ----------
 * Two or three lines in the artist line's font, over the list, until the next key (or
 * a while: longer texts stay longer). Rows where Menu does something else
 * (Home's Move, forgetting a device or a network) have none. */

static const char *setting_help(setting_t st)
{
    switch (st) {
    case ST_THEME: return "Pick how Fathom looks. More themes can go in fathom/themes.";
    case ST_HOME_SCREEN: return "Show, hide and move the items on the Home screen.";
    case ST_PACKS: return "The characters that names in Japanese, Korean and Chinese need, to download once.";
    case ST_COVERS: {
        int parts = covers_theme_parts();
        if (!parts) return "Current theme shows no covers in lists.";
        if (!(parts & UI_COVERS_ALBUMS) && (parts & UI_COVERS_SONGS))
            return "Show album covers in lists of songs. Current theme shows albums as a grid of covers.";
        return "Show album covers in lists of albums and of songs.";
    }
    case ST_ALBUM_FLOW: return "Browse albums by their covers: in every list of albums, or only inside an artist.";
    case ST_ALBUM_ARTISTS:
        if (grid_layout()) return "Display artist name in album search results. Current theme's album grid shows names only.";
        return "Display artist name when browsing albums.";
    case ST_WRAP: return "Turn slowly past the end of Albums, Artists, Songs and the library's other lists to their start, and back.";
    case ST_BRIGHTNESS: return "How bright the screen is. Press <Play>, then turn the wheel.";
    case ST_TIMEOUT: return "How long the screen stays on. Saves battery.";
    case ST_DIM: return "Dims the screen 5 seconds before it turns off.";
    case ST_ON_CHARGING: return "Keeps the screen on while the player is plugged in.";
    case ST_DARK_KEYS: return "Which keys still work with the screen off: turn them off so presses in a pocket or bag do nothing. Power and headphone buttons always work.";
    case ST_DARK_PLAY: return "<Play> plays and pauses with the screen off.";
    case ST_DARK_TRACK: return "<Prev> and <Next> skip songs, or wind when held, with the screen off.";
    case ST_DARK_VOLUME: return "The volume keys work with the screen off.";
    case ST_LANGUAGE: return "Interface language. More in fathom/lang.";
    case ST_CLOCK_HOURS: return "The time of day as 14:05 (24-hour) or as 2:05 PM (12-hour): in the header, About and the battery's history.";
    case ST_OUTPUT: return "Where the sound goes. <Play> shows each step in the path.";
    case ST_PURE: return "Skips EQ, crossfeed, stereo width, balance and levelling, for bit-perfect sound.";
    case ST_EQ: return "Shape the sound with an equaliser. Each output keeps its own.";
    case ST_BALANCE: return "Left/right balance. Press <Play>, then turn the wheel.";
    case ST_CROSSFEED: return "Each ear hears a little of the other side, as with speakers.";
    case ST_WIDTH: return "How far apart left and right are, from mono to wider. Press <Play>, then turn the wheel.";
    case ST_VOL_LIMIT: return "Caps the volume, to protect your ears. Per output.";
    case ST_LEVELLING: return "Plays songs at the same loudness, or albums as mastered.";
    case ST_TRANSPORT: return "With a USB DAC: Bluetooth and screen off for the cleanest sound.";
    case ST_USB_DAC: return "Use the player as an external USB DAC.";
    case ST_DAC_FILTER: return "The DAC chip's filter, for headphones and line out. To taste.";
    case ST_SHUFFLE: return "Shuffle current playlist.";
    case ST_SHUF_FRESH: return "Songs you haven't heard in a while come up sooner.";
    case ST_SHUF_INTERLUDES: return "Leaves short intros, skits and interludes out of shuffle.";
    case ST_SHUF_WORKS: return "Keeps a work's parts together and in order, like a symphony's movements.";
    case ST_SHUF_SPOKEN: return "Leaves out tracks whose genre is audiobook, podcast or spoken.";
    case ST_REPEAT: return "Repeat all, or one song.";
    case ST_PAUSE_UNPLUG: return "Pauses when wired headphones are unplugged.";
    case ST_BATTERY: return "Charge and time left. <Play> shows the battery history.";
    case ST_AUTO_OFF: return "Turns the player off when it's not in use.";
    case ST_POD_AUTO: return "Your shows' new episodes download by themselves, while charging on Wi-Fi.";
    case ST_POD_KEEP: return "How many of each show's newest unplayed episodes are downloaded.";
    case ST_POD_CLEAN: return "A played episode's download is deleted after this long.";
    case ST_POD_SPEED: return "Episodes faster, without the voices going up. Music always plays as it is.";
    case ST_SLEEP: return "Stops the music after a set time or at the end of the album.";
    case ST_RESCAN: return "Read the music folder again, showing how far it has got. Files not read before are tried again. <Back> lets it carry on while you listen.";
    case ST_FIND_COVERS: return "Finds covers online for albums without one. Keeps only sure matches.";
    case ST_N_SONGS: case ST_N_ALBUMS: case ST_N_ARTISTS: case ST_N_PLAYLISTS: return "Library counts.";
    case ST_N_UNREAD: return "Music files Fathom couldn't read: damaged, or ones that stopped it. They aren't in the library. Rescan tries them again.";
    case ST_USB_COMPUTER: return "What to do when plugged into a computer.";
    case ST_USB_DRIVE: return "Use the player as a USB drive, to copy music.";
    default: return NULL;
    }
}

static const char *page_help(int set)
{
    static const char *const H[] = {
        [SET_INTERFACE] = "Themes, the Home screen, list settings and languages.",
        [SET_DISPLAY] = "Screen brightness, time-outs and the keys that work with it off.",
        [SET_SOUND] = "Output, EQ, stereo width, balance, volume and levelling.",
        [SET_BLUETOOTH] = "Pair and connect Bluetooth headphones and speakers.",
        [SET_WIFI] = "Join and manage Wi-Fi networks.",
        [SET_SHARE] = "Copy music to the player from a computer, over Wi-Fi.",
        [SET_SSH] = "Connect to the player through SSH.",
        [SET_USB] = "What the player does when you plug it into a computer.",
        [SET_PLAYBACK] = "Shuffle options, repeat, sleep timer and pause on unplug.",
        [SET_PODCASTS] = "Downloading new episodes, keeping and deleting them, speed.",
        [SET_POWER] = "Battery and auto power off.",
        [SET_LIBRARY] = "Rescan library and library stats.",
        [SET_ABOUT] = "Device info and firmware updates.",
    };
    return set >= 0 && set < (int)(sizeof H / sizeof H[0]) ? H[set] : NULL;
}

static const char *row_help(const level_t *l)
{
    int i = l->sel, n = list_count(l), w;
    switch (l->kind) {
    case L_SETTINGS: return page_help(i);
    case L_BLUETOOTH:
        if (!S.hooks.bt_state) return NULL;
        if (i >= BT_DEV_ROW && i - BT_DEV_ROW < S.bt_n && S.bt[i - BT_DEV_ROW].battery[0]) {   /* (AirPods) */
            static char h[80];
            const ui_bt_dev_t *d = &S.bt[i - BT_DEV_ROW];
            snprintf(h, sizeof h, "%s%s%s", d->battery, d->battery_case[0] ? " " : "", d->battery_case);
            return h;
        }
        return i == 0 ? "Turns Bluetooth on or off. Off saves battery."
             : i == 1 ? "Search for available Bluetooth devices."
             : i == 2 ? "Optimize sound quality vs Bluetooth range."
             : i == 3 ? "AirPods: taking one out pauses, putting it back within 2 minutes plays again." : NULL;
    case L_WIFI:
        switch (wifi_row(i, &w)) {
        case WR_TOGGLE: return "Turns Wi-Fi on or off. Off saves battery.";
        case WR_LINK:   /* (joined: <Menu> is the network's menu, Forget) */
            return S.wifi_st.state == UI_WIFI_CONNECTED ? NULL : "The network you're on. <Play> shows its address and signal.";
        case WR_SEARCH: return "Refresh the list of networks.";
        default: return NULL;
        }
    case L_SHARE:
        if (!S.hooks.share_state) return NULL;
        if (i == 0) return "Turns the network drive on or off.";
        if (S.share.state != UI_SHARE_ON) return NULL;
        return i == 1 ? "The name to type on your computer to connect."
             : i == 2 ? "Use this IP if you can't connect with the hostname."
             : i == 3 || i == 4 ? "Username and password for the network drive."
             : i == 5 ? "Check it matches when your computer warns about the connection."
             : "Generate a new password.";
    case L_SSH:
        if (!S.hooks.ssh_state) return NULL;
        if (i == 0) return "Turns SSH on or off.";
        if (S.ssh.state != UI_SSH_ON) return NULL;
        return i == 1 || i == 2 ? "The address to connect to, over USB or Wi-Fi."
             : i == 3 || i == 4 ? "Username and password for SSH."
             : "Generate a new password.";
    case L_ABOUT:
        if (i >= n) return NULL;
        switch (about_row(i)) {
        case AB_RESET: return "Reset all settings to defaults. Press <Play> twice.";
        case AB_UNINSTALL: return "Put the player back on HiBy's own firmware.";
        case AB_AUTO: return "Check for updates three times a day over Wi-Fi.";
        case AB_CHECK: return "Check for a newer version of Fathom.";
        case AB_TIPS: return "The keys worth knowing, as shown after installing.";
        case AB_WHATSNEW: return NULL;
        default:
            if (!strcmp(S.about_lbl[i], UI_ABOUT_CREDIT)) return UI_ABOUT_NOTICE;
            if (!strcmp(S.about_lbl[i], "Clock"))
                return S.hooks.clock_set ? "Set from the internet over Wi-Fi, or by hand: press <Play>. Your time zone is there too."
                                         : "Set from the internet over Wi-Fi. In UTC.";
            if (!strcmp(S.about_lbl[i], "Charge cycles")) return "Battery wear, in full charges used.";
            return NULL;
        }
    case L_UPD_ASK:
        return i == 0 ? "Download and install it. Also in Settings > About."
                      : "Hide it from Home until a newer version is out.";
    case L_PACKS: {
        pack_row_t r[PACK_ROWS];
        if (i >= packs_rows(r)) return NULL;
        switch (r[i].kind) {
        case PR_NEEDED: return "Some of your songs have names in other languages. <Play> downloads the characters they need, once, over Wi-Fi.";
        case PR_SHARED: return "Chinese and Japanese share many characters, drawn a little differently. <Play> changes whose are used.";
        case PR_HIDE: return "Take Get language packs off Home. The packs stay here.";
        default: break;
        }
        switch (S.packs[r[i].pack].state) {
        case UI_PACK_GETTING: return "Downloading. <Play> cancels.";
        case UI_PACK_THERE: return "Names in this language are shown. Press <Play> twice to remove it.";
        case UI_PACK_FAILED: return "<Play> tries again, over Wi-Fi.";
        default: return "Press <Play> to download it, over Wi-Fi. It stays on the card.";
        }
    }
    case L_UNINSTALL:
        if (i >= n) return NULL;
        switch (uninstall_row(i)) {
        case UR_LOOK: return "Put HiBy's update file for the player at the top of the card or in Music.";
        case UR_VERSION: return "Use your player's version of HiBy's firmware, or a newer one.";
        case UR_GO: return "Press <Play> twice. Your music stays on the card.";
        default: return NULL;
        }
    default:
        if (!is_setting_level(l->kind) || l->kind == L_QUICK || i >= n) return NULL;
        if (setting_at(l, i) == ST_LEVELLING && !S.pure) {   /* (and how far its measuring is) */
            static char h[240];
            int done, total;
            if (levelling_left(&done, &total) >= 0) {
                char d[16], t[16];
                snprintf(d, sizeof d, "%d", done);
                snprintf(t, sizeof t, "%d", total);
                tr_fill(h, sizeof h, "%s of %s songs ready. The rest are measured while charging and not playing.",
                        d, t);
                return h;
            }
        }
        return setting_help(setting_at(l, i));
    }
}

/* Menu on a Settings row: its help, if it has one (1). */
int show_help(const level_t *l)
{
    const char *h = S.now_playing_view ? NULL : row_help(l);
    if (!h) return 0;
    int ms = 2000 + 45 * (int)strlen(h);
    toast_show(h, ms > 7000 ? 7000 : ms, S.f->sub);   /* (between the rows and the meta: three lines at most) */
    S.help_shown = 1;
    return 1;
}

/* Any key puts a help away (and then does what it does). */
void help_hide(void)
{
    if (!S.help_shown) return;
    S.help_shown = 0;
    toast_hide(NULL);                        /* (its timer with it) */
}

/* Settings > Playback's shuffle rows, to the player (at start and when changed). */
void shuffle_prefs_apply(void)
{
    if (!S.player) return;
    player_shuffle_prefs_t sp = {
        .freshness = settings_get_int("shuffle.freshness", UI_SHUF_FRESH_DEFAULT),
        .skip_interludes = settings_get_int("shuffle.skip_interludes", UI_SHUF_INTERLUDES_DEFAULT),
        .exclude_spoken = settings_get_int("shuffle.exclude_spoken", UI_EXCLUDE_SPOKEN_DEFAULT),
        .keep_works = settings_get_int("shuffle.keep_works", UI_SHUF_WORKS_DEFAULT),
    };
    player_set_shuffle_prefs(S.player, &sp);
}

/* OK on a quick settings / Display row. */
void setting_ok(setting_t st)
{
    switch (st) {
    case ST_BATTERY:                       /* its history */
        if (!S.hooks.battery_report) break;
        battery_load();
        push_ui(L_BATTERY, "Battery", 0);
        break;
    case ST_BRIGHTNESS: S.editing = !S.editing; break;
    case ST_PURE: if (S.hooks.pure_toggle) S.hooks.pure_toggle(); break;
    case ST_LANGUAGE: {                    /* English, then the card's translations, round */
        static char names[16][64];
        int n = S.hooks.languages ? S.hooks.languages(names, 16) : 0;
        if (!n) { ui_toast("No translations on the card: see fathom/lang", 2500); break; }
        const char *cur = settings_get("display.language", "");
        int i = 0;
        while (i < n && strcmp(names[i], cur)) i++;            /* n: English now */
        const char *next = i >= n ? names[0] : i + 1 < n ? names[i + 1] : "";
        settings_set("display.language", next);
        if (S.hooks.language_set) S.hooks.language_set(next);
        break;
    }
    case ST_TRANSPORT: if (S.hooks.transport_toggle) S.hooks.transport_toggle(); break;
    case ST_OUTPUT: if (S.hooks.signal_path) push_ui(L_SIGNAL, "Signal path", 0); break;
    case ST_CROSSFEED:                     /* Off, Light, Medium, Strong */
        if (S.pure) { ui_toast("Bypassed in Pure mode", 1500); break; }
        if (S.hooks.sound_adjust) S.hooks.sound_adjust(UI_SOUND_CROSSFEED, 1);
        break;
    case ST_BALANCE: case ST_WIDTH: case ST_VOL_LIMIT:
        if (st != ST_VOL_LIMIT && S.pure) { ui_toast("Bypassed in Pure mode", 1500); break; }
        if (S.hooks.sound_adjust && S.hooks.sound_adjust(sound_of(st), 0) == 0)
            S.editing = !S.editing;
        break;
    case ST_SHUFFLE: if (S.player) player_set_shuffle(S.player, !player_shuffle(S.player)); break;
    case ST_REPEAT: if (S.player) player_set_repeat(S.player, (repeat_t)((player_repeat(S.player) + 1) % 3)); break;
    case ST_SLEEP:
        if (!S.player) break;
        /* (SLEEPS[0]: off; the radio or a podcast playing has no album to end: not offered) */
        player_set_sleep(S.player, next_of(SLEEPS, (int)COUNT_OF(SLEEPS) - (S.now.radio || S.now.podcast), player_sleep_minutes(S.player), 0));
        break;
    case ST_STOP_AFTER: if (S.player) player_set_stop_after(S.player, !player_stop_after(S.player)); break;
    case ST_DIM: setting_flip("display.dim", UI_DIM_DEFAULT); break;
    case ST_ON_CHARGING: setting_flip("display.on_charging", UI_ON_CHARGING_DEFAULT); break;
    case ST_DARK_KEYS: push_ui(L_DARK_KEYS, "Keys with screen off", 0); break;
    case ST_DARK_PLAY: case ST_DARK_TRACK: case ST_DARK_VOLUME: setting_flip(DARK_SETTINGS[st - ST_DARK_PLAY], 1); break;
    case ST_COVERS:
    {
        int parts = covers_theme_parts() & (UI_COVERS_ALBUMS | UI_COVERS_SONGS), v = settings_get_int("display.covers", UI_COVERS_DEFAULT) & 3;
        if (!covers_theme_parts()) { ui_toast("Current theme shows no covers in lists", 2000); break; }
        /* (a theme whose albums are a grid: the songs' part alone, on and off, the albums' kept for other themes) */
        if (parts == UI_COVERS_ALBUMS || parts == UI_COVERS_SONGS) settings_set_int("display.covers", v ^ parts);
        else settings_set_int("display.covers", (v + 1) & 3);
        break;
    }
    case ST_ALBUM_FLOW: {
        int v = settings_get_int("display.album_flow", UI_ALBUM_FLOW_DEFAULT);
        settings_set_int("display.album_flow", v >= 0 && v < 2 ? v + 1 : 0);
        break;
    }
    case ST_THEME: push_ui(L_THEMES, "Theme", 0); break;
    case ST_PACKS: push_ui(L_PACKS, "Language packs", 0); break;
    case ST_HOME_SCREEN:
        push_ui(L_HOME_EDIT, "Home screen items", 0);
        ui_toast("<Play> shows or hides. <Menu>: Move", 2500);
        break;
    case ST_WRAP: setting_flip("display.wrap", UI_WRAP_DEFAULT); break;
    case ST_CLOCK_HOURS: settings_set_int("clock.hours", ui_clock_12h() ? 24 : 12); break;
    case ST_ALBUM_ARTISTS:
        settings_set_int("display.album_artists", !album_artists_on());
        library_set_album_artists(S.lib, album_artists_on());
        break;
    case ST_DAC_FILTER: if (S.hooks.dac_filter_next) S.hooks.dac_filter_next(); break;
    case ST_EQ: {                          /* the profiles, for the output playing now */
        if (S.pure) { ui_toast("Bypassed in Pure mode", 1500); break; }
        char t[80];
        tr_fill(t, sizeof t, "EQ: %s", S.eq_out[0] ? S.eq_out : tr("this output"), NULL);
        push(L_EQ, t, 0);
        break;
    }
    case ST_LEVELLING: {
        if (S.pure) { ui_toast("Bypassed in Pure mode", 1500); break; }
        int v = settings_get_int("sound.levelling", LEVEL_OFF);
        if (v < LEVEL_OFF || v > LEVEL_ALBUM) v = LEVEL_OFF;      /* (a value edited by hand: shown as Off, and Off it is) */
        v = (v + 1) % 3;
        settings_set_int("sound.levelling", v);
        if (S.player) player_set_levelling(S.player, (levelling_t)v);
        int done = 0, total = 0;
        if (v == LEVEL_TRACK && levelling_left(&done, &total) >= 0) {   /* (just turned on) */
            char msg[200];
            char d[16], n[16];
            snprintf(d, sizeof d, "%d", done);
            snprintf(n, sizeof n, "%d", total);
            tr_fill(msg, sizeof msg, "%s of %s songs ready. The rest are measured while the player is charging"
                                     " and not playing, which can take hours.", d, n);
            toast_show(msg, 7000, S.f->sub);
        }
        break;
    }
    case ST_PAUSE_UNPLUG: setting_flip("playback.pause_on_unplug", UI_PAUSE_ON_UNPLUG_DEFAULT); break;
    case ST_SHUF_FRESH: case ST_SHUF_INTERLUDES: case ST_SHUF_WORKS: case ST_SHUF_SPOKEN: {
        static const char *const key[] = {"shuffle.freshness", "shuffle.skip_interludes",
                                          "shuffle.keep_works", "shuffle.exclude_spoken"};
        static const int def[] = {UI_SHUF_FRESH_DEFAULT, UI_SHUF_INTERLUDES_DEFAULT,
                                  UI_SHUF_WORKS_DEFAULT, UI_EXCLUDE_SPOKEN_DEFAULT};
        int k = (int)(st - ST_SHUF_FRESH);
        setting_flip(key[k], def[k]);
        shuffle_prefs_apply();
        if (S.player && player_shuffle(S.player)) ui_toast("From the next shuffle", 1500);
        break;
    }
    case ST_AUTO_OFF:
        settings_set_int("power.auto_off", next_of(AUTO_OFFS, COUNT_OF(AUTO_OFFS), settings_get_int("power.auto_off", UI_AUTO_OFF_DEFAULT), 1));
        break;
    case ST_POD_AUTO: setting_flip("podcasts.auto", 1); break;
    case ST_POD_KEEP:
        settings_set_int("podcasts.keep", next_of(POD_KEEPS, COUNT_OF(POD_KEEPS), settings_get_int("podcasts.keep", 2), 0));
        break;
    case ST_POD_CLEAN:
        settings_set_int("podcasts.clean_days", next_of(POD_CLEANS, COUNT_OF(POD_CLEANS), settings_get_int("podcasts.clean_days", 7), 0));
        break;
    case ST_POD_SPEED: pod_speed_next(); break;
    case ST_RESCAN: if (S.hooks.rescan) S.hooks.rescan(); ui_show_scan(); break;
    case ST_FIND_COVERS: covers_find_all(); break;
    case ST_N_UNREAD: push_ui(L_UNREAD, "Files not read", 0); break;
    case ST_USB_DRIVE: if (S.hooks.usb_drive) S.hooks.usb_drive(); break;
    case ST_USB_COMPUTER: {      /* Ask, USB drive, USB DAC, Just charge */
        static const int order[] = {UI_USB_ASK, UI_USB_DRIVE, UI_USB_DAC, UI_USB_CHARGE};
        settings_set_int("usb.computer", next_of(order, COUNT_OF(order), settings_get_int("usb.computer", UI_USB_ASK), 1));
        break;
    }
    case ST_USB_DAC: if (S.hooks.usb_dac) S.hooks.usb_dac(); break;
    case ST_BT: push_ui(L_BLUETOOTH, "Bluetooth", 0); break;   /* the devices, and on/off */
    case ST_WIFI:                                              /* the networks, and on/off */
        push_ui(L_WIFI, "Wi-Fi", 0);
        if (S.hooks.wifi_do) S.hooks.wifi_do(UI_WIFI_SCAN, NULL, NULL);
        break;
    default: break;
    case ST_TIMEOUT: next_timeout(); break;
    }
}
