/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * fathom-sim: the Fathom UI on the desktop.
 *
 *   fathom-sim [--theme N] [--zoom Z] [--music DIR]
 *                                              interactive SDL window; --music scans DIR
 *                                              (read-only) into build/sim-data first
 *   fathom-sim --screenshots DIR               headless: write DIR/<theme>-<screen>.bmp
 *   fathom-sim --theme-shots DIR [--themes T]  headless: the contributed themes alone (those in the folder T;
 *                                              build/sim-data/themes without it), each on the screens
 *                                              a theme may lay out: DIR/user-<n>-<screen>.bmp
 *   fathom-sim --motion DIR [--theme N]        headless: frames captured mid-animation
 *   fathom-sim --stale-check [DIR] [--theme N] headless: drawn as the H2 draws (only what changed); after each step
 *                                              the screen's memory against a fresh drawing: what was left over
 *                                              (DIR: a picture of each screen that had some)
 *   fathom-sim --bench [SECONDS]               headless: the UI's wakeups, redraws and CPU per second
 *                                              (FATHOM_BENCH_THEME=NAME: in that theme, with --themes T;
 *                                              FATHOM_BENCH_SCROLL=1: the lists scrolled, alone, and their keys
 *                                              timed, fast and slowly, for comparing two builds;
 *                                              FATHOM_BENCH_SCREENS=SECONDS: every screen of the pictures at rest,
 *                                              those that draw anything said)
 *   fathom-sim --lang-check FILE               headless: every screen's words through the menus, in
 *                                              the language FILE (tools/lang/check.py)
 *   fathom-sim --wifi-wait                     headless: a station chosen while Wi-Fi is still joining
 *   fathom-sim --type-test                     headless: typing with the wheel, the cursor moved with Prev and Next
 *   fathom-sim --ui-checks                     headless: the UI's defects found by reading, one check each
 *                                              plays once it has joined (a test)
 *
 * Keys: Up/Down = wheel, Enter = centre (Play), Esc/Backspace = Back,
 *       N = long-press Back (Now Playing), Space = play/pause,
 *       Left/Right = previous/next, M = Menu (context menu), H = hold Menu (quick settings),
 *       [ / ] = hold Menu + wheel (brightness), , / . = hold Prev / Next (seek),
 *       T = next theme, Q = quit.
 */
#include <FLAC/metadata.h>
#include <FLAC/stream_encoder.h>
#ifndef FATHOM_SIM_HEADLESS
#include <SDL.h>
#endif
#include <ftw.h>
#include <limits.h>
#include <errno.h>
#include <execinfo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <string.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#elif defined __linux__
#include <malloc.h>
#endif

#include "core/datetime.h"
#include "core/thread.h"
#include "core/tz.h"
#include "core/lang.h"
#include "core/settings.h"
#include "audio/engine.h"
#include "audio/eq.h"
#include "audio/gain.h"
#include "ui/sound_text.h"
#include "audio/output.h"
#include "library/library.h"
#include "net/radiodir.h"
#include "net/podcast.h"
#include "net/podsync.h"
#include "net/coverfind.h"
#include "net/lyricfind.h"
#include "net/radioicon.h"
#include "audio/crossfeed.h"
#include "audio/width.h"
#include "lvgl.h"
#include "player/player.h"
#include "ui/theme.h"
#include "ui/assets.h"
#include "ui/fonts.h"
#include "ui/ui.h"
#include "core/clock.h"

#define DB_PATH  "build/sim-data/library.db"
#define ART_DIR  "build/sim-data/art"

static library_t *g_lib;
static int g_bench;         /* --bench, --ui-checks: the clock output, for real-time playing */
static engine_t *g_eng;
static player_t *g_player;

static int g_n_themes;      /* built-in themes, then any in build/sim-data/themes */
/* Home > Radio: the example stations (the simulator can't play them: no FFmpeg),
 * or once one is added from Find stations, build/sim-data/radio.txt (never in
 * screenshots: they show the example) */
#define SIM_RADIO "build/sim-data/radio.txt"
static int g_shots;
static int sim_radio(radio_station_t *out, int max)
{
    return g_shots ? radio_load("assets/radio.txt", out, max) : radio_load_list(SIM_RADIO, "assets/radio.txt", out, max);
}
static int sim_radio_add(const radio_station_t *st) { return g_shots ? 1 : radio_add(SIM_RADIO, "assets/radio.txt", st); }
static int sim_radio_remove(const char *url) { return g_shots ? 0 : radio_remove(SIM_RADIO, "assets/radio.txt", url); }
/* Find stations: the directory's answers saved in tests/fixtures/radiodir (no
 * network here); g_dir_fail: as if no server answered, g_dir_slow: one that
 * takes its time (until the request is dropped) */
static int g_dir_fail, g_dir_slow;
static long sim_dir_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    while (g_dir_slow && !flag_get(abort)) {
        struct timespec t = {0, 20 * 1000 * 1000L};
        nanosleep(&t, NULL);
    }
    if (g_dir_fail || g_dir_slow) return -1;
    if (strstr(url, "/byurl?")) return -1;            /* (a stream looked up for its logo: none here) */
    const char *name = strstr(url, "/json/countries") ? "countries"
                     : strstr(url, "tag=jazz") && strstr(url, "order=random") ? "stations-jazz-random"
                     : strstr(url, "tag=jazz") ? "stations-jazz"
                     : strstr(url, "countrycode=GB") ? "stations-gb"
                     : strstr(url, "name=") ? "stations-fip"
                     : strstr(url, "/json/url/") ? NULL : "stations-popular";
    if (!name) return 0;                              /* a play counted */
    char path[256];
    snprintf(path, sizeof path, "tests/fixtures/radiodir/%s.json", name);
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    int more = fgetc(f) != EOF;
    fclose(f);
    buf[n] = '\0';
    return more ? -2 : (long)n;
}
/* Podcasts: feeds and Apple's search from tests/data/podcasts (no network
 * here); a download is a small stand-in file, a show's image the picture in
 * tests/data/covers. The screenshots start from sample shows of their own
 * (sim_pod_seed). */
static long sim_pod_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    int feed = !strstr(url, "itunes.apple.com");
    const char *file = feed ? "tests/data/podcasts/feed.xml" : "tests/data/podcasts/search.json";
    FILE *f = fopen(file, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    /* (the saved feed stops mid-item, and one that doesn't end is taken for
     * cut off and not read: ended here, as tests/test_podsync.c does) */
    if (feed) n += (size_t)snprintf(buf + n, cap - n, "\n</rss>\n");
    return (long)n;
}
static int64_t sim_pod_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                                const volatile int *abort)
{
    for (int i = 1; i <= 20 && !flag_get(abort); i++) {
        if (progress) progress((uint64_t)i * 5, 100, ctx);
        struct timespec t = {0, 100 * 1000 * 1000L};
        nanosleep(&t, NULL);
    }
    if (flag_get(abort)) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    fprintf(f, "%s\n", url);
    fclose(f);
    return 1;
}
static int64_t sim_cf_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                               const volatile int *abort);
static int64_t sim_pod_get(const char *url, const char *path, http_progress_fn progress, void *ctx,
                           const volatile int *abort)
{
    size_t n = strlen(url);
    if (n > 4 && !strcmp(url + n - 4, ".jpg")) return sim_cf_download(url, path, progress, ctx, abort);   /* a show's image */
    return sim_pod_download(url, path, progress, ctx, abort);
}
/* Covers found online: MusicBrainz "finds" the album asked for (its title and
 * artist read back from the question), and once more live; Apple nothing;
 * every picture is tests/data/covers/cover.jpg */
static void sim_unquote(const char *url, const char *field, char *out, size_t cap)
{
    char dec[1600];
    size_t o = 0;
    for (const char *p = url; *p && o + 1 < sizeof dec; p++) {
        if (*p == '%' && p[1] && p[2]) { char h[3] = {p[1], p[2], 0}; dec[o++] = (char)strtol(h, NULL, 16); p += 2; }
        else dec[o++] = *p;
    }
    dec[o] = '\0';
    out[0] = '\0';
    const char *f = strstr(dec, field);
    if (!f || f[strlen(field)] != '"') return;
    size_t k = 0;
    for (const char *p = f + strlen(field) + 1; *p && *p != '"' && k + 2 < cap; p++) {
        if (*p == '\\' && p[1]) p++;
        if (*p == '"' || *p == '\\') out[k++] = '\\';   /* (back into JSON) */
        out[k++] = *p;
    }
    out[k] = '\0';
}
/* Lyrics, made up (the simulator asks nobody): what LRCLIB would answer for
 * any song, and the three songs the pictures show: the one cued has timed
 * ones kept, its album's second a page of plain ones, the next album's first
 * none. */
#define SIM_LYRICS_TIMED \
    "[ar:Nobody]\n[00:00.00]A drop falls into still water\n[00:00.00]and the rings go out\n[00:00.00]as far as the shore\n" \
    "[00:12.00]Count the fathoms down\n[00:17.00]to where the light gets thin\n[00:22.00]\n" \
    "[00:26.00]Somewhere a wheel is turning, slowly, in the dark\n[00:31.00]one song at a time\n[00:36.00]and the night is long enough\n" \
    "[00:41.00]for every one of them\n"
#define SIM_LYRICS_PLAIN \
    "A drop falls into still water\nand the rings go out\nas far as the shore\n\n" \
    "Count the fathoms down\nto where the light gets thin\n\n" \
    "Somewhere a wheel is turning\none song at a time\nand the night is long enough\nfor every one of them\n\n" \
    "A drop falls into still water\nand the rings come back again\n"
static const char *g_sim_lf_search;          /* LRCLIB's search's made-up answer (NULL: as its answer for a song) */
static long sim_lf_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    if (g_sim_lf_search && strstr(url, "/api/search?")) return snprintf(buf, cap, "%s", g_sim_lf_search);
    const char *d = strstr(url, "&duration=");
    return snprintf(buf, cap, "{\"trackName\":\"x\",\"duration\":%d,\"instrumental\":false,\"plainLyrics\":\"Made-up words\","
                              "\"syncedLyrics\":\"[00:01.00]Made-up words, timed\\n[00:06.00]for a song the simulator plays\\n"
                              "[00:11.00]one line every five seconds\\n[00:16.00]until the song is over\"}", d ? atoi(d + 10) : 0);
}
static void sim_lyrics_seed(const char *dir)
{
    lib_list_t albums, tracks;
    if (!g_lib || library_list(g_lib, LIB_ALBUMS, 0, &albums) < 2) return;
    for (int k = 0; k < 3; k++) {
        lib_track_t t;
        char path[1100];
        int n = library_list(g_lib, LIB_ALBUM_TRACKS, albums.ids[k < 2 ? 1 : albums.n > 2 ? 2 : 0], &tracks);
        int at = k == 1 ? 1 : 0;
        if (n > at && library_track(g_lib, tracks.ids[at], &t) == 0) {
            lyrics_song_t s = {t.path, t.artist, t.title, t.album};
            const char *text = k == 0 ? SIM_LYRICS_TIMED : SIM_LYRICS_PLAIN;
            if (k < 2) lyrics_store_save(dir, &s, text, strlen(text));
            else {
                lyrics_store_path(dir, &s, "lrc", path, sizeof path);
                remove(path);
                lyrics_store_path(dir, &s, "none", path, sizeof path);
                remove(path);
            }
        }
        if (n > 0) library_list_free(&tracks);
    }
    library_list_free(&albums);
}

static long sim_cf_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    if (!strstr(url, "musicbrainz.org")) return snprintf(buf, cap, "{\"resultCount\":0,\"results\":[]}");
    char t[600], a[600];
    sim_unquote(url, "releasegroup:", t, sizeof t);
    sim_unquote(url, "artist:", a, sizeof a);
    return snprintf(buf, cap,
        "{\"release-groups\":[{\"id\":\"sim-1\",\"score\":100,\"title\":\"%s\",\"first-release-date\":\"2002\","
        "\"artist-credit\":[{\"name\":\"%s\"}]},{\"id\":\"sim-2\",\"score\":90,\"title\":\"%s (Live)\","
        "\"first-release-date\":\"2004\",\"artist-credit\":[{\"name\":\"%s\"}]}]}", t, a, t, a);
}
static int64_t sim_cf_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                               const volatile int *abort)
{
    (void)url; (void)progress; (void)ctx; (void)abort;
    FILE *in = fopen("tests/data/covers/cover.jpg", "rb"), *out = in ? fopen(path, "wb") : NULL;
    char b[8192];
    size_t n, total = 0;
    while (out && (n = fread(b, 1, sizeof b, in)) > 0) total += fwrite(b, 1, n, out);
    if (in) fclose(in);
    if (out) fclose(out);
    return out && total ? (int64_t)total : -1;
}
/* Radio stations' icons: every logo is the picture in tests/data/covers (no
 * network here). The screenshots fetch none: theirs are put there before
 * (sim_icon_seed), so each run shows the same. */
static int g_icons_seeded;
static long sim_icon_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)url; (void)abort;
    if (g_icons_seeded) return -1;
    FILE *f = fopen("tests/data/covers/cover.jpg", "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return (long)n;
}
/* The example stations' icons for the screenshots: albums' covers from the
 * library stand in for the logos (after ricon_start) */
static void sim_icon_seed(const char *dir)
{
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) {}
    mkdir(dir, 0755);
    g_icons_seeded = 1;
    radio_station_t st[8];
    int n = radio_load("assets/radio.txt", st, 8), at = 0;
    lib_list_t al;
    static uint16_t px[LIB_ART_LARGE * LIB_ART_LARGE], small[LIB_ART_SMALL * LIB_ART_SMALL];
    if (!g_lib || library_list(g_lib, LIB_ALBUMS, 0, &al) <= 0) return;
    for (int i = 0; i < n; i++) {
        char p[700];
        if (ricon_path(st[i].icon, p, sizeof p)) continue;
        for (at += 3; at < al.n; at++)             /* (not the ones the podcasts took) */
            if (library_art(g_lib, al.ids[at], LIB_ART_LARGE, px) == 0 && library_art(g_lib, al.ids[at], LIB_ART_SMALL, small) == 0) break;
        if (at >= al.n) break;
        /* FATHOM_SIM_FAVICON=file.png: the stations' logos are that picture (a
         * small one: how a site's favicon looks as Now Playing's cover; the
         * "radionp" screen then plays the first station that has a logo) */
        const char *fav = getenv("FATHOM_SIM_FAVICON");
        FILE *ff = fav ? fopen(fav, "rb") : NULL;
        if (ff) {
            static unsigned char enc[64 * 1024];
            size_t en = fread(enc, 1, sizeof enc, ff);
            fclose(ff);
            if (library_logo_decode(enc, en, px, small, NULL)) continue;
        }
        FILE *f = fopen(p, "wb");
        if (f) { fwrite(small, 1, sizeof small, f); fwrite(px, 1, sizeof px, f); fclose(f); }
    }
    library_list_free(&al);
}
/* Settings > Wi-Fi for the screenshots: connected, with a saved network, a new
 * one with a password and an open one in range (made-up names) */
static int shot_wifi_state(char *busy, size_t cap, ui_wifi_status_t *st)
{
    if (cap) busy[0] = '\0';
    if (st) *st = (ui_wifi_status_t){.state = UI_WIFI_CONNECTED, .ssid = "Harbour House", .ip = "192.168.1.24", .dbm = -52};
    return 1;
}
static int shot_wifi_networks(ui_wifi_net_t *out, int max)
{
    static const ui_wifi_net_t NET[] = {
        {"Harbour House", -52, 1, 1, 1}, {"Cafe Upstairs", -61, 1, 0, 0}, {"Old Workshop", -70, 1, 1, 0}, {"Library Guest", -80, 0, 0, 0}};
    int n = (int)(sizeof NET / sizeof NET[0]) < max ? (int)(sizeof NET / sizeof NET[0]) : max;
    for (int i = 0; i < n; i++) out[i] = NET[i];
    return n;
}
static void shot_wifi_do(int what, const char *ssid, const char *password) { (void)what; (void)ssid; (void)password; }

/* What's new, as a release's whatsnew.txt gives it (the screenshots; About's row) */
#define SIM_WHATS_NEW_VERSION "v0.14.1"
#define SIM_WHATS_NEW "Hotfix: Eliminates clicking sound when you skip, go back or seek\n" \
                      "Easier to read update and What's new screens\n"
static int sim_pod_opml(char *path, size_t cap)
{
    snprintf(path, cap, "build/sim-data/podcasts/subscriptions.opml");
    FILE *f = fopen(path, "rb");
    if (f) fclose(f);
    return f ? 1 : 0;
}
/* Sample shows for the screenshots: one read (three episodes: the newest not
 * on the card, one half heard and downloaded, one played), two with new
 * episodes; each with a picture (albums' covers from the library stand in
 * for the shows' images) */
static void sim_pod_seed(const char *dir)
{
    char cmd[300];
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir);
    if (system(cmd)) {}
    static const char *const SHOWS[][2] = {{"The Slow & Steady Show", "https://feeds.example.com/slow.xml"},
                                          {"Radiolab", "https://feeds.simplecast.com/EmVW7VGp"},
                                          {"Caf\xc3\xa9 Talk", "https://example.com/cafe.rss"}};
    for (int i = 0; i < 3; i++) {
        pod_show_t s = {0};
        snprintf(s.title, sizeof s.title, "%s", SHOWS[i][0]);
        snprintf(s.url, sizeof s.url, "%s", SHOWS[i][1]);
        pod_hash(s.url, s.id);
        pod_shows_add(dir, &s);
        s.refreshed = 1795064400;
        s.latest = 1795064400;
        pod_show_save(dir, &s);
        pod_show_seen(dir, s.id, i == 0 ? 1795064400 : 1795000000);
    }
    lib_list_t al;
    static uint16_t px[LIB_ART_LARGE * LIB_ART_LARGE], small[LIB_ART_SMALL * LIB_ART_SMALL];
    if (g_lib && library_list(g_lib, LIB_ALBUMS, 0, &al) > 0) {
        int show = 0;
        for (int i = 0; i < al.n && show < 3; i++) {
            if (library_art(g_lib, al.ids[i], LIB_ART_LARGE, px) || library_art(g_lib, al.ids[i], LIB_ART_SMALL, small)) continue;
            char id[13], p[800];
            pod_hash(SHOWS[show++][1], id);
            pod_cover_path(dir, id, p, sizeof p);
            FILE *c = fopen(p, "wb");
            if (c) { fwrite(px, 1, sizeof px, c); fclose(c); }
            pod_thumb_path(dir, id, p, sizeof p);
            c = fopen(p, "wb");
            if (c) { fwrite(small, 1, sizeof small, c); fclose(c); }
        }
        library_list_free(&al);
    }
    char buf[8192];
    FILE *f = fopen("tests/data/podcasts/feed.xml", "rb");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    pod_show_t s = {0};
    pod_episode_t e[8];
    snprintf(s.url, sizeof s.url, "%s", SHOWS[0][1]);
    pod_hash(s.url, s.id);
    int ne = pod_parse_feed(buf, n, &s, e, 8);
    if (ne < 3) return;
    pod_episodes_save(dir, s.id, e, ne);
    pod_state_t st = {0};
    snprintf(st.key, sizeof st.key, "%s", e[1].key);
    st.pos_ms = 23 * 60 * 1000;
    st.len_ms = (uint32_t)e[1].dur_s * 1000;
    pod_state_put(dir, s.id, &st);
    snprintf(st.key, sizeof st.key, "%s", e[2].key);
    st.pos_ms = 0;
    st.played = 1;
    st.played_at = 1795064400;
    pod_state_put(dir, s.id, &st);
    char p[800];
    pod_episode_path(dir, s.id, &e[1], p, sizeof p);
    f = fopen(p, "wb");
    if (f) { fputs("stand-in", f); fclose(f); }
    /* and its chapters, as fetched with the download */
    pod_chapters_path(dir, s.id, e[1].key, p, sizeof p);
    FILE *in = fopen("tests/data/podcasts/chapters.json", "rb"), *out = fopen(p, "wb");
    size_t k;
    while (in && out && (k = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, k, out);
    if (in) fclose(in);
    if (out) fclose(out);
}

/* Settings > Network drive, as on an H2 serving over Wi-Fi */
static int sim_share_state(ui_share_t *st)
{
    *st = (ui_share_t){.state = UI_SHARE_ON, .host = "fathom-h2.local", .ip = "192.168.1.23",
                       .user = "fathom", .password = "k7mq2p9x", .cert = "3F 2A 91 0C 77 AB"};
    return 1;
}
static void sim_share_do(int what) { (void)what; }
/* Settings > SSH, on, with Wi-Fi connected */
static int sim_ssh_state(ui_ssh_t *st)
{
    *st = (ui_ssh_t){.state = UI_SSH_ON, .usb_ip = "10.42.0.1", .wifi_ip = "192.168.1.23", .password = "r4tw8nce"};
    return 1;
}
static void sim_ssh_do(int what) { (void)what; }
/* Sound > Balance and Volume limit, as on the headphone jack (balance on the engine) */
static int g_sim_bal, g_sim_limit, g_sim_xf, g_sim_width = 3;
static void sim_sound_value(int what, char *out, size_t cap)
{
    /* (the H2's own words: ui/sound_text.h) */
    if (what == UI_SOUND_CROSSFEED) snprintf(out, cap, "%s", tr(crossfeed_name(g_sim_xf)));
    else if (what == UI_SOUND_WIDTH) sound_text_width(WIDTH_STEPS[g_sim_width], out, cap);
    else if (what == UI_SOUND_BALANCE) sound_text_balance(g_sim_bal, out, cap);
    else sound_text_limit_db(g_sim_limit, out, cap);
}
static int sim_sound_adjust(int what, int dir)
{
    if (what == UI_SOUND_CROSSFEED) {
        g_sim_xf = (g_sim_xf + (dir < 0 ? XF_LEVELS - 1 : 1)) % XF_LEVELS;
        if (g_eng) engine_set_crossfeed(g_eng, g_sim_xf);
        return 0;
    }
    if (what == UI_SOUND_WIDTH) {
        g_sim_width = g_sim_width + dir < 0 ? 0 : g_sim_width + dir >= WIDTH_N_STEPS ? WIDTH_N_STEPS - 1 : g_sim_width + dir;
        if (g_eng) engine_set_width(g_eng, WIDTH_STEPS[g_sim_width]);
        return 0;
    }
    if (what == UI_SOUND_BALANCE) {
        g_sim_bal = g_sim_bal + dir < -12 ? -12 : g_sim_bal + dir > 12 ? 12 : g_sim_bal + dir;
        float l, r;
        balance_gains(g_sim_bal, &l, &r);
        if (g_eng) engine_set_balance(g_eng, l, r);
    } else {
        g_sim_limit = g_sim_limit + dir * 3 < -30 ? -30 : g_sim_limit + dir * 3 > 0 ? 0 : g_sim_limit + dir * 3;
    }
    return 0;
}
/* Sound > Pure mode and the signal path, as for a FLAC on the headphone jack */
static int g_sim_pure;
static void sim_pure_toggle(void) { g_sim_pure = !g_sim_pure; ui_set_pure(g_sim_pure, g_sim_pure); }
static int sim_signal_path(int i, char *label, size_t lc, char *value, size_t vc)
{
    static const char *const rows[][2] = {
        {"File", "FLAC 24-bit 96 kHz"}, {"Levelling", "Off"}, {"EQ", "Off"}, {"Balance", "Centre"},
        {"Volume", "In the DAC -32.0 dB"}, {"Output", "ES9018K2M headphones"}, {"Sent as", "32-bit 96 kHz"},
        {"Result", "Bit-perfect"}};
    if (i < 0 || i >= (int)(sizeof rows / sizeof rows[0])) return -1;
    snprintf(label, lc, "%s", tr(rows[i][0]));   /* (translated as the H2's are) */
    if (g_sim_pure && (i == 1 || i == 2 || i == 3)) snprintf(value, vc, "%s", tr("Bypassed"));
    else if (i == 4) tr_fill(value, vc, "In the DAC %s", "-32.0 dB", NULL);
    else if (i == 5) snprintf(value, vc, "ES9018K2M %s", tr("headphones"));
    else snprintf(value, vc, "%s", i == 0 || i == 6 ? rows[i][1] : tr(rows[i][1]));
    return 0;
}
static void sim_transport_toggle(void) { settings_set_int("sound.transport", !settings_get_int("sound.transport", UI_TRANSPORT_DEFAULT)); }
static void sim_battery_info(char *out, size_t cap) { tr_fill(out, cap, "%s, charging", "86%", NULL); }
/* Settings > Interface > Language: build/sim-data/lang */
static int sim_languages(char names[][64], int max) { return lang_list("build/sim-data/lang", names, max); }
/* --lang-check: the language stays the one given (Settings > Language does nothing) */
static int g_lang_check;
static void sim_language_set(const char *name)
{
    if (g_lang_check) return;
    char path[300];
    snprintf(path, sizeof path, "build/sim-data/lang/%s.txt", name ? name : "");
    lang_load(name && name[0] ? path : NULL);
}
/* Settings > About > Check for updates: a newer release on offer; the steps
 * go by at a press (the simulator has no network) */
static ui_update_t g_sim_upd = {.state = UI_UPD_IDLE, .current = "v0.7.0", .latest = "v0.8.0", .size = 16234567};
static void sim_update_state(ui_update_t *st) { *st = g_sim_upd; }

/* Settings > Interface > Language packs, with a stand-in for the download:
 * asked for, it is "downloading" (42 %) until the screenshots or a check say
 * it has come; removed, it is absent */
#define SIM_PACKS 4
static ui_pack_t g_sim_packs[SIM_PACKS] = {
    {.id = "ja", .name = "Japanese", .state = UI_PACK_ABSENT, .bytes = 3304868, .han = 1},
    {.id = "ko", .name = "Korean", .state = UI_PACK_ABSENT, .bytes = 2553390},
    {.id = "zh-hans", .name = "Chinese (Simplified)", .state = UI_PACK_ABSENT, .bytes = 3282028, .han = 1, .brief = "Simplified"},
    {.id = "zh-hant", .name = "Chinese (Traditional)", .state = UI_PACK_ABSENT, .bytes = 6637170, .han = 1, .brief = "Traditional"}};
static const char *const SIM_PACK_ID[SIM_PACKS] = {"ja", "ko", "zh-hans", "zh-hant"};
static int g_sim_pack_did = -1, g_sim_pack_at = -1;   /* the last packs_do, and for which pack (tests) */
static int sim_packs_state(ui_pack_t *out, int cap)
{
    int n = cap < SIM_PACKS ? cap : SIM_PACKS;
    for (int i = 0; i < n; i++) out[i] = g_sim_packs[i];
    return n;
}
static void advance(uint32_t ms);              /* (time stepped by hand: below) */
static uint32_t fake_tick(void);                /* (its clock: below) */
static void sim_packs_all(int state)
{
    for (int k = 0; k < SIM_PACKS; k++) {
        g_sim_packs[k].state = state;
        g_sim_packs[k].first = 0;
        g_sim_packs[k].songs = 0;
    }
}
static void sim_packs_do(int i, int what)
{
    if (i < 0 || i >= SIM_PACKS) return;
    g_sim_pack_did = what;
    g_sim_pack_at = i;
    if (what == UI_PACK_FIRST) {                /* its shapes for the shared characters */
        for (int k = 0; k < SIM_PACKS; k++) g_sim_packs[k].first = k == i;
        ui_packs_first(SIM_PACK_ID[i]);
        ui_packs_changed(1);
        return;
    }
    g_sim_packs[i].message[0] = 0;
    g_sim_packs[i].state = what == UI_PACK_GET ? UI_PACK_GETTING : UI_PACK_ABSENT;
    g_sim_packs[i].percent = 42;
    ui_packs_changed(what == UI_PACK_REMOVE);
}
static void sim_update_do(int what)
{
    int next[] = {[UI_UPD_CHECK] = UI_UPD_AVAILABLE, [UI_UPD_START] = UI_UPD_READY,
                  [UI_UPD_CANCEL] = UI_UPD_AVAILABLE, [UI_UPD_INSTALL] = UI_UPD_INSTALLING};
    g_sim_upd.state = next[what];
}
/* Settings > About > Uninstall Fathom: HiBy's V2.3 found; the steps go by at a press */
static ui_uninstall_t g_sim_uni = {.state = UI_UNI_READY, .file = "H2-Firmware-V2.3.upt", .ver = "2025-11-11"};
static void sim_uninstall_state(ui_uninstall_t *st) { *st = g_sim_uni; }
static void sim_uninstall_do(int what)
{
    int next[] = {[UI_UNI_CHECK] = UI_UNI_READY, [UI_UNI_APPLY] = UI_UNI_PENDING,
                  [UI_UNI_CANCEL] = UI_UNI_IDLE, [UI_UNI_RESTART] = UI_UNI_PENDING};
    g_sim_uni.state = next[what];
}
/* Settings > Sound > EQ: one profile, an AutoEQ one (for the EQ editor's screens) */
static const char SIM_EQ[] = "Preamp: -6.0 dB\n"
                             "Filter 1: ON LSC Fc 105 Hz Gain 2.6 dB Q 0.70\n"
                             "Filter 2: ON PK Fc 514 Hz Gain -4.4 dB Q 0.68\n"
                             "Filter 3: ON PK Fc 8903 Hz Gain 6.0 dB Q 1.66\n"
                             "Filter 4: ON PK Fc 183 Hz Gain 2.0 dB Q 0.77\n"
                             "Filter 5: ON PK Fc 4613 Hz Gain 3.4 dB Q 2.46\n"
                             "Filter 6: ON HSC Fc 10000 Hz Gain -0.5 dB Q 0.70\n"
                             "Filter 7: ON PK Fc 1517 Hz Gain -1.0 dB Q 2.33\n"
                             "Filter 8: ON PK Fc 929 Hz Gain 1.2 dB Q 2.75\n"
                             "Filter 9: ON PK Fc 44 Hz Gain -0.5 dB Q 2.16\n"
                             "Filter 10: ON PK Fc 618 Hz Gain -0.5 dB Q 2.86\n";
/* The simulator's profiles: their names alone (each reads as SIM_EQ), "AirPods Pro" to start with;
 * those the checks make, rename and delete are kept here while it runs */
static char g_sim_eqs[16][64] = {"AirPods Pro"};
static int g_sim_eq_n = 1;
static int sim_eq_find(const char *name)
{
    for (int i = 0; i < g_sim_eq_n; i++)
        if (!strcasecmp(g_sim_eqs[i], name)) return i;
    return -1;
}
static int sim_eq_list(char names[][64], int max)
{
    int n = g_sim_eq_n < max ? g_sim_eq_n : max;
    for (int i = 0; i < n; i++) snprintf(names[i], 64, "%s", g_sim_eqs[i]);
    return n;
}
static int sim_eq_get(const char *name, eq_profile_t *p)
{
    char err[128];
    if (sim_eq_find(name) < 0) return -1;
    return eq_parse(SIM_EQ, p, err, sizeof err);
}
static int sim_eq_put(const char *name, const eq_profile_t *p)
{
    (void)p;
    if (sim_eq_find(name) >= 0) return 0;
    if (g_sim_eq_n == 16) return -1;
    snprintf(g_sim_eqs[g_sim_eq_n++], 64, "%s", name);
    return 0;
}
static void sim_eq_set(const char *name) { settings_set("eq.headphones", name ? name : ""); }   /* (the one output here) */
static int sim_eq_remove(const char *name)
{
    int i = sim_eq_find(name);
    if (i < 0) return -1;
    memmove(g_sim_eqs[i], g_sim_eqs[i + 1], (size_t)(--g_sim_eq_n - i) * 64);
    return 0;
}
static int sim_eq_rename(const char *from, const char *to)
{
    int i = sim_eq_find(from), j = sim_eq_find(to);
    if (i < 0 || (j >= 0 && j != i)) return -1;
    snprintf(g_sim_eqs[i], 64, "%s", to);
    settings_replace("eq.", from, to);
    return 0;
}
static void sim_eq_preview(const eq_profile_t *p) { (void)p; }

/* The theme editor: themes saved in the simulator's own themes folder */
/* What a spectrum meter shows in the simulator's pictures and checks: music,
 * fuller in the bass (32 bands, 40 Hz to 16 kHz, 0..255) */
static const uint8_t SIM_METER[METER_BANDS] = {150, 185, 205, 214, 200, 190, 178, 182, 170, 160, 166, 150, 142, 148, 136, 128,
                                               132, 120, 112, 118, 104, 96, 100, 90, 82, 86, 74, 66, 70, 58, 46, 34};
#define SIM_THEMES_DEFAULT "build/sim-data/themes"
/* The contributed themes' folder (--themes DIR: another, to look at themes in the making) */
static const char *g_sim_themes = SIM_THEMES_DEFAULT;
#define SIM_THEMES g_sim_themes
/* --theme-shots: the pictures of the contributed themes alone, each on several screens */
static int g_theme_shots;
static theme_t *g_themes;
static int sim_theme_save(const theme_t *t, const char *file, char *saved, size_t cap)
{
    return ui_theme_write(SIM_THEMES, t, file, saved, cap);
}
static int sim_themes_reload(void) { return g_n_themes = ui_reload_user_themes(SIM_THEMES, g_themes, UI_MAX_THEMES); }
static int sim_theme_remove(const char *file) { return ui_theme_delete(SIM_THEMES, file); }

/* A made-up week on battery, for Settings > Power > Battery: charged
 * overnight, mostly playing with the screen off, the screen on a little each
 * hour, paused late; one day switched off for three hours (not known how
 * long: no Wi-Fi), one topped up at lunch */
static int sim_battery_report(batrep_t *rep, int days)
{
    static batrec_t r[8000];
    int n = 0;
    const int64_t now = 1795000000 - 1795000000 % 86400 + 7 * 86400 + 15 * 3600 + 20 * 60;   /* (a Tuesday, 15:20 UTC) */
    double level = 40;
    int last_pct = -1, last_flags = -1;
    for (int64_t t = now - 7 * 86400; t <= now; t += 60) {
        int hour = (int)(t / 3600 % 24), min = (int)(t / 60 % 60), day = (int)((now - t) / 86400);
        int charging = hour < 6 || (day == 2 && hour == 13 && min < 40);
        if (day == 4 && hour >= 12 && hour < 15) {          /* off */
            if (last_flags >= 0 && r[n - 1].kind != BL_OFF) r[n++] = (batrec_t){t, (uint8_t)last_pct, (uint8_t)last_flags, BL_OFF, 0, 0};
            level -= 0.3 / 60;
            continue;
        }
        if (n && r[n - 1].kind == BL_OFF) {                 /* on again: its clock where it stopped */
            r[n++] = (batrec_t){t, (uint8_t)last_pct, (uint8_t)last_flags, BL_BOOT, 0, 0};
            last_flags = -1;
        }
        int act = hour >= 22 ? BL_ACT_PAUSED : min < 10 ? BL_ACT_SCREEN : BL_ACT_PLAYING;
        static const double rate[BL_ACTS] = {4.0, 12.0, 1.5};
        level += charging ? 30.0 / 60 : -rate[act] / 60;
        if (level > 100) level = 100;
        if (level < 1) level = 1;
        int pct = (int)ceil(level - 1e-9);
        int flags = (charging ? BL_CHARGING : 0) | (act == BL_ACT_SCREEN ? BL_SCREEN | BL_PLAYING : act == BL_ACT_PLAYING ? BL_PLAYING : 0);
        if ((pct != last_pct || flags != last_flags || t + 60 > now) && n < 8000) {
            r[n++] = (batrec_t){t, (uint8_t)pct, (uint8_t)flags, BL_SAMPLE, 0, 0};
            last_pct = pct, last_flags = flags;
        }
    }
    batlog_report(r, n, days, rep);
    return 0;
}

/* About's first rows, as on the H2 (the rest is the device's) */
/* The clock as set in About > Clock (0: not set, as on a new H2; the
 * computer's own clock is left alone) */
static int64_t g_sim_clock;

static int sim_clock_set(int64_t t)
{
    g_sim_clock = t;
    return 0;
}

static int sim_about(int i, char *label, size_t lc, char *value, size_t vc)
{
    if (i > 2) return -1;
    if (i == 2) {
        snprintf(label, lc, "Clock");
        if (g_sim_clock) ui_clock_text(g_sim_clock, value, vc);   /* (the device's own words) */
        else snprintf(value, vc, "Not set (<Play> sets it)");
        return 0;
    }
    snprintf(label, lc, "%s", i == 0 ? UI_ABOUT_CREDIT : "Version");
    snprintf(value, vc, "%s", i == 0 ? "" : "v0.15.0");
    return 0;
}

/* Rescan's screen: a scan made up, at one step (the screenshots) */
static ui_scan_t g_sim_scan;
static int g_sim_scanning;
static int sim_scan_progress(ui_scan_t *p)
{
    if (!g_sim_scanning) return 0;
    *p = g_sim_scan;
    return 1;
}
static void sim_rescan(void) { g_sim_scanning = 1; }

static const ui_hooks_t g_hooks = {.about = sim_about, .rescan = sim_rescan, .scan_progress = sim_scan_progress, .clock_set = sim_clock_set, .fonts = ui_theme_fonts, .icon = ui_theme_icon, .font_px = ui_theme_font_px, .picture = ui_theme_picture, .preview = ui_theme_preview, .theme_applied = ui_theme_applied, .radio_stations = sim_radio,
                                   .radio_add = sim_radio_add, .radio_remove = sim_radio_remove,
                                   .share_state = sim_share_state, .share_do = sim_share_do,
                                   .ssh_state = sim_ssh_state, .ssh_do = sim_ssh_do,
                                   .sound_value = sim_sound_value, .sound_adjust = sim_sound_adjust,
                                   .pure_toggle = sim_pure_toggle, .signal_path = sim_signal_path,
                                   .transport_toggle = sim_transport_toggle, .battery_info = sim_battery_info,
                                   .languages = sim_languages, .language_set = sim_language_set,
                                   .update_state = sim_update_state, .update_do = sim_update_do,
                                   .packs_state = sim_packs_state, .packs_do = sim_packs_do,
                                   .uninstall_state = sim_uninstall_state, .uninstall_do = sim_uninstall_do,
                                   .eq_list = sim_eq_list, .eq_get = sim_eq_get, .eq_put = sim_eq_put,
                                   .eq_preview = sim_eq_preview, .eq_remove = sim_eq_remove, .eq_rename = sim_eq_rename,
                                   .eq_set = sim_eq_set,
                                   .podcast_opml = sim_pod_opml,
                                   .theme_save = sim_theme_save, .themes_reload = sim_themes_reload,
                                   .theme_remove = sim_theme_remove,
                                   .battery_report = sim_battery_report};

static void cue_sample(void);

/* ---- headless screenshots ---- */

static uint8_t g_fb[UI_W * UI_H * 2] __attribute__((aligned(64)));   /* (LVGL asserts an aligned buffer) */

static unsigned long g_null_px;   /* (the pixels sent: the checks of what is drawn at rest) */
static void null_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)px;
    g_null_px += (unsigned long)lv_area_get_size(a);
    lv_display_flush_ready(d);
}

static int write_bmp(const char *path, const lv_draw_buf_t *buf)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int w = buf->header.w, h = buf->header.h;
    int row = (w * 3 + 3) & ~3;
    uint32_t size = 54 + (uint32_t)row * h;
    uint8_t hdr[54] = {'B', 'M'};
    #define PUT32(o, v) do { hdr[o] = (uint8_t)(v); hdr[o+1] = (uint8_t)((v) >> 8); \
                             hdr[o+2] = (uint8_t)((v) >> 16); hdr[o+3] = (uint8_t)((v) >> 24); } while (0)
    PUT32(2, size); PUT32(10, 54); PUT32(14, 40); PUT32(18, w); PUT32(22, h);
    hdr[26] = 1; hdr[28] = 24;
    PUT32(34, (uint32_t)row * h);
    fwrite(hdr, 1, 54, f);
    uint8_t pad[3] = {0};
    for (int y = h - 1; y >= 0; y--) {
        fwrite(buf->data + (size_t)y * buf->header.stride, 1, (size_t)w * 3, f);  /* LVGL RGB888 is B,G,R */
        fwrite(pad, 1, (size_t)(row - w * 3), f);
    }
    fclose(f);
    return 0;
}


/* The screens the pictures are taken of (ui_show.inc), in order (and --bench's
 * FATHOM_BENCH_SCREENS: each looked at, at rest) */
static const char *const screens[] = {"home", "albums", "tracks", "playlists", "playlist", "nowplaying", "themes",
                                      "quick", "context", "info", "queue",
                                      "lyrics", "lyricsahead", "lyricsplain", "lyricsmore", "lyricsnone",   /* (while the song cued is the one playing) */
                                      "glyphs", "search",
                                      "artists", "artist", "artistsongs", "albumartists", "homeedit",
                                      "usbask", "wifiask", "interface", "packs", "packsgetting", "packsthere", "packsfailed", "packshelp", "packsshared", "homepacks", "packsneeded", "usbdrive", "scrub", "sound", "radio", "radionp", "share", "ssh", "toast", "abouthelp", "genres", "folders", "folder", "years", "homeend", "homeall", "signal", "purenp",
                                      "rdir", "rdirgenres", "rdirresults", "rdirbusy", "rdircountries", "rdirsearch",
                                      "rdirctx", "rdirerror", "rdirnp", "rdirnpmenu", "rdirrandom",
                                      "about", "clockset", "clockdone", "update", "updatelatest", "updatefailed", "updateprogress",
                                      "updateready", "updateinstall", "battery", "battery7", "batterysince",
                                      "batteryhistory", "battery7-tokyo", "batteryhistory-tokyo", "uninstall", "uninstallchecking", "uninstallfailed",
                                      "uninstallnone", "uninstallpending", "homeupdate", "askupdate", "askignore", "askinstall", "askinstallwn", "eqedit", "eqband",
                                      "themesnew", "themeedit", "themecolours", "themecolour", "themesave",
                                      "podcasts", "podshow", "podsearch", "podnp", "podchapters", "podmenu", "podsettings",
                                      "settings", "wifi", "libsettings", "libhelp", "libunread", "unread", "unreadwhere", "xfhelp", "whatsnew", "whatsnewend", "aboutwn", "covermenu", "covermenuown", "coverfind",
                                      "albummenu", "artistmenu", "aartistmenu", "homealbumsmenu", "homesearchmenu", "homemove",
                                      "smartlists", "smartopen", "smartmenu",
                                      "cv-tracks", "cv-artist", "cv-artistsongs", "cv-playlist", "cv-queue",
                                      "welcome", "welcomeend", "abouttips", "rescanlooking", "rescanchecking", "rescan", "rescanalbums", "rescanworking", "rescancovers",
                                      "favourites", "favalbums", "favartists", "favplaylists", "npfavs", "favempty"};

static int screenshots(const char *dir, theme_t *themes, const ui_fonts_t *fonts)
{
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, null_flush);
    ui_set_new_install(getenv("SIM_NEW_INSTALL") != NULL);   /* (a fresh install's Home) */
    ui_set_music_missing(getenv("SIM_NO_MUSIC") != NULL);   /* (no Music folder) */
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_battery(86, 1);   /* the desktop has no H2 battery: a fixed sample value, charging (two icons) */
    ui_set_bt_link(UI_BT_LINK_CONNECTED);   /* and headphones, so the header shows every kind of icon */
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    /* FATHOM_SIM_OUTPUT: wired headphones of that name in place of the Bluetooth ones (a theme's {output},
     * and what it shows with no Bluetooth icon); FATHOM_SIM_PURE: Pure mode with it, bit-perfect;
     * FATHOM_SIM_BT_NAME: the Bluetooth ones named */
    if (getenv("FATHOM_SIM_OUTPUT")) {
        ui_set_bt_link(UI_BT_LINK_NONE);
        ui_set_output(getenv("FATHOM_SIM_OUTPUT"));
        if (getenv("FATHOM_SIM_PURE")) ui_set_pure(1, 1);
    }
    else if (getenv("FATHOM_SIM_BT_NAME")) ui_set_output(getenv("FATHOM_SIM_BT_NAME"));   /* (the Bluetooth headphones' name, as the player has it) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */

    /* FATHOM_SIM_FLOW_FRAMES=1: not the screenshots but the cover flow in
     * motion, a picture every 40 ms into dir (frame-0000.bmp on), for a GIF
     * of it. FATHOM_SIM_THEME: which theme, 0 on.
     * FATHOM_SIM_FLOW_SCRIPT: what the wheel does, read left to right:
     *   >N   to Albums' Nth album (0: the first) before anything is recorded
     *   +    a turn on, and a picture      -   a turn back, and a picture
     *   .N   N pictures with nothing turned
     * so "+.10" is a turn every 440 ms, "+++" three turns 40 ms apart (six
     * that close and the rest go a letter at a time), ".1+" one 80 ms after
     * the last (slow enough to count as one album again). Without it, the
     * sample library's Debut (69) on by four, a quick spin to M, the wheel
     * slowing to Maxinquaye (156), and back by two. */
    if (getenv("FATHOM_SIM_FLOW_FRAMES")) {
        int th = getenv("FATHOM_SIM_THEME") ? atoi(getenv("FATHOM_SIM_THEME")) : 0;
        const char *sc = getenv("FATHOM_SIM_FLOW_SCRIPT");
        if (!sc) sc = ">69 .25 +.10 +.10 +.10 +.10 .6 +++++++++++++++ .1+ .1+ .2+ .2+ .3+ .4+ .30 -.12 -.12 .35";
        ui_set_theme(th >= 0 && th < g_n_themes ? th : 0);
        settings_set_int("display.album_flow", 1);
        ui_set_battery(86, 0);                          /* (not charging: its mark pulses, and every frame would differ) */
        ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
        ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
        ui_show("albums");
        ui_key(UI_KEY_UP);                              /* (the sample's second album: from the first) */
        int n = 0;
        for (; *sc; sc++) {
            int key = *sc == '+' || *sc == '-', idle = 0;
            if (*sc == '>' && !n) {
                /* (100 ms apart: each turn one album, however many there are) */
                for (int to = (int)strtol(sc + 1, (char **)&sc, 10); to > 0; to--) {
                    lv_tick_inc(100);
                    lv_timer_handler();
                    ui_key(UI_KEY_DOWN);
                }
                sc--;
                continue;
            }
            if (*sc == '.') { idle = (int)strtol(sc + 1, (char **)&sc, 10); sc--; }
            if (!key && !idle) continue;
            if (!n) for (int i = 0; i < 80; i++) { lv_tick_inc(20); lv_timer_handler(); }   /* (at rest first, its covers read) */
            for (int f = 0; f < (key ? 1 : idle); f++, n++) {
                if (key) ui_key(*sc == '+' ? UI_KEY_DOWN : UI_KEY_UP);
                /* (LVGL's clock is stepped here, 40 ms a frame in two halves: the
                 * slides move by it, whatever the computer's own time) */
                lv_tick_inc(20);
                lv_timer_handler();
                lv_tick_inc(20);
                lv_timer_handler();
                lv_obj_update_layout(lv_screen_active());
                lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
                char path[1024];
                snprintf(path, sizeof path, "%s/frame-%04d.bmp", dir, n);
                if (img) { write_bmp(path, img); lv_draw_buf_destroy(img); }
            }
        }
        printf("%d frames in %s\n", n, dir);
        return 0;
    }

    static const char *const slug[] = {"studio-mint", "studio-ember", "studio-pastel", "pixel-pastel"};
    /* FATHOM_SIM_ONLY_THEME: the pictures of one theme alone (0-3): its first
     * ones are then taken with the song cued, as only the first theme's are
     * otherwise (the podcasts' pictures leave an episode "playing") */
    const char *only_theme = getenv("FATHOM_SIM_ONLY_THEME");
    for (int t = 0; t < 4 && t < g_n_themes; t++) {   /* the built-in themes */
        if (g_theme_shots || (only_theme && atoi(only_theme) != t)) continue;
        ui_set_theme(t);
        for (size_t s = 0; s < sizeof screens / sizeof screens[0]; s++) {
            if (s > 0 && !strcmp(screens[s - 1], "wifi")) {   /* (its made-up networks: for that screen only) */
                ui_set_hooks(&g_hooks);
                ui_wifi_changed();
            }
            lv_obj_t *sample = NULL;
            if (g_sim_scanning) { g_sim_scanning = 0; ui_show_scan(); }   /* (the last one's put away) */
            if (!strcmp(screens[s], "glyphs")) {    /* digits vs letters, and the fallback font */
                ui_show("home");
                const ui_fonts_t *ff = ui_theme_fonts(&themes[t]);
                sample = lv_label_create(lv_screen_active());
                lv_obj_set_style_bg_color(sample, lv_color_hex(themes[t].surface), 0);
                lv_obj_set_style_bg_opa(sample, LV_OPA_COVER, 0);
                lv_obj_set_style_text_color(sample, lv_color_hex(themes[t].text), 0);
                if (ff) lv_obj_set_style_text_font(sample, ff->body, 0);
                lv_obj_set_style_pad_all(sample, 8, 0);
                lv_obj_set_width(sample, UI_W);
                lv_label_set_text(sample, "0258 OZSB 1lI7 :09\n\xC5\x8Csaka \xC4\x88u \xC5\x9Cveti\n"
                                          "\xD0\x9C\xD0\xBE\xD1\x81\xD0\xBA\xD0\xB2\xD0\xB0 "
                                          "\xCE\x95\xCE\xBB\xCE\xBB\xCE\xAC\xCE\xB4\xCE\xB1 \xC5\x81\xC3\xB3" "d\xC5\xBA\n"
                                          "Ti\xE1\xBA\xBFng Vi\xE1\xBB\x87t \xC4\x91\xC6\xB0\xE1\xBB\xA3" "c");
                lv_obj_align(sample, LV_ALIGN_BOTTOM_MID, 0, 0);
            } else if (!strcmp(screens[s], "radionp")) {    /* a station, as it connects */
                radio_station_t st[4];
                int n = radio_load("assets/radio.txt", st, 4);
                if (g_player && n > 0) {
                    int at = 0;
                    for (int i = 0; getenv("FATHOM_SIM_FAVICON") && i < n; i++)
                        if (st[i].icon[0]) { at = i; break; }
                    player_radio_play(g_player, st, n, at);
                    player_radio_set_info(g_player, "Some Artist", "A song on the radio", NULL);
                }
                ui_show("nowplaying");
            } else if (!strcmp(screens[s], "npfavs")) {   /* (a song, not the episode the podcasts' pictures left) */
                cue_sample();
                ui_show(screens[s]);
            } else if (!strcmp(screens[s], "rdirbusy") || !strcmp(screens[s], "rdirerror")) {   /* still asking; no answer */
                g_dir_slow = !strcmp(screens[s], "rdirbusy");
                g_dir_fail = !g_dir_slow;
                ui_show(screens[s]);
            } else if (!strncmp(screens[s], "rdirnp", 6) || !strcmp(screens[s], "rdirrandom")) {
                /* with the keys: a station of the list played (and Menu on it), or Random station */
                ui_show(strcmp(screens[s], "rdirrandom") ? "rdirresults" : "rdir");
                ui_key(UI_KEY_OK);
                for (int i = 0; i < 100 && !strcmp(screens[s], "rdirrandom"); i++) {   /* the answer comes in */
                    struct timespec ts = {0, 5 * 1000 * 1000L};
                    nanosleep(&ts, NULL);
                    ui_tick();
                }
                if (!strcmp(screens[s], "rdirnpmenu")) ui_key(UI_KEY_MENU);
                ui_set_theme(t);                            /* (the slide finished) */
            } else if (!strncmp(screens[s], "rescan", 6)) {   /* Settings > Library > Rescan, at each step */
                ui_show("libsettings");
                memset(&g_sim_scan, 0, sizeof g_sim_scan);
                if (!strcmp(screens[s], "rescanlooking")) g_sim_scan = (ui_scan_t){.step = UI_SCAN_LOOKING, .done = 3204};
                else if (!strcmp(screens[s], "rescanchecking")) g_sim_scan = (ui_scan_t){.step = UI_SCAN_LOOKING, .done = 118, .total = -1};
                else if (!strcmp(screens[s], "rescan")) {
                    g_sim_scan = (ui_scan_t){.step = UI_SCAN_SONGS, .done = 1225, .total = 9812};
                    snprintf(g_sim_scan.file, sizeof g_sim_scan.file, "%s", "07 - The Long Way Round (Live at the Roundhouse).flac");
                } else if (!strcmp(screens[s], "rescanalbums")) g_sim_scan = (ui_scan_t){.step = UI_SCAN_ALBUMS, .done = 6120, .total = 9812};
                else if (!strcmp(screens[s], "rescanworking")) g_sim_scan = (ui_scan_t){.step = UI_SCAN_ALBUMS, .done = 7, .total = -1};
                else g_sim_scan = (ui_scan_t){.step = UI_SCAN_COVERS, .done = 12, .total = 31};
                g_sim_scanning = 1;
                ui_show_scan();
            } else if (!strcmp(screens[s], "purenp")) {    /* Pure mode: the badge */
                sim_pure_toggle();
                ui_show("nowplaying");
            } else if (!strcmp(screens[s], "usbdrive")) {
                ui_show("nowplaying");
                sample = ui_message_screen("USB drive",
                                           "Eject the player on your computer, or unplug the cable, to go back to your music.");
            } else if (!strncmp(screens[s], "update", 6)) {   /* the update's screens, in each state */
                static const struct { const char *name; ui_update_t u; } st[] = {
                    {"update", {.state = UI_UPD_AVAILABLE}},
                    {"updatelatest", {.state = UI_UPD_LATEST}},
                    {"updatefailed", {.state = UI_UPD_FAILED, .message = "Not enough space on the card", .need_mb = 63}},
                    {"updateprogress", {.state = UI_UPD_DOWNLOADING, .done = 6815744, .total = 16234567}},
                    {"updateready", {.state = UI_UPD_READY}},
                    {"updateinstall", {.state = UI_UPD_INSTALLING}},
                };
                for (size_t k = 0; k < sizeof st / sizeof st[0]; k++)
                    if (!strcmp(st[k].name, screens[s])) {
                        ui_update_t u = st[k].u;
                        snprintf(u.current, sizeof u.current, "%s", g_sim_upd.current);
                        snprintf(u.latest, sizeof u.latest, "%s", g_sim_upd.latest);
                        u.size = g_sim_upd.size;
                        g_sim_upd = u;
                    }
                ui_show("update");
            } else if (!strcmp(screens[s], "homepacks") || !strcmp(screens[s], "packsneeded")) {
                /* the library has names in Japanese and Korean and neither pack is there:
                 * Home's "Get language packs", and the page it opens */
                sim_packs_all(UI_PACK_ABSENT);
                g_sim_packs[0].songs = 342;
                g_sim_packs[1].songs = 27;
                settings_set("packs.ignored", "");
                ui_packs_changed(0);
                ui_show("home");
                for (int k = 0; k < 12; k++) ui_key(UI_KEY_UP);   /* the top: the entry */
                if (!strcmp(screens[s], "packsneeded")) ui_key(UI_KEY_OK);
                ui_set_theme(t);                            /* (the slide finished) */
            } else if (!strncmp(screens[s], "packs", 5)) {       /* Language packs, in each state */
                const char *is = screens[s] + 5;
                g_sim_packs[0].state = !strcmp(is, "getting") ? UI_PACK_GETTING : !strcmp(is, "there") ? UI_PACK_THERE
                                       : !strcmp(is, "failed") ? UI_PACK_FAILED : UI_PACK_ABSENT;
                g_sim_packs[0].percent = 42;
                g_sim_packs[0].message[0] = 0;
                for (int k = 1; k < SIM_PACKS; k++) g_sim_packs[k].state = UI_PACK_ABSENT;
                if (!strcmp(is, "shared")) {                 /* Japanese and both Chinese there: the choice's row */
                    g_sim_packs[0].state = g_sim_packs[2].state = g_sim_packs[3].state = UI_PACK_THERE;
                    g_sim_packs[2].first = 1;
                }
                ui_show("packs");
                if (!strcmp(is, "help")) ui_key(UI_KEY_MENU);    /* what the row is for */
                if (!strcmp(is, "shared")) for (int k = 0; k < SIM_PACKS; k++) { ui_key(UI_KEY_DOWN); advance(150); }   /* onto that row */
                sim_packs_all(UI_PACK_ABSENT);
            } else if (!strncmp(screens[s], "uninstall", 9)) {   /* Uninstall Fathom, in each state */
                static const struct { const char *name; ui_uninstall_t u; } st[] = {
                    {"uninstall", {.state = UI_UNI_READY, .ver = "2025-11-11"}},
                    {"uninstallchecking", {.state = UI_UNI_CHECKING, .done = 25000000, .total = 61400000}},
                    {"uninstallfailed", {.state = UI_UNI_FAILED, .message = "This update is for another player"}},
                    {"uninstallnone", {.state = UI_UNI_FAILED, .message = "No HiBy update file on the card", .no_file = 1}},
                    {"uninstallpending", {.state = UI_UNI_PENDING}},
                };
                for (size_t k = 0; k < sizeof st / sizeof st[0]; k++)
                    if (!strcmp(st[k].name, screens[s])) g_sim_uni = st[k].u;
                ui_show("uninstall");
            } else if (!strcmp(screens[s], "homeupdate") || !strcmp(screens[s], "askupdate") ||
                       !strcmp(screens[s], "askignore") || !strncmp(screens[s], "askinstall", 10)) {
                /* a newer version found by the check: first on Home, and its page
                 * (the update's stand-in back at rest: its progress screen takes the keys) */
                g_sim_upd.state = UI_UPD_IDLE;
                ui_update_changed();
                settings_set("update.found", "v0.11.0");
                settings_set("update.ignored", "");
                /* "askinstallwn": as a release has it, What's new in About first */
                if (!strcmp(screens[s], "askinstallwn")) ui_set_whats_new(SIM_WHATS_NEW_VERSION, SIM_WHATS_NEW, 0);
                ui_show("home");
                for (int k = 0; k < 12; k++) ui_key(UI_KEY_UP);   /* the top: the entry */
                ui_key(!strcmp(screens[s], "homeupdate") ? UI_KEY_DOWN : UI_KEY_OK);
                if (!strcmp(screens[s], "askignore")) ui_key(UI_KEY_DOWN), ui_key(UI_KEY_OK);   /* Ignore: Home, without it */
                if (!strncmp(screens[s], "askinstall", 10)) ui_key(UI_KEY_OK);   /* Install: About > Updates */
                ui_set_theme(t);                            /* (the slide finished) */
                settings_set("update.found", "");
            } else if (!strcmp(screens[s], "wifi")) {      /* Settings > Wi-Fi, with made-up networks in range */
                ui_hooks_t h = g_hooks;
                h.wifi_state = shot_wifi_state;
                h.wifi_networks = shot_wifi_networks;
                h.wifi_do = shot_wifi_do;
                ui_set_hooks(&h);
                ui_wifi_changed();
                ui_show("wifi");
                ui_key(UI_KEY_DOWN);
                ui_key(UI_KEY_DOWN);
                ui_key(UI_KEY_DOWN);
                ui_key(UI_KEY_DOWN);                         /* on the new network: its arrow */
                ui_set_theme(t);
            } else if (!strncmp(screens[s], "whatsnew", 8)) {   /* after an update: the release's points (and turned to the end) */
                ui_show("home");
                /* FATHOM_SIM_WHATSNEW: a release's whatsnew.txt instead (its version, then its points) */
                char wv[32] = "", wt[1024] = "";
                FILE *wf = getenv("FATHOM_SIM_WHATSNEW") ? fopen(getenv("FATHOM_SIM_WHATSNEW"), "r") : NULL;
                if (wf) {
                    if (fgets(wv, sizeof wv, wf)) wv[strcspn(wv, "\r\n")] = '\0';
                    wt[fread(wt, 1, sizeof wt - 1, wf)] = '\0';
                    fclose(wf);
                }
                ui_set_whats_new(wt[0] ? wv : SIM_WHATS_NEW_VERSION, wt[0] ? wt : SIM_WHATS_NEW, 1);
                if (!strcmp(screens[s], "whatsnewend")) for (int k = 0; k < 8; k++) ui_key(UI_KEY_DOWN);
            } else if (!strcmp(screens[s], "aboutwn")) {  /* Settings > About, its What's new row */
                ui_set_whats_new(SIM_WHATS_NEW_VERSION, SIM_WHATS_NEW, 0);
                ui_show("about");
            } else if (!strcmp(screens[s], "homemove")) {  /* Settings > Home: Menu (moving), two down (the pill with it) */
                ui_show("homeedit");
                ui_key(UI_KEY_MENU);
                ui_key(UI_KEY_DOWN);
                ui_key(UI_KEY_DOWN);
                ui_set_theme(t);                            /* (the pill's slide finished) */
            } else if (!strcmp(screens[s], "xfhelp")) {   /* Menu on Sound > Crossfeed: its help */
                ui_show("sound");
                ui_key(UI_KEY_DOWN);
                ui_key(UI_KEY_MENU);
            } else if (!strcmp(screens[s], "libhelp")) {  /* Menu on Find missing covers: its help */
                ui_show("libsettings");
                ui_key(UI_KEY_MENU);
            } else if (!strcmp(screens[s], "abouthelp")) {   /* About's credit, and Menu: the legal notice */
                ui_show("about");
                for (int k = 0; k < 8; k++) ui_key(UI_KEY_UP);
                ui_key(UI_KEY_MENU);
            } else if (!strncmp(screens[s], "welcome", 7)) {   /* a fresh install's (and turned to the end) */
                ui_show("home");
                ui_show_welcome();
                if (!strcmp(screens[s], "welcomeend")) for (int k = 0; k < 8; k++) ui_key(UI_KEY_DOWN);
            } else if (!strcmp(screens[s], "abouttips")) {     /* Settings > About, its Tips row */
                ui_show("about");
            } else if (!strncmp(screens[s], "cv-", 3)) {   /* Covers in lists: Albums, songs (then back) */
                settings_set_int("display.covers", 3);
                ui_show(screens[s] + 3);
            } else if (!strcmp(screens[s], "clockdone")) {   /* About > Clock set by hand, with the keys: checked */
                g_sim_clock = 0;
                settings_set("clock.tz", "UTC");
                int64_t t0 = (int64_t)time(NULL);       /* (where it starts: the computer's clock) */
                ui_show("about");                       /* (on Check for updates: the Clock row is above) */
                static const ui_key_t keys[] = {
                    UI_KEY_UP, UI_KEY_OK,               /* Date and time, from the clock as it is, in UTC */
                    UI_KEY_BACK,                        /* left at once: nothing set */
                    UI_KEY_OK,
                    UI_KEY_OK, UI_KEY_DOWN, UI_KEY_OK,  /* the year: one on */
                    UI_KEY_DOWN, UI_KEY_OK, UI_KEY_UP, UI_KEY_BACK,   /* the month: one back (Back keeps it) */
                    UI_KEY_DOWN, UI_KEY_OK, UI_KEY_UP, UI_KEY_OK,     /* the day: one back */
                    UI_KEY_DOWN, UI_KEY_OK, UI_KEY_DOWN, UI_KEY_DOWN, UI_KEY_OK,   /* the hours: two on */
                    UI_KEY_DOWN, UI_KEY_OK, UI_KEY_UP, UI_KEY_OK,     /* the minutes: one back */
                    UI_KEY_DOWN, UI_KEY_DOWN, UI_KEY_OK, UI_KEY_DOWN, UI_KEY_DOWN, UI_KEY_OK,   /* the zone: two on (no further) */
                    UI_KEY_BACK};                       /* left: set, the time typed taken as that zone's */
                int left = 1;
                for (size_t q = 0; q < sizeof keys / sizeof keys[0]; q++) {
                    ui_key(keys[q]);
                    if (q == 2) left = g_sim_clock == 0;
                }
                int64_t t1 = (int64_t)time(NULL), want[2];
                int zone = tz_find(TZ_ZONES[2].name);   /* (UTC, then two on) */
                for (int w = 0; w < 2; w++) {           /* (the minute may have turned meanwhile) */
                    dt_t dt;
                    dt_from_time(w ? t1 : t0, &dt);
                    dt_adjust(&dt, DT_YEAR, 1);
                    dt_adjust(&dt, DT_MONTH, -1);
                    dt_adjust(&dt, DT_DAY, -1);
                    dt_adjust(&dt, DT_HOUR, 1);
                    dt_adjust(&dt, DT_HOUR, 1);
                    dt_adjust(&dt, DT_MIN, -1);
                    want[w] = tz_to_utc(zone, dt_to_time(&dt));
                }
                if (!left || (g_sim_clock != want[0] && g_sim_clock != want[1]) ||
                    strcmp(settings_get("clock.tz", ""), TZ_ZONES[2].name)) {
                    fprintf(stderr, "clock set by hand: %lld in %s, expected %lld in %s (left unset first: %d)\n",
                            (long long)g_sim_clock, settings_get("clock.tz", ""), (long long)want[0], TZ_ZONES[2].name, left);
                    return 1;
                }
                /* a zone alone: the clock left as it is */
                int64_t before = g_sim_clock;
                ui_show("about");
                static const ui_key_t zkeys[] = {UI_KEY_UP, UI_KEY_OK, UI_KEY_DOWN, UI_KEY_DOWN, UI_KEY_DOWN, UI_KEY_DOWN,
                                                 UI_KEY_DOWN, UI_KEY_OK, UI_KEY_UP, UI_KEY_OK, UI_KEY_BACK};
                for (size_t q = 0; q < sizeof zkeys / sizeof zkeys[0]; q++) ui_key(zkeys[q]);
                if (g_sim_clock != before || strcmp(settings_get("clock.tz", ""), TZ_ZONES[1].name)) {
                    fprintf(stderr, "a time zone alone: clock %lld (was %lld), zone %s, expected %s\n", (long long)g_sim_clock,
                            (long long)before, settings_get("clock.tz", ""), TZ_ZONES[1].name);
                    return 1;
                }
                ui_show("about");                       /* (its Clock row: the time set, in that zone) */
            } else if (strstr(screens[s], "-tokyo")) {   /* in a time zone (UTC+9): its days and hours */
                char base[32];
                snprintf(base, sizeof base, "%.*s", (int)(strstr(screens[s], "-tokyo") - screens[s]), screens[s]);
                settings_set("clock.tz", "Tokyo, Seoul");
                ui_show(base);
            } else if (!strcmp(screens[s], "toast")) {    /* a long one: it wraps */
                ui_show("ssh");
                ui_toast("Over USB and Wi-Fi, with the password", 3000);
            } else {
                ui_show(screens[s]);
            }
            int on_top = !strcmp(screens[s], "usbdrive") || !strcmp(screens[s], "toast") || !strcmp(screens[s], "unreadwhere") || !strcmp(screens[s], "libhelp") || !strcmp(screens[s], "packshelp") || !strcmp(screens[s], "xfhelp") ||
                         !strncmp(screens[s], "whatsnew", 8) || !strncmp(screens[s], "welcome", 7) || !strcmp(screens[s], "abouthelp") ||
                         !strncmp(screens[s], "lyrics", 6) ||
                         !strcmp(screens[s], "clockset") || !strncmp(screens[s], "rescan", 6) ||
                         (g_sim_upd.state >= UI_UPD_DOWNLOADING && g_sim_upd.state <= UI_UPD_RESTARTING) ||
                         !strcmp(screens[s], "uninstallpending") || !strcmp(screens[s], "uninstallnone");   /* (the update's progress screen) */
            /* a pop-up over a screen (a help, a toast): shot over that screen, not on
             * black (the top layer alone is drawn on nothing) */
            int over = !strcmp(screens[s], "toast") || !strcmp(screens[s], "unreadwhere") || !strcmp(screens[s], "libhelp") ||
                       !strcmp(screens[s], "packshelp") || !strcmp(screens[s], "xfhelp") || !strcmp(screens[s], "abouthelp");
            lv_obj_t *what = on_top && !over ? lv_layer_top() : lv_screen_active();
            lv_obj_t *lifted[32];
            uint32_t n_lifted = 0;
            if (over) {                                  /* (the top layer's, put on the screen for the shot, and back) */
                n_lifted = lv_obj_get_child_count(lv_layer_top());
                if (n_lifted > 32) n_lifted = 32;
                for (uint32_t c = 0; c < n_lifted; c++) lifted[c] = lv_obj_get_child(lv_layer_top(), (int32_t)c);
                for (uint32_t c = 0; c < n_lifted; c++) lv_obj_set_parent(lifted[c], what);
            }
            lv_obj_update_layout(what);
            lv_draw_buf_t *img = lv_snapshot_take(what, LV_COLOR_FORMAT_RGB888);
            for (uint32_t c = 0; c < n_lifted; c++) lv_obj_set_parent(lifted[c], lv_layer_top());
            if (!img) { fprintf(stderr, "snapshot failed\n"); return 1; }
            char path[1024];
            snprintf(path, sizeof path, "%s/%s-%s.bmp", dir, slug[t], screens[s]);
            if (write_bmp(path, img)) { fprintf(stderr, "cannot write %s\n", path); return 1; }
            lv_draw_buf_destroy(img);
            if (sample) lv_obj_delete(sample);
            if (!strcmp(screens[s], "radionp") || !strncmp(screens[s], "rdirnp", 6) || !strcmp(screens[s], "rdirrandom"))
                cue_sample();   /* off the radio for the next theme */
            if (!strcmp(screens[s], "purenp")) sim_pure_toggle();   /* (off again) */
            g_dir_fail = 0;
            if (g_dir_slow) { g_dir_slow = 0; ui_show("home"); }   /* (the request dropped) */
            if (g_sim_upd.state != UI_UPD_IDLE) {               /* (the progress screen goes) */
                g_sim_upd.state = UI_UPD_IDLE;
                ui_update_changed();
            }
            if (!strncmp(screens[s], "cv-", 3)) settings_set_int("display.covers", UI_COVERS_DEFAULT);
            if (!strcmp(screens[s], "clockdone") || strstr(screens[s], "-tokyo")) settings_set("clock.tz", "UTC");
            if (!strncmp(screens[s], "whatsnew", 8) || !strncmp(screens[s], "welcome", 7)) ui_key(UI_KEY_BACK);   /* (put away: Back) */
            if (!strcmp(screens[s], "homemove")) {          /* (back where it was, and done) */
                ui_key(UI_KEY_UP);
                ui_key(UI_KEY_UP);
                ui_key(UI_KEY_OK);
            }
            if (!strncmp(screens[s], "whatsnew", 8) || !strcmp(screens[s], "aboutwn") || !strcmp(screens[s], "askinstallwn"))
                ui_set_whats_new("", "", 0);
            if (!strcmp(screens[s], "toast") || !strcmp(screens[s], "unreadwhere") || !strcmp(screens[s], "libhelp") || !strcmp(screens[s], "packshelp") || !strcmp(screens[s], "xfhelp") || !strcmp(screens[s], "abouthelp") ||
                !strcmp(screens[s], "clockset") || !strcmp(screens[s], "clockdone"))   /* (gone before the next screens: clockdone's "Clock set") */
                for (uint32_t c = 0; c < lv_obj_get_child_count(lv_layer_top()); c++)
                    lv_obj_add_flag(lv_obj_get_child(lv_layer_top(), (int32_t)c), LV_OBJ_FLAG_HIDDEN);
            if (!strcmp(screens[s], "homepacks") || !strcmp(screens[s], "packsneeded")) {   /* (the offer gone before the next screens) */
                sim_packs_all(UI_PACK_ABSENT);
                ui_packs_changed(0);
            }
            printf("%s\n", path);
        }
        /* Albums as cover flow (Settings > Interface > Cover flow): at rest some
         * way into Albums, at the list's start, and half way from one album to
         * the next ("flow", "flowstart", "flowslide") */
        for (int m = 0; m < 6; m++) {
            /* ("flowartist", "flowartistalbums": set to Inside artists, an artist's albums are a cover flow and Albums a list) */
            static const char *const NAME[] = {"flow", "flowstart", "flowslide", "flowfast", "flowartist", "flowartistalbums"};
            if (g_sim_scanning) { g_sim_scanning = 0; ui_show_scan(); }   /* (the last screen's put away) */
            settings_set_int("display.album_flow", m >= 4 ? 2 : 1);
            ui_show(m == 4 ? "artist" : "albums");
            for (int k = 0; m == 3 && k < 12; k++) {       /* quick turns: a letter at a time, once it is quick */
                struct timespec gap = {0, 20 * 1000 * 1000L};
                ui_key(UI_KEY_DOWN);
                nanosleep(&gap, NULL);
                lv_timer_handler();
            }
            for (int k = 0; (m == 0 || m == 2) && k < 9; k++) {   /* (a turn at a time: quick ones leap) */
                struct timespec gap = {0, 100 * 1000 * 1000L};
                ui_key(UI_KEY_DOWN);
                nanosleep(&gap, NULL);
                lv_timer_handler();
            }
            for (int k = 0; k < 40; k++) {                 /* (its covers come a few a tick) */
                struct timespec ts = {0, (m == 2 && k >= 30 ? 9 : 4) * 1000 * 1000L};
                if (m == 2 && k == 30) ui_key(UI_KEY_DOWN);   /* the slide begins: caught about 90 ms in */
                nanosleep(&ts, NULL);
                lv_tick_inc((uint32_t)(ts.tv_nsec / 1000000));
                lv_timer_handler();
            }
            lv_obj_update_layout(lv_screen_active());
            lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
            char path[1024];
            snprintf(path, sizeof path, "%s/%s-%s.bmp", dir, slug[t], NAME[m]);
            if (img) { write_bmp(path, img); lv_draw_buf_destroy(img); printf("%s\n", path); }
            settings_set_int("display.album_flow", 0);
            ui_show("home");
        }
    }
    /* contributed themes (build/sim-data/themes, or --themes DIR): the home
     * screen, to check fonts and colours; with --theme-shots, the screens a
     * theme may lay out too, in the states that change them */
    static const char *const user_screens[] = {"home", "albums", "tracks", "playlists", "interface", "search",
                                               "nowplaying", "playing", "scrub", "radionp", "podnp"};
    /* FATHOM_SIM_SCREENS: other screens than those, by ui_show()'s names, with commas between */
    static char own_list[512];
    const char *own[32];
    size_t n_own = 0;
    if (g_theme_shots && getenv("FATHOM_SIM_SCREENS")) {
        snprintf(own_list, sizeof own_list, "%s", getenv("FATHOM_SIM_SCREENS"));
        for (char *save = NULL, *tok = strtok_r(own_list, ",", &save); tok && n_own < 32; tok = strtok_r(NULL, ",", &save)) own[n_own++] = tok;
    }
    for (int t = 4; t < g_n_themes; t++) {
        /* Fathom's own folders (Hifi system, Nocturne, Shell, Side B) only when no --themes folder is named: given one,
         * its themes alone are drawn (tools/release/make-assets.py draws one theme at a time) */
        if (themes[t].builtin && strcmp(g_sim_themes, SIM_THEMES_DEFAULT)) continue;
        if (themes[t].status == THEME_ERROR) {
            if (g_theme_shots) printf("%s can't be used: %s\n", themes[t].name, themes[t].note);
            continue;
        }
        ui_set_theme(t);
        for (size_t s = 0; s < (n_own ? n_own : g_theme_shots ? sizeof user_screens / sizeof user_screens[0] : 1); s++) {
            const char *what = n_own ? own[s] : user_screens[s];
            if (!strcmp(what, "radionp")) {
                radio_station_t st[4];
                int n = radio_load("assets/radio.txt", st, 4);
                if (g_player && n > 0) {
                    player_radio_play(g_player, st, n, 0);
                    player_radio_set_info(g_player, "Some Artist", "A song on the radio", NULL);
                }
                ui_show("nowplaying");
            } else if (!strcmp(what, "playing")) {            /* the song, playing (no pause over the cover) */
                ui_show("nowplaying");
                if (g_player) player_pause(g_player, 0);
                ui_tick_1s();
                /* a theme that shows a line of the lyrics ({lyric}): the song's read (a worker's, real time),
                 * and its timer moved by a clock (this path's stands still) */
                if (ui_test_lyric_line(0)) {
                    lv_tick_set_cb(fake_tick);
                    for (int i = 0; i < 100 && !ui_test_lyric_line(0)[0]; i++) {
                        usleep(10000);
                        advance(10);
                    }
                }
                /* FATHOM_SIM_PLAYING_MS: that long playing before the picture (a spinning cover turned) */
                if (getenv("FATHOM_SIM_PLAYING_MS")) {             /* (this path's pictures stand still: a clock for this) */
                    lv_tick_set_cb(fake_tick);
                    advance((uint32_t)atoi(getenv("FATHOM_SIM_PLAYING_MS")));
                }
            } else if (!strcmp(what, "toast")) {              /* a toast over Home: the theme's [popup] */
                ui_show("home");
                ui_toast("Added to queue", 3000);
            } else if (!strcmp(what, "volume")) {             /* the volume's pop-up over Albums: where the area puts it */
                ui_show("albums");
                ui_volume(60, 100, -2000, NULL, 1);
            } else {
                ui_show(what);
            }
            /* (a toast or a pop-up is on the top layer: put on the screen for the picture, and back) */
            int lift = !strcmp(what, "toast") || !strcmp(what, "volume");
            lv_obj_t *lifted[32];                            /* (those shown: the hidden ones are many by now) */
            uint32_t n_lifted = 0;
            for (uint32_t c = 0; lift && c < lv_obj_get_child_count(lv_layer_top()) && n_lifted < 32; c++)
                if (!lv_obj_has_flag(lv_obj_get_child(lv_layer_top(), (int32_t)c), LV_OBJ_FLAG_HIDDEN))
                    lifted[n_lifted++] = lv_obj_get_child(lv_layer_top(), (int32_t)c);
            for (uint32_t k = 0; k < n_lifted; k++) lv_obj_set_parent(lifted[k], lv_screen_active());
            lv_obj_update_layout(lv_screen_active());
            lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
            for (uint32_t k = 0; k < n_lifted; k++) {
                lv_obj_set_parent(lifted[k], lv_layer_top());
                lv_obj_add_flag(lifted[k], LV_OBJ_FLAG_HIDDEN);   /* (gone before the next screens) */
            }
            if (!img) return 1;
            char path[1024];
            snprintf(path, sizeof path, "%s/user-%d-%s.bmp", dir, t, what);
            if (write_bmp(path, img)) return 1;
            lv_draw_buf_destroy(img);
            if (!s) printf("%s (%s: %s)\n", path, themes[t].name, themes[t].note[0] ? themes[t].note : "ok");
            else printf("%s\n", path);
            if (!strcmp(what, "scrub")) ui_key(UI_KEY_BACK);          /* (the marker let go: the next theme's starts from the song's place) */
            if (strcmp(what, "home") && strcmp(what, "nowplaying")) cue_sample();   /* (off the radio or the episode; paused at its start again) */
        }
        ui_show("home");
    }
    return 0;
}

/* ---- headless motion test: fake clock, frames captured mid-animation ---- */

static uint32_t g_fake_ms;
static uint32_t fake_tick(void) { return g_fake_ms; }

static void advance(uint32_t ms)
{
    for (uint32_t t = 0; t < ms; t += 5) { g_fake_ms += 5; lv_timer_handler(); }
}

/* ---- headless check of what is left on the panel ----
 * The H2 draws straight into the screen's memory, and only what changed
 * (LVGL's direct mode); the pictures above are each drawn whole, so a part
 * that is not drawn again where it should be never shows in them. Here the
 * interface is driven as on the H2 and, after each step, what the screen's
 * memory holds is compared with a fresh drawing of everything: any pixel
 * that differs was left over (a seek marker's ends on a theme's Now Playing,
 * seen on the H2 and in no picture). */
static int g_stale_bad;
/* The panel: it has only the rectangles it was sent (the H2's flush tells the
 * kernel which part changed, and that part alone goes to the panel) */
static uint8_t g_panel[UI_W * UI_H * 2];
static int g_panel_rects;

static void panel_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)px;
    for (int y = a->y1; y <= a->y2 && y < UI_H; y++)
        if (y >= 0 && a->x1 >= 0 && a->x2 < UI_W)
            memcpy(g_panel + ((size_t)y * UI_W + a->x1) * 2, g_fb + ((size_t)y * UI_W + a->x1) * 2, (size_t)(a->x2 - a->x1 + 1) * 2);
    g_panel_rects++;
    lv_display_flush_ready(d);
}

static void stale(const char *dir, const char *label)
{
    lv_refr_now(NULL);
    lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    if (!img) return;
    long n = 0;
    int x0 = UI_W, y0 = UI_H, x1 = -1, y1 = -1;
    for (int y = 0; y < UI_H; y++) {
        const uint16_t *want = (const uint16_t *)(const void *)(img->data + (size_t)y * img->header.stride);
        const uint16_t *have = (const uint16_t *)(const void *)(g_panel + (size_t)y * UI_W * 2);
        for (int x = 0; x < UI_W; x++) {
            if (want[x] == have[x]) continue;
            n++;
            if (x < x0) x0 = x;
            if (x > x1) x1 = x;
            if (y < y0) y0 = y;
            if (y > y1) y1 = y;
        }
    }
    if (n) {
        g_stale_bad++;
        printf("FAIL stale: %s: %ld pixels left over, in %d,%d to %d,%d\n", label, n, x0, y0, x1, y1);
    }
    if (n || getenv("FATHOM_STALE_ALL")) {          /* (FATHOM_STALE_ALL: every step's picture, to see what was driven) */
        if (dir) {                                  /* what the screen holds, for a look */
            lv_draw_buf_t *got = lv_draw_buf_create(UI_W, UI_H, LV_COLOR_FORMAT_RGB888, 0);
            for (int y = 0; got && y < UI_H; y++)
                for (int x = 0; x < UI_W; x++) {
                    uint16_t v;
                    memcpy(&v, g_panel + ((size_t)y * UI_W + x) * 2, 2);
                    uint8_t *o = got->data + (size_t)y * got->header.stride + x * 3;
                    o[2] = (uint8_t)((v >> 11) << 3); o[1] = (uint8_t)(((v >> 5) & 63) << 2); o[0] = (uint8_t)((v & 31) << 3);
                }
            char path[1024];
            snprintf(path, sizeof path, "%s/stale-%s.bmp", dir, label);
            if (got) { write_bmp(path, got); lv_draw_buf_destroy(got); }
        }
    }
    lv_draw_buf_destroy(img);
}

static int stale_check(const char *dir, theme_t *themes, const ui_fonts_t *fonts, int theme)
{
    lv_tick_set_cb(fake_tick);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, panel_flush);
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_battery(86, 0);
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
    for (int t = 0; t < g_n_themes; t++) {
        if ((theme >= 0 && t != theme) || themes[t].status == THEME_ERROR) continue;
        char n[64];
        ui_set_theme(t);
        ui_show("home");
        advance(400);
        snprintf(n, sizeof n, "%d-home", t); stale(dir, n);
        /* the selection down Home and back, a list opened and scrolled past its foot and back */
        for (int i = 0; i < 6; i++) { ui_key(UI_KEY_DOWN); advance(200); snprintf(n, sizeof n, "%d-home-down%d", t, i); stale(dir, n); }
        for (int i = 0; i < 6; i++) { ui_key(UI_KEY_UP); advance(200); }
        ui_show("albums");
        advance(400);
        for (int i = 0; i < 20; i++) { ui_key(UI_KEY_DOWN); advance(200); snprintf(n, sizeof n, "%d-albums-down%d", t, i); stale(dir, n); }
        for (int i = 0; i < 8; i++) { ui_key(UI_KEY_UP); advance(200); snprintf(n, sizeof n, "%d-albums-up%d", t, i); stale(dir, n); }
        /* Now Playing: the wheel moves the seek marker along the bar, then back, then lets go */
        ui_show("nowplaying");
        advance(400);
        snprintf(n, sizeof n, "%d-np", t); stale(dir, n);
        for (int i = 0; i < 24; i++) { ui_key(UI_KEY_DOWN); advance(120); snprintf(n, sizeof n, "%d-seek%d", t, i); stale(dir, n); }
        for (int i = 0; i < 30; i++) { ui_key(UI_KEY_UP); advance(120); snprintf(n, sizeof n, "%d-seekback%d", t, i); stale(dir, n); }
        ui_key(UI_KEY_BACK);
        advance(400);
        snprintf(n, sizeof n, "%d-np-after", t); stale(dir, n);
        /* ...and from the middle of the song (the marker let go there with <Play>), so
         * that it crosses the part of the bar that is lit, and a theme's knob */
        {   /* (the player moves on its own thread, in real time: the clock here is made up) */
            struct timespec ts = {0, 300 * 1000 * 1000L};
            if (g_player) player_pause(g_player, 0);
            nanosleep(&ts, NULL);
            if (g_player) player_seek_by(g_player, 70 * 1000);
            nanosleep(&ts, NULL);
            if (g_player) player_pause(g_player, 1);
            nanosleep(&ts, NULL);
        }
        ui_tick_1s();
        advance(600);
        snprintf(n, sizeof n, "%d-mid", t); stale(dir, n);
        for (int i = 0; i < 16; i++) { ui_key(UI_KEY_UP); advance(120); snprintf(n, sizeof n, "%d-midback%d", t, i); stale(dir, n); }
        for (int i = 0; i < 30; i++) { ui_key(UI_KEY_DOWN); advance(120); snprintf(n, sizeof n, "%d-midon%d", t, i); stale(dir, n); }
        ui_key(UI_KEY_BACK);
        advance(400);
        snprintf(n, sizeof n, "%d-mid-after", t); stale(dir, n);
        ui_tick_1s();
        advance(1200);
        snprintf(n, sizeof n, "%d-np-later", t); stale(dir, n);
        ui_show("home");
        advance(300);
    }
    printf("stale-check: %s (%d rectangles sent to the panel)\n", g_stale_bad ? "FAILED" : "ok", g_panel_rects);
    return g_stale_bad != 0;
}

/* ---- headless translation check: every screen's words, through the menus ---- */

static FILE *g_lc_out;

static void lc_labels(lv_obj_t *o, const char *where)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return;
    if (lv_obj_check_type(o, &lv_label_class)) {
        const char *t = lv_label_get_text(o);
        if (t && *t) fprintf(g_lc_out, "%s\t%s\n", where, t);
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++) lc_labels(lv_obj_get_child(o, (int32_t)i), where);
}

static void lc_settle(void)
{
    advance(600);   /* (slides and fades over) */
    ui_tick();
    lv_timer_handler();
}

static void lc_dump(const char *where)
{
    lc_settle();
    lc_labels(lv_screen_active(), where);
    lc_labels(lv_layer_top(), where);
}

/* From Home, down the rows given (their indexes), each opened with OK; 0 if the
 * last one opened something (a deeper list or another screen) */
static int lc_go(const int *path, int n)
{
    ui_show("home");
    for (int k = 0; k < n; k++) {
        int sel, rows, d = ui_list_state(&sel, &rows, NULL);
        if (d < 1 || path[k] >= rows) return -1;
        for (int g = 0; sel != path[k] && g < 200; g++) {
            ui_key(sel < path[k] ? UI_KEY_DOWN : UI_KEY_UP);
            ui_list_state(&sel, NULL, NULL);
        }
        if (sel != path[k]) return -1;
        ui_key(UI_KEY_OK);
        lc_settle();
        if (k < n - 1 && ui_list_state(NULL, NULL, NULL) != d + 1) return -1;
    }
    return 0;
}

static void lc_walk(int *path, int n, const char *where)
{
    char here[512];
    if (lc_go(path, n)) { if (getenv("LC_DEBUG")) fprintf(stderr, "can't reach %s\n", where); return; }
    lc_dump(where);
    int rows, fixed, d = ui_list_state(NULL, &rows, &fixed);
    if (d != n + 1 || n >= 6) return;                         /* not a list (or deep enough) */
    if (getenv("LC_DEBUG")) fprintf(stderr, "%s: depth %d, %d rows\n", where, d, rows);
    int visit = rows > 30 ? 3 : rows;                         /* long lists: music, a few rows */
    for (int i = 0; i < visit; i++) {
        path[n] = i;
        /* Menu on the row: its actions or its help */
        if (lc_go(path, n) == 0) {
            int sel;
            for (int g = 0; ui_list_state(&sel, NULL, NULL) == d && sel != i && g < 200; g++) ui_key(sel < i ? UI_KEY_DOWN : UI_KEY_UP);
            ui_key(UI_KEY_MENU);
            snprintf(here, sizeof here, "%s > [%d] Menu", where, i);
            lc_dump(here);
        }
        snprintf(here, sizeof here, "%s > [%d]", where, i);
        if (!fixed) lc_walk(path, n + 1, here);
    }
}

static int lang_check(const char *file, theme_t *themes, const ui_fonts_t *fonts)
{
    lv_tick_set_cb(fake_tick);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, null_flush);
    if (lang_load(file)) { fprintf(stderr, "cannot load %s\n", file); return 1; }
    g_lang_check = 1;
    ui_set_new_install(getenv("SIM_NEW_INSTALL") != NULL);   /* (a fresh install's Home) */
    ui_set_music_missing(getenv("SIM_NO_MUSIC") != NULL);   /* (no Music folder) */
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_battery(86, 0);
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
    ui_set_theme(0);
    g_lc_out = stdout;
    int path[8];
    lc_walk(path, 0, "Home");
    /* Now Playing, its menu, quick settings */
    ui_show("nowplaying"); lc_dump("Now playing");
    ui_key(UI_KEY_MENU); lc_dump("Now playing > Menu");
    ui_show("nowplaying"); ui_key(UI_KEY_MENU_LONG); lc_dump("Quick settings");
    ui_show("home"); ui_toast("Over USB and Wi-Fi, with the password", 3000); lc_dump("Toast");
    return 0;
}

/* ---- a station chosen before Wi-Fi has joined (the ui_wifi_wait test) ----
 * Wi-Fi as the UI sees it, faked: off, starting, on with nothing joined, or
 * connected. Nothing here reaches a network: the stations are made up and
 * this build's player has nothing that could open them. */
static struct { int on, state, toggles, wakes; char busy[16]; } g_ww;
static int ww_state(char *busy, size_t cap, ui_wifi_status_t *st)
{
    snprintf(busy, cap, "%s", g_ww.busy);
    if (st) *st = (ui_wifi_status_t){.state = g_ww.state};
    return g_ww.on;
}
static int ww_networks(ui_wifi_net_t *out, int max) { (void)out; (void)max; return 0; }
static void ww_do(int what, const char *ssid, const char *password)
{
    (void)ssid; (void)password;
    if (what == UI_WIFI_TOGGLE) g_ww.toggles++;
}
static void ww_wake(void) { g_ww.wakes++; }
static int ww_ready(char *why, size_t cap)
{
    if (g_ww.state == UI_WIFI_CONNECTED) return 0;
    snprintf(why, cap, "%s", g_ww.on || g_ww.busy[0] ? "Not connected yet: Settings > Wi-Fi" : "Wi-Fi is off: Settings > Wi-Fi");
    return -1;
}
static int ww_stations(radio_station_t *out, int max)
{
    static const radio_station_t st[2] = {{.name = "One", .url = "http://127.0.0.1:9/one"},
                                          {.name = "Two", .url = "http://127.0.0.1:9/two"}};
    int n = max < 2 ? max : 2;
    memcpy(out, st, (size_t)n * sizeof *out);
    return n;
}
static void ww_set(int on, int state, const char *busy)
{
    g_ww.on = on;
    g_ww.state = state;
    snprintf(g_ww.busy, sizeof g_ww.busy, "%s", busy);
    ui_wifi_changed();
}
/* the station on the radio (1, 2), 0 off the radio */
static int ww_on_air(void)
{
    const radio_station_t *s = player_radio_station(g_player);
    return !s ? 0 : !strcmp(s->name, "One") ? 1 : 2;
}
static int g_ww_bad;
#define WW(cond) do { if (!(cond)) { fprintf(stderr, "wifi-wait: line %d: %s\n", __LINE__, #cond); g_ww_bad++; } } while (0)

/* A scratch folder to run in (the library and settings go in build/sim-data
 * under where the simulator is run), removed afterwards. */
static int ww_scratch(char *dir, size_t cap)
{
    const char *t = getenv("TMPDIR");
    snprintf(dir, cap, "%s/fathom-wifi-wait-XXXXXX", t && *t ? t : "/tmp");
    if (!mkdtemp(dir) || chdir(dir) || mkdir("build", 0755)) { perror("wifi-wait: scratch folder"); return -1; }
    return 0;
}
static int ww_rm(const char *path, const struct stat *st, int type, struct FTW *f)
{
    (void)st; (void)type; (void)f;
    return remove(path);
}

/* Radio's list with station `row` (1, 2) selected */
static void ww_radio_list(int row)
{
    ui_show("radio");
    int sel = 0;
    for (int g = 0; g < 8 && ui_list_state(&sel, NULL, NULL) && sel != row; g++) ui_key(sel < row ? UI_KEY_DOWN : UI_KEY_UP);
    advance(300);
}

/* ---- typing with the wheel (the ui_typing test): letters go in at the
 * cursor, <Prev> and <Next> move it, Back deletes the letter before it ---- */
static int g_ty_bad;
#define TY(cond) do { if (!(cond)) { fprintf(stderr, "type-test: line %d: %s\n", __LINE__, #cond); g_ty_bad++; } } while (0)
static int ty_is(const char *text, int cursor)
{
    int c = -1;
    const char *e = ui_test_entry(&c);
    if (strcmp(e, text) || c != cursor) fprintf(stderr, "type-test: \"%s\" at %d (wanted \"%s\" at %d)\n", e, c, text, cursor);
    return !strcmp(e, text) && c == cursor;
}

/* Three short songs for the scratch library (Easy, Echo, Ember), so a search
 * has results. */
static int ty_songs(void)
{
    static const char *const NAME[] = {"Easy", "Echo", "Ember"};
    if (mkdir("ty-music", 0755)) return -1;
    for (int i = 0; i < 3; i++) {
        char path[64];
        snprintf(path, sizeof path, "ty-music/%s.flac", NAME[i]);
        FLAC__StreamEncoder *e = FLAC__stream_encoder_new();
        FLAC__stream_encoder_set_channels(e, 2);
        FLAC__stream_encoder_set_bits_per_sample(e, 16);
        FLAC__stream_encoder_set_sample_rate(e, 44100);
        FLAC__StreamMetadata *vc = FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT);
        const char *kv[][2] = {{"TITLE", NAME[i]}, {"ARTIST", "Some Band"}, {"ALBUM", "An Album"}};
        for (int k = 0; k < 3; k++) {
            FLAC__StreamMetadata_VorbisComment_Entry en;
            FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&en, kv[k][0], kv[k][1]);
            FLAC__metadata_object_vorbiscomment_append_comment(vc, en, false);
        }
        FLAC__stream_encoder_set_metadata(e, &vc, 1);
        int ok = FLAC__stream_encoder_init_file(e, path, NULL, NULL) == FLAC__STREAM_ENCODER_INIT_STATUS_OK;
        if (ok) {
            static FLAC__int32 pcm[2 * 441];
            FLAC__stream_encoder_process_interleaved(e, pcm, 441);
            FLAC__stream_encoder_finish(e);
        }
        FLAC__stream_encoder_delete(e);
        FLAC__metadata_object_delete(vc);
        if (!ok) return -1;
    }
    return library_scan(g_lib, "ty-music", NULL, NULL) == 3 ? 0 : -1;
}

/* A name with a letter of two bytes (a playlist called "Caf\xc3\xa9" being
 * renamed): the cursor steps over the whole letter and <Back> deletes the
 * whole of it. (By bytes, <Prev> stopped inside the letter, and a letter
 * typed or deleted there left a name that isn't text.) */
static void ty_utf8(void)
{
    setenv("FATHOM_SIM_SEARCH", "caf\xc3\xa9s", 1);
    ui_show("search");
    advance(400);
    TY(ty_is("caf\xc3\xa9s", 6));
    ui_key(UI_KEY_PREV);
    TY(ty_is("caf\xc3\xa9s", 5));
    ui_key(UI_KEY_PREV);                          /* over the whole letter */
    TY(ty_is("caf\xc3\xa9s", 3));
    ui_key(UI_KEY_NEXT);
    TY(ty_is("caf\xc3\xa9s", 5));
    ui_key(UI_KEY_BACK);                          /* and the whole of it deleted */
    TY(ty_is("cafs", 3));
    ui_key(UI_KEY_NEXT);
    ui_key(UI_KEY_NEXT);                          /* (no further than the end) */
    TY(ty_is("cafs", 4));
    for (int i = 0; i < 4; i++) ui_key(UI_KEY_BACK);
    TY(ty_is("", 0));
    ui_key(UI_KEY_BACK);
    advance(400);
}

/* The highlight is drawn on the selected row, whatever happens to the list
 * under it: Settings > Bluetooth loses its rows while Bluetooth starts again
 * (Audio changed), and has them back. In 0.17.0 the highlight stayed on Audio
 * with the selection on the first row, and <Play> turned Bluetooth off. */
static int g_tb_on = 1, g_tb_toggled, g_tb_range;
static int tb_state(char *busy, size_t cap)
{
    snprintf(busy, cap, "%s", g_tb_on ? "" : "Starting");
    return g_tb_on;
}
static int tb_devices(ui_bt_dev_t *out, int max) { (void)out; (void)max; return 0; }
static void tb_do(int what, const char *addr)
{
    (void)addr;
    if (what == UI_BT_RANGE) g_tb_range++;         /* (it starts again a moment later, as on the H2: the test says when) */
    if (what == UI_BT_TOGGLE) g_tb_toggled++;
}
static void ty_pill(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.bt_state = tb_state;
    hooks.bt_devices = tb_devices;
    hooks.bt_do = tb_do;
    ui_set_hooks(&hooks);
    ui_show("bluetooth");
    advance(400);
    int sel = -1, n = 0;
    ui_list_state(&sel, &n, NULL);
    TY(sel == 0 && n == 4 && ui_test_pill_row() == 0);
    ui_key(UI_KEY_DOWN);
    ui_key(UI_KEY_DOWN);
    advance(400);
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 2 && ui_test_pill_row() == 2);
    ui_key(UI_KEY_OK);                            /* Audio: Bluetooth starts again, */
    ui_tick_1s();                                 /* a moment later (drawn once more with its rows still there), */
    ui_list_state(&sel, &n, NULL);
    TY(g_tb_range == 1 && n == 4 && sel == 2);
    g_tb_on = 0;                                  /* one row left */
    ui_bt_changed();
    advance(400);
    ui_list_state(&sel, &n, NULL);
    TY(n == 1 && sel == 0 && ui_test_pill_row() == 0);
    g_tb_on = 1;                                  /* back on (nothing says so: the page's next drawing sees it): */
    ui_tick_1s();                                 /* Audio selected again, and shown so */
    advance(400);
    ui_list_state(&sel, &n, NULL);
    TY(n == 4 && sel == 2 && ui_test_pill_row() == 2);
    ui_key(UI_KEY_OK);                            /* <Play> there changes Audio again, not Bluetooth */
    TY(g_tb_range == 2 && !g_tb_toggled);
    g_tb_on = 1;
    ui_bt_changed();
    advance(400);
    ui_set_hooks(&g_hooks);
}

/* Typing is finished with <Menu> or the wheel's end, never by <Play>: a
 * doubled letter typed quickly is two letters. (Twice <Play> quickly joined
 * the network, after taking out the letter the first press typed: the "ss"
 * of a password typed quickly lost an s, and the rest was sent.) */
static char g_tp_pass[80];
static int g_tp_joins, g_tp_unready;
static int tp_state(char *busy, size_t cap, ui_wifi_status_t *st)
{
    if (cap) busy[0] = '\0';
    if (st) *st = (ui_wifi_status_t){.state = UI_WIFI_ON};
    return 1;
}
static int tp_networks(ui_wifi_net_t *out, int max)
{
    if (max < 1) return 0;
    out[0] = (ui_wifi_net_t){.ssid = "Home", .dbm = -50, .secured = 1};
    return 1;
}
static void tp_do(int what, const char *ssid, const char *password)
{
    (void)ssid;
    if (what != UI_WIFI_CONNECT) return;
    g_tp_joins++;
    snprintf(g_tp_pass, sizeof g_tp_pass, "%s", password ? password : "");
}
static int tp_ready(char *why, size_t cap)
{
    if (!g_tp_unready) return 0;
    snprintf(why, cap, "Wi-Fi is off");
    return -1;
}
static void ty_password(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = tp_state;
    hooks.wifi_networks = tp_networks;
    hooks.wifi_do = tp_do;
    ui_set_hooks(&hooks);
    ui_show("wifi");
    ui_wifi_changed();
    advance(400);
    int depth = ui_list_state(NULL, NULL, NULL);
    for (int i = 0; i < 3; i++) ui_key(UI_KEY_DOWN);   /* the network (after On, its link, Search) */
    ui_key(UI_KEY_OK);
    advance(400);
    TY(ui_list_state(NULL, NULL, NULL) == depth + 1 && ui_test_typing() && ty_is("", 0));
    ui_key(UI_KEY_OK);                            /* a, */
    advance(100);
    ui_key(UI_KEY_OK);                            /* and a again quickly: both typed, nothing joined */
    TY(ty_is("aa", 2) && g_tp_joins == 0);
    ui_key(UI_KEY_MENU);                          /* <Menu>: the capitals (not Join) */
    ui_key(UI_KEY_OK);
    ui_key(UI_KEY_MENU);                          /* the digits */
    ui_key(UI_KEY_OK);
    advance(100);
    ui_key(UI_KEY_OK);
    TY(ty_is("aaA00", 5) && g_tp_joins == 0);
    ui_key(UI_KEY_MENU);
    ui_key(UI_KEY_MENU);                          /* (symbols, then a again) */
    ui_key(UI_KEY_UP);                            /* before a: Join */
    ui_key(UI_KEY_OK);                            /* too short: said, and nothing taken out */
    TY(ty_is("aaA00", 5) && g_tp_joins == 0 && ui_test_toast() && strstr(ui_test_toast(), "8 characters"));
    ui_key(UI_KEY_DOWN);                          /* a */
    for (int i = 0; i < 3; i++) {
        ui_key(UI_KEY_OK);
        advance(50);
    }
    TY(ty_is("aaA00aaa", 8));
    ui_key(UI_KEY_UP);
    ui_key(UI_KEY_OK);                            /* Join: exactly what was typed */
    advance(400);
    TY(g_tp_joins == 1 && !strcmp(g_tp_pass, "aaA00aaa") && ui_list_state(NULL, NULL, NULL) == depth);
    /* A router's key, 64 hexadecimal digits, can be typed and is sent whole;
     * 64 of anything else stops at 63 ("63 characters at most") */
    char key[65];
    memset(key, 'a', 64), key[64] = '\0';
    ui_key(UI_KEY_OK);                            /* the network again */
    advance(400);
    for (int i = 0; i < 65; i++) ui_key(UI_KEY_OK);   /* (the 65th: no room, nothing) */
    TY(ty_is(key, 64));
    ui_key(UI_KEY_UP);                            /* Join */
    ui_key(UI_KEY_OK);
    advance(400);
    TY(g_tp_joins == 2 && !strcmp(g_tp_pass, key) && ui_list_state(NULL, NULL, NULL) == depth);
    ui_key(UI_KEY_OK);
    advance(400);
    for (int i = 0; i < 6; i++) ui_key(UI_KEY_DOWN);   /* g */
    ui_key(UI_KEY_OK);
    for (int i = 0; i < 6; i++) ui_key(UI_KEY_UP);     /* a */
    for (int i = 0; i < 63; i++) ui_key(UI_KEY_OK);
    key[0] = 'g', key[63] = '\0';
    TY(ty_is(key, 63) && ui_test_toast() && strstr(ui_test_toast(), "63 characters"));
    ui_key(UI_KEY_UP);
    ui_key(UI_KEY_OK);
    advance(400);
    TY(g_tp_joins == 3 && !strcmp(g_tp_pass, key));
    memset(g_tp_pass, 0, sizeof g_tp_pass);
    ui_set_hooks(&g_hooks);
}

/* Find stations and Find podcasts search by themselves a second after the
 * last letter (Wi-Fi connected: never asked for between two letters), the
 * selection staying on the typing; <Menu> goes to what was found. */
static volatile int g_tf_asks;
static long tf_dir_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    if (!strstr(url, "/stations/")) return strstr(url, "/json/url/") ? 0 : -1;
    g_tf_asks++;
    return snprintf(buf, cap, "[{\"name\":\"Radio A\",\"url\":\"http://127.0.0.1:9/a\",\"codec\":\"MP3\"},"
                              "{\"name\":\"Radio B\",\"url\":\"http://127.0.0.1:9/b\",\"codec\":\"MP3\"}]");
}
static long tf_pod_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    if (!strstr(url, "itunes.apple.com")) return -1;
    g_tf_asks++;
    /* shows named after what was typed (what doesn't match it is left out of a search's answer) */
    const char *t = strstr(url, "term=");
    char term[64] = "";
    if (t) snprintf(term, sizeof term, "%.*s", (int)strcspn(t + 5, "&+%"), t + 5);
    return snprintf(buf, cap, "{\"resultCount\":2,\"results\":["
                              "{\"collectionName\":\"%s Show A\",\"artistName\":\"X\",\"feedUrl\":\"https://example.com/a.rss\"},"
                              "{\"collectionName\":\"Show B %s\",\"artistName\":\"Y\",\"feedUrl\":\"https://example.com/b.rss\"}]}",
                    term, term);
}
static void tf_wait(int rows)
{
    int n = 0;
    for (int i = 0; i < 300 && (ui_list_state(NULL, &n, NULL), n) != rows; i++) {
        ui_tick();
        usleep(10 * 1000);
    }
}
/* to_end: turns of the wheel back from its letter to the wheel's end (Search) */
static void ty_find_one(int to_end)
{
    int sel = -1, n = 0, depth = ui_list_state(NULL, NULL, NULL);
    g_tf_asks = 0;
    TY(ui_test_typing() && ty_is("", 0));
    ui_key(UI_KEY_MENU);                          /* nothing typed: said so, nothing asked */
    advance(100);
    TY(g_tf_asks == 0 && ui_test_toast() && strstr(ui_test_toast(), "Type a name"));
    ui_key(UI_KEY_DOWN);                          /* (the wheel from where it was: a letter) */
    ui_key(UI_KEY_OK);
    advance(100);
    ui_key(UI_KEY_OK);                            /* two letters, quickly: typed, no search yet */
    advance(600);
    ui_tick();
    ui_list_state(&sel, &n, NULL);
    TY(strlen(ui_test_entry(NULL)) == 2 && g_tf_asks == 0 && n == 1 && sel == 0);
    advance(500);                                 /* a second after the last letter: asked */
    tf_wait(3);
    ui_list_state(&sel, &n, NULL);
    TY(g_tf_asks == 1 && n == 3 && sel == 0 && ui_test_typing());   /* the typing stays where it is */
    ui_key(UI_KEY_MENU);                          /* <Menu>: to what was found, not asked again */
    advance(100);
    ui_list_state(&sel, &n, NULL);
    TY(g_tf_asks == 1 && sel == 1 && !ui_test_typing());
    ui_key(UI_KEY_BACK);                          /* up to the typing, */
    ui_key(UI_KEY_OK);                            /* typing again */
    ui_key(UI_KEY_BACK);
    ui_key(UI_KEY_BACK);                          /* nothing typed: what was found goes */
    advance(1200);
    ui_tick();
    ui_list_state(&sel, &n, NULL);
    TY(ty_is("", 0) && n == 1 && sel == 0 && g_tf_asks == 1);
    g_tp_unready = 1;                             /* Wi-Fi not connected: nothing asked by itself, */
    ui_key(UI_KEY_OK);
    advance(1200);
    ui_tick();
    TY(g_tf_asks == 1 && ui_list_state(NULL, NULL, NULL) == depth && ui_test_typing());
    g_tp_unready = 0;
    for (int i = 0; i < to_end; i++) ui_key(UI_KEY_UP);   /* the wheel's end: Search, asked for */
    ui_key(UI_KEY_OK);
    tf_wait(3);
    advance(100);
    ui_list_state(&sel, &n, NULL);
    TY(g_tf_asks == 2 && n == 3 && sel == 1 && !ui_test_typing());   /* its answer selected */
    ui_key(UI_KEY_BACK);
    ui_key(UI_KEY_BACK);                          /* out */
    advance(400);
}
static void ty_find(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.radio_ready = tp_ready;
    ui_set_hooks(&hooks);
    rdir_set_fetch(tf_dir_fetch);
    ui_show("rdirsearch");                        /* Radio > Find stations > Search by name ("fip", found) */
    advance(400);
    for (int i = 0; i < 3; i++) ui_key(UI_KEY_BACK);
    ui_tick();
    ty_find_one(1);                               /* (the wheel was on Search: now on a) */
    podsync_set_fetch(tf_pod_fetch);
    mkdir("pods", 0755);
    podsync_start("pods");
    ui_show("podcasts");                          /* Podcasts > Find podcasts */
    advance(400);
    ui_key(UI_KEY_OK);
    advance(400);
    ty_find_one(2);                               /* (the wheel starts on a: now on b) */
    podsync_stop();
    ui_set_hooks(&g_hooks);
}

static int type_check(theme_t *themes, const ui_fonts_t *fonts)
{
    lv_tick_set_cb(fake_tick);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, null_flush);
    if (!g_player) { fprintf(stderr, "type-test: no player\n"); return 1; }
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_theme(0);
    setenv("FATHOM_SIM_SEARCH", "abd", 1);        /* typed already; the wheel on E */
    ui_show("search");
    advance(400);
    int depth = ui_list_state(NULL, NULL, NULL);
    TY(ty_is("abd", 3));
    ui_key(UI_KEY_PREV);                          /* before the d */
    TY(ty_is("abd", 2));
    ui_key(UI_KEY_UP);
    ui_key(UI_KEY_UP);                            /* E, D, C */
    ui_key(UI_KEY_OK);
    TY(ty_is("abcd", 3));                         /* in at the cursor, which moves on */
    advance(600);
    ui_key(UI_KEY_BACK);                          /* the letter before the cursor */
    TY(ty_is("abd", 2));
    ui_key(UI_KEY_PREV);
    ui_key(UI_KEY_PREV);
    ui_key(UI_KEY_PREV);                          /* (no further than the start) */
    TY(ty_is("abd", 0));
    ui_key(UI_KEY_BACK);                          /* nothing before it: nothing goes, and Search stays */
    TY(ty_is("abd", 0) && ui_list_state(NULL, NULL, NULL) == depth);
    ui_key(UI_KEY_OK);
    TY(ty_is("cabd", 1));
    advance(100);
    ui_key(UI_KEY_OK);                            /* twice fast: the letter twice (a doubled letter), not Results */
    TY(ty_is("ccabd", 2) && ui_test_typing());
    ui_key(UI_KEY_BACK);
    ui_key(UI_KEY_BACK);
    TY(ty_is("abd", 0));
    advance(600);
    for (int i = 0; i < 5; i++) ui_key(UI_KEY_NEXT);   /* (no further than the end) */
    TY(ty_is("abd", 3));
    ui_key(UI_KEY_BACK);
    ui_key(UI_KEY_BACK);
    ui_key(UI_KEY_BACK);
    TY(ty_is("", 0) && ui_list_state(NULL, NULL, NULL) == depth);
    ui_key(UI_KEY_BACK);                          /* nothing typed: Back leaves */
    advance(400);
    TY(ui_list_state(NULL, NULL, NULL) < depth);

    /* With results: <Menu> goes to them and the typing is left (no
     * cursor, the wheel moves through the list, the typing row one of its
     * rows); <Play> on that row types again; <Back> goes up to it, then out. */
    TY(ty_songs() == 0);
    setenv("FATHOM_SIM_SEARCH", "", 1);
    ui_show("search");
    advance(400);
    int sel = -1, n = 0;
    TY(ui_test_typing());
    ui_key(UI_KEY_OK);                            /* the wheel's letter: e */
    TY(ty_is("e", 1));
    ui_list_state(&sel, &n, NULL);
    TY(sel == 0 && n > 2);                        /* (the test library has names with a word in e) */
    ui_key(UI_KEY_DOWN);                          /* typing: the wheel changes the letter, not the row */
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 0 && ui_test_typing());
    advance(600);
    ui_key(UI_KEY_MENU);                          /* <Menu>: the results, nothing typed */
    ui_list_state(&sel, NULL, NULL);
    TY(ty_is("e", 1) && sel == 1 && !ui_test_typing());
    advance(600);
    ui_key(UI_KEY_DOWN);
    ui_key(UI_KEY_UP);
    ui_key(UI_KEY_UP);                            /* up onto the typing row: a row */
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 0 && !ui_test_typing());
    ui_key(UI_KEY_UP);                            /* (and no further) */
    ui_key(UI_KEY_DOWN);                          /* down again: the first result, the letters as they were */
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 1 && ty_is("e", 1) && !ui_test_typing());
    ui_key(UI_KEY_UP);
    ui_key(UI_KEY_OK);                            /* <Play> on the typing row: typing again, nothing added */
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 0 && ui_test_typing() && ty_is("e", 1));
    advance(100);
    ui_key(UI_KEY_OK);                            /* (not the second of two: a letter) */
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 0 && ui_test_typing() && strlen(ui_test_entry(NULL)) == 2);
    advance(600);
    ui_key(UI_KEY_BACK);
    TY(ty_is("e", 1));
    for (int i = 0; i < 6; i++) ui_key(UI_KEY_UP);   /* f back to the wheel's end: Results */
    ui_key(UI_KEY_OK);                            /* to the results again */
    ui_key(UI_KEY_DOWN);
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 2 && !ui_test_typing());
    advance(600);
    ui_key(UI_KEY_BACK);                          /* <Back> in the results: up to the typing row, a row still */
    ui_list_state(&sel, NULL, NULL);
    TY(sel == 0 && !ui_test_typing() && ty_is("e", 1));
    ui_key(UI_KEY_OK);                            /* <Play> there: the letters */
    TY(ui_test_typing() && ty_is("e", 1));
    advance(600);
    ui_key(UI_KEY_MENU);                          /* the results once more */
    advance(600);
    depth = ui_list_state(&sel, NULL, NULL);
    TY(sel == 1);
    ui_key(UI_KEY_BACK);
    TY(ui_list_state(NULL, NULL, NULL) == depth); /* (the first <Back>: still Search) */
    ui_key(UI_KEY_BACK);                          /* the second: out, with a letter typed */
    advance(400);
    TY(ui_list_state(NULL, NULL, NULL) < depth);
    ty_utf8();
    ty_pill();
    ty_password();
    ty_find();
    if (!g_ty_bad) printf("type-test: all checks passed\n");
    return g_ty_bad != 0;
}

static int wifi_wait_check(theme_t *themes, const ui_fonts_t *fonts)
{
    lv_tick_set_cb(fake_tick);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, null_flush);
    if (!g_player) { fprintf(stderr, "wifi-wait: no player\n"); return 1; }
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = ww_networks;
    hooks.wifi_do = ww_do;
    hooks.wifi_wake = ww_wake;
    hooks.radio_ready = ww_ready;
    hooks.radio_stations = ww_stations;
    ui_set_hooks(&hooks);
    ui_set_battery(86, 0);
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
    ui_set_theme(0);
    int depth, sel = -1;

    /* Wi-Fi starting (as at boot): Play on a station is kept, not thrown away */
    ww_set(0, UI_WIFI_OFF, "Starting");
    ww_radio_list(1);
    depth = ui_list_state(&sel, NULL, NULL);
    WW(depth > 0 && sel == 1);
    ui_key(UI_KEY_OK);
    advance(100);
    WW(ww_on_air() == 0);                         /* not yet */
    WW(ui_list_state(NULL, NULL, NULL) == depth); /* and not asked "Turn on Wi-Fi?" */
    WW(g_ww.wakes == 1 && g_ww.toggles == 0);
    ww_set(1, UI_WIFI_ON, "");                    /* started, nothing joined yet */
    WW(ww_on_air() == 0);
    ww_set(1, UI_WIFI_CONNECTING, "");
    WW(ww_on_air() == 0);
    ww_set(1, UI_WIFI_CONNECTED, "");             /* joined: the station chosen starts */
    advance(100);
    WW(ww_on_air() == 1);

    /* on with nothing joined: the same, for the other station */
    ww_set(1, UI_WIFI_ON, "");
    ww_radio_list(2);
    ui_key(UI_KEY_OK);
    WW(ww_on_air() == 1 && g_ww.wakes == 2);
    ww_set(1, UI_WIFI_CONNECTED, "");
    advance(100);
    WW(ww_on_air() == 2);

    /* moved to another row meanwhile: nothing starts by itself */
    ww_set(1, UI_WIFI_ON, "");
    ww_radio_list(1);
    ui_key(UI_KEY_OK);
    ui_key(UI_KEY_UP);
    ww_set(1, UI_WIFI_CONNECTED, "");
    advance(100);
    WW(ww_on_air() == 2 && g_ww.wakes == 3);

    /* never joined: given up after 45 s, and a connection later starts nothing */
    ww_set(1, UI_WIFI_ON, "");
    ww_radio_list(1);
    ui_key(UI_KEY_OK);
    for (int s = 0; s < 46; s++) { g_fake_ms += 1000; ui_tick_1s(); }
    ww_set(1, UI_WIFI_CONNECTED, "");
    advance(100);
    WW(ww_on_air() == 2 && g_ww.wakes == 4);

    /* Wi-Fi off: asked as before (nothing woken), and Turn on still leads to the station */
    ww_set(0, UI_WIFI_OFF, "");
    ww_radio_list(1);
    depth = ui_list_state(NULL, NULL, NULL);
    ui_key(UI_KEY_OK);
    advance(400);
    WW(ui_list_state(NULL, NULL, NULL) == depth + 1);   /* "Turn on Wi-Fi?" */
    WW(g_ww.wakes == 4 && g_ww.toggles == 0);
    ui_key(UI_KEY_OK);                            /* Turn on */
    advance(400);
    WW(g_ww.toggles == 1 && ww_on_air() == 2);
    ww_set(0, UI_WIFI_OFF, "Starting");
    ww_set(1, UI_WIFI_CONNECTED, "");
    advance(100);
    WW(ww_on_air() == 1);

    /* connected: Play plays at once */
    ww_radio_list(2);
    ui_key(UI_KEY_OK);
    WW(ww_on_air() == 2 && g_ww.wakes == 4);

    player_pause(g_player, 1);
    printf("wifi-wait: %s\n", g_ww_bad ? "FAILED" : "ok");
    return g_ww_bad ? 1 : 0;
}

/* ---- the UI's checks (the ui_checks test): one for each defect found by
 * reading ui.c (the audit of 2026-11-26), on a scratch
 * library of four albums of three songs, half a minute of silence each,
 * through the clock output: nothing ends by itself while a check runs. ---- */
static int g_uc_bad;
#define UC(cond) do { if (!(cond)) { fprintf(stderr, "ui-checks: line %d: %s\n", __LINE__, #cond); g_uc_bad++; } } while (0)

#define UC_LONG "Beta Is The Second Letter Of The Greek Alphabet And Too Long For A Row"
static int uc_song(const char *file, const char *title, const char *artist, const char *album, int no)
{
    char path[96], num[8];
    snprintf(path, sizeof path, "uc-music/%s.flac", file);
    snprintf(num, sizeof num, "%d", no);
    FLAC__StreamEncoder *e = FLAC__stream_encoder_new();
    FLAC__stream_encoder_set_channels(e, 2);
    FLAC__stream_encoder_set_bits_per_sample(e, 16);
    FLAC__stream_encoder_set_sample_rate(e, 44100);
    FLAC__StreamMetadata *vc = FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT);
    const char *kv[][2] = {{"TITLE", title}, {"ARTIST", artist}, {"ALBUM", album}, {"TRACKNUMBER", num}};
    for (int k = 0; k < 4; k++) {
        FLAC__StreamMetadata_VorbisComment_Entry en;
        FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&en, kv[k][0], kv[k][1]);
        FLAC__metadata_object_vorbiscomment_append_comment(vc, en, false);
    }
    FLAC__stream_encoder_set_metadata(e, &vc, 1);
    int ok = FLAC__stream_encoder_init_file(e, path, NULL, NULL) == FLAC__STREAM_ENCODER_INIT_STATUS_OK;
    if (ok) {
        static FLAC__int32 pcm[2 * 4410];          /* a quiet 440 Hz (-20 dB): something for a meter to measure */
        for (int i = 0; i < 4410; i++) pcm[2 * i] = pcm[2 * i + 1] = (FLAC__int32)(3277 * sin(2 * M_PI * 440 * i / 44100.0));
        for (int i = 0; i < 300; i++) FLAC__stream_encoder_process_interleaved(e, pcm, 4410);
        FLAC__stream_encoder_finish(e);
    }
    FLAC__stream_encoder_delete(e);
    FLAC__metadata_object_delete(vc);
    return ok ? 0 : -1;
}

static int uc_songs(void)
{
    static const char *const ALBUM[] = {"Alpha", UC_LONG, "Gamma", "Delta"};
    static const char *const ARTIST[] = {"Ann", "Bob And A Band Whose Name Is Much Too Long For One Row Of A List", "Cat", "Dan"};
    static const char *const SONG[] = {"Amber", "Aster", "Azure", "Birch", "Bloom", "Brook",
                                       "Cedar", "Clove", "Coral", "Dune", "Dusk", "Dawn"};
    if (mkdir("uc-music", 0755)) return -1;
    for (int i = 0; i < 12; i++)
        if (uc_song(SONG[i], SONG[i], ARTIST[i / 3], ALBUM[i / 3], i % 3 + 1)) return -1;
    return library_scan(g_lib, "uc-music", NULL, NULL) == 12 ? 0 : -1;
}

/* The open list's row `row` selected, with the wheel */
static void uc_row(int row)
{
    int sel = 0;
    for (int g = 0; g < 40 && ui_list_state(&sel, NULL, NULL) && sel != row; g++) {
        ui_key(sel < row ? UI_KEY_DOWN : UI_KEY_UP);
        advance(100);                             /* (slowly: the wheel turned fast goes by more than a row) */
    }
    advance(300);
}

/* An album without a cover: a plain square of the theme's surface colour in
 * Albums. (It was filled with the low 16 bits of the colour's 24, read as a
 * pixel: a blue square on a dark theme, a salmon one on a light one. The
 * songs here have no covers.) */
static void uc_plain_square(void)
{
    for (int t = 0; t < g_n_themes; t++) {
        if (g_themes[t].status == THEME_ERROR) continue;   /* (one that can't be used isn't set: the last one's squares stay) */
        ui_set_theme(t);
        ui_show("albums");
        advance(600);
        int pitch = 0, cover = 0;
        ui_test_rows(&pitch, &cover);
        if (!cover) continue;                     /* (a theme's lists without covers: [list] cover = no, Nocturne's) */
        uint32_t c = g_themes[t].surface, low = theme_rgb565(c) & 0xffff;
        uint16_t right = (uint16_t)(((c >> 19) & 31) << 11 | ((c >> 10) & 63) << 5 | ((c >> 3) & 31));
        lv_obj_update_layout(lv_screen_active());
        lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
        UC(img != NULL);
        if (!img) continue;
        long n_right = 0, n_low = 0;
        for (int y = 0; y < UI_H; y++) {
            const uint16_t *row = (const uint16_t *)(const void *)(img->data + (size_t)y * img->header.stride);
            for (int x = 0; x < UI_W; x++) {
                n_right += row[x] == right;
                n_low += low != right && row[x] == low;
            }
        }
        lv_draw_buf_destroy(img);
        UC(n_right >= LIB_ART_SMALL * LIB_ART_SMALL * 3 / 4);
        UC(n_low == 0);
        if (n_low || n_right < LIB_ART_SMALL * LIB_ART_SMALL * 3 / 4)
            printf("theme %d (%s): %ld pixels of the surface's colour, %ld of its low 16 bits\n", t, g_themes[t].name, n_right, n_low);
    }
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* U1: a media key with the screen off starts no scrolling text (a long name
 * selected scrolled on unseen, 60 times a second, until the screen came on) */
static void uc_asleep_marquee(void)
{
    ui_show("albums");
    uc_row(1);                                    /* the long name */
    advance(1500);
    UC(lv_anim_count_running() > 0);              /* lit: it scrolls after a second */
    ui_set_awake(0);
    advance(100);
    UC(lv_anim_count_running() == 0);
    ui_key(UI_KEY_NEXT);
    advance(1500);
    UC(lv_anim_count_running() == 0);
    ui_set_awake(1);
    advance(1500);
    UC(lv_anim_count_running() > 0);              /* and again once it's lit */
    ui_show("home");
    advance(400);
}

/* The whole library cued, paused on song `start` (by name: Amber, Aster ... Dusk) */
static void uc_cue(int start)
{
    lib_list_t songs;
    if (library_list(g_lib, LIB_SONGS, 0, &songs) <= 0) { UC(!"songs"); return; }
    player_cue(g_player, songs.ids, songs.n, start);
    library_list_free(&songs);
    ui_tick();
}
static int uc_index(void)
{
    player_now_t now;
    player_now(g_player, &now);
    return now.index;
}

/* U3: a long text scrolls twice, then rests cut with "..." (it scrolled for as
 * long as the screen was lit: 40 redraws a second); a key, or a new song's
 * long name, starts it again */
static void uc_marquee_passes(void)
{
    ui_show("albums");
    uc_row(0);                                    /* (a key: Albums opened by name presses none) */
    uc_row(1);                                    /* the long name */
    advance(1500);
    UC(ui_test_row_scrolls());
    advance(90000);                               /* (two passes: well under a minute) */
    UC(!ui_test_row_scrolls());
    UC(lv_anim_count_running() == 0);
    uc_row(0);
    uc_row(1);
    advance(1500);
    UC(ui_test_row_scrolls());                    /* a key: again */

    uc_cue(3);                                    /* Birch: the long artist and album */
    ui_show("nowplaying");
    ui_set_awake(0);                              /* (opened by name: no key armed it; waking does) */
    ui_set_awake(1);
    advance(1500);
    UC(lv_anim_count_running() > 0);
    advance(90000);
    UC(lv_anim_count_running() == 0);
    uc_cue(0);                                    /* Amber, short names, then Birch again: no key */
    advance(300);
    ui_tick();                                    /* (the player's news, and the second's redraw: no ticks in these checks) */
    ui_tick_1s();
    advance(900);
    uc_cue(3);
    advance(300);
    ui_tick();
    ui_tick_1s();
    advance(900);
    UC(lv_anim_count_running() > 0);              /* the new names scroll */
    ui_show("home");
    advance(400);
}

/* Now Playing put away by the computer's cable (no key): its long lines stop
 * scrolling unseen (they went on, hidden, 50 wakeups a second till their passes
 * ended) */
static void uc_np_marquee_hidden(void)
{
    uc_cue(3);                                    /* Birch: the long artist and album */
    ui_show("nowplaying");
    ui_set_awake(0);                              /* (opened by name: no key armed it; waking does) */
    ui_set_awake(1);
    advance(1500);
    UC(lv_anim_count_running() > 0);
    ui_usb_prompt();
    advance(1000);                                /* (the slide over) */
    UC(lv_anim_count_running() == 0);
    ui_usb_prompt_close();
    ui_show("home");
    advance(400);
}

/* U2: <Prev> and <Next> on a typing screen move the cursor only from the H2's
 * own keys with the screen lit: with it off, and from the headphones' buttons,
 * they are the song's (both were swallowed by the typing) */
static void uc_typing_media(void)
{
    uc_cue(0);
    setenv("FATHOM_SIM_SEARCH", "abd", 1);
    ui_show("search");
    advance(400);
    ui_key(UI_KEY_PREV);                          /* lit: the cursor, not the song */
    UC(ty_is("abd", 2) && uc_index() == 0);
    ui_set_awake(0);
    ui_key(UI_KEY_NEXT);                          /* off: the song */
    UC(ty_is("abd", 2) && uc_index() == 1);
    ui_set_awake(1);
    ui_media_key(UI_KEY_NEXT);                    /* the headphones': the song */
    UC(ty_is("abd", 2) && uc_index() == 2);
    ui_key(UI_KEY_NEXT);
    UC(ty_is("abd", 3) && uc_index() == 2);
    player_pause(g_player, 1);
    setenv("FATHOM_SIM_SEARCH", "", 1);
    ui_show("home");
    advance(400);
}

/* Favourites, as a person goes: an album added from its Menu is in Favourites > Albums alone
 * (not its songs in Favourites > Songs), opened from there is its songs, removed from there
 * leaves the list and the menu's row; Now Playing's Favourites marks the album playing; none
 * at all says how to add some */
static void uc_favourites(void)
{
    lib_list_t a = {0}, all = {0};
    if (!g_lib || library_list(g_lib, LIB_ALBUMS, 0, &a) < 3) { library_list_free(&a); return; }
    library_list(g_lib, LIB_ALBUMS, 0, &all);
    for (int i = 0; i < all.n; i++) library_set_fav(g_lib, LIB_FAV_ALBUM, all.ids[i], 0);   /* (from nothing) */
    library_list_free(&all);
    int64_t album = a.ids[2];
    library_list_free(&a);
    int n = 0, sel = 0, fav_songs = library_count(g_lib, LIB_FAVOURITES, 0);
    ui_show("albums");
    advance(400);
    ui_key(UI_KEY_DOWN);                         /* ("albums" opens on the second: the third) */
    advance(400);
    ui_key(UI_KEY_MENU);
    advance(400);
    uc_row(ui_test_ctx_row("Add to favourites"));
    ui_key(UI_KEY_OK);
    advance(400);
    UC(library_fav(g_lib, LIB_FAV_ALBUM, album) && library_count(g_lib, LIB_FAV_ALBUMS, 0) == 1);
    UC(library_count(g_lib, LIB_FAVOURITES, 0) == fav_songs);   /* (its songs aren't favourite songs) */
    ui_key(UI_KEY_MENU);                         /* the same menu now offers to remove it */
    advance(400);
    UC(ui_test_ctx_row("Remove from favourites") >= 0 && ui_test_ctx_row("Add to favourites") < 0);
    ui_key(UI_KEY_BACK);
    advance(400);
    ui_show("home");
    advance(400);
    uc_row(ui_test_row("Favourites"));
    ui_key(UI_KEY_OK);
    advance(400);
    int albums_row = ui_test_row("Albums");
    UC(albums_row >= 0);
    uc_row(albums_row);
    ui_key(UI_KEY_OK);
    advance(400);
    ui_list_state(&sel, &n, NULL);
    UC(n == 1);
    ui_key(UI_KEY_OK);                           /* opened: its songs */
    advance(400);
    lib_list_t t = {0};
    ui_list_state(&sel, &n, NULL);
    UC(n == library_list(g_lib, LIB_ALBUM_TRACKS, album, &t) && n > 0);
    library_list_free(&t);
    ui_key(UI_KEY_BACK);
    advance(400);
    ui_key(UI_KEY_MENU);                         /* removed from there: gone from the list */
    advance(400);
    uc_row(ui_test_ctx_row("Remove from favourites"));
    ui_key(UI_KEY_OK);
    advance(400);
    ui_list_state(&sel, &n, NULL);
    UC(n == 0 && !library_fav(g_lib, LIB_FAV_ALBUM, album));
    ui_key(UI_KEY_BACK);                         /* and the menu has no Albums row */
    advance(400);
    UC(ui_test_row("Albums") < 0);
    /* Now Playing: Menu > Favourites > This album */
    ui_show("nowplaying");
    advance(400);
    ui_key(UI_KEY_MENU);
    advance(400);
    uc_row(ui_test_ctx_row("Favourites"));
    ui_key(UI_KEY_OK);
    advance(400);
    int this_album = ui_test_row("This album");
    UC(this_album >= 0 && ui_test_row("This song") >= 0);
    uc_row(this_album);
    ui_key(UI_KEY_OK);
    advance(400);
    player_now_t now;
    player_now(g_player, &now);
    UC(now.active && library_fav(g_lib, LIB_FAV_ALBUM, now.track.album_id));
    UC(library_favourite(g_lib, now.track.id) <= 0);   /* (the song itself: not marked) */
    /* Menu on a kind of favourite (Home > Favourites): all its songs, "Play all" and the rest */
    int64_t fav_album = now.track.album_id, was = now.track.id;   /* (the song the checks after this one expect) */
    ui_show("home");
    advance(400);
    uc_row(ui_test_row("Favourites"));
    ui_key(UI_KEY_OK);
    advance(400);
    uc_row(ui_test_row("Albums"));
    ui_key(UI_KEY_MENU);
    advance(400);
    UC(ui_test_ctx_row("Play all") >= 0 && ui_test_ctx_row("Shuffle all") >= 0 && ui_test_ctx_row("Add all to queue") >= 0 &&
       ui_test_ctx_row("Play all next") >= 0 && ui_test_ctx_row("Add all to playlist") >= 0 && ui_test_ctx_row("Play") < 0);
    /* (Add all to queue: Play all would start the song, and the checks after this one need the player as it is) */
    int before = player_queue_len(g_player);
    uc_row(ui_test_ctx_row("Add all to queue"));
    ui_key(UI_KEY_OK);
    advance(400);
    lib_list_t fa = {0};
    library_list(g_lib, LIB_ALBUM_TRACKS, fav_album, &fa);
    UC(fa.n > 0 && player_queue_len(g_player) == before + fa.n && player_queue_at(g_player, before) == fa.ids[0]);
    library_list_free(&fa);
    player_cue(g_player, &was, 1, 0);            /* (the queue as the checks after this one expect it) */
    /* elsewhere the menus keep their own words */
    ui_show("albums");
    advance(400);
    ui_key(UI_KEY_MENU);
    advance(400);
    UC(ui_test_ctx_row("Play") >= 0 && ui_test_ctx_row("Play all") < 0);
    ui_key(UI_KEY_BACK);
    advance(400);
    library_set_fav(g_lib, LIB_FAV_ALBUM, fav_album, 0);
    ui_show("home");
    advance(400);
}

/* Menu on an artist: Play, Shuffle, Play next, Add to queue, Add to playlist, Add to
 * favourites (it had Shuffle alone); on what Search found and on a song in a folder, the
 * song's or album's menu (it said "No actions here") */
static void uc_more_menus(void)
{
    int n = 0;
    const char *t;
    ui_show("artists");
    advance(400);
    ui_key(UI_KEY_MENU);
    advance(400);
    ui_list_state(NULL, &n, NULL);
    t = ui_test_toast();
    UC(n == 6 && !(t && strstr(t, "No actions")));
    ui_key(UI_KEY_BACK);
    advance(400);

    setenv("FATHOM_SIM_SEARCH", "d", 1);
    ui_show("search");
    advance(800);
    uc_row(1);
    ui_key(UI_KEY_MENU);
    advance(400);
    ui_list_state(NULL, &n, NULL);
    t = ui_test_toast();
    UC(n >= 3 && !(t && strstr(t, "No actions")));
    if (n < 3 || (t && strstr(t, "No actions"))) printf("search menu: %d rows, toast %s\n", n, t ? t : "-");
    ui_key(UI_KEY_BACK);
    advance(400);
    setenv("FATHOM_SIM_SEARCH", "", 1);

    ui_show("folder");
    advance(400);
    int rows = 0, sel = 0;
    ui_list_state(&sel, &rows, NULL);
    for (int r = 0; r < rows; r++) {             /* the first song in it (folders come first) */
        uc_row(r);
        ui_key(UI_KEY_MENU);
        advance(400);
        t = ui_test_toast();
        if (!(t && strstr(t, "No actions"))) break;
        advance(1200);
    }
    ui_list_state(NULL, &n, NULL);
    t = ui_test_toast();
    UC(n >= 3 && !(t && strstr(t, "No actions")));
    ui_key(UI_KEY_BACK);
    ui_show("home");
    advance(400);
}

/* U4: a list that gets shorter by itself takes its selection with it. The
 * queue's last row when the song ends (the selection stayed past the end:
 * <Play> and <Menu> did nothing); Search under quick settings when a rescan
 * drops a song it had found (its results were only read again with Search on
 * top: the song's row stayed, empty). */
static void uc_shrink(void)
{
    int sel = -1, n = 0, n0 = 0;
    uc_cue(9);                                    /* Dawn: Dune and Dusk queued after it */
    ui_show("nowplaying");
    ui_show("queue");
    advance(400);
    ui_list_state(NULL, &n, NULL);
    UC(n == 2);
    uc_row(1);
    player_next(g_player);                        /* (as when the song ends) */
    ui_tick();
    ui_tick_1s();
    advance(400);
    ui_list_state(&sel, &n, NULL);
    UC(n == 1 && sel == 0 && ui_test_pill_row() == 0);
    player_pause(g_player, 1);

    setenv("FATHOM_SIM_SEARCH", "dusk", 1);
    setenv("FATHOM_SIM_SEARCH_ROW", "1", 1);
    ui_show("search");
    advance(400);
    int depth = ui_list_state(NULL, &n0, NULL);
    UC(n0 >= 2);                                  /* the typing row, and Dusk */
    ui_key(UI_KEY_MENU_LONG);                     /* quick settings over Search */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == depth + 1);
    UC(remove("uc-music/Dusk.flac") == 0);
    library_scan(g_lib, "uc-music", NULL, NULL);
    ui_library_changed();
    ui_key(UI_KEY_MENU);                          /* and away */
    advance(400);
    UC(ui_list_state(&sel, &n, NULL) == depth && n == n0 - 1 && sel < n);
    UC(uc_song("Dusk", "Dusk", "Dan", "Delta", 2) == 0);
    library_scan(g_lib, "uc-music", NULL, NULL);
    ui_library_changed();
    setenv("FATHOM_SIM_SEARCH", "", 1);
    unsetenv("FATHOM_SIM_SEARCH_ROW");
    ui_show("home");
    advance(400);
}

/* A song's id, by its title (-1: none) */
static int64_t uc_id(const char *title)
{
    lib_list_t songs;
    int64_t id = -1;
    if (library_list(g_lib, LIB_SONGS, 0, &songs) <= 0) return -1;
    for (int i = 0; i < songs.n; i++) {
        lib_track_t t;
        if (library_track(g_lib, songs.ids[i], &t) == 0 && !strcmp(t.title, title)) id = songs.ids[i];
    }
    library_list_free(&songs);
    return id;
}
static int uc_queued(int64_t id)
{
    for (int i = 0; i < player_queue_len(g_player); i++)
        if (player_queue_at(g_player, i) == id) return i;
    return -1;
}

/* U5: the queue's menu and Move are for a song, not a row: the song changing
 * meanwhile moves the rows up, and "Remove from queue" removed the next song,
 * the wheel moved another. */
static void uc_queue_menu(void)
{
    int64_t dawn = uc_id("Dawn"), dune = uc_id("Dune");
    int sel = -1;
    uc_cue(6);                                    /* Cedar: Clove, Coral, Dawn, Dune, Dusk after it */
    ui_show("nowplaying");
    ui_show("queue");
    advance(400);
    uc_row(2);
    UC(dawn > 0 && player_queue_at(g_player, 2) == dawn);
    ui_key(UI_KEY_MENU);                          /* Play now, Move, Remove from queue, Clear queue */
    advance(400);
    player_next(g_player);                        /* the song ends: Dawn is the second row now */
    ui_tick();
    uc_row(2);
    ui_key(UI_KEY_OK);                            /* Remove from queue */
    advance(400);
    UC(player_queue_len(g_player) == 3 && uc_queued(dawn) < 0 && uc_queued(dune) == 1);
    player_pause(g_player, 1);

    uc_cue(6);
    ui_show("nowplaying");
    ui_show("queue");
    advance(400);
    uc_row(2);
    ui_key(UI_KEY_MENU);
    advance(400);
    uc_row(1);
    ui_key(UI_KEY_OK);                            /* Move: the wheel moves Dawn */
    advance(400);
    player_next(g_player);
    ui_tick();
    ui_tick_1s();
    advance(400);
    ui_list_state(&sel, NULL, NULL);
    UC(sel == 1 && ui_test_pill_row() == 1);      /* the highlight went up with it */
    ui_key(UI_KEY_UP);
    advance(400);
    ui_list_state(&sel, NULL, NULL);
    UC(uc_queued(dawn) == 0 && uc_queued(dune) == 2 && sel == 0);
    ui_key(UI_KEY_OK);
    /* a long Back while moving: Now playing, the song where it was dropped */
    ui_key(UI_KEY_MENU);
    advance(400);
    uc_row(1);
    ui_key(UI_KEY_OK);                            /* Move */
    advance(400);
    ui_key(UI_KEY_DOWN);
    advance(200);
    ui_key(UI_KEY_BACK_LONG);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 0 && uc_queued(dawn) == 1);
    ui_key(UI_KEY_BACK_LONG);                     /* (the queue again: the wheel moves the selection, not Dawn) */
    advance(400);
    ui_key(UI_KEY_DOWN);
    advance(200);
    UC(uc_queued(dawn) == 1);
    /* Clear queue: a second press */
    ui_key(UI_KEY_MENU);
    advance(400);
    uc_row(ui_test_ctx_row("Clear queue"));
    ui_key(UI_KEY_OK);
    advance(400);
    const char *t = ui_test_toast();
    UC(player_queue_len(g_player) > 0 && t && strstr(t, "Press again"));
    ui_key(UI_KEY_OK);
    advance(400);
    UC(player_queue_len(g_player) == 0);
    player_pause(g_player, 1);
    ui_show("home");
    advance(400);
}

/* <Menu> on what is shown, then <Play> on its action `label`; 0 if it was there */
static int uc_menu(const char *label)
{
    ui_key(UI_KEY_MENU);
    advance(400);
    int row = ui_test_ctx_row(label);
    if (row < 0) return -1;
    uc_row(row);
    ui_key(UI_KEY_OK);
    advance(400);
    return 0;
}

/* U6: what is opened from Now Playing doesn't pile up under it. Show queue
 * and back to Now Playing with a long <Back>, ten times, left a Queue each
 * time: with the eight levels in use <Menu> did nothing, and from Now Playing
 * it showed the list under it and marked that level as opened from there. */
static void uc_piles(void)
{
    int n = 0;
    uc_cue(0);
    ui_show("nowplaying");
    advance(400);
    for (int i = 0; i < 10; i++) {
        UC(uc_menu("Show queue") == 0);
        UC(ui_list_state(NULL, &n, NULL) == 2 && n == 11);       /* Home and the Queue */
        ui_key(UI_KEY_BACK_LONG);
        advance(400);
        UC(ui_list_state(NULL, NULL, NULL) == 0);
    }
    for (int i = 0; i < 4; i++) {                 /* Go to artist: its page, once */
        UC(uc_menu("Go to artist") == 0);
        UC(ui_list_state(NULL, NULL, NULL) == 2);
        ui_key(UI_KEY_BACK_LONG);
        advance(400);
    }
    /* quick settings, Bluetooth from them, and back to Now Playing: the same */
    for (int i = 0; i < 4; i++) {
        ui_key(UI_KEY_MENU_LONG);
        advance(400);
        UC(ui_list_state(NULL, NULL, NULL) == 2);
        ui_key(UI_KEY_BACK_LONG);
        advance(400);
    }

    /* Two "Add to playlist" opened from Now Playing, for two songs: the first
     * one's list of playlists is gone when the second opens (left under it,
     * it added the second's song) */
    UC(uc_menu("Add to playlist") == 0);
    ui_key(UI_KEY_BACK_LONG);
    advance(400);
    player_next(g_player);
    ui_tick();
    UC(uc_menu("Add to playlist") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == 2);
    ui_key(UI_KEY_BACK);                          /* (nothing chosen) */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 0);
    ui_key(UI_KEY_BACK_LONG);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 1);     /* Home, not the first one's list */
    player_pause(g_player, 1);

    /* ...and one opened from a list, left under pages opened since, is no
     * longer for its song once another has been opened: <Play> in it adds
     * nothing (it made a playlist of the other's song) */
    ui_show("songs");
    advance(400);
    UC(uc_menu("Add to playlist") == 0);
    ui_key(UI_KEY_BACK_LONG);
    advance(400);
    UC(uc_menu("Go to artist") == 0);
    ui_key(UI_KEY_OK);
    advance(400);
    UC(uc_menu("Add to playlist") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == 6);     /* Home, Songs, the first list, the artist, the album, the second */
    for (int i = 0; i < 3; i++) { ui_key(UI_KEY_BACK); advance(400); }
    UC(ui_list_state(NULL, NULL, NULL) == 3);     /* the first one again */
    ui_key(UI_KEY_OK);                            /* New playlist */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 2 && library_playlist_count_writable(g_lib) == 0);

    /* A new playlist made from a list opened from Playlists (a smart one, its song's Add to
     * playlist > New playlist): back in Playlists it's there (Playlists under the menu kept
     * the rows it had read, on the H2 2026-12-06) */
    ui_show("smartopen");
    advance(400);
    int pls_n = 0;
    if (ui_list_state(NULL, NULL, NULL) == 3) {
        ui_key(UI_KEY_BACK);
        advance(400);
        ui_list_state(NULL, &pls_n, NULL);
        ui_key(UI_KEY_OK);                        /* (the smart list again) */
        advance(400);
        UC(uc_menu("Add to playlist") == 0);
        ui_key(UI_KEY_OK);                        /* New playlist */
        advance(400);
        UC(library_playlist_count_writable(g_lib) == 1);
        ui_key(UI_KEY_BACK);
        advance(400);
        int back_n = 0;
        UC(ui_list_state(NULL, &back_n, NULL) == 2 && back_n == pls_n + 1);
        /* the new playlist emptied (its song's Remove from playlist): it says it's empty, not
         * that its songs aren't on the card (on the H2 2026-12-06) */
        lib_list_t mine;
        int64_t new_id = 0;
        if (library_list(g_lib, LIB_PLAYLISTS, 0, &mine) >= 0) {
            for (int i = 0; i < mine.n; i++)
                if (library_playlist_writable(g_lib, mine.ids[i])) new_id = mine.ids[i];
            library_list_free(&mine);
        }
        char new_name[256] = "";
        UC(new_id && library_playlist_name(g_lib, new_id, new_name, sizeof new_name) == 0);
        int at = ui_test_row(new_name);
        UC(at >= 0);
        if (at >= 0) uc_row(at);
        ui_key(UI_KEY_OK);
        advance(400);
        UC(ui_list_state(NULL, NULL, NULL) == 3);
        UC(uc_menu("Remove from playlist") == 0);
        const char *e = ui_test_empty();
        UC(e && strstr(e, "No songs yet"));
        ui_key(UI_KEY_BACK);
        advance(400);
        lib_list_t pl;
        if (library_list(g_lib, LIB_PLAYLISTS, 0, &pl) >= 0) {   /* (gone again: the checks after count none) */
            for (int i = 0; i < pl.n; i++)
                if (library_playlist_writable(g_lib, pl.ids[i])) library_playlist_delete(g_lib, pl.ids[i]);
            library_list_free(&pl);
        }
    } else UC(!"smartopen");

    /* The ten levels in use, by going from page to page in the lists (a
     * song's artist, an album of theirs, a song's artist...): <Menu> on Now
     * Playing opens nothing, and stays there; the lists are as they were. */
    ui_show("songs");
    advance(400);
    UC(uc_menu("Go to album") == 0);
    for (int i = 0; i < 3; i++) {
        UC(uc_menu("Go to artist") == 0);
        ui_key(UI_KEY_OK);                        /* their album */
        advance(400);
    }
    UC(uc_menu("Go to artist") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == 10);
    ui_key(UI_KEY_BACK_LONG);
    advance(400);
    ui_key(UI_KEY_MENU);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 0);     /* still Now Playing */
    ui_key(UI_KEY_BACK_LONG);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 10);
    ui_key(UI_KEY_BACK);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 9);     /* <Back> closes a page: not to Now Playing */
    ui_show("home");
    advance(400);
}

/* Wi-Fi for the checks: on (ww_state), with these networks in range */
static ui_wifi_net_t g_uc_net[4];
static int g_uc_nets;
static int uc_networks(ui_wifi_net_t *out, int max)
{
    int n = g_uc_nets < max ? g_uc_nets : max;
    memcpy(out, g_uc_net, (size_t)n * sizeof *out);
    return n;
}
static char g_uc_joined[33], g_uc_pressed[18];
static void uc_wifi_do(int what, const char *ssid, const char *password)
{
    (void)password;
    if (what == UI_WIFI_CONNECT) snprintf(g_uc_joined, sizeof g_uc_joined, "%s", ssid);
}
/* ...and Bluetooth: on, with these devices */
static ui_bt_dev_t g_uc_dev[3];
static int uc_bt_state(char *busy, size_t cap) { snprintf(busy, cap, "%s", ""); return 1; }
static int uc_bt_devices(ui_bt_dev_t *out, int max)
{
    int n = max < 3 ? max : 3;
    memcpy(out, g_uc_dev, (size_t)n * sizeof *out);
    return n;
}
static void uc_bt_do(int what, const char *addr)
{
    if (what == UI_BT_PRESS) snprintf(g_uc_pressed, sizeof g_uc_pressed, "%s", addr);
}
static void uc_wifi_hooks(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = uc_networks;
    hooks.wifi_do = uc_wifi_do;
    hooks.bt_state = uc_bt_state;
    hooks.bt_devices = uc_bt_devices;
    hooks.bt_do = uc_bt_do;
    ui_set_hooks(&hooks);
    ww_set(1, UI_WIFI_ON, "");
}
/* The open list's row that reads `text` selected and <Play> pressed; 0 if it was there */
static int uc_open(const char *text)
{
    int row = ui_test_row(text);
    if (row < 0) return -1;
    uc_row(row);
    ui_key(UI_KEY_OK);
    advance(400);
    return 0;
}

/* Wi-Fi: the network joined is in its row at the top, not again in the list;
 * <Menu> on that row: Forget this network (a second press forgets it) */
static int uc_joined_state(char *busy, size_t cap, ui_wifi_status_t *st)
{
    snprintf(busy, cap, "%s", "");
    if (st) *st = (ui_wifi_status_t){.state = UI_WIFI_CONNECTED, .ssid = "Home", .ip = "192.168.1.9", .dbm = -50};
    return 1;
}
static void uc_wifi_joined(void)
{
    uc_wifi_hooks();
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = uc_joined_state;
    hooks.wifi_networks = uc_networks;
    hooks.wifi_do = uc_wifi_do;
    ui_set_hooks(&hooks);
    g_uc_net[0] = (ui_wifi_net_t){.ssid = "Home", .dbm = -50, .secured = 1, .saved = 1, .connected = 1};
    g_uc_net[1] = (ui_wifi_net_t){.ssid = "Cafe", .dbm = -70, .secured = 1};
    g_uc_nets = 2;
    ui_wifi_changed();
    ui_show("wifi");
    advance(400);
    int n = 0;
    ui_list_state(NULL, &n, NULL);
    int once = n == 4 && ui_test_row("Home") == 1 && ui_test_row("Cafe") == 3;
    UC(once);
    uc_row(1);
    ui_key(UI_KEY_MENU);
    advance(400);
    int forget = ui_test_ctx_row("Forget this network") >= 0;
    UC(forget);
    if (!once || !forget) printf("wifi joined: %d rows, Home on %d, Cafe on %d, forget %d\n", n, ui_test_row("Home"), ui_test_row("Cafe"), forget);
    ui_key(UI_KEY_BACK);
    g_uc_nets = 0;
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* The output switched to Line out by what's plugged in (device/output.c
 * route_apply, as it announces a switch; never at a start): the message says
 * it plays at full level and isn't for headphones, and stays a while;
 * Headphones as before */
static void uc_line_out_warning(void)
{
    ui_show("home");
    advance(300);
    int ms = 0;
    ui_toast(sound_text_route(1, &ms), ms);
    advance(100);
    const char *t = ui_test_toast();
    int said = t && !strcmp(t, "Line out: full level, not for headphones") && ms >= 3000;
    UC(said);
    advance((uint32_t)ms - 500);
    int stays = ui_test_toast() != NULL;
    UC(stays);
    advance(1000);
    ui_toast(sound_text_route(0, &ms), ms);
    advance(100);
    t = ui_test_toast();
    int hp = t && !strcmp(t, "Headphones") && ms == 1200;
    UC(hp);
    if (!said || !stays || !hp) printf("line out warning: said %d, stays %d, headphones %d\n", said, stays, hp);
    advance(1500);
}

/* The Wi-Fi switch pressed while it says Starting: Wi-Fi turned off (and
 * kept off at the next start), not asked to start a second time; pressed
 * when it's off, on as before */
static void uc_wifi_starting(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = ww_networks;
    hooks.wifi_do = ww_do;
    ui_set_hooks(&hooks);
    char was[8];
    snprintf(was, sizeof was, "%s", settings_get("wifi.on", "0"));
    settings_set_int("wifi.on", 1);
    g_ww.toggles = 0;
    ww_set(0, UI_WIFI_OFF, "Starting");
    ui_show("wifi");
    advance(400);
    uc_row(0);
    ui_key(UI_KEY_OK);
    advance(300);
    int off = g_ww.toggles == 1 && settings_get_int("wifi.on", -1) == 0;
    UC(off);
    ww_set(0, UI_WIFI_OFF, "");
    ui_key(UI_KEY_OK);
    advance(300);
    int on = g_ww.toggles == 2 && settings_get_int("wifi.on", -1) == 1;
    UC(on);
    if (!off || !on) printf("wifi starting: %d presses passed on, wifi.on %d\n", g_ww.toggles, settings_get_int("wifi.on", -1));
    settings_set("wifi.on", was);
    ww_set(0, UI_WIFI_OFF, "");
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* A list at its end shown with more rows than before (a theme with more): no empty rows
 * below its last (the owner's report: Home at Settings after Tagged's tiles, in a cassette theme) */
static void uc_more_rows_at_end(void)
{
    int five = -1, seven = -1, n = 0, top;
    for (int t = 0; t < g_n_themes; t++) {
        if (!strcmp(g_themes[t].name, "Side B")) five = t;
        if (!strcmp(g_themes[t].name, "Shell")) seven = t;
    }
    if (five < 0 || seven < 0) { UC(0); return; }
    ui_set_theme(five);
    ui_show("home");
    advance(300);
    ui_list_state(NULL, &n, NULL);
    uc_row(n - 1);                                /* the last item: the top 5 rows above it */
    advance(300);
    ui_set_theme(seven);                          /* seven rows (Shell's), still at the end: the top comes up, none empty */
    advance(300);
    top = ui_test_top();
    UC(n <= 7 ? top == 0 : top == n - 7);
    if (!(n <= 7 ? top == 0 : top == n - 7)) printf("more rows at the end: %d items, top %d\n", n, top);
    ui_set_theme(0);
    ui_show("home");
    advance(300);
}

/* Covers in lists in a theme whose lists have no covers (Nocturne: [list] cover = no): it says
 * "Not in theme", a press says why and changes nothing, Menu's help says so; in Fathom's own it
 * changes as before. The choice kept, for other themes. */
static void uc_covers_not_in_theme(void)
{
    int noct = -1;
    for (int t = 0; t < g_n_themes; t++)
        if (!strcmp(g_themes[t].name, "Nocturne")) noct = t;
    if (noct < 0) { UC(0); return; }
    int was = settings_get_int("display.covers", UI_COVERS_DEFAULT);
    settings_set_int("display.covers", 3);
    ui_set_theme(noct);
    ui_show("interface");
    advance(300);
    int r = ui_test_row("Covers in lists");
    uc_row(r);
    int said = r >= 0 && !strcmp(ui_test_row_meta(r), "Not in theme");
    ui_key(UI_KEY_OK);
    advance(100);
    const char *t = ui_test_toast();
    int why = t && !strcmp(t, "Current theme shows no covers in lists") && settings_get_int("display.covers", 0) == 3;
    advance(2500);
    ui_key(UI_KEY_MENU);
    advance(100);
    t = ui_test_toast();
    int help = t && !strcmp(t, "Current theme shows no covers in lists.");
    advance(6000);
    ui_set_theme(0);
    ui_show("interface");
    advance(300);
    r = ui_test_row("Covers in lists");
    uc_row(r);
    int own = r >= 0 && !strcmp(ui_test_row_meta(r), "Albums, songs");
    ui_key(UI_KEY_OK);
    advance(300);
    int turns = settings_get_int("display.covers", 0) == 0 && !strcmp(ui_test_row_meta(r), "Off");
    UC(said && why && help && own && turns);
    if (!(said && why && help && own && turns))
        printf("covers not in theme: said %d, why %d, help %d, own %d, turns %d\n", said, why, help, own, turns);
    settings_set_int("display.covers", was);
    ui_show("home");
    advance(300);
}

/* The time zone asked once (none set): the clock's screen on its zone, Play keeps it; not again */
static void uc_ask_time_zone(void)
{
    char was[64];
    snprintf(was, sizeof was, "%s", settings_get("clock.tz", ""));
    settings_set("clock.tz", "");
    settings_set_int("clock.tz_asked", 0);
    ui_show("home");
    advance(300);
    ui_ask_time_zone();
    ui_tick_1s();
    advance(300);
    int open = ui_test_title() && settings_get_int("clock.tz_asked", 0) == 1;
    ui_key(UI_KEY_DOWN);                          /* (the wheel: the zone) */
    advance(100);
    ui_key(UI_KEY_OK);                            /* kept, and done */
    advance(300);
    const char *z = settings_get("clock.tz", "");
    int kept = z[0] && strcmp(z, "UTC");
    ui_ask_time_zone();                           /* asked already: nothing */
    settings_set("clock.tz", "");
    ui_ask_time_zone();
    ui_tick_1s();
    advance(300);
    ui_key(UI_KEY_BACK);                          /* (if it opened anyway: shut) */
    advance(200);
    int once = settings_get_int("clock.tz_asked", 0) == 1;
    UC(open && kept && once);
    if (!(open && kept && once)) printf("time zone ask: open %d, kept %d (%s), once %d\n", open, kept, z, once);
    /* <Back>: not now, the wheel turned or not (the zone it was on was kept) */
    settings_set("clock.tz", "");
    settings_set_int("clock.tz_asked", 0);
    ui_ask_time_zone();
    ui_tick_1s();
    advance(300);
    open = ui_test_title() != NULL;
    ui_key(UI_KEY_DOWN);
    ui_key(UI_KEY_DOWN);
    advance(100);
    ui_key(UI_KEY_BACK);
    advance(300);
    z = settings_get("clock.tz", "");
    UC(open && !z[0] && settings_get_int("clock.tz_asked", 0) == 1 && ui_list_state(NULL, NULL, NULL) == 1);
    if (z[0]) printf("time zone ask: <Back> (not now) kept %s\n", z);
    settings_set("clock.tz", was);
    settings_set_int("clock.tz_asked", 0);
    ui_show("home");
    advance(300);
}

/* Deleting a theme with its own folder (the owner's report: "delete it on a computer"): the
 * folder and all in it go; only "NAME/theme.ini" is taken, nothing above or beside it */
static void uc_theme_folder_delete(void)
{
    const char *u = "uc-themes";
    mkdir(u, 0755);
    mkdir("uc-themes/Gone", 0755);
    mkdir("uc-themes/Gone/fonts", 0755);
    mkdir("uc-themes/Kept", 0755);
    const char *files[] = {"uc-themes/Gone/theme.ini", "uc-themes/Gone/back.png", "uc-themes/Gone/fonts/Some.ttf",
                           "uc-themes/Kept/theme.ini", "uc-themes/Kept.theme"};
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        FILE *f = fopen(files[i], "w");
        if (f) { fputs("x\n", f); fclose(f); }
    }
    struct stat st;
    UC(ui_theme_delete(u, "../uc-themes/Kept/theme.ini") != 0);   /* (above it: refused) */
    UC(ui_theme_delete(u, "Kept/back.png") != 0);                 /* (not its theme.ini: refused) */
    UC(ui_theme_delete(u, "/Kept/theme.ini") != 0);
    UC(ui_theme_delete(u, "Gone/theme.ini") == 0 && stat("uc-themes/Gone", &st) != 0);
    UC(stat("uc-themes/Kept/theme.ini", &st) == 0 && stat("uc-themes/Kept.theme", &st) == 0);
    UC(ui_theme_delete(u, "Kept.theme") == 0 && stat("uc-themes/Kept.theme", &st) != 0);   /* (a file theme, as before) */
    unlink("uc-themes/Kept/theme.ini");
    rmdir("uc-themes/Kept");
    rmdir(u);
}

/* U3: a Wi-Fi password typed from quick settings, opened over Search, leaves
 * what was typed in Search as it was (one text for every typing screen: the
 * password took its place, and the wheel was left on a letter Search hasn't) */
static void uc_typing_kept(void)
{
    g_uc_net[0] = (ui_wifi_net_t){.ssid = "Net", .dbm = -50, .secured = 1};
    g_uc_nets = 1;
    uc_wifi_hooks();
    setenv("FATHOM_SIM_SEARCH", "dusk", 1);
    ui_show("search");
    advance(400);
    int depth = ui_list_state(NULL, NULL, NULL);
    UC(ty_is("dusk", 4));
    ui_key(UI_KEY_MENU_LONG);                     /* quick settings > Wi-Fi > Net: its password */
    advance(400);
    UC(uc_open("Wi-Fi") == 0);
    UC(uc_open("Net") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == depth + 3 && ty_is("", 0));
    for (int i = 0; i < 3; i++) ui_key(UI_KEY_MENU);   /* the wheel to the signs: further than Search's letters go */
    ui_key(UI_KEY_OK);
    advance(600);
    UC(strlen(ui_test_entry(NULL)) == 1);
    ui_key(UI_KEY_BACK);                          /* the sign deleted, */
    for (int i = 0; i < 3; i++) { ui_key(UI_KEY_BACK); advance(400); }   /* and back out to Search */
    UC(ui_list_state(NULL, NULL, NULL) == depth && ty_is("dusk", 4));
    ui_key(UI_KEY_OK);                            /* the wheel where it was, on E */
    UC(ty_is("duske", 5));
    advance(600);
    setenv("FATHOM_SIM_SEARCH", "", 1);
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* U11: in Settings > Wi-Fi and Bluetooth the selection is a network or a
 * device, not a row: a search that puts the strongest first leaves it on the
 * one it was on (<Play> joined the one that had taken its row); and <Play>
 * acts on the list as drawn, not on one the platform has since made. */
static void uc_net_follow(void)
{
    static const ui_wifi_net_t A = {.ssid = "Alpha net", .dbm = -40}, B = {.ssid = "Beta net", .dbm = -60},
                               C = {.ssid = "Gamma net", .dbm = -70}, D = {.ssid = "Delta net", .dbm = -30};
    int sel = -1;
    g_uc_net[0] = A; g_uc_net[1] = B; g_uc_net[2] = C;
    g_uc_nets = 3;
    uc_wifi_hooks();
    ui_show("wifi");
    advance(400);
    UC(ui_test_row("Beta net") == 4);
    uc_row(4);
    g_uc_net[0] = B; g_uc_net[1] = C; g_uc_net[2] = A;      /* a search: another order */
    ui_wifi_changed();
    advance(400);
    ui_list_state(&sel, NULL, NULL);
    UC(sel == 3 && ui_test_pill_row() == 3 && ui_test_row("Beta net") == 3);
    ui_key(UI_KEY_OK);
    UC(!strcmp(g_uc_joined, "Beta net"));
    advance(400);
    g_uc_net[0] = D;                                        /* another in its row, not yet said nor drawn: */
    g_uc_joined[0] = 0;
    ui_key(UI_KEY_OK);                                      /* <Play> is for the row as it shows */
    UC(!strcmp(g_uc_joined, "Beta net"));
    advance(400);
    g_uc_net[0] = A; g_uc_net[1] = B; g_uc_net[2] = C;
    ui_wifi_changed();
    advance(400);
    ui_list_state(&sel, NULL, NULL);
    UC(sel == 3 && ui_test_pill_row() == 3);                /* (Beta gone, then back in another row: the row it was on) */

    static const ui_bt_dev_t X = {.addr = "00:00:00:00:00:01", .name = "Xray"}, Y = {.addr = "00:00:00:00:00:02", .name = "Yoke"},
                             Z = {.addr = "00:00:00:00:00:03", .name = "Zulu"};
    g_uc_dev[0] = X; g_uc_dev[1] = Y; g_uc_dev[2] = Z;
    ui_show("bluetooth");
    advance(400);
    UC(ui_test_row("Yoke") == 5);
    uc_row(5);
    g_uc_dev[0] = Y; g_uc_dev[1] = Z; g_uc_dev[2] = X;
    ui_bt_changed();
    advance(400);
    ui_list_state(&sel, NULL, NULL);
    UC(sel == 4 && ui_test_pill_row() == 4);
    g_uc_dev[0] = Z; g_uc_dev[1] = X; g_uc_dev[2] = X;      /* (not yet said nor drawn) */
    ui_key(UI_KEY_OK);
    UC(!strcmp(g_uc_pressed, Y.addr));
    advance(400);

    /* AirPods: their battery on their row while connected (else "Connected"), the
     * case's in the row's help; and the row that says whether a bud out pauses */
    g_uc_dev[0] = X; g_uc_dev[1] = Y; g_uc_dev[2] = Z;
    g_uc_dev[1].connected = 1;
    ui_bt_changed();
    advance(400);
    UC(!strcmp(ui_test_row_meta(ui_test_row("Yoke")), "Connected"));
    snprintf(g_uc_dev[1].battery, sizeof g_uc_dev[1].battery, "L: 90%% - R: 88%%");
    snprintf(g_uc_dev[1].battery_case, sizeof g_uc_dev[1].battery_case, "Case: 75%%");
    ui_bt_changed();
    advance(400);
    UC(!strcmp(ui_test_row_meta(ui_test_row("Yoke")), "L: 90% - R: 88%"));
    UC(ui_test_row("Ear detection") == 3 && !strcmp(ui_test_row_meta(3), "On"));
    uc_row(3);
    ui_key(UI_KEY_OK);
    UC(!strcmp(ui_test_row_meta(3), "Off") && settings_get_int("bluetooth.ear_pause", 1) == 0);
    ui_key(UI_KEY_OK);
    UC(!strcmp(ui_test_row_meta(3), "On") && settings_get_int("bluetooth.ear_pause", 0) == 1);
    g_uc_dev[1] = Y;
    advance(400);
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* A network that asks for WPA3 only (which the H2's Wi-Fi chip can't do) is
 * listed but not joined: <Play> says why, with no password screen and no join */
static void uc_wpa3_only(void)
{
    g_uc_net[0] = (ui_wifi_net_t){.ssid = "Newer net", .dbm = -45, .secured = UI_WIFI_WPA3_ONLY};
    g_uc_nets = 1;
    g_uc_joined[0] = 0;
    uc_wifi_hooks();
    ui_show("wifi");
    advance(400);
    int depth = ui_list_state(NULL, NULL, NULL);
    UC(uc_open("Newer net") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == depth && !g_uc_joined[0]);
    UC(ui_test_toast() && strstr(ui_test_toast(), "WPA3"));
    advance(3000);
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* The open menu's action `label`, with the wheel and <Play>, no time passing */
static void uc_act(const char *label)
{
    int row = ui_test_ctx_row(label);
    UC(row >= 0);
    for (int i = 0; i < row; i++) ui_key(UI_KEY_DOWN);
    ui_key(UI_KEY_OK);
}

/* U7: "Delete playlist" asks for a second press, of the same menu: armed on
 * one playlist, a single press within 3 s deleted another */
static void uc_delete_armed(void)
{
    int64_t dawn = uc_id("Dawn");
    int64_t one = library_playlist_create(g_lib, "One"), two = library_playlist_create(g_lib, "Two");
    UC(one > 0 && two > 0 && library_playlist_add(g_lib, one, &dawn, 1) == 0 && library_playlist_add(g_lib, two, &dawn, 1) == 0);
    ui_show("playlists");
    advance(400);
    int r1 = ui_test_row("One"), r2 = ui_test_row("Two");
    UC(r1 >= 0 && r2 >= 0);
    uc_row(r1);
    ui_key(UI_KEY_MENU);
    uc_act("Delete playlist");                    /* "Press again": not pressed again */
    ui_key(UI_KEY_BACK);
    advance(50);
    ui_key(r2 > r1 ? UI_KEY_DOWN : UI_KEY_UP);    /* (they are next to each other) */
    ui_key(UI_KEY_MENU);
    uc_act("Delete playlist");                    /* the other one's: its first press */
    UC(library_playlist_count_writable(g_lib) == 2);
    advance(50);
    ui_key(UI_KEY_OK);                            /* and its second */
    UC(library_playlist_count_writable(g_lib) == 1);
    advance(400);
    library_playlist_delete(g_lib, one);
    library_playlist_delete(g_lib, two);
    ui_library_changed();
    ui_show("home");
    advance(400);
}

/* U8: <Menu> on a setting shows its help each time: after a help had gone by
 * itself, the next <Menu> did nothing (it was taken for the press that puts
 * a help away) */
static void uc_help_again(void)
{
    ui_show("settings");
    advance(400);
    ui_key(UI_KEY_MENU);
    advance(200);
    UC(ui_test_toast() != NULL);
    advance(8000);                                /* gone by itself */
    UC(ui_test_toast() == NULL);
    ui_key(UI_KEY_MENU);
    advance(200);
    UC(ui_test_toast() != NULL);
    ui_key(UI_KEY_MENU);                          /* (and <Menu> on a help still puts it away) */
    advance(200);
    UC(ui_test_toast() == NULL);
    ui_show("home");
    advance(400);
}

/* U9: the Welcome (and What's new) over everything: <Menu> held does nothing
 * (quick settings opened under it, there when it was put away) */
static void uc_welcome_menu(void)
{
    ui_show("home");
    advance(400);
    ui_show_welcome();
    advance(400);
    ui_key(UI_KEY_MENU_LONG);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 1);
    ui_key(UI_KEY_BACK);                          /* the Welcome away: Home */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 1);
    ui_key(UI_KEY_MENU_LONG);                     /* (and now it opens) */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 2);
    ui_show("home");
    advance(400);
}

/* Uninstall's screen ("No HiBy update file": copy one to the card) is over
 * everything: a cable plugged in then put the computer's question under it,
 * unseen, and Back took the question instead of the page. The question now
 * comes over it; answered, Uninstall's screen is back. */
static void uc_uninstall_usb(void)
{
    ui_uninstall_t keep = g_sim_uni;
    g_sim_uni = (ui_uninstall_t){.state = UI_UNI_FAILED, .message = "No HiBy update file on the card", .no_file = 1};
    ui_show("home");
    advance(400);
    ui_show("uninstall");
    ui_uninstall_changed();
    advance(400);
    int d = ui_list_state(NULL, NULL, NULL);
    UC(ui_test_uninstall_screen());
    ui_usb_prompt();
    advance(400);
    UC(!ui_test_uninstall_screen() && ui_list_state(NULL, NULL, NULL) == d + 1);
    ui_key(UI_KEY_BACK);                          /* the question's Back */
    advance(400);
    UC(ui_test_uninstall_screen() && ui_list_state(NULL, NULL, NULL) == d);
    ui_key(UI_KEY_BACK);                          /* the screen's own: the page goes */
    advance(400);
    UC(!ui_test_uninstall_screen() && ui_list_state(NULL, NULL, NULL) == d - 1);
    g_sim_uni = keep;
    ui_show("home");
    advance(400);
}

/* U10: the question asked when a computer is connected goes when the cable
 * comes out, also from under quick settings opened over it (it stayed there,
 * and the next cable put a second one on top) */
static void uc_usb_question(void)
{
    ui_show("home");
    advance(400);
    ui_usb_prompt();
    advance(400);
    ui_key(UI_KEY_MENU_LONG);                     /* quick settings over the question */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 3);
    ui_usb_prompt();                              /* (said again: still one question) */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 3);
    ui_usb_prompt_close();                        /* the cable out */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 2 && ui_test_row("Wi-Fi") < 0 && ui_test_row("Brightness") >= 0);   /* quick settings still */
    ui_key(UI_KEY_BACK);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 1);     /* and Home under them, no question */
}

/* U12: Now Playing > Menu > Find cover that can't start (no network) leaves
 * Now Playing showing, not the list under it; and with Wi-Fi off, the
 * question it asks goes back to Now Playing */
static void uc_find_cover_np(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = uc_networks;
    hooks.wifi_do = ww_do;
    hooks.radio_ready = ww_ready;
    ui_set_hooks(&hooks);
    ww_set(1, UI_WIFI_ON, "");                    /* on, nothing joined */
    uc_cue(0);
    ui_show("nowplaying");
    advance(400);
    UC(uc_menu("Find cover") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == 0);     /* said why; still Now Playing */
    ww_set(0, UI_WIFI_OFF, "");
    UC(uc_menu("Find cover") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == 2);     /* "Turn on Wi-Fi?" */
    ui_key(UI_KEY_BACK);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 0);
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* R5: an update that is on the card already (no room to install it, or an
 * install to finish at a restart): Try again fetches nothing, so it is not
 * answered with "Turn on Wi-Fi?" (with Wi-Fi off the update could only be
 * given up). A failure that does need the network still asks. */
/* A character pack whose pages aren't in memory: the text is laid out at its
 * full width and drawn empty, without waiting for the card, and drawn again
 * by itself when the pack's thread has brought the pages in. A pack of two
 * characters is made here (all ink, 12 pixels), and read as from a slow card. */
static int g_uc_draws;
static void uc_count_draw(lv_event_t *e) { (void)e; g_uc_draws++; }

static long uc_ink(lv_obj_t *obj)
{
    lv_obj_update_layout(obj);
    lv_draw_buf_t *img = lv_snapshot_take(obj, LV_COLOR_FORMAT_ARGB8888);
    if (!img) return -1;
    long n = 0;
    for (uint32_t y = 0; y < img->header.h; y++)
        for (uint32_t x = 0; x < img->header.w; x++)
            n += img->data[(size_t)y * img->header.stride + (size_t)x * 4 + 3] > 128;
    lv_draw_buf_destroy(img);
    return n;
}

/* A pack of two characters, 12 pixels, every pixel of them `ink` (0..15), written as `path` */
enum { UCP_CELLS = 2, UCP_PX = 12 };
static int uc_make_pack(const char *dir, const char *path, int ink)
{
    enum { PG = 4096, CELLS = UCP_CELLS, PX = UCP_PX, ROW = 6, CELL = ROW * PX };
    static unsigned char img[3 * PG];
    static const unsigned CP[CELLS] = {0x3042, 0x6771};
    memset(img, 0, sizeof img);
    memcpy(img, "FATHGLY1", 8);
    img[8] = CELLS;
    img[12] = 1;
    img[17] = PG >> 8;                            /* the index at page 1 */
    img[21] = (3 * PG) >> 8;                      /* the file's length */
    unsigned char *h = img + 24;
    h[0] = PX; h[2] = ROW; h[4] = CELL; h[9] = (2 * PG) >> 8; h[12] = (unsigned char)(signed char)-1; h[13] = 4;
    for (int i = 0; i < CELLS; i++) {
        img[PG + i * 4] = (unsigned char)CP[i];
        img[PG + i * 4 + 1] = (unsigned char)(CP[i] >> 8);
        img[PG + i * 4 + 2] = (unsigned char)i;
    }
    memset(img + 2 * PG, ink * 0x11, CELLS * CELL);
    mkdir(dir, 0755);
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(img, 1, sizeof img, f) == sizeof img;
    if (f) ok = fclose(f) == 0 && ok;
    return ok;
}

static void uc_pack_arrives(void)
{
    enum { CELLS = UCP_CELLS, PX = UCP_PX };
    int ok = uc_make_pack("uc-packs", "uc-packs/glyphs-uc.bin", 15);
    UC(ok);
    if (!ok) return;

    ui_packs_dir("uc-packs");
    ui_packs_test(1, 150);                        /* nothing in memory; 150 ms a page */
    /* (on a screen of its own: on the player's, anything drawn near the label
     * draws it too, and the count below would be the status bar's) */
    lv_obj_t *was = lv_screen_active(), *scr = lv_obj_create(NULL);
    lv_screen_load(scr);
    lv_obj_t *lab = lv_label_create(scr);
    lv_obj_set_style_text_font(lab, ui_font_pack(PX), 0);
    lv_obj_set_style_text_color(lab, lv_color_white(), 0);
    lv_obj_center(lab);
    lv_obj_add_event_cb(lab, uc_count_draw, LV_EVENT_DRAW_MAIN, NULL);
    unsigned empty0, drawn0, redraws0, empty, drawn, redraws;
    ui_packs_counts(&empty0, &drawn0, &redraws0);
    lv_label_set_text(lab, "\xE3\x81\x82\xE6\x9D\xB1");     /* the two characters */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    g_uc_draws = 0;
    advance(40);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    ui_packs_counts(&empty, &drawn, &redraws);
    UC(g_uc_draws > 0);                           /* drawn... */
    UC((t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000 < 120);   /* ...without the page's 150 ms */
    UC(lv_obj_get_width(lab) == CELLS * PX);      /* its place kept */
    UC(empty - empty0 == CELLS && drawn == drawn0 && redraws == redraws0);            /* both empty, nothing asked yet */
    /* Nothing touches the label from here on. When the pages are there (in
     * real time: 3 s at most) the pack's timer asks once for the screen to be
     * drawn again, and the label is, from its cells. */
    for (int i = 0; i < 150 && redraws == redraws0; i++) {
        usleep(20000);
        g_uc_draws = 0;
        advance(40);
        ui_packs_counts(NULL, NULL, &redraws);
    }
    advance(80);
    ui_packs_counts(&empty, &drawn, &redraws);
    UC(redraws == redraws0 + 1);
    UC(g_uc_draws > 0 && drawn - drawn0 == CELLS && empty - empty0 == CELLS);
    advance(1000);
    ui_packs_counts(&empty, &drawn, &redraws);
    UC(redraws == redraws0 + 1 && empty - empty0 == CELLS);   /* once: the timer has gone */
    UC(uc_ink(lab) == CELLS * PX * PX);           /* (looked at last: taking the picture draws it again) */
    lv_screen_load(was);
    lv_obj_delete(scr);
    ui_packs_test(0, 0);
    ui_packs_dir("build/packs");
    advance(100);
}

/* Settings > Interface > Language packs: <Play> on a pack downloads it,
 * cancels the download, or (twice within 3 s) removes it; a failure is said
 * once, with its reason. The download itself is the simulator's stand-in. */
static void uc_packs_page(void)
{
    int n = 0;
    ui_show("interface");
    advance(300);
    UC(ui_test_row("Language packs") >= 0);
    g_sim_packs[0].state = UI_PACK_ABSENT;
    ui_show("packs");
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS && ui_test_row("Japanese") == 0 && ui_test_row("Korean") == 1);

    g_sim_pack_did = -1;
    ui_key(UI_KEY_OK);                            /* not there: download */
    advance(200);
    UC(g_sim_pack_did == UI_PACK_GET && g_sim_packs[0].state == UI_PACK_GETTING);
    UC(!strcmp(ui_test_row_meta(0), "42%"));
    g_sim_packs[0].percent = -1;                  /* nothing of it here yet: connecting, not "0%" */
    ui_packs_changed(0);
    advance(100);
    UC(!strcmp(ui_test_row_meta(0), "Connecting\xE2\x80\xA6"));
    g_sim_packs[0].percent = 0;                   /* its first bytes */
    ui_packs_changed(0);
    advance(100);
    UC(!strcmp(ui_test_row_meta(0), "0%"));
    ui_key(UI_KEY_OK);                            /* downloading: cancel */
    advance(200);
    UC(g_sim_pack_did == UI_PACK_CANCEL && g_sim_packs[0].state == UI_PACK_ABSENT);

    g_sim_packs[0].state = UI_PACK_THERE;         /* it has come */
    ui_packs_changed(1);
    advance(200);
    g_sim_pack_did = -1;
    ui_key(UI_KEY_OK);                            /* there: once asks... */
    advance(200);
    UC(g_sim_pack_did == -1 && ui_test_toast() && strstr(ui_test_toast(), "again"));
    advance(3200);                                /* ...and is forgotten after 3 s */
    ui_key(UI_KEY_OK);
    advance(200);
    UC(g_sim_pack_did == -1 && g_sim_packs[0].state == UI_PACK_THERE);
    ui_key(UI_KEY_OK);                            /* twice: removed */
    advance(200);
    UC(g_sim_pack_did == UI_PACK_REMOVE && g_sim_packs[0].state == UI_PACK_ABSENT);
    UC(ui_test_toast() && !strcmp(ui_test_toast(), "Removed"));   /* (not "Press again" left on the screen) */
    advance(3500);

    g_sim_packs[0].state = UI_PACK_FAILED;        /* a download that failed: why, once */
    snprintf(g_sim_packs[0].message, sizeof g_sim_packs[0].message, "Couldn't reach the server");
    ui_packs_changed(0);
    advance(200);
    UC(ui_test_toast() && !strcmp(ui_test_toast(), "Couldn't reach the server"));
    advance(4000);
    UC(ui_test_toast() == NULL);
    ui_packs_changed(0);                          /* (nothing new: not said again) */
    advance(200);
    UC(ui_test_toast() == NULL);
    g_sim_pack_did = -1;
    ui_key(UI_KEY_OK);                            /* failed: <Play> tries again */
    advance(200);
    UC(g_sim_pack_did == UI_PACK_GET);
    g_sim_packs[0].state = UI_PACK_ABSENT;
    g_sim_packs[0].message[0] = 0;

    /* the second pack is its own: <Play> on its row asks for it, not for the first */
    ui_key(UI_KEY_DOWN);
    advance(300);
    g_sim_pack_did = g_sim_pack_at = -1;
    ui_key(UI_KEY_OK);
    advance(200);
    UC(g_sim_pack_did == UI_PACK_GET && g_sim_pack_at == 1);
    UC(g_sim_packs[1].state == UI_PACK_GETTING && g_sim_packs[0].state == UI_PACK_ABSENT);
    /* Remove armed on one pack doesn't remove the other */
    g_sim_packs[0].state = g_sim_packs[1].state = UI_PACK_THERE;
    ui_packs_changed(0);
    advance(200);
    g_sim_pack_did = -1;
    ui_key(UI_KEY_OK);                            /* the second: once */
    advance(200);
    ui_key(UI_KEY_UP);
    advance(300);
    ui_key(UI_KEY_OK);                            /* the first: once (not "twice") */
    advance(200);
    UC(g_sim_pack_did == -1 && g_sim_packs[0].state == UI_PACK_THERE && g_sim_packs[1].state == UI_PACK_THERE);
    advance(3500);
    g_sim_packs[0].state = g_sim_packs[1].state = UI_PACK_ABSENT;
    ui_show("home");
    advance(400);
}

/* Language packs with two packs there that share characters: a last row,
 * "Chinese characters as", and <Play> on it goes round the packs that have them
 * (not Korean, not one that isn't there). With fewer than two: no such row. */
static void uc_packs_shared(void)
{
    int n = 0;
    sim_packs_all(UI_PACK_ABSENT);
    g_sim_packs[0].state = g_sim_packs[1].state = UI_PACK_THERE;     /* Japanese and Korean: nothing shared */
    ui_show("packs");
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS && ui_test_row("Chinese characters as") < 0);
    g_sim_packs[2].state = UI_PACK_THERE;                            /* and Simplified Chinese */
    ui_packs_changed(1);
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS + 1 && ui_test_row("Chinese characters as") == SIM_PACKS);
    uc_row(SIM_PACKS);
    g_sim_pack_did = g_sim_pack_at = -1;
    ui_key(UI_KEY_OK);                            /* from Japanese (the first there) to Simplified */
    advance(300);
    UC(g_sim_pack_did == UI_PACK_FIRST && g_sim_pack_at == 2 && g_sim_packs[2].first);
    ui_key(UI_KEY_OK);                            /* and round to Japanese: Korean and the absent Traditional passed over */
    advance(300);
    UC(g_sim_pack_did == UI_PACK_FIRST && g_sim_pack_at == 0 && g_sim_packs[0].first && !g_sim_packs[2].first);
    g_sim_packs[3].state = UI_PACK_THERE;                            /* Traditional too: three to go round */
    ui_packs_changed(1);
    advance(300);
    ui_key(UI_KEY_OK);
    advance(300);
    ui_key(UI_KEY_OK);
    advance(300);
    UC(g_sim_pack_at == 3 && g_sim_packs[3].first);
    /* the one whose shapes are used is removed: the row follows what is left */
    g_sim_packs[3].state = g_sim_packs[2].state = UI_PACK_ABSENT;
    ui_packs_changed(1);
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS && ui_test_row("Chinese characters as") < 0);
    sim_packs_all(UI_PACK_ABSENT);
    ui_packs_first("");
    ui_show("home");
    advance(400);
}

/* The library has names a pack would draw, and the pack isn't there: Home has
 * "Get language packs", whatever the language and however many. It opens
 * Language packs, where the first row, "Needed by your library", fetches every
 * pack the library needs, one after another; the packs it needs are listed
 * first; "Hide from Home" puts the offer off. */
static void uc_packs_offer(void)
{
    int n = 0, n0 = 0;
    sim_packs_all(UI_PACK_ABSENT);
    settings_set("packs.ignored", "");
    ui_packs_changed(0);
    ui_show("home");
    advance(300);
    ui_list_state(NULL, &n0, NULL);
    UC(ui_test_row("Get language packs") < 0);    /* nothing needed: Home as ever */
    ui_show("packs");
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS && ui_test_row("Needed by your library") < 0 && ui_test_row("Hide from Home") < 0);

    g_sim_packs[1].songs = 27;                    /* a scan found Korean names: one row on Home... */
    ui_packs_changed(0);
    ui_show("home");
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == n0 + 1 && ui_test_row("Get language packs") == 0);
    g_sim_packs[0].songs = 342;                   /* ...and Japanese: still the one row, the same words */
    ui_packs_changed(0);
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == n0 + 1 && ui_test_row("Get language packs") == 0);

    uc_row(0);
    ui_key(UI_KEY_OK);                            /* the page: what is needed, its packs first, the others, Hide */
    advance(400);
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS + 2 && ui_test_row("Needed by your library") == 0 && ui_test_row("Japanese") == 1 && ui_test_row("Korean") == 2);
    UC(ui_test_row("Chinese (Simplified)") == 3 && ui_test_row("Hide from Home") == SIM_PACKS + 1);

    g_sim_pack_did = g_sim_pack_at = -1;
    ui_key(UI_KEY_OK);                            /* Needed: the first of them is fetched */
    advance(300);
    UC(g_sim_pack_did == UI_PACK_GET && g_sim_pack_at == 0 && g_sim_packs[0].state == UI_PACK_GETTING);
    ui_key(UI_KEY_OK);                            /* again while it downloads: cancelled, and the rest not fetched */
    advance(300);
    UC(g_sim_pack_did == UI_PACK_CANCEL && g_sim_pack_at == 0 && g_sim_packs[1].state == UI_PACK_ABSENT);
    g_sim_pack_did = g_sim_pack_at = -1;
    ui_packs_changed(0);
    advance(300);
    UC(g_sim_pack_did == -1);                     /* (nothing starts by itself after a cancel) */

    ui_key(UI_KEY_OK);                            /* Needed again: the first... */
    advance(300);
    UC(g_sim_pack_did == UI_PACK_GET && g_sim_pack_at == 0);
    g_sim_packs[0].state = UI_PACK_THERE;         /* ...it has come: the next is fetched by itself */
    g_sim_pack_did = g_sim_pack_at = -1;
    ui_packs_changed(1);
    advance(300);
    UC(g_sim_pack_did == UI_PACK_GET && g_sim_pack_at == 1 && g_sim_packs[1].state == UI_PACK_GETTING);
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS + 2 && ui_test_row("Needed by your library") == 0);          /* (Korean still to come) */
    g_sim_packs[1].state = UI_PACK_THERE;         /* the last: nothing more is asked for, the two rows go */
    g_sim_pack_did = -1;
    ui_packs_changed(1);
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(g_sim_pack_did == -1 && n == SIM_PACKS && ui_test_row("Needed by your library") < 0 && ui_test_row("Hide from Home") < 0);
    UC(ui_test_row("Japanese") == 0 && ui_test_row("Korean") == 1);
    ui_show("home");
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == n0 && ui_test_row("Get language packs") < 0);                           /* and Home's row with them */

    /* one that fails stops it: the next isn't fetched, and the reason is said */
    g_sim_packs[0].state = g_sim_packs[1].state = UI_PACK_ABSENT;
    ui_packs_changed(1);
    ui_show("packs");
    advance(300);
    ui_key(UI_KEY_OK);
    advance(300);
    g_sim_packs[0].state = UI_PACK_FAILED;
    snprintf(g_sim_packs[0].message, sizeof g_sim_packs[0].message, "Couldn't reach the server");
    g_sim_pack_did = g_sim_pack_at = -1;
    ui_packs_changed(0);
    advance(300);
    UC(g_sim_pack_did == -1 && g_sim_packs[1].state == UI_PACK_ABSENT);
    UC(ui_test_toast() && !strcmp(ui_test_toast(), "Couldn't reach the server"));
    advance(4000);
    ui_key(UI_KEY_OK);                            /* Needed once more: the one that failed is tried again */
    advance(300);
    UC(g_sim_pack_did == UI_PACK_GET && g_sim_pack_at == 0);
    ui_key(UI_KEY_OK);                            /* (cancelled: the stand-in leaves it absent) */
    advance(300);

    /* a row that comes or goes above the selection doesn't move it to another pack: Korean removed
     * (the row for what is needed comes back, first), the highlight is still on Korean. Seen on the H2. */
    {
        int sel = -1;
        g_sim_packs[0].state = g_sim_packs[1].state = UI_PACK_THERE;
        ui_packs_changed(1);
        advance(300);
        uc_row(1);                                /* Korean, with nothing needed: the second row */
        UC(ui_test_row("Korean") == 1);
        g_sim_packs[1].state = UI_PACK_ABSENT;    /* removed */
        ui_packs_changed(1);
        advance(300);
        ui_list_state(&sel, NULL, NULL);
        UC(ui_test_row("Needed by your library") == 0 && ui_test_row("Korean") == 2 && sel == 2);
        g_sim_packs[1].state = UI_PACK_THERE;     /* and back: the row above goes, the highlight stays with it */
        ui_packs_changed(1);
        advance(300);
        ui_list_state(&sel, NULL, NULL);
        UC(ui_test_row("Korean") == 1 && sel == 1);
        g_sim_packs[0].state = g_sim_packs[1].state = UI_PACK_ABSENT;
        ui_packs_changed(1);
        advance(300);
        uc_row(0);
    }

    /* only Korean needed: its pack comes before Japanese's */
    g_sim_packs[0].songs = 0;
    ui_packs_changed(0);
    advance(300);
    UC(ui_test_row("Needed by your library") == 0 && ui_test_row("Korean") == 1 && ui_test_row("Japanese") == 2);
    g_sim_packs[0].songs = 342;
    ui_packs_changed(0);
    advance(300);

    /* Hide from Home: these packs aren't offered again; the page keeps what is needed */
    uc_row(SIM_PACKS + 1);
    ui_key(UI_KEY_OK);
    advance(400);
    UC(!strcmp(settings_get("packs.ignored", ""), "ja,ko"));
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));
    ui_list_state(NULL, &n, NULL);
    UC(n == SIM_PACKS + 1 && ui_test_row("Hide from Home") < 0 && ui_test_row("Needed by your library") == 0);
    advance(3500);
    ui_show("home");
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == n0 && ui_test_row("Get language packs") < 0);

    g_sim_packs[2].songs = 12;                    /* later the library gets Chinese names: offered, the others still put off */
    ui_packs_changed(0);
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == n0 + 1 && ui_test_row("Get language packs") == 0);
    g_sim_packs[2].state = UI_PACK_THERE;         /* fetched: nothing left to offer */
    ui_packs_changed(1);
    advance(300);
    ui_list_state(NULL, &n, NULL);
    UC(n == n0);

    sim_packs_all(UI_PACK_ABSENT);
    settings_set("packs.ignored", "");
    ui_packs_changed(0);
    ui_show("home");
    advance(400);
}

/* Two packs with the same character: the one put first draws it; with none
 * put first, the first by name does. (aa: every pixel full; bb: every pixel
 * faint, under what uc_ink counts.) */
static void uc_packs_order(void)
{
    int ok = uc_make_pack("uc-order", "uc-order/glyphs-aa.bin", 15) && uc_make_pack("uc-order", "uc-order/glyphs-bb.bin", 1);
    UC(ok);
    if (!ok) return;
    const long full = UCP_CELLS * UCP_PX * UCP_PX;
    ui_packs_first("");
    ui_packs_dir("uc-order");
    lv_obj_t *was = lv_screen_active(), *scr = lv_obj_create(NULL);
    lv_screen_load(scr);
    lv_obj_t *lab = lv_label_create(scr);
    lv_obj_set_style_text_font(lab, ui_font_pack(UCP_PX), 0);
    lv_obj_set_style_text_color(lab, lv_color_white(), 0);
    lv_obj_center(lab);
    lv_label_set_text(lab, "\xE3\x81\x82\xE6\x9D\xB1");
    for (int i = 0; i < 50 && uc_ink(lab) != full; i++) { usleep(20000); advance(40); }   /* (its pages may be fetched) */
    UC(uc_ink(lab) == full);                      /* by name: aa */
    ui_packs_first("bb");
    for (int i = 0; i < 50 && uc_ink(lab) != 0; i++) { usleep(20000); advance(40); }
    UC(uc_ink(lab) == 0);                         /* bb put first */
    ui_packs_first("no-such-pack");
    for (int i = 0; i < 50 && uc_ink(lab) != full; i++) { usleep(20000); advance(40); }
    UC(uc_ink(lab) == full);                      /* one that isn't there: by name again */
    ui_packs_first("bb");
    ui_packs_first("");
    for (int i = 0; i < 50 && uc_ink(lab) != full; i++) { usleep(20000); advance(40); }
    UC(uc_ink(lab) == full);                      /* and none */
    lv_screen_load(was);
    lv_obj_delete(scr);
    ui_packs_dir("build/packs");
    advance(100);
}

/* A name with Japanese and no pack for it: the boxes, and once for a card
 * where the packs are */
static void uc_packs_told(void)
{
    const ui_fonts_t *ff = g_n_themes > 0 ? ui_theme_fonts(&g_themes[0]) : NULL;
    UC(ff != NULL);
    if (!ff) return;
    ui_packs_dir("uc-no-packs");                  /* (no such folder) */
    settings_set_int("packs.told", 0);
    g_sim_packs[0].state = UI_PACK_ABSENT;
    ui_packs_wanted(1);
    advance(4000);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL);                  /* nothing Japanese seen: nothing said */
    lv_obj_t *lab = lv_label_create(lv_screen_active());
    lv_obj_set_style_text_font(lab, ff->body, 0);
    lv_label_set_text(lab, "\xE3\x81\x82\xE6\x9D\xB1");
    advance(100);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));
    UC(settings_get_int("packs.told", 0) == 1);
    advance(7000);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));   /* held: there until <Back> */
    ui_key(UI_KEY_BACK);
    advance(100);
    UC(ui_test_toast() == NULL);
    lv_label_set_text(lab, "\xE3\x81\x84");      /* another, later: not said again */
    advance(100);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL);
    /* Before the library's names have been counted (a first start after the
     * update): the toast waits, for Home may be about to offer; counted, and
     * nothing offered, it is said. Seen on the H2: both at that first start. */
    settings_set_int("packs.told", 0);
    ui_packs_counted(0);
    lv_label_set_text(lab, "\xE3\x81\x88");
    advance(100);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL && settings_get_int("packs.told", 0) == 0);     /* not yet */
    ui_packs_counted(1);                          /* counted: no names of the library's need a pack (songs 0) */
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs") && settings_get_int("packs.told", 0) == 1);
    advance(7000);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));   /* held: there until <Back> */
    ui_key(UI_KEY_BACK);
    advance(100);
    /* ...and counted with names that do: Home offers, the toast keeps quiet */
    settings_set_int("packs.told", 0);
    ui_packs_counted(0);
    lv_label_set_text(lab, "\xE3\x81\x8A");
    advance(100);
    ui_tick_1s();
    advance(100);
    g_sim_packs[0].songs = 342;
    ui_packs_counted(1);
    ui_packs_changed(0);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL && settings_get_int("packs.told", 0) == 0);
    g_sim_packs[0].songs = 0;
    ui_packs_changed(0);
    /* a start where nothing ever counts: the toast is free again after a minute */
    ui_packs_counted(0);
    lv_label_set_text(lab, "\xE3\x81\x8B");
    advance(100);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL);
    advance(61000);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));
    advance(7000);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));   /* held: there until <Back> */
    ui_key(UI_KEY_BACK);
    advance(100);
    ui_packs_counted(1);

    /* A pack has just come. The last picture before it was read had boxes in
     * it: that isn't a name still in want of a pack, and nothing is said. (On
     * the H2 the toast came right after everything needed had been fetched.) */
    settings_set_int("packs.told", 0);
    ui_packs_dir("uc-no-packs");
    lv_label_set_text(lab, "\xE3\x81\x82");      /* drawn as a box: no pack */
    advance(100);
    ui_packs_dir("uc-packs");                     /* its pack arrives: the folder named again, the screen told */
    g_sim_packs[0].state = UI_PACK_THERE;
    ui_packs_changed(1);
    advance(200);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL && settings_get_int("packs.told", 0) == 0);
    g_sim_packs[0].state = UI_PACK_ABSENT;
    ui_packs_dir("uc-no-packs");
    ui_packs_changed(1);
    advance(200);
    ui_packs_wanted(1);

    settings_set_int("packs.told", 0);            /* Korean is told the same way (a card not told yet) */
    lv_label_set_text(lab, "\xED\x95\x9C");      /* a Hangul syllable */
    advance(100);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs") && settings_get_int("packs.told", 0) == 1);
    advance(7000);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));   /* held: there until <Back> */
    ui_key(UI_KEY_BACK);
    advance(100);
    settings_set_int("packs.told", 0);            /* with every pack there: nothing to offer */
    sim_packs_all(UI_PACK_THERE);
    lv_label_set_text(lab, "\xE3\x81\x86");
    advance(100);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL && settings_get_int("packs.told", 0) == 0);
    sim_packs_all(UI_PACK_ABSENT);
    lv_obj_delete(lab);
    ui_packs_dir("build/packs");
    advance(100);
}

static void uc_update_no_net(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = uc_networks;
    hooks.wifi_do = ww_do;
    hooks.radio_ready = ww_ready;
    ui_set_hooks(&hooks);
    ww_set(0, UI_WIFI_OFF, "");
    ui_update_t was = g_sim_upd, failed = {.state = UI_UPD_FAILED, .message = "Not enough space on the card", .need_mb = 63, .no_net = 1};
    snprintf(failed.current, sizeof failed.current, "%s", was.current);
    snprintf(failed.latest, sizeof failed.latest, "%s", was.latest);
    for (int kept = 1; kept >= 0; kept--) {
        failed.no_net = kept;
        g_sim_upd = failed;
        ui_show("update");
        advance(400);
        int before = ui_list_state(NULL, NULL, NULL);
        ui_key(UI_KEY_DOWN);                      /* the second row: Try again */
        advance(200);
        ui_key(UI_KEY_OK);
        advance(400);
        if (kept) UC(g_sim_upd.state == UI_UPD_AVAILABLE && ui_list_state(NULL, NULL, NULL) == before);
        else UC(g_sim_upd.state == UI_UPD_FAILED && ui_list_state(NULL, NULL, NULL) != before);   /* asked for Wi-Fi */
        ui_show("home");
        advance(400);
    }
    g_sim_upd = was;
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* U13: Playlists with nothing in it (no music yet): <Play> opens nothing (it
 * opened "Never played": "no row" and that playlist were the same number).
 * Before the scratch library is made. */
static void uc_empty_playlists(void)
{
    int n = -1;
    ui_show("playlists");
    advance(400);
    UC(ui_list_state(NULL, &n, NULL) == 2 && n == 0);
    ui_key(UI_KEY_OK);
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 2);
    ui_show("home");
    advance(400);
}

/* The scratch library's album `i` (by name: Alpha, Beta..., Delta, Gamma) */
static int64_t uc_album(int i)
{
    lib_list_t al;
    int64_t id = -1;
    if (library_list(g_lib, LIB_ALBUMS, 0, &al) > i) id = al.ids[i];
    library_list_free(&al);
    return id;
}

/* R2: the cover flow shows a cover made while it is open (a scan's cover
 * pass in the background): the album stayed "has none" there until the flow
 * was left and opened again */
static void uc_flow_new_cover(void)
{
    static uint16_t large[LIB_ART_LARGE * LIB_ART_LARGE], small[LIB_ART_SMALL * LIB_ART_SMALL];
    int64_t beta = uc_album(1);
    settings_set_int("display.album_flow", 1);
    ui_show("albums");                            /* (its second album in the middle) */
    advance(400);
    UC(beta > 0 && ui_test_flow_cover(beta) == 0);
    for (size_t i = 0; i < sizeof large / sizeof large[0]; i++) large[i] = 0xF800;
    for (size_t i = 0; i < sizeof small / sizeof small[0]; i++) small[i] = 0xF800;
    UC(library_store_found_cover(g_lib, beta, large, small) == 0);
    ui_covers_changed();
    advance(400);
    UC(ui_test_flow_cover(beta) == 1);
    /* an album's cover changed (found, removed): the flow drawn once, its covers read again
     * (it was drawn twice: the covers' reset drew it, and the flow's own forgetting again) */
    int paints = ui_test_flow_paints();
    ui_test_cover_changed(beta);
    UC(ui_test_flow_paints() == paints + 1 && ui_test_flow_cover(beta) == 1);
    advance(400);
    settings_set_int("display.album_flow", 0);
    ui_show("home");
    advance(400);
}

/* R4: a row under the cover flow doesn't scroll its text there, unseen (the
 * artist's long name, selected in the list the flow was opened from, started
 * scrolling after a second and kept the screen being drawn) */
static void uc_flow_hidden_row(void)
{
    settings_set_int("display.album_flow", 2);    /* an artist's albums as a cover flow */
    ui_show("albumartists");
    uc_row(1);                                    /* the long name */
    advance(1500);
    UC(ui_test_row_scrolls());                    /* in the list: it scrolls */
    ui_key(UI_KEY_OK);
    advance(400);
    UC(ui_test_flow_cover(uc_album(1)) >= 0);     /* the flow, with their album */
    advance(1500);
    UC(!ui_test_row_scrolls());
    ui_key(UI_KEY_BACK);                          /* the list again: it does */
    advance(1900);
    UC(ui_test_row_scrolls());
    settings_set_int("display.album_flow", 0);
    ui_show("home");
    advance(400);
}

/* The station directory for the checks: three made-up stations, whatever is
 * asked (nothing here reaches a network, and this build's player has nothing
 * that could open them) */
static long uc_dir_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)abort;
    if (!strstr(url, "/stations/")) return strstr(url, "/json/url/") ? 0 : -1;
    return snprintf(buf, cap, "[{\"name\":\"Radio A\",\"url\":\"http://127.0.0.1:9/a\",\"codec\":\"MP3\"},"
                              "{\"name\":\"Radio B\",\"url\":\"http://127.0.0.1:9/b\",\"codec\":\"MP3\"},"
                              "{\"name\":\"Radio C\",\"url\":\"http://127.0.0.1:9/c\",\"codec\":\"MP3\"}]");
}
static int uc_stations(void)
{
    player_now_t now;
    player_now(g_player, &now);
    return now.radio ? now.count : 0;
}
/* the directory's answer, once it is in (the open list has `rows` rows) */
static void uc_dir_wait(int rows)
{
    int n = 0;
    for (int i = 0; i < 300 && (ui_list_state(NULL, &n, NULL), n) != rows; i++) {
        ui_tick();
        usleep(10 * 1000);
    }
    advance(400);
}

/* R6: a station playing by itself (the list it was started from has been
 * left) is given a list again by <Play> on it in a new list: Next and
 * Previous go through that one (it was shown in Now Playing, and stayed alone) */
static void uc_radio_relist(void)
{
    rdir_set_fetch(uc_dir_fetch);
    ui_show("rdirgenres");                        /* Radio > Find stations > Genres, on Jazz */
    advance(400);
    ui_key(UI_KEY_OK);
    uc_dir_wait(4);                               /* Random station, and the three */
    UC(uc_open("Radio B") == 0);
    UC(uc_stations() == 3 && ui_list_state(NULL, NULL, NULL) == 0);
    ui_key(UI_KEY_BACK_LONG);                     /* its list, */
    advance(400);
    ui_key(UI_KEY_BACK);                          /* left: it plays on alone */
    advance(400);
    UC(uc_stations() == 1);
    ui_key(UI_KEY_OK);                            /* the genre opened again: a new list */
    uc_dir_wait(4);
    UC(uc_open("Radio B") == 0);
    UC(ui_list_state(NULL, NULL, NULL) == 0);     /* Now Playing, the station still on */
    UC(uc_stations() == 3);
    ui_key(UI_KEY_NEXT);
    ui_tick();
    {
        const radio_station_t *st = player_radio_station(g_player);
        UC(st && !strcmp(st->name, "Radio C"));
    }
    uc_cue(0);                                    /* (off the radio) */
    UC(uc_stations() == 0);
    ui_show("home");
    advance(400);
}

/* R3 (its second half): the cover flow's pictures (645 KB) are given back
 * while Now Playing is over it, and are there again, on the same album, when
 * the flow shows again */
static void uc_flow_under_np(void)
{
    int sel = -1;
    int64_t beta = uc_album(1);
    settings_set_int("display.album_flow", 1);
    ui_show("albums");
    advance(400);
    UC(ui_test_flow_cover(beta) == 1);            /* (the cover it was given above) */
    ui_key(UI_KEY_BACK_LONG);                     /* Now Playing over it */
    advance(600);
    UC(ui_list_state(NULL, NULL, NULL) == 0 && ui_test_flow_cover(beta) == -1);
    ui_tick_1s();
    UC(ui_test_flow_cover(beta) == -1);
    ui_key(UI_KEY_BACK_LONG);                     /* and the flow again */
    advance(600);
    ui_list_state(&sel, NULL, NULL);
    UC(sel == 1 && ui_test_flow_cover(beta) == 1 && ui_test_flow_cover(uc_album(0)) == 0 && ui_test_flow_cover(uc_album(2)) == 0);
    ui_key(UI_KEY_DOWN);                          /* it turns as before */
    advance(600);
    ui_list_state(&sel, NULL, NULL);
    UC(sel == 2 && ui_test_flow_cover(uc_album(3)) == 0);
    settings_set_int("display.album_flow", 0);
    ui_show("home");
    advance(400);
    UC(ui_test_flow_cover(beta) == -1);
}

/* A label's text set with no memory for its copy, then again: its copy freed
 * once when it goes (the freeing was put on a second time: freed twice) */
static void uc_set_text_oom(void)
{
    UC(ui_test_set_text_oom() == 1);
}

/* The memory in use (the C library's: LVGL's too, LV_STDLIB_CLIB) */
#if defined __has_feature
#if __has_feature(address_sanitizer)
#define UC_ASAN 1
#endif
#endif
#if defined __SANITIZE_ADDRESS__ && !defined UC_ASAN
#define UC_ASAN 1
#endif
static size_t uc_heap(void)
{
#if defined UC_ASAN
    return 0;                                     /* (ASan's allocator: its own count, 12 MB more a round of themes
                                                   * with nothing leaked, the same build without it flat) */
#elif defined __APPLE__
    return mstats().bytes_used;
#elif defined __GLIBC__ && (__GLIBC__ > 2 || __GLIBC_MINOR__ >= 33)
    return mallinfo2().uordblks;
#else
    return 0;                                     /* (not known here: the check holds) */
#endif
}

/* Every theme chosen, round after round, each on Home, Now Playing and Albums:
 * the memory in use the same after each round (the fonts' files and sets are
 * kept once made: the first round makes them) */
static void uc_theme_memory(void)
{
    size_t after[4];
    for (int round = 0; round < 4; round++) {
        for (int t = 0; t < g_n_themes; t++) {
            ui_set_theme(t);
            ui_show("home");
            advance(150);
            ui_show("nowplaying");
            advance(150);
            ui_show("albums");
            advance(150);
        }
        ui_set_theme(0);
        ui_show("home");
        advance(400);
        after[round] = uc_heap();
        if (getenv("UC_DEBUG")) fprintf(stderr, "ui-checks: themes, round %d: %zu bytes in use\n", round, after[round]);
    }
    UC(after[3] <= after[1] + 16 * 1024);
}

/* A toast held until <Back>, put away by the volume's bar coming up over it: the
 * next <Back> is <Back> (it went to the toast, gone already: nothing happened) */
static void uc_held_toast_volume(void)
{
    ui_show("settings");
    advance(300);
    ui_toast("Held until Back", 0);
    UC(ui_test_toast() != NULL);
    ui_volume(61, 100, -1950, NULL, 1);                  /* (turned: the bar shows) */
    UC(ui_test_level_shown() && ui_test_toast() == NULL);
    ui_key(UI_KEY_BACK);
    advance(600);
    UC(ui_list_state(NULL, NULL, NULL) == 1);     /* Home: out of Settings */
    ui_volume(60, 100, -2000, NULL, 0);
    advance(1500);
    ui_show("home");
    advance(300);
}

/* U14 (the first of four small ones): Rename playlist on a name longer than
 * the typing screen holds shows whole letters (the last was cut in two), and
 * Done with nothing changed leaves the name as it is (it saved the cut one) */
static void uc_rename_long(void)
{
    char name[128] = "", now[128] = "";
    for (int i = 0; i < 40; i++) strcat(name, "\xc3\xa9");      /* forty letters of two bytes */
    int64_t pl = library_playlist_create(g_lib, name), dawn = uc_id("Dawn");
    UC(pl > 0 && library_playlist_add(g_lib, pl, &dawn, 1) == 0);
    ui_show("playlists");
    advance(400);
    int row = ui_test_row(name);
    UC(row >= 0);
    uc_row(row);
    UC(uc_menu("Rename playlist") == 0);
    UC(strlen(ui_test_entry(NULL)) == 62);        /* 31 whole letters */
    library_playlist_delete(g_lib, pl);
    memset(name, 'n', 70);                        /* and one of seventy plain letters */
    name[70] = 0;
    pl = library_playlist_create(g_lib, name);
    UC(pl > 0 && library_playlist_add(g_lib, pl, &dawn, 1) == 0);
    ui_show("playlists");
    advance(400);
    row = ui_test_row(name);
    UC(row >= 0);
    uc_row(row);
    UC(uc_menu("Rename playlist") == 0);
    UC(strlen(ui_test_entry(NULL)) == 63);
    ui_key(UI_KEY_UP);                            /* the wheel on Done */
    ui_key(UI_KEY_OK);
    advance(400);
    library_playlist_name(g_lib, pl, now, sizeof now);
    UC(!strcmp(now, name) && ui_list_state(NULL, NULL, NULL) == 2);
    library_playlist_delete(g_lib, pl);
    ui_library_changed();
    ui_show("home");
    advance(400);
}

/* U14 (the second): the marker on Now Playing's bar, then <Play>: the song
 * goes to the marker, however long since the screen was last drawn (the jump
 * was worked out from where the song was then: up to a second further on) */
static void uc_scrub(void)
{
    player_now_t now;
    uc_cue(0);
    player_pause(g_player, 0);                    /* playing, in real time */
    ui_show("nowplaying");
    advance(400);
    usleep(300 * 1000);
    ui_tick();
    ui_key(UI_KEY_DOWN);                          /* the marker: 5 s on from 0:00 */
    usleep(800 * 1000);                           /* (nothing drawn meanwhile) */
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    ui_key(UI_KEY_OK);
    usleep(150 * 1000);
    player_now(g_player, &now);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    long since = (long)(t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
    long off = (long)now.pos_ms - (5000 + since);         /* (0.8 s late, as it was) */
    if (getenv("UC_DEBUG")) fprintf(stderr, "ui-checks: scrubbed to %u ms, %ld ms after: %ld ms from the marker\n", now.pos_ms, since, off);
    UC(off > -400 && off < 400);
    player_pause(g_player, 1);
    ui_show("home");
    advance(400);
}

/* The same on a song that is only cued (after a restart) or paused: <Play>
 * puts the song at the marker and nothing starts; the next <Play> plays from
 * there. (Cued, the jump was dropped: the marker went back and nothing had
 * moved.) */
static void uc_scrub_paused(void)
{
    player_now_t now;
    engine_stop(g_eng);                           /* (nothing loaded in the engine) */
    uc_cue(0);                                    /* cued: as after a restart */
    ui_show("nowplaying");
    advance(400);
    ui_key(UI_KEY_DOWN);                          /* the marker: 5 s on from 0:00 */
    advance(200);
    ui_key(UI_KEY_OK);
    advance(400);
    player_now(g_player, &now);
    if (getenv("UC_DEBUG")) fprintf(stderr, "ui-checks: cued, scrubbed to %u ms, playing %d\n", now.pos_ms, now.playing);
    eng_status_t st;
    engine_status(g_eng, &st);
    UC(now.pos_ms == 5000 && !now.playing && st.state == ENG_STOPPED);
    ui_key(UI_KEY_OK);                            /* Play: from there, in real time */
    usleep(300 * 1000);
    ui_tick();
    player_now(g_player, &now);
    UC(now.playing && now.pos_ms >= 5000 && now.pos_ms < 6500);
    ui_key(UI_KEY_OK);                            /* paused */
    usleep(200 * 1000);
    ui_tick();
    advance(1200);                                /* (drawn since: the marker starts from where the song is) */
    player_now(g_player, &now);
    uint32_t was = now.pos_ms;
    UC(!now.playing);
    ui_key(UI_KEY_DOWN);                          /* 5 s on */
    advance(200);
    ui_key(UI_KEY_OK);
    usleep(300 * 1000);
    ui_tick();
    player_now(g_player, &now);
    long off = (long)now.pos_ms - (long)(was / 1000 * 1000 + 5000);
    if (getenv("UC_DEBUG")) fprintf(stderr, "ui-checks: paused at %u ms, scrubbed to %u ms, playing %d\n", was, now.pos_ms, now.playing);
    UC(!now.playing && off > -100 && off < 100);
    ui_show("home");
    advance(400);
}

/* Settings > Library > Rescan's screen while the scan stands still (a long file read, a
 * folder listed slowly): nothing drawn. Its four lines were set again every 250 ms, the
 * same words, and drawn again each time. */
static void uc_scan_still(void)
{
    ui_show("libsettings");
    g_sim_scan = (ui_scan_t){.step = UI_SCAN_SONGS, .done = 1225, .total = 9812};
    snprintf(g_sim_scan.file, sizeof g_sim_scan.file, "%s", "07 - The Long Way Round (Live at the Roundhouse).flac");
    g_sim_scanning = 1;
    ui_show_scan();
    advance(1000);
    g_null_px = 0;
    advance(2000);
    unsigned long still = g_null_px;
    g_sim_scan.done++;                            /* (a song more: drawn) */
    advance(500);
    UC(still == 0 && g_null_px > 0);
    if (still) printf("scan still: %lu pixels drawn in 2 s with nothing changed\n", still);
    g_sim_scanning = 0;
    ui_show_scan();                               /* (put away: no scan) */
    ui_show("home");
    advance(400);
}

/* U14 (the third): Volume levelling with a value in settings.ini that isn't
 * one of its three (edited by hand: -5) shows Off, and <Play> goes on to
 * Track (it went to -1, and the player was given that) */
static void uc_levelling(void)
{
    settings_set_int("sound.levelling", -5);
    ui_show("sound");
    advance(400);
    UC(uc_open("Volume levelling") == 0);
    UC(settings_get_int("sound.levelling", 0) == LEVEL_TRACK && player_levelling(g_player) == LEVEL_TRACK);
    settings_set_int("sound.levelling", LEVEL_OFF);
    player_set_levelling(g_player, LEVEL_OFF);
    ui_show("home");
    advance(400);
}

/* Settings > Display > Keys with screen off: all three on before anyone
 * chooses (the player's keys worked with the screen off before the setting);
 * each row turns its key off and on again, and the Display row says how many
 * are on. (What the player does with them: tests/test_input.c and main.c's
 * handle_event.) */
static int uc_dark_meta(const char *row, const char *want)
{
    const char *meta = ui_test_row_meta(ui_test_row(row));
    if (strcmp(meta, want)) fprintf(stderr, "ui-checks: %s: \"%s\", not \"%s\"\n", row, meta, want);
    return !strcmp(meta, want);
}
static void uc_dark_keys(void)
{
    int n = 0;
    ui_show("settings");                          /* Settings > Display's help says the keys are there */
    advance(400);
    uc_row(ui_test_row("Display"));
    ui_key(UI_KEY_MENU);
    advance(300);
    UC(ui_test_toast() && strstr(ui_test_toast(), "the keys that work with it off"));
    ui_key(UI_KEY_BACK);                          /* (the help put away) */
    advance(300);
    ui_show("display");
    advance(400);
    UC(ui_dark_keys() == UI_DARK_ALL);
    UC(uc_dark_meta("Keys with screen off", "All"));
    UC(uc_open("Keys with screen off") == 0);
    UC(ui_list_state(NULL, &n, NULL) && n == 3);
    UC(uc_dark_meta("Play", "On") && uc_dark_meta("Prev and Next", "On") && uc_dark_meta("Volume keys", "On"));
    UC(uc_open("Play") == 0);
    UC(ui_dark_keys() == (UI_DARK_TRACK | UI_DARK_VOLUME) && settings_get_int("display.dark_play", 1) == 0);
    UC(uc_dark_meta("Play", "Off"));
    UC(uc_open("Prev and Next") == 0);
    UC(ui_dark_keys() == UI_DARK_VOLUME && settings_get_int("display.dark_track", 1) == 0);
    ui_key(UI_KEY_BACK);
    advance(600);
    UC(uc_dark_meta("Keys with screen off", "1 of 3"));
    UC(uc_open("Keys with screen off") == 0);
    UC(uc_open("Volume keys") == 0);
    UC(ui_dark_keys() == 0 && uc_dark_meta("Volume keys", "Off"));
    ui_key(UI_KEY_BACK);
    advance(600);
    UC(uc_dark_meta("Keys with screen off", "None"));
    UC(uc_open("Keys with screen off") == 0);    /* all on again */
    UC(uc_open("Play") == 0 && uc_open("Prev and Next") == 0 && uc_open("Volume keys") == 0);
    UC(ui_dark_keys() == UI_DARK_ALL);
    ui_key(UI_KEY_BACK);
    advance(600);
    UC(uc_dark_meta("Keys with screen off", "All"));
    ui_show("home");
    advance(400);
}

/* U14 (the fourth): a list of the station directory that says "Waiting for
 * Wi-Fi" is asked for once Wi-Fi has joined, also when Now Playing (or Wi-Fi's
 * own page) is over it by then (it went on saying so until <Play>) */
static void uc_radio_waiting(void)
{
    int n = -1;
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = uc_networks;
    hooks.wifi_do = ww_do;
    hooks.wifi_wake = ww_wake;
    hooks.radio_ready = ww_ready;
    ui_set_hooks(&hooks);
    rdir_set_fetch(uc_dir_fetch);
    ww_set(1, UI_WIFI_ON, "");                    /* on, nothing joined yet */
    ui_show("rdirgenres");
    advance(400);
    ui_key(UI_KEY_OK);                            /* Jazz: "Waiting for Wi-Fi" */
    advance(400);
    int depth = ui_list_state(NULL, &n, NULL);
    UC(n == 0);
    ui_key(UI_KEY_BACK_LONG);                     /* Now Playing meanwhile */
    advance(400);
    ww_set(1, UI_WIFI_CONNECTED, "");             /* joined */
    uc_dir_wait(4);
    ui_key(UI_KEY_BACK_LONG);
    advance(400);
    UC(ui_list_state(NULL, &n, NULL) == depth && n == 4);
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* "The library's names aren't counted yet", said before ui_init as the device
 * says it, still holds after: the toast for boxes waits. (Kept where ui_init
 * clears, it was lost: on the H2 the toast came at a first start all the same.) */
static void uc_packs_before_init(const ui_fonts_t *ff)
{
    UC(ff != NULL);
    if (!ff) return;
    ui_packs_dir("uc-no-packs");
    settings_set_int("packs.told", 0);
    sim_packs_all(UI_PACK_ABSENT);
    lv_obj_t *lab = lv_label_create(lv_screen_active());
    lv_obj_set_style_text_font(lab, ff->body, 0);
    lv_label_set_text(lab, "\xE3\x81\x82\xE6\x9D\xB1");     /* boxes: no pack */
    advance(200);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() == NULL && settings_get_int("packs.told", 0) == 0);
    ui_packs_counted(1);
    ui_tick_1s();
    advance(100);
    UC(ui_test_toast() && strstr(ui_test_toast(), "Language packs"));
    advance(7000);
    ui_key(UI_KEY_BACK);                          /* (held until <Back>) */
    advance(100);
    lv_obj_delete(lab);
    settings_set_int("packs.told", 0);
    ui_packs_wanted(1);
    ui_packs_dir("build/packs");
    advance(100);
}

/* The Lyrics screen's state once its lookup has answered (a worker's: real time) */
static int uc_lyrics_wait(char *now, size_t cap)
{
    for (int i = 0; i < 400 && ui_test_lyrics(now, cap) == LF_LOOKING; i++) { usleep(5000); advance(50); }
    advance(250);
    return ui_test_lyrics(now, cap);
}

/* Lyrics: opened from Now Playing's menu, they follow the song (its place,
 * and the song itself when it changes); the wheel reads ahead and it follows
 * again once the wheel rests; Play is the music's; a song with none says so,
 * and Play there looks online; Back puts the screen away, onto Now Playing. */
static void uc_lyrics(void)
{
    char now[256];
    player_now_t n;
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = uc_networks;
    hooks.wifi_do = ww_do;
    hooks.radio_ready = ww_ready;
    ui_set_hooks(&hooks);
    ww_set(1, UI_WIFI_CONNECTED, "");
    lf_set_fetch(sim_lf_fetch);                   /* (the made-up answer: nobody is asked) */
    lf_start("uc-lyrics");
    FILE *f = fopen("uc-music/Amber.lrc", "w");
    if (f) { fputs("[00:01.00]First line\n[00:10.00]Second line\n[00:20.00]Third line\n", f); fclose(f); }
    uc_cue(0);                                    /* Amber, paused at its start */
    ui_show("nowplaying");
    advance(400);
    UC(ui_test_lyrics(now, sizeof now) == -2);
    UC(uc_menu("Lyrics") == 0);
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND);
    player_now(g_player, &n);                     /* (paused a few seconds in: the checks before played it) */
    UC(!strcmp(now, n.pos_ms < 1000 ? "" : n.pos_ms < 10000 ? "First line" : "Second line"));
    player_seek_by(g_player, 14000 - (int)n.pos_ms);   /* to 0:14, in its second line */
    player_tick(g_player);
    advance(400);
    player_now(g_player, &n);
    UC(n.pos_ms >= 10000 && n.pos_ms < 20000);
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Second line"));
    ui_key(UI_KEY_DOWN);                          /* read ahead... */
    advance(100);
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Third line"));
    ui_key(UI_KEY_DOWN);                          /* (no further than the last line) */
    advance(100);
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Third line"));
    advance(4500);                                /* ...and back with the song once the wheel rests */
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Second line"));
    ui_key(UI_KEY_MENU);                          /* Menu: with the wheel alone, said; the screen stays */
    advance(200);
    UC(ui_test_toast() && strstr(ui_test_toast(), "wheel"));
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Second line"));
    ui_key(UI_KEY_DOWN);
    advance(4500);                                /* (it stays where it was read to) */
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Third line"));
    ui_key(UI_KEY_MENU);                          /* Menu again: with the song, said, and back at its line */
    advance(200);
    UC(ui_test_toast() && strstr(ui_test_toast(), "follow the song"));
    advance(600);
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Second line"));
    player_now(g_player, &n);
    int playing = n.playing;
    ui_key(UI_KEY_OK);                            /* Play is the music's, the screen stays */
    advance(200);
    player_now(g_player, &n);
    UC(n.playing != playing && ui_test_lyrics(now, sizeof now) == LF_FOUND);
    ui_key(UI_KEY_OK);
    advance(200);
    ui_key(UI_KEY_MENU_LONG);                     /* quick settings, as anywhere: the lyrics go first */
    advance(400);
    UC(ui_test_lyrics(now, sizeof now) == -2 && ui_list_state(NULL, NULL, NULL) > 0);
    ui_key(UI_KEY_MENU);                          /* (put away: Now Playing) */
    advance(400);
    UC(ui_list_state(NULL, NULL, NULL) == 0);
    UC(uc_menu("Lyrics") == 0);
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND);
    ui_key(UI_KEY_NEXT);                          /* the next song (Aster: no lyrics): the screen is that song's */
    advance(400);
    UC(uc_lyrics_wait(now, sizeof now) == LF_NONE);
    ui_key(UI_KEY_UP);                            /* (nothing to turn through) */
    advance(100);
    UC(ui_test_lyrics(now, sizeof now) == LF_NONE);
    ui_key(UI_KEY_OK);                            /* Play: looked up online (the simulator's made-up answer), kept, shown */
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND);
    ui_key(UI_KEY_BACK);                          /* put away: Now Playing, as it was opened from */
    advance(300);
    UC(ui_test_lyrics(now, sizeof now) == -2 && ui_list_state(NULL, NULL, NULL) == 0);
    UC(uc_menu("Lyrics") == 0);                   /* again: from the card this time */
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND);
    ui_key(UI_KEY_BACK_LONG);                     /* a long Back puts it away too */
    advance(300);
    UC(ui_test_lyrics(now, sizeof now) == -2 && ui_list_state(NULL, NULL, NULL) == 0);
    /* a song with none, and no Wi-Fi: Play puts the screen away and asks for Wi-Fi */
    UC(uc_menu("Lyrics") == 0);
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND);
    ui_key(UI_KEY_NEXT);                          /* (Briar) */
    advance(400);
    UC(uc_lyrics_wait(now, sizeof now) == LF_NONE);
    ww_set(0, UI_WIFI_OFF, "");
    ui_key(UI_KEY_OK);
    advance(400);
    UC(ui_test_lyrics(now, sizeof now) == -2 && ui_list_state(NULL, NULL, NULL) >= 1);   /* (the question) */
    ui_key(UI_KEY_BACK);
    advance(400);
    ww_set(1, UI_WIFI_CONNECTED, "");
    /* from a list, a song that isn't the one playing: read with the wheel, from its first line */
    ui_show("home");
    advance(300);
    uc_open("Songs");
    uc_row(0);                                    /* Amber (Aster is "playing") */
    UC(uc_menu("Lyrics") == 0);
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND && !strcmp(now, "First line"));
    ui_key(UI_KEY_DOWN);
    advance(100);
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Second line"));
    advance(4500);                                /* (it stays where it was read to) */
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, "Second line"));
    ui_key(UI_KEY_MENU);                          /* (Menu: nothing to follow, and it says so; the screen stays) */
    advance(200);
    UC(ui_test_toast() && strstr(ui_test_toast(), "while it plays") && ui_test_lyrics(now, sizeof now) == LF_FOUND);
    UC(ui_test_lyrics_heading() > 0 && ui_test_lyrics_heading() <= 30);   /* (one line) */
    ui_key(UI_KEY_BACK);
    advance(300);
    /* the heading is one line, however long the title and the artist (cut with
     * dots: a long one went on to a second row, over the words): Birch, whose
     * artist's name is too long for a row */
    uc_row(3);
    UC(uc_menu("Lyrics") == 0);
    uc_lyrics_wait(now, sizeof now);
    UC(ui_test_lyrics_heading() > 0 && ui_test_lyrics_heading() <= 30);
    if (ui_test_lyrics_heading() > 30) printf("lyrics: the heading is %d px high\n", ui_test_lyrics_heading());
    ui_key(UI_KEY_BACK);
    advance(300);
    uc_row(0);                                    /* (Amber again) */
    int depth = ui_list_state(NULL, NULL, NULL);
    UC(ui_test_lyrics(now, sizeof now) == -2 && depth == 2);   /* (Songs, as it was opened from) */
    /* the wheel turned faster than the lines slide, in long lyrics: no part of
     * the screen is left without lines while they catch up. (They fell
     * further behind than the lines laid out reached: an empty band where
     * they came from, on the H2; 100 px and more here.) */
    f = fopen("uc-music/Amber.lrc", "w");
    if (f) {
        for (int i = 0; i < 60; i++) fprintf(f, "[00:%02d.%02d]Line %d of the song\n", i / 4, i % 4 * 25, i);
        fclose(f);
    }
    UC(uc_menu("Lyrics") == 0);
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND);
    int gap = 0;
    for (int i = 0; i < 30; i++) {
        ui_key(UI_KEY_DOWN);
        advance(10);
        if (i >= 12 && ui_test_lyrics_gap() > gap) gap = ui_test_lyrics_gap();   /* (well into the lyrics: lines on every side) */
    }
    for (int i = 0; i < 12; i++) {
        ui_key(UI_KEY_UP);
        advance(10);
        if (ui_test_lyrics_gap() > gap) gap = ui_test_lyrics_gap();
    }
    UC(gap >= 0 && gap <= 40);
    if (gap > 40) printf("lyrics, the wheel fast: %d px of the screen without a line\n", gap);
    advance(600);
    UC(ui_test_lyrics_gap() <= 40);
    ui_key(UI_KEY_BACK);
    advance(300);
    remove("uc-music/Amber.lrc");
    /* words alone found online before (Briar, playing), and Wi-Fi: LRCLIB's
     * search is asked for timed ones, which take the page's place and are kept */
    player_now(g_player, &n);
    lyrics_song_t ls = {n.track.path, n.track.artist, n.track.title, n.track.album};
    static const char WORDS[] = "Plain words\nfor this song";
    char search[1200], kept[1100];
    int secs = (int)((n.track.duration_ms + 500) / 1000);
    /* (another song of the artist's first, of the same length, that the search gives for a word of the title: passed over) */
    snprintf(search, sizeof search, "[{\"trackName\":\"%s Rose\",\"artistName\":\"%s\",\"duration\":%d,\"syncedLyrics\":\"[00:00.00]Another song\"},"
             "{\"trackName\":\"%s\",\"artistName\":\"%s\",\"duration\":%d,\"syncedLyrics\":\"[00:00.00]Timed at last\"}]",
             n.track.title, n.track.artist, secs, n.track.title, n.track.artist, secs);
    g_sim_lf_search = search;
    UC(lyrics_store_save("uc-lyrics", &ls, WORDS, sizeof WORDS - 1) == 0);
    ui_show("nowplaying");
    advance(400);
    UC(uc_menu("Lyrics") == 0);
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND);
    for (int i = 0; i < 100 && strcmp(now, "Timed at last"); i++) { usleep(5000); advance(50); ui_test_lyrics(now, sizeof now); }
    UC(!strcmp(now, "Timed at last"));
    lyrics_store_path("uc-lyrics", &ls, "lrc", kept, sizeof kept);
    FILE *k = fopen(kept, "r");
    char got[64] = "";
    if (k) { if (!fgets(got, sizeof got, k)) got[0] = '\0'; fclose(k); }
    UC(!strncmp(got, "[00:00.00]Timed at last", 23));
    ui_key(UI_KEY_BACK);
    advance(300);
    g_sim_lf_search = NULL;
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(400);
}

/* Lyrics without times with a line taller than the page (a verse written as
 * one line): the rows of it that fit, cut above the line at the foot, and the
 * wheel goes down it a row at a time, on to the next line at its end, and
 * back up it from its end. (It was set whole: it ran over "Turn for more" and
 * off the screen, and the rest of it couldn't be read.) */
static void uc_lyrics_long_line(void)
{
    char now[2048], line[1200] = "";
    FILE *f = fopen("uc-music/Amber.lrc", "w");
    for (int i = 0; i < 60; i++) {
        char w[16];
        snprintf(w, sizeof w, "%sword%d", i ? " " : "", i);
        strcat(line, w);
    }
    if (f) { fprintf(f, "A first short line\n%s\nThe last line\n", line); fclose(f); }
    ui_show("home");
    advance(300);
    uc_open("Songs");
    uc_row(0);                                    /* Amber (Aster is "playing") */
    UC(uc_menu("Lyrics") == 0);
    UC(uc_lyrics_wait(now, sizeof now) == LF_FOUND && !strcmp(now, "A first short line"));
    UC(ui_test_lyrics_backdrop() == 0);           /* (its album has no cover: no picture held for one, 150 KB) */
    int hint = 0, skip = -1, foot = ui_test_lyrics_page(&hint, &skip);
    UC(foot > 0 && foot <= hint && skip == 0);
    ui_key(UI_KEY_DOWN);                          /* the long line: from its first row */
    advance(100);
    foot = ui_test_lyrics_page(&hint, &skip);
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, line) && skip == 0);
    UC(foot > 0 && foot <= hint);
    if (foot > hint) printf("lyrics: a long line's page goes to %d px, over its foot at %d\n", foot, hint);
    int rows = 0;
    for (; rows < 40; rows++) {                   /* down it a row at a time, to the next line */
        ui_key(UI_KEY_DOWN);
        advance(100);
        ui_test_lyrics(now, sizeof now);
        if (strcmp(now, line)) break;
        int s2 = -1;
        foot = ui_test_lyrics_page(&hint, &s2);
        UC(s2 == rows + 1 && foot <= hint);
    }
    UC(rows > 0 && rows < 40 && !strcmp(now, "The last line"));
    ui_key(UI_KEY_UP);                            /* back: its last rows */
    advance(100);
    ui_test_lyrics_page(&hint, &skip);
    UC(ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, line) && skip == rows);
    for (int i = 0; i < rows; i++) ui_key(UI_KEY_UP);
    advance(100);
    ui_test_lyrics_page(&hint, &skip);
    UC(skip == 0 && ui_test_lyrics(now, sizeof now) == LF_FOUND && !strcmp(now, line));
    ui_key(UI_KEY_UP);                            /* the line before it: as before */
    advance(100);
    ui_test_lyrics(now, sizeof now);
    UC(!strncmp(now, "A first short line", 18));
    ui_key(UI_KEY_BACK);
    advance(300);
    remove("uc-music/Amber.lrc");
    ui_show("home");
    advance(300);
}

/* Find podcasts' answer coming after Podcasts was closed under it (every
 * level closed at once while it was looked up): it isn't taken, and nothing
 * stays in memory for it. (Taken, a list of its shows, 29 KB, was made
 * again and held until Podcasts was opened and left once more.) */
static _Atomic int g_pod_slow_go;
static long uc_pod_slow_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)url;
    for (int i = 0; i < 400 && !g_pod_slow_go && !flag_get(abort); i++) usleep(5000);
    return snprintf(buf, cap, "{\"resultCount\":1,\"results\":[{\"collectionName\":\"Slow Show\",\"artistName\":\"X\","
                              "\"feedUrl\":\"https://example.com/slow.rss\"}]}");
}
static void uc_pod_search_left(void)
{
    ui_hooks_t hooks = g_hooks;
    hooks.wifi_state = ww_state;
    hooks.wifi_networks = uc_networks;
    hooks.wifi_do = ww_do;
    hooks.radio_ready = ww_ready;
    ui_set_hooks(&hooks);
    ww_set(1, UI_WIFI_CONNECTED, "");
    podsync_set_fetch(uc_pod_slow_fetch);
    mkdir("uc-pods", 0755);
    podsync_start("uc-pods");
    g_pod_slow_go = 0;
    ui_show("podcasts");
    advance(300);
    ui_key(UI_KEY_OK);                            /* Find podcasts */
    advance(200);
    ui_key(UI_KEY_OK);                            /* "a" */
    ui_key(UI_KEY_MENU);                          /* looked up */
    advance(200);
    ui_show("home");                              /* every level closed at once (as the update question's Check for updates does) */
    advance(300);
    UC(ui_list_state(NULL, NULL, NULL) == 1 && ui_test_pod_held() == 0);
    g_pod_slow_go = 1;                            /* the answer comes */
    for (int i = 0; i < 100; i++) { usleep(5000); ui_tick(); advance(20); }
    UC(ui_test_pod_held() == 0);
    if (ui_test_pod_held()) printf("podcasts: %zu bytes held after Podcasts was left\n", ui_test_pod_held());
    podsync_stop();
    ui_set_hooks(&g_hooks);
    ui_show("home");
    advance(300);
}

/* A streamed episode that can't be started says why, once (it showed as
 * stopped, nothing more): no Wi-Fi; then, Play with a network, the server
 * not reached or not one it plays (an address with no server's name in it;
 * here, with no FFmpeg, the latter) */
static const char *uc_toast_says(void)
{
    for (int i = 0; i < 200 && !ui_test_toast(); i++) {
        usleep(5000);
        ui_tick();
        advance(20);
    }
    return ui_test_toast() ? ui_test_toast() : "";
}

static void uc_pod_stream_failed(void)
{
    if (!g_player) return;
    player_episode_t pe = {0};
    snprintf(pe.show, sizeof pe.show, "A Show");
    snprintf(pe.title, sizeof pe.title, "An Episode");
    snprintf(pe.path, sizeof pe.path, "http://:0/an-episode.mp3");
    ui_show("nowplaying");
    advance(4000);                                /* (no message left over) */
    player_radio_net(g_player, 0);
    player_episode_play(g_player, &pe);
    const char *t = uc_toast_says();
    UC(!strcmp(t, "Couldn't play \u201CAn Episode\u201D: no Wi-Fi"));
    if (getenv("UC_DEBUG")) fprintf(stderr, "ui-checks: episode: \"%s\"\n", t);
    advance(4000);                                /* (gone, and not said again) */
    UC(ui_test_toast() == NULL);
    player_radio_net(g_player, 1);
    player_toggle_pause(g_player);                /* Play: tried again */
    t = uc_toast_says();
    UC(!strcmp(t, "Couldn't play \u201CAn Episode\u201D: can't reach the server") ||
       !strcmp(t, "Couldn't play \u201CAn Episode\u201D"));
    if (getenv("UC_DEBUG")) fprintf(stderr, "ui-checks: episode again: \"%s\"\n", t);
    advance(4000);
    ui_show("home");
    advance(300);
}

/* The theme editor's preview follows what's changed (it is drawn only when
 * something it shows changes: it was drawn whole every second): the accent
 * turned with the wheel colours its selection, and back */
static void uc_theme_preview(void)
{
    ui_show("themeedit");                         /* (a new theme, on Accent) */
    advance(300);
    uint32_t was = ui_test_theme_preview();
    ui_key(UI_KEY_OK);                            /* the accent, with the wheel */
    ui_key(UI_KEY_DOWN);
    advance(200);
    uint32_t next = ui_test_theme_preview();
    ui_key(UI_KEY_UP);
    advance(200);
    UC(was && next != was && ui_test_theme_preview() == was);
    ui_key(UI_KEY_OK);
    advance(100);
    ui_show("home");
    advance(300);
}

/* A saved theme changed and changed back (Selection twice) isn't "Not saved": one
 * <Back> leaves the editor (it said "Not saved: press <Back> again" for any change made) */
static void uc_theme_unchanged(void)
{
    int was = 0;
    ui_test_theme(&was);
    ui_show("themeedit");                         /* (a new theme: saved first) */
    advance(300);
    int row = ui_test_row("Save");
    UC(row >= 0);
    if (row < 0) return;
    uc_row(row);
    ui_key(UI_KEY_OK);
    advance(500);
    UC(!strcmp(uc_toast_says(), "Saved, and in use"));
    row = ui_test_row("Selection");
    uc_row(row);
    char before[32];
    snprintf(before, sizeof before, "%s", ui_test_row_meta(row));
    ui_key(UI_KEY_OK);                            /* Pill or Bar, */
    advance(200);
    UC(strcmp(ui_test_row_meta(row), before));
    ui_key(UI_KEY_OK);                            /* ...and back */
    advance(200);
    UC(!strcmp(ui_test_row_meta(row), before));
    int depth = ui_list_state(NULL, NULL, NULL);
    ui_key(UI_KEY_BACK);
    advance(300);
    UC(ui_list_state(NULL, NULL, NULL) == depth - 1);
    /* (gone again, and the theme the checks were in) */
    ui_show("themes");
    advance(300);
    row = ui_test_row("Harbour");
    UC(row >= 0);
    if (row >= 0) {
        uc_row(row);
        ui_key(UI_KEY_MENU);                      /* edit it */
        advance(300);
        row = ui_test_row("Delete this theme");
        UC(row >= 0);
        if (row >= 0) {
            uc_row(row);
            ui_key(UI_KEY_OK);
            ui_key(UI_KEY_OK);
            advance(500);
            UC(!strcmp(uc_toast_says(), "Theme deleted"));
        }
    }
    ui_set_theme(was);
    ui_show("home");
    advance(300);
}

/* A theme whose Home is tiles, 3 across and 2 rows a screen, in the scratch
 * folder: added to the themes before the UI starts (uc_home_tiles uses it) */
#define UC_TILES "Tiles Check"
#define UC_DIAL "Dial Check"
#define UC_DISC "Disc Check"
static void uc_tiles_theme(void)
{
    static theme_t found[UI_MAX_THEMES];
    FILE *f;
    if (mkdir("uc-themes", 0755) || mkdir("uc-themes/" UC_TILES, 0755)) return;
    if ((f = fopen("uc-themes/" UC_TILES "/theme.ini", "w"))) {
        fputs("[theme]\nname = " UC_TILES "\n[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
              "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n", f);
        fclose(f);
    }
    if ((f = fopen("uc-themes/" UC_TILES "/home.layout", "w"))) {
        fputs("[layout]\nformat = 1\n[list]\ntiles = 3\nrows = 2\n", f);
        fclose(f);
    }
    /* ...and lists of albums and Settings laid out apart (uc_kind_layouts); the others as list.layout (none: Fathom's) */
    if ((f = fopen("uc-themes/" UC_TILES "/albums.layout", "w"))) {
        fputs("[layout]\nformat = 1\n[list]\nrows = 3\ngap = 0\ncover = 64\nnumber = yes\n", f);
        fclose(f);
    }
    if ((f = fopen("uc-themes/" UC_TILES "/settings.layout", "w"))) {
        fputs("[layout]\nformat = 1\n[list]\nrows = 8\n", f);
        fclose(f);
    }
    /* ...and a Now Playing that says the volume itself: no pop-up over it (uc_own_volume) */
    if ((f = fopen("uc-themes/" UC_TILES "/nowplaying.layout", "w"))) {
        fputs("[layout]\nformat = 1\n[screen]\nvolume = layout\n[text t]\nx = 10\ny = 10\ntext = {title}\n"
              "[text v]\nx = 10\ny = 60\ntext = vol {volume}\n"
              "[meter m]\nx = 10\ny = 100\nw = 120\nh = 40\nbars = 12\nsegments = 8\nbg = surface\npeak = yes\n"
              "[text pk]\nx = 150\ny = 100\ntext = PREV OFF\ntext.prev_key = PREV ON\n"
              "[dial k]\nx = 260\ny = 150\nsize = 40\nsource = volume\n"
              "[cover c]\nx = 200\ny = 10\nsize = 100\nradius = pill\nspin = 10\n"
              "[text nk]\nx = 150\ny = 130\ntext = NEXT OFF\ntext.next_key = NEXT ON\n"
              "[progress lv]\nx = 10\ny = 190\nw = 120\nh = 4\nsource = level_left\n"
              "[backdrop bd]\nbottom = 30\nopacity = 0\n"
              "[text ly]\nx = 150\ny = 160\nw = 160\ntext = {lyric}\nwhen = lyric\n", f);
        fclose(f);
    }
    /* ...and one whose dial is the song's place, with discs for its lists' pictures (uc_dial_seek) */
    if (!mkdir("uc-themes/" UC_DIAL, 0755)) {
        if ((f = fopen("uc-themes/" UC_DIAL "/theme.ini", "w"))) {
            fputs("[theme]\nname = " UC_DIAL "\n[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                  "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n", f);
            fclose(f);
        }
        if ((f = fopen("uc-themes/" UC_DIAL "/nowplaying.layout", "w"))) {
            fputs("[layout]\nformat = 1\n[text t]\nx = 10\ny = 10\ntext = {title}\n"
                  "[dial d]\nx = 100\ny = 60\nsize = 120\nsource = position\nfrom = 0\nto = 360\n"
                  /* (a picture in one colour, another while seeking: uc_image_state) */
                  "[image h]\nx = 10\ny = 200\nfile = heart.png\ncolor = #FF0000\ncolor.scrubbing = #0000FF\n", f);
            fclose(f);
        }
        FILE *in = fopen(FATHOM_ASSETS_DIR "/themes/heart.png", "rb");
        if (in && (f = fopen("uc-themes/" UC_DIAL "/heart.png", "wb"))) {
            char buf[4096];
            size_t got;
            while ((got = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, got, f);
            fclose(f);
        }
        if (in) fclose(in);
        if ((f = fopen("uc-themes/" UC_DIAL "/list.layout", "w"))) {
            fputs("[layout]\nformat = 1\n[list]\nrows = 4\ncover = 44\ncover_radius = pill\n", f);
            fclose(f);
        }
        /* (its header in the cover's colour: uc_header_art) */
        if ((f = fopen("uc-themes/" UC_DIAL "/header.layout", "w"))) {
            fputs("[layout]\nformat = 1\n[screen]\nheight = 24\nbg = surface\n"
                  "[box band]\nx = 0\ny = 0\nw = 320\nh = 24\nbg = surface\nbg.cover = art\n", f);
            fclose(f);
        }
    }
    /* ...and one whose Albums alone has 4 rows of discs, as large as the other lists' pictures (uc_disc_rows) */
    if (!mkdir("uc-themes/" UC_DISC, 0755)) {
        if ((f = fopen("uc-themes/" UC_DISC "/theme.ini", "w"))) {
            fputs("[theme]\nname = " UC_DISC "\n[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                  "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n", f);
            fclose(f);
        }
        if ((f = fopen("uc-themes/" UC_DISC "/albums.layout", "w"))) {
            fputs("[layout]\nformat = 1\n[list]\nrows = 4\ncover_radius = pill\n", f);
            fclose(f);
        }
    }
    int n = ui_load_themes(FATHOM_ASSETS_DIR, "uc-themes", found, UI_MAX_THEMES);
    for (int i = 0; i < n && g_n_themes < UI_MAX_THEMES; i++)
        if (!strcmp(found[i].name, UC_TILES) || !strcmp(found[i].name, UC_DIAL) || !strcmp(found[i].name, UC_DISC))
            g_themes[g_n_themes++] = found[i];
}

/* A dial of the song's place is at the marker's while seeking, as the times are (it stayed at the
 * song's: nothing moved under the wheel), and back at the song's when the marker is let go; and a
 * list whose pictures are discs ([list] cover_radius = pill) draws them at a size of its own. */
static void uc_dial_seek(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_DIAL)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    player_now_t now;
    ui_set_theme(t);
    uc_cue(0);                                    /* cued, at 0:00 */
    ui_show("nowplaying");
    advance(400);
    player_now(g_player, &now);
    int len = (int)(now.len_ms / 1000);
    UC(len > 5 && ui_test_dial() == 0);
    ui_key(UI_KEY_DOWN);                          /* the marker: 5 s on */
    advance(50);
    UC(len > 5 && ui_test_dial() == 3600 * 5 / len);
    ui_key(UI_KEY_BACK);                          /* let go */
    advance(50);
    UC(ui_test_dial() == 0);
    ui_show("albums");
    advance(400);
    int cover = 0;
    ui_test_rows(NULL, &cover);
    UC(cover == 44);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A list after another whose pictures are as large, with other corners and fewer rows (a theme whose
 * Albums alone has 4 rows of discs): the pictures are made again for the rows there are now. (They
 * were only shaped again, for 7 where 6 had been made: written past their memory, and a row not
 * made yet asked to draw, which stopped the player.) */
static void uc_disc_rows(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_DISC)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    ui_show("albums");
    advance(400);
    int cover = 0, rows = ui_test_rows(NULL, &cover);
    UC(rows == 4 && ui_test_cover_slots() == 6);
    ui_key(UI_KEY_BACK);                          /* the list above it: Fathom's own rows */
    advance(400);
    int cover2 = 0, rows2 = ui_test_rows(NULL, &cover2);
    UC(rows2 > rows && cover2 == cover);
    UC(ui_test_cover_slots() == 0 || ui_test_cover_slots() == rows2 + 2);
    ui_key(UI_KEY_OK);                            /* and into Albums again */
    advance(400);
    UC(ui_test_rows(NULL, NULL) == 4 && ui_test_cover_slots() == 6);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A layout's picture in one colour takes that colour's states (`color.scrubbing`), as texts, bars and dials
 * do: it kept the colour it was built with. Its rows while seeking are not those at rest, and are again
 * once the marker is let go. */
static uint32_t uc_rows_sum(int y0, int y1);
static void uc_image_state(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_DIAL)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    uc_cue(0);
    ui_show("nowplaying");
    advance(400);
    uint32_t rest = uc_rows_sum(196, 236);
    UC(rest != uc_rows_sum(150, 190));            /* (the picture is there: not rows of the ground alone... */
    ui_key(UI_KEY_DOWN);                          /* the marker */
    advance(50);
    UC(uc_rows_sum(196, 236) != rest);
    ui_key(UI_KEY_BACK);                          /* let go */
    advance(50);
    UC(uc_rows_sum(196, 236) == rest);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A header in the cover's colours takes them over a list too, at a new song and after a start: it took them
 * on Now Playing only (the theme's own colour after a start, the last album's after a song, until Now Playing
 * was opened). The header's pixels over Albums before Now Playing has been seen with this song, and after. */
static void uc_header_art(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_DIAL)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);                              /* (its Now Playing made anew: no cover read yet) */
    lib_list_t songs;
    if (library_list(g_lib, LIB_SONGS, 0, &songs) <= 0) { UC(!"songs"); return; }
    int n_songs = songs.n, differ = 0;
    library_list_free(&songs);
    uint32_t first = 0;
    for (int k = 0; k < 6; k++) {                 /* (songs across the library: of several albums) */
        uc_cue(k * (n_songs - 1) / 5);
        ui_show("albums");
        advance(400);
        uint32_t before = uc_rows_sum(0, 20);
        ui_show("nowplaying");
        advance(400);
        ui_show("albums");
        advance(400);
        UC(before == uc_rows_sum(0, 20));
        if (!k) first = before;
        else if (before != first) differ = 1;
    }
    UC(differ);                                   /* (covers of more than one colour among them) */
    uc_cue(0);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A header's `cover` state over a list is the answer its art colours come from: a station playing, its
 * song's cover come while a list is the screen, and the header's `bg.cover = art` takes it; gone, it is
 * the plain ground again. (The state was the picture as Now Playing last drew it: the band stayed plain
 * until Now Playing was opened.) */
static void uc_header_cover(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_DIAL)) t = i;
    UC(t >= 0 && g_player);
    if (t < 0 || !g_player) return;
    ui_set_theme(t);                              /* (its Now Playing made anew: no picture shown) */
    ui_show("albums");
    advance(400);
    static radio_station_t st[1];
    memset(st, 0, sizeof st);
    snprintf(st[0].name, sizeof st[0].name, "Check FM");
    snprintf(st[0].url, sizeof st[0].url, "http://127.0.0.1:9/none");   /* (nothing answers there) */
    player_radio_play(g_player, st, 1, 0);
    ui_tick();
    advance(600);
    uint32_t plain = uc_rows_sum(0, 20);
    static uint16_t red[LIB_ART_LARGE * LIB_ART_LARGE];
    for (size_t i = 0; i < sizeof red / sizeof red[0]; i++) red[i] = 0xF800;
    ui_set_radio_art(red);
    advance(600);
    UC(uc_rows_sum(0, 20) != plain);
    ui_set_radio_art(NULL);
    advance(600);
    UC(uc_rows_sum(0, 20) == plain);
    uc_cue(0);
    advance(4000);                                /* (anything said of the station: gone) */
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* Two themes for what the layouts draw and move (uc_marks, uc_still_under, uc_graph_ground,
 * uc_footer_volume), in the scratch folder as Tiles Check is. Draw Check: its lists on a
 * picture, the playing mark a picture (another paused), Home as tiles with that mark and a
 * line at its edge; a Now Playing that moves (a strip with when = playing, a meter, a
 * turning cover, a long title) and a text that ends before another shown only playing.
 * Draw Check B: a header with a strip that moves while it plays (always, and the pictures
 * of uc_rows_kept differed by its frame), its lists on surface with no
 * picture and a footer that says the volume, Home as tiles with mark = no. */
#define UC_DRAW "Draw Check"
#define UC_DRAW_B "Draw Check B"
static void uc_put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (f) { fputs(text, f); fclose(f); }
}
static void uc_copy(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb"), *out = in ? fopen(to, "wb") : NULL;
    char buf[4096];
    size_t n;
    while (out && (n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
    if (out) fclose(out);
    if (in) fclose(in);
}
static void uc_draw_themes(void)
{
    static theme_t found[UI_MAX_THEMES];
    static const char *const INI = "\nlicence = CC0\nformat = 1\nbase = dark\n[color]\nbg = #101010\nsurface = #303030\n"
                                   "text = #F0F0F0\ntext_muted = #B0B0B0\nselect_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n";
    char ini[512];
#define LT FATHOM_ASSETS_DIR "/../tests/data/themes/Layout Test/"
    if (mkdir("uc-themes/" UC_DRAW, 0755) || mkdir("uc-themes/" UC_DRAW_B, 0755)) return;
    snprintf(ini, sizeof ini, "[theme]\nname = %s%s", UC_DRAW, INI);
    uc_put("uc-themes/" UC_DRAW "/theme.ini", ini);
    uc_copy(LT "dot-play.png", "uc-themes/" UC_DRAW "/play.png");
    uc_copy(LT "dot-pause.png", "uc-themes/" UC_DRAW "/pause.png");
    uc_copy(LT "back.png", "uc-themes/" UC_DRAW "/back.png");
    uc_put("uc-themes/" UC_DRAW "/list.layout", "[layout]\nformat = 1\n[screen]\nbg = surface\nimage = back.png\n"
                                                "[list]\nmark_image = play.png\nmark_paused = pause.png\n");
    uc_put("uc-themes/" UC_DRAW "/home.layout", "[layout]\nformat = 1\n[list]\ntiles = 3\nrows = 2\n"
                                                "mark_image = play.png\nmark_edge = left\n");
    uc_put("uc-themes/" UC_DRAW "/nowplaying.layout",
           "[layout]\nformat = 1\n"
           "[image reel]\nx = 10\ny = 10\nfile = play.png\nframes = 2\nfps = 4\nwhen = playing\n"
           "[meter m]\nx = 10\ny = 40\nw = 120\nh = 40\nbars = 12\n"
           "[cover c]\nx = 200\ny = 10\nsize = 100\nradius = pill\nspin = 10\n"
           "[text t]\nx = 10\ny = 150\nw = 140\noverflow = scroll\ntext = {title} and a long long long long long title\n"
           "[text s]\nright = 10\ny = 120\ntext = ONLY WHILE PLAYING\nwhen = playing\n"
           "[text e]\nx = 10\ny = 120\ntext = {state}\nends_before = s\n");
    snprintf(ini, sizeof ini, "[theme]\nname = %s%s", UC_DRAW_B, INI);
    uc_put("uc-themes/" UC_DRAW_B "/theme.ini", ini);
    uc_copy(LT "dot-play.png", "uc-themes/" UC_DRAW_B "/play.png");
    uc_put("uc-themes/" UC_DRAW_B "/header.layout", "[layout]\nformat = 1\n[text title]\nx = 30\ny = 0\nh = 28\ntext = {screen}\n"
                                                  "[image lamp]\nx = 8\ny = 8\nfile = play.png\nframes = 2\nfps = 4\nwhen = playing\n");
    uc_put("uc-themes/" UC_DRAW_B "/list.layout", "[layout]\nformat = 1\n[screen]\nbg = surface\n[list]\nbottom = 30\n");
    uc_put("uc-themes/" UC_DRAW_B "/footer.layout", "[layout]\nformat = 1\n[screen]\nheight = 30\n[text v]\nx = 10\ny = 4\ntext = vol {volume}\n");
    uc_put("uc-themes/" UC_DRAW_B "/home.layout", "[layout]\nformat = 1\n[list]\ntiles = 3\nrows = 2\nmark = no\nbottom = 30\n");
#undef LT
    int n = ui_load_themes(FATHOM_ASSETS_DIR, "uc-themes", found, UI_MAX_THEMES);
    for (int i = 0; i < n && g_n_themes < UI_MAX_THEMES; i++)
        if (!strcmp(found[i].name, UC_DRAW) || !strcmp(found[i].name, UC_DRAW_B)) g_themes[g_n_themes++] = found[i];
}

/* Song Check: a header that says what plays (uc_song_header): the song, its number only when
 * it has one, its genre only when it has one (these songs have none), the next song's artist,
 * the file and its folder, PLAYING only while it plays, and the clock; lists whose rows that
 * open more are red (uc_opens_more) */
#define UC_SONG "Song Check"
static void uc_song_theme(void)
{
    static theme_t found[UI_MAX_THEMES];
    if (mkdir("uc-themes/" UC_SONG, 0755)) return;
    uc_put("uc-themes/" UC_SONG "/theme.ini", "[theme]\nname = " UC_SONG "\nlicence = CC0\nformat = 1\nbase = dark\n[color]\n"
                                             "bg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                                             "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n");
    uc_put("uc-themes/" UC_SONG "/header.layout",
           "[layout]\nformat = 1\n[text s]\nx = 8\ny = 0\nh = 28\ntext = {screen}\n"
           "[text t]\nx = 100\ny = 0\ntext = {title}\n"
           "[text n]\nx = 100\ny = 14\ntext = No {track}\nwhen = track\n"
           "[text g]\nx = 140\ny = 14\ntext = G {genre}\nwhen = genre\n"
           "[text a]\nx = 140\ny = 0\ntext = N {next_artist}\n"
           "[text f]\nx = 180\ny = 0\ntext = F {file}\n"
           "[text d]\nx = 180\ny = 14\ntext = D {folder}\n"
           "[text p]\nx = 220\ny = 14\ntext = PLAYING\nwhen = playing\n"
           "[text c]\nright = 4\ny = 0\ntext = {clock}\n");
    uc_put("uc-themes/" UC_SONG "/list.layout", "[layout]\nformat = 1\n[list]\ncolor.opens_more = #FF0000\n");
    int n = ui_load_themes(FATHOM_ASSETS_DIR, "uc-themes", found, UI_MAX_THEMES);
    for (int i = 0; i < n && g_n_themes < UI_MAX_THEMES; i++)
        if (!strcmp(found[i].name, UC_SONG)) g_themes[g_n_themes++] = found[i];
}

/* One more: the albums as a grid, three across and two rows (uc_album_grid) */
#define UC_GRID "Grid Check"
static void uc_grid_theme(void)
{
    static theme_t found[UI_MAX_THEMES];
    if (mkdir("uc-themes/" UC_GRID, 0755)) return;
    uc_put("uc-themes/" UC_GRID "/theme.ini", "[theme]\nname = " UC_GRID "\nlicence = CC0\nformat = 1\nbase = dark\n[color]\n"
                                             "bg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                                             "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n");
    uc_put("uc-themes/" UC_GRID "/albums.layout", "[layout]\nformat = 1\n[screen]\nbg = #101010\nbg_to = #000000\n"
                                                 "[list]\ntiles = 3\nrows = 2\n[selection]\nbg = #F0F0F0\nbg_to = #B0B0B0\n");
    int n = ui_load_themes(FATHOM_ASSETS_DIR, "uc-themes", found, UI_MAX_THEMES);
    for (int i = 0; i < n && g_n_themes < UI_MAX_THEMES; i++)
        if (!strcmp(found[i].name, UC_GRID)) g_themes[g_n_themes++] = found[i];
}

/* One more: Home split, its rows and a pane with the cover of what plays (uc_home_pane) */
#define UC_PANE "Pane Check"
static void uc_pane_theme(void)
{
    static theme_t found[UI_MAX_THEMES];
    if (mkdir("uc-themes/" UC_PANE, 0755)) return;
    uc_put("uc-themes/" UC_PANE "/theme.ini", "[theme]\nname = " UC_PANE "\nlicence = CC0\nformat = 1\nbase = dark\n[color]\n"
                                             "bg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                                             "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n");
    uc_put("uc-themes/" UC_PANE "/home.layout", "[layout]\nformat = 1\n[list]\nrows = 7\nmargin_right = 152\n"
                                                "[pane]\nx = 168\ny = 0\nw = 152\nh = 212\nshow = playing\nsize = 120\nname = yes\n");
    int n = ui_load_themes(FATHOM_ASSETS_DIR, "uc-themes", found, UI_MAX_THEMES);
    for (int i = 0; i < n && g_n_themes < UI_MAX_THEMES; i++)
        if (!strcmp(found[i].name, UC_PANE)) g_themes[g_n_themes++] = found[i];
}

/* A theme's place in the list, by its name (-1: none) */
static int uc_theme(const char *name)
{
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, name)) return i;
    return -1;
}

/* Fathom's own themes that are folders: Hifi system, Nocturne, Shell, Side A and
 * Side B come after the four files, by name, as Fathom's own (never edited or deleted), with
 * their folders, and their layouts are used: Side B's lists have seven rows. (Side A is in
 * Fathom's own code only: not in its public copy, nor on a release's card.) */
static void uc_builtin_folders(void)
{
    int a = uc_theme("Side A") >= 0, nb = 8 + a;
    UC(g_n_themes >= nb);
    if (g_n_themes < nb) return;
    UC(!strcmp(g_themes[4].name, "Hifi system") && !strcmp(g_themes[5].name, "Nocturne") && !strcmp(g_themes[6].name, "Shell")
       && (!a || !strcmp(g_themes[7].name, "Side A")) && !strcmp(g_themes[7 + a].name, "Side B"));
    for (int i = 0; i < nb; i++) UC(g_themes[i].builtin && !g_themes[i].file[0]);
    /* (the four files: Fathom's themes folder for their pictures, their layouts named after them) */
    UC(theme_folder(&g_themes[0]) && !strcmp(g_themes[0].own, "studio-mint") && !strcmp(g_themes[3].own, "pixel-pastel"));
    for (int i = 4; i < nb; i++) UC(theme_folder(&g_themes[i]) && g_themes[i].status == THEME_OK);
    for (int i = nb; i < g_n_themes; i++) UC(!g_themes[i].builtin);
    ui_set_theme(uc_theme("Side B"));
    ui_show("albums");
    advance(400);
    int pitch = 0, cover = 0;
    UC(ui_test_rows(&pitch, &cover) == 7 && pitch == 29);   /* ((212 - 4) / 7) */
    ui_set_theme(0);
    ui_show("albums");
    advance(400);
    UC(ui_test_rows(&pitch, &cover) == 5);
}

/* New themes without a restart: the themes' folder is read again each time Settings > Interface >
 * Theme opens. A theme put there meanwhile is listed; one taken away isn't. The one in use taken
 * away stays in use as it was read (its layout's rows, its name in Settings), in none of the rows;
 * broken meanwhile, its row says "can't load", and picking it keeps it as it was. Last, the list is
 * as before (the folder here is the scratch one the other checks' themes are in). */
static void uc_themes_rescan(void)
{
    static const char *const INI = "[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                                   "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n";
    const char *was = g_sim_themes;
    g_sim_themes = "uc-themes";                   /* (what the reload reads here) */
    int n0 = g_n_themes, at = 0, sel = -1, n = 0;
    char ini[512];
    ui_set_theme(0);
    ui_show("themes");
    advance(400);
    UC(ui_theme_count() == n0 && ui_test_row("Arrived") < 0);   /* (read again: the same) */
    /* one put there: listed the next time the page opens */
    mkdir("uc-themes/Arrived", 0755);
    snprintf(ini, sizeof ini, "[theme]\nname = Arrived\nformat = 1\n%s", INI);
    uc_put("uc-themes/Arrived/theme.ini", ini);
    ui_show("themes");
    advance(400);
    UC(ui_theme_count() == n0 + 1 && ui_test_row("Arrived") >= 0);
    UC(ui_list_state(&sel, &n, NULL) && sel == 0 && n == n0 + 2);   /* (the one in use selected; New basic theme) */
    /* ...one taken away: gone from it */
    unlink("uc-themes/Arrived/theme.ini");
    rmdir("uc-themes/Arrived");
    ui_show("themes");
    advance(400);
    UC(ui_theme_count() == n0 && ui_test_row("Arrived") < 0);
    /* the one in use taken away: still in use, as it was (its lists' 3 rows), in none of the rows */
    mkdir("uc-themes/Leaving", 0755);
    snprintf(ini, sizeof ini, "[theme]\nname = Leaving\nformat = 1\n%s", INI);
    uc_put("uc-themes/Leaving/theme.ini", ini);
    uc_put("uc-themes/Leaving/list.layout", "[layout]\nformat = 1\n[list]\nrows = 3\n");
    ui_show("themes");
    advance(400);
    int leaving = ui_test_row("Leaving");
    UC(leaving > 0);
    uc_row(leaving);
    ui_key(UI_KEY_OK);                            /* picked */
    advance(600);
    UC(!strcmp(ui_test_theme(&at), "Leaving") && at == leaving);
    unlink("uc-themes/Leaving/list.layout");
    unlink("uc-themes/Leaving/theme.ini");
    rmdir("uc-themes/Leaving");
    ui_show("themes");
    advance(400);
    UC(ui_test_row("Leaving") < 0 && ui_theme_count() == n0);
    UC(!strcmp(ui_test_theme(&at), "Leaving") && at == -1);
    UC(ui_list_state(&sel, NULL, NULL) && sel == 0);
    int pitch = 0;
    UC(ui_test_rows(&pitch, NULL) == 3);          /* (drawn as before) */
    ui_show("interface");
    advance(400);
    int row = ui_test_row("Theme");
    UC(row >= 0 && !strcmp(ui_test_row_meta(row), "Leaving"));
    ui_show("albums");
    advance(400);
    UC(ui_test_rows(&pitch, NULL) == 3);
    /* the one in use broken meanwhile: "can't load" in its row, still in use as it was */
    mkdir("uc-themes/Breaks", 0755);
    snprintf(ini, sizeof ini, "[theme]\nname = Breaks\nformat = 1\n%s", INI);
    uc_put("uc-themes/Breaks/theme.ini", ini);
    ui_show("themes");
    advance(400);
    int breaks = ui_test_row("Breaks");
    UC(breaks > 0);
    uc_row(breaks);
    ui_key(UI_KEY_OK);
    advance(600);
    UC(!strcmp(ui_test_theme(&at), "Breaks") && at == breaks);
    snprintf(ini, sizeof ini, "[theme]\nname = Breaks\nformat = 1\n%s[shape]\nradius = big\n", INI);
    uc_put("uc-themes/Breaks/theme.ini", ini);
    ui_show("themes");
    advance(400);
    UC(ui_test_row("Breaks") == breaks && !strcmp(ui_test_row_meta(breaks), "can't load"));
    UC(ui_list_state(&sel, NULL, NULL) && sel == breaks);
    ui_key(UI_KEY_OK);                            /* picked again: why it can't, and it stays */
    UC(strstr(uc_toast_says(), "radius = big") != NULL);
    UC(!strcmp(ui_test_theme(&at), "Breaks") && at == breaks);
    advance(4000);
    /* as before */
    unlink("uc-themes/Breaks/theme.ini");
    rmdir("uc-themes/Breaks");
    ui_set_theme(0);
    ui_show("themes");
    advance(400);
    UC(ui_theme_count() == n0 && g_n_themes == n0 && !strcmp(ui_test_theme(&at), g_themes[0].name) && at == 0);
    g_sim_themes = was;
    ui_show("home");
    advance(400);
}

/* A theme with layouts keeps its designer's look: Menu on it in the theme list says so and opens no
 * editor (one without layouts opens it, as before). Where its albums are a grid of covers, Covers in
 * lists turns the songs' part alone on and off (the albums' kept for other themes), and Artist names
 * in Albums' help says the grid shows names only. */
static void uc_theme_designer(void)
{
    static const char *const INI = "[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                                   "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n";
    const char *was = g_sim_themes;
    int covers = settings_get_int("display.covers", UI_COVERS_DEFAULT), at = 0;
    char ini[512];
    g_sim_themes = "uc-themes";
    mkdir("uc-themes/Gridded", 0755);
    snprintf(ini, sizeof ini, "[theme]\nname = Gridded\nformat = 1\n%s", INI);
    uc_put("uc-themes/Gridded/theme.ini", ini);
    uc_put("uc-themes/Gridded/albums.layout", "[layout]\nformat = 1\n[list]\ntiles = 3\nrows = 2\n");
    mkdir("uc-themes/Plain", 0755);
    snprintf(ini, sizeof ini, "[theme]\nname = Plain\nformat = 1\n%s", INI);
    uc_put("uc-themes/Plain/theme.ini", ini);
    ui_set_theme(0);
    ui_show("themes");
    advance(400);
    /* Menu on the one with layouts: why, and no editor */
    int gridded = ui_test_row("Gridded"), plain = ui_test_row("Plain");
    UC(gridded > 0 && plain > 0);
    uc_row(gridded);
    ui_key(UI_KEY_MENU);
    advance(100);
    const char *t = ui_test_toast();
    int designer = t && !strcmp(t, "This theme's look is set by its designer") && ui_test_title() && strstr(ui_test_title(), "Theme");
    UC(designer);
    advance(2500);
    /* ...on one without: the editor */
    uc_row(plain);
    ui_key(UI_KEY_MENU);
    advance(300);
    int edits = ui_test_title() && strstr(ui_test_title(), "Plain");   /* (‹ Plain) */
    UC(edits);
    ui_key(UI_KEY_BACK);
    advance(400);
    /* the grid theme in use: Covers in lists is the songs' part */
    uc_row(ui_test_row("Gridded"));
    ui_key(UI_KEY_OK);
    advance(600);
    UC(!strcmp(ui_test_theme(&at), "Gridded"));
    settings_set_int("display.covers", 1);
    ui_show("interface");
    advance(400);
    int r = ui_test_row("Covers in lists");
    uc_row(r);
    int off = r >= 0 && !strcmp(ui_test_row_meta(r), "Off");
    ui_key(UI_KEY_OK);
    advance(300);
    int songs = settings_get_int("display.covers", 0) == 3 && !strcmp(ui_test_row_meta(r), "Songs");
    ui_key(UI_KEY_OK);
    advance(300);
    int back = settings_get_int("display.covers", 0) == 1 && !strcmp(ui_test_row_meta(r), "Off");
    UC(off && songs && back);
    /* Artist names in Albums: its help says the grid shows names only */
    r = ui_test_row("Artist names in Albums");
    uc_row(r);
    ui_key(UI_KEY_MENU);
    advance(100);
    t = ui_test_toast();
    int help = t && strstr(t, "album grid shows names only") != NULL;
    UC(help);
    if (!(designer && edits && off && songs && back && help))
        printf("theme designer: designer %d, edits %d, covers off %d songs %d back %d, artists help %d\n", designer, edits, off,
               songs, back, help);
    advance(8000);
    /* as before */
    unlink("uc-themes/Gridded/albums.layout");
    unlink("uc-themes/Gridded/theme.ini");
    rmdir("uc-themes/Gridded");
    unlink("uc-themes/Plain/theme.ini");
    rmdir("uc-themes/Plain");
    settings_set_int("display.covers", covers);
    ui_set_theme(0);
    ui_show("themes");
    advance(400);
    g_sim_themes = was;
    ui_show("home");
    advance(400);
}

/* A theme's own preview ([theme] preview) in Settings > Interface > Theme: shown at the right while its row is
 * selected (another theme's in its place as the selection moves to it), none on a theme without one (Fathom's
 * own) or with one too large, and none once the list is left */
static void uc_theme_list_preview(void)
{
    static const char *const INI = "[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\ntext_muted = #B0B0B0\n"
                                   "select_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n";
    static const char *const NAMES[] = {"Pictured A", "Pictured B", "Pictured Large"};
#define LT FATHOM_ASSETS_DIR "/../tests/data/themes/Layout Test/"
    static const char *const FROM[] = {LT "dot-play.png", LT "knob.png", LT "back.png"};
#undef LT
    const char *was = g_sim_themes;
    g_sim_themes = "uc-themes";
    int n0 = g_n_themes, x, y, w, h;
    char ini[512], dir[96], path[128];
    for (int i = 0; i < 3; i++) {
        snprintf(dir, sizeof dir, "uc-themes/%s", NAMES[i]);
        mkdir(dir, 0755);
        snprintf(ini, sizeof ini, "[theme]\nname = %s\nformat = 1\npreview = preview.png\n%s", NAMES[i], INI);
        snprintf(path, sizeof path, "%s/theme.ini", dir);
        uc_put(path, ini);
        snprintf(path, sizeof path, "%s/preview.png", dir);
        uc_copy(FROM[i], path);
    }
    ui_set_theme(0);
    ui_show("themes");
    advance(400);
    UC(ui_theme_count() == n0 + 3);
    UC(ui_test_theme_list_preview(NULL, NULL, NULL, NULL) == 0);   /* (Fathom's own, in use: none, the list as it was) */
    int a = ui_test_row("Pictured A"), b = ui_test_row("Pictured B"), large = ui_test_row("Pictured Large");
    UC(a > 0 && b > 0 && large > 0);
    uc_row(a);
    UC(ui_test_theme_list_preview(&x, &y, &w, &h) == 1 && w == 12 && h == 12 && x == UI_W - (12 + 8) - 6);
    printf("theme list preview: %dx%d at %d,%d\n", w, h, x, y);
    uc_row(b);                                   /* (the next theme's in its place) */
    UC(ui_test_theme_list_preview(NULL, NULL, &w, &h) == 1 && w == 14 && h == 14);
    uc_row(large);                               /* (320 x 212: over 160 x 120, not shown) */
    UC(ui_test_theme_list_preview(NULL, NULL, NULL, NULL) == 0);
    uc_row(a);
    UC(ui_test_theme_list_preview(NULL, NULL, NULL, NULL) == 1);
    uc_row(0);
    UC(ui_test_theme_list_preview(NULL, NULL, NULL, NULL) == 0);
    uc_row(a);
    ui_show("home");                             /* (the list left: none) */
    advance(400);
    UC(ui_test_theme_list_preview(NULL, NULL, NULL, NULL) == 0);
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "uc-themes/%s/theme.ini", NAMES[i]);
        unlink(path);
        snprintf(path, sizeof path, "uc-themes/%s/preview.png", NAMES[i]);
        unlink(path);
        snprintf(dir, sizeof dir, "uc-themes/%s", NAMES[i]);
        rmdir(dir);
    }
    ui_show("themes");
    advance(400);
    UC(ui_theme_count() == n0);
    g_sim_themes = was;
    ui_show("home");
    advance(400);
}

/* EQs have names of their own: New EQ asks for one ("My EQ", "My EQ 2" ... to keep or type
 * over) before making it, and Back there makes none; the editor's first row renames it, not
 * into another's name, and every output that had it chosen follows. */
static int uc_eq_has(const char *name) { return sim_eq_find(name) >= 0; }
static int uc_sel(void);
static void uc_eq_new(void)                       /* from Settings > Sound: EQ, New EQ */
{
    ui_show("sound");
    advance(300);
    ui_key(UI_KEY_OK);                            /* EQ: Off, the profiles, New EQ */
    advance(400);
    uc_row(1 + g_sim_eq_n);
    ui_key(UI_KEY_OK);
    advance(400);
}

static void uc_eq_names(void)
{
    int n0 = g_sim_eq_n;
    uc_eq_new();
    int asked = strstr(ui_test_title(), "New EQ") != NULL && !strcmp(ui_test_entry(NULL), "My EQ");
    UC(asked);
    ui_key(UI_KEY_MENU);                          /* kept as it is */
    advance(400);
    int made = uc_eq_has("My EQ") && g_sim_eq_n == n0 + 1 && strstr(ui_test_title(), "My EQ") != NULL;
    UC(made);
    ui_key(UI_KEY_BACK);                          /* the EQ list: on the new one */
    advance(400);
    int on_new = uc_sel() == ui_test_row("My EQ") && uc_sel() > 0;
    UC(on_new);
    if (!on_new) printf("eq new: list on row %d, My EQ is row %d\n", uc_sel(), ui_test_row("My EQ"));
    uc_eq_new();
    int second = !strcmp(ui_test_entry(NULL), "My EQ 2");
    UC(second);
    ui_key(UI_KEY_MENU);
    advance(400);
    settings_set("eq.headphones", "My EQ 2");     /* (chosen for an output: it follows the rename) */
    uc_row(0);                                    /* the editor's name row */
    ui_key(UI_KEY_OK);
    advance(400);
    int renaming = strstr(ui_test_title(), "EQ name") != NULL && !strcmp(ui_test_entry(NULL), "My EQ 2");
    UC(renaming);
    ui_key(UI_KEY_BACK);                          /* "My EQ": the first's name */
    ui_key(UI_KEY_BACK);
    advance(300);
    ui_key(UI_KEY_MENU);
    advance(400);
    int refused = strstr(ui_test_title(), "EQ name") != NULL && uc_eq_has("My EQ 2");
    UC(refused);
    ui_key(UI_KEY_OK);                            /* a letter more: free */
    advance(300);
    char typed[64];
    snprintf(typed, sizeof typed, "%s", ui_test_entry(NULL));
    ui_key(UI_KEY_MENU);
    advance(400);
    int renamed = !uc_eq_has("My EQ 2") && uc_eq_has(typed) && strstr(ui_test_title(), typed) != NULL &&
                  !strcmp(settings_get("eq.headphones", ""), typed);
    UC(renamed);
    int before = g_sim_eq_n;
    uc_eq_new();
    for (int i = 0; i < 12 && strstr(ui_test_title(), "New EQ"); i++) { ui_key(UI_KEY_BACK); advance(150); }
    int cancelled = g_sim_eq_n == before && !strstr(ui_test_title(), "New EQ");
    UC(cancelled);
    if (!asked || !made || !second || !renaming || !refused || !renamed || !cancelled)
        printf("eq names: asked %d, made %d, second %d, renaming %d, refused %d, renamed %d (%s), cancelled %d; title %s\n",
               asked, made, second, renaming, refused, renamed, typed, cancelled, ui_test_title());
    g_sim_eq_n = n0;                              /* (the simulator's profiles as they were) */
    settings_set("eq.headphones", "");
    ui_show("home");
    advance(300);
}

/* The library's lists go round (display.wrap, on by default): in Albums (as Home opens it), a
 * slow click past the last row goes to the first and back past the first to the last; a fast
 * spin stops at the end, and a slow click after it goes round. Home doesn't, nor an album's
 * songs; with the setting off, Albums doesn't either. */
static int uc_sel(void)
{
    int sel = -1;
    ui_list_state(&sel, NULL, NULL);
    return sel;
}

static void uc_wrap(void)
{
    int n = 0;
    ui_show("home");
    advance(400);
    uc_row(0);
    advance(300);
    ui_key(UI_KEY_UP);                            /* Home: held at its first row */
    advance(300);
    int home = uc_sel();
    UC(home == 0);
    ui_show("albums");
    advance(400);
    uc_row(0);
    UC(ui_list_state(NULL, &n, NULL) && n > 3);
    advance(300);
    ui_key(UI_KEY_UP);                            /* back past the first: the last */
    advance(300);
    int up = uc_sel();
    UC(up == n - 1);
    ui_key(UI_KEY_DOWN);                          /* on past the last: the first */
    advance(300);
    int down = uc_sel();
    UC(down == 0);
    for (int i = 0; i < n + 60; i++) {            /* a fast spin, longer than the list: it stops at the end */
        ui_key(UI_KEY_DOWN);
        advance(20);
    }
    int spun = uc_sel();
    UC(spun == n - 1);
    advance(1000);                                /* (the letter gone) */
    ui_key(UI_KEY_DOWN);                          /* ...and a slow click after it goes round */
    advance(300);
    int after = uc_sel();
    UC(after == 0);
    ui_key(UI_KEY_OK);                            /* an album's songs: held at their ends */
    advance(600);
    uc_row(0);
    advance(300);
    ui_key(UI_KEY_UP);
    advance(300);
    int songs = uc_sel();
    UC(songs == 0);
    ui_key(UI_KEY_BACK);
    advance(600);
    settings_set_int("display.wrap", 0);          /* off: Albums' ends hold too */
    uc_row(0);
    advance(300);
    ui_key(UI_KEY_UP);
    advance(300);
    int held = uc_sel();
    UC(held == 0);
    settings_set_int("display.wrap", UI_WRAP_DEFAULT);
    if (home != 0 || up != n - 1 || down != 0 || spun != n - 1 || after != 0 || songs != 0 || held != 0)
        printf("wrap: Home %d; Albums (%d) up from the first %d, down from the last %d, spun %d, then %d; "
               "an album's songs %d; off %d\n", home, n, up, down, spun, after, songs, held);
    ui_show("home");
    advance(300);
}


/* A theme's footer (Shell's) stays in front of the list: a forward slide brought the list
 * to the front, over it, and it was left hidden there (seen only for a moment as lists slid
 * back). Into Albums and out, to Now Playing and back: in front each time; not on Now Playing. */
static void uc_footer_stays(void)
{
    int shell = uc_theme("Shell");
    UC(shell >= 0);
    if (shell < 0) return;
    ui_set_theme(shell);
    ui_show("albums");                            /* (Home, then Albums opened from it) */
    advance(400);
    int first = ui_test_footer();
    UC(first == 1);
    ui_key(UI_KEY_BACK);                          /* back to Home: the lists slide back */
    advance(600);
    int back = ui_test_footer();
    UC(back == 1 && !strcmp(ui_test_title(), "Fathom"));
    ui_key(UI_KEY_OK);                            /* into Albums again: they slide forward */
    advance(600);
    int forward = ui_test_footer();
    UC(forward == 1 && strstr(ui_test_title(), "Albums") != NULL);
    ui_key(UI_KEY_BACK);
    advance(600);
    ui_key(UI_KEY_OK);
    advance(600);
    int again = ui_test_footer();
    UC(again == 1);
    ui_key(UI_KEY_BACK_LONG);                     /* Now Playing */
    advance(600);
    int np = ui_test_footer();
    UC(np == -1 || np == 2);                      /* (hidden, or under Now Playing as it slid in) */
    ui_key(UI_KEY_BACK_LONG);                     /* ...and back to the list */
    advance(600);
    int out = ui_test_footer();
    UC(out == 1);
    if (first != 1 || back != 1 || forward != 1 || again != 1 || (np != -1 && np != 2) || out != 1)
        printf("footer: in Albums %d, back %d, forward %d, forward again %d, on Now Playing %d, back from it %d (title %s)\n",
               first, back, forward, again, np, out, ui_test_title());
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A text of one line in a box of its own height (h, valign) that is a little
 * lower than the font's line (Side B's artist and album, between the label's
 * lines): it stays still. It fitted across, but not quite the box's height, and
 * scrolling (overflow = scroll) moved it up and down, out of sight at times. */
static uint32_t uc_rows_sum(int y0, int y1)
{
    lv_obj_update_layout(lv_screen_active());
    lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    if (!img) return 0;
    uint32_t sum = 2166136261u;
    for (int y = y0; y < y1; y++) {
        const uint8_t *row = img->data + (size_t)y * img->header.stride;
        for (int x = 0; x < UI_W * 2; x++) sum = (sum ^ row[x]) * 16777619u;
    }
    lv_draw_buf_destroy(img);
    return sum;
}

static void uc_still_lines(void)
{
    ui_set_theme(uc_theme("Side B"));
    ui_show("nowplaying");
    advance(400);
    uint32_t first = uc_rows_sum(28 + 42, 28 + 87);   /* (the artist's and the album's rows, at rest) */
    ui_key(UI_KEY_BRIGHTER);                      /* (a key: a second later, long texts scroll) */
    ui_key(UI_KEY_DIMMER);
    int moved = 0;
    for (int i = 0; i < 12; i++) {
        for (int k = 0; k < 2; k++) { advance(250); }
        ui_tick_1s();
        if (uc_rows_sum(28 + 42, 28 + 87) != first) moved++;
    }
    UC(first && moved == 0);
    if (moved) printf("still lines: the artist's or album's rows changed in %d of 12 looks\n", moved);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A Now Playing that shows the volume itself ([screen] volume = layout): turning
 * the volume there brings no pop-up, and its {volume} says the new one; on a list
 * the pop-up shows as ever, and in a theme without it, over Now Playing too */
static void uc_own_volume(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_TILES)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    ui_show("nowplaying");
    advance(400);
    ui_volume(30, 100, -3500, "-35.0 dB", 1);
    advance(50);
    UC(!ui_test_level_shown());
    UC(ui_test_np_text("vol 30"));
    UC(ui_test_dial() == -1350 + 2700 * 30 / 100);   /* (a dial: -135 to 135 degrees, at every step) */
    ui_volume(31, 100, -3450, "-34.5 dB", 0);
    advance(50);
    UC(ui_test_dial() == -1350 + 2700 * 31 / 100);
    ui_volume(30, 100, -3500, "-35.0 dB", 0);
    advance(50);
    ui_show("albums");
    advance(400);
    ui_volume(31, 100, -3450, "-34.5 dB", 1);
    advance(50);
    UC(ui_test_level_shown());
    advance(1500);                                /* (gone again) */
    ui_set_theme(0);
    ui_show("nowplaying");
    advance(400);
    ui_volume(32, 100, -3400, "-34.0 dB", 1);
    advance(50);
    UC(ui_test_level_shown());                    /* (Fathom's own Now Playing: the pop-up) */
    advance(1500);
    ui_volume(60, 100, -2000, NULL, 0);
    ui_show("home");
    advance(400);
}

/* A spectrum meter on Now Playing ([meter]): lit while it plays, nothing lit
 * paused; measured only while it shows; and, without the pictures' sample,
 * from what the player really plays (the engine's bands, on its null output) */
static void uc_meter(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_TILES)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    ui_show("albums");
    advance(300);
    UC(!ui_test_meter_on());                      /* (a list: nothing measured) */
    ui_show("nowplaying");
    advance(300);
    UC(ui_test_meter_on());
    UC(ui_test_backdrop() >= 1);                  /* (its backdrop, unseen at opacity 0): the cover blurred, made */
    player_pause(g_player, 0);
    ui_tick_1s();                                 /* (the screen learns it plays: as each second) */
    advance(400);
    UC(ui_test_meter_level() > 150);              /* (the sample: 214 at most) */
    /* the music's level too ([progress] source = level_left): risen to the sample's in under a second */
    UC(ui_test_level_on());
    advance(800);
    UC(ui_test_music_level(1) == 76 && ui_test_music_level(0) == 72);
    player_pause(g_player, 1);
    ui_tick_1s();
    advance(1500);
    UC(ui_test_meter_level() == 0);               /* (paused: all fallen) */
    UC(ui_test_music_level(1) == 0);
    /* the engine's own: what plays (the sample library's songs, decoded), measured */
    ui_test_meter(NULL);
    player_pause(g_player, 0);
    int lit = 0;
    ui_tick_1s();
    for (int i = 0; i < 40 && !lit; i++) {       /* (its output plays out in real time, not the checks' fast one) */
        struct timespec nap = {0, 50 * 1000 * 1000};
        nanosleep(&nap, NULL);
        advance(50);
        lit = ui_test_meter_level() > 0 && ui_test_music_level(0) > 0;
    }
    UC(lit);
    if (!lit) printf("meter: nothing measured from what plays (bands %d, level %d)\n", ui_test_meter_level(), ui_test_music_level(0));
    player_pause(g_player, 1);
    ui_test_meter(SIM_METER);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
    UC(!ui_test_meter_on());
    UC(!ui_test_level_on());
    UC(ui_test_backdrop() == -1);                 /* (Fathom's own Now Playing: none, its pixels gone) */
}

/* {lyric} and {lyric_next} (Tiles Check's Now Playing shows the one): the line sung where the song is,
 * from its .lrc (the worker's: real time); nothing before the first line, nor once the last has had the
 * lines' average gap (3 s, the least); not followed with a theme that shows none */
static const char *uc_lyric_at(int ms)
{
    player_now_t n;
    player_now(g_player, &n);
    for (int i = 0; i < 100 && abs((int)n.pos_ms - ms) > 300; i++) {   /* (once the engine has started: real time) */
        player_seek_by(g_player, ms - (int)n.pos_ms);
        player_tick(g_player);
        usleep(20000);
        advance(20);
        player_now(g_player, &n);
    }
    advance(300);
    return ui_test_lyric_line(0);
}

static void uc_lyric_line(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_TILES)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    uc_cue(0);                                    /* (the song cued: its lyrics beside it, as a .lrc) */
    player_now_t n;
    player_now(g_player, &n);
    char lrc[1100];
    snprintf(lrc, sizeof lrc, "%s", n.track.path);
    char *dot = strrchr(lrc, '.');
    if (dot) snprintf(dot, sizeof lrc - (size_t)(dot - lrc), ".lrc");
    FILE *f = fopen(lrc, "w");
    if (f) { fputs("[00:01.00]First line\n[00:04.00]Second line\n[00:07.00]Third line\n", f); fclose(f); }
    ui_set_theme(t);
    ui_show("nowplaying");
    const char *now = uc_lyric_at(5000);
    for (int i = 0; i < 200 && now && strcmp(now, "Second line"); i++) {   /* (read by the worker) */
        usleep(5000);
        advance(100);
        now = ui_test_lyric_line(0);
    }
    UC(now && !strcmp(now, "Second line") && !strcmp(ui_test_lyric_line(1), "Third line"));
    now = uc_lyric_at(500);
    UC(now && !now[0] && !ui_test_lyric_line(1)[0]);   /* (before the first line) */
    now = uc_lyric_at(8000);
    UC(now && !strcmp(now, "Third line") && !ui_test_lyric_line(1)[0]);
    now = uc_lyric_at(11000);
    UC(now && !now[0]);                           /* (the last line's 3 s over) */
    remove(lrc);
    ui_set_theme(0);
    advance(200);
    UC(ui_test_lyric_line(0) == NULL);           /* (Fathom's own: no line followed) */
}

static int frame(const char *dir, const char *name);   /* (below: a picture of the screen) */

static lv_draw_buf_t *uc_screen(void);

/* Two sets of rows kept (rows_build): in a theme whose Home has rows of its own,
 * Home and a list each shown again from the set kept for it, drawn as a set made
 * afresh (the theme applied again drops them) draws it: the screen and each row. */
/* The fonts' tables of character pairs (fonts.c) don't pile up: the font sets are kept for
 * the session, and each table with its font (20 KB), so every theme tried added its fonts'
 * (1-3 MB once all of them had been chosen). Given back at each change of theme: what
 * they hold after all the themes is about what one theme's fonts make. */
static void uc_font_pairs(void)
{
    int was = 0;
    ui_test_theme(&was);
    size_t most = 0;
    for (int t = 0; t < g_n_themes; t++) {
        ui_set_theme(t);
        ui_show("albums"); advance(300);
        ui_show("home"); advance(300);
        size_t b = ui_font_pairs_bytes();
        if (b > most) most = b;
        if (getenv("UC_DEBUG")) fprintf(stderr, "ui-checks: theme %d: font pairs %zu bytes\n", t, b);
    }
    UC(most > 0 && most <= 512 * 1024);   /* (piled up, all the themes' made over 2 MB) */
    ui_set_theme(was);
    advance(300);
}

static void uc_rows_kept(void)
{
    static char da[16384], db[16384];
    int bad = 0, reused0 = ui_test_rows_reused();
    for (int t = 0; t < g_n_themes; t++) {
        ui_set_theme(t);
        for (int which = 0; which < 3; which++) {            /* 0: Albums shown again; 1: Home; 2: Songs (each row's length) */
            const char *list = which == 2 ? "songs" : "albums";
            ui_show("home"); advance(300);
            ui_show(list); advance(300);
            ui_show("home"); advance(300);
            if (which != 1) ui_show(list);
            advance(300);
            lv_draw_buf_t *a = uc_screen();
            ui_test_rows_dump(da, sizeof da);
            ui_set_theme(t);                                  /* (afresh: the same place) */
            advance(1);                                       /* (before the selected row's marquee: 1 s after the last key) */
            lv_draw_buf_t *b = uc_screen();
            ui_test_rows_dump(db, sizeof db);
            int tiles = (which == 1 && ui_test_tiles(NULL, NULL, NULL) > 0) ||   /* (Home as tiles: its rows hidden, unused; */
                        (which == 0 && ui_test_grid(NULL, NULL, NULL, NULL, NULL, NULL) > 0);   /* the albums' grid's too) */
            int same = a && b && a->header.w == b->header.w && a->header.h == b->header.h && (tiles || !strcmp(da, db));
            for (uint32_t y = 0; same && y < a->header.h; y++)   /* (pixels: a row's padding is anything) */
                same = !memcmp(a->data + y * a->header.stride, b->data + y * b->header.stride, (size_t)a->header.w * 2);
            if (!same && bad++ < 4) {
                printf("rows kept: %s in %s differs from a set made afresh (%ux%u/%u, %ux%u/%u, dumps %s)\n", which == 1 ? "Home" : which ? "Songs" : "Albums", g_themes[t].name,
                       a ? a->header.w : 0, a ? a->header.h : 0, a ? a->header.stride : 0, b ? b->header.w : 0, b ? b->header.h : 0, b ? b->header.stride : 0,
                       strcmp(da, db) ? "differ" : "same");
                if (strcmp(da, db)) printf("kept:\n%s\nafresh:\n%s\n", da, db);
                if (getenv("FATHOM_SIM_ROWS_SHOT") && a && b) {
                    long n = 0, y0 = -1, y1 = -1;
                    for (uint32_t y = 0; y < a->header.h; y++)
                        for (uint32_t x = 0; x < a->header.w; x++)
                            if (((uint16_t *)(void *)(a->data + y * a->header.stride))[x] != ((uint16_t *)(void *)(b->data + y * b->header.stride))[x]) {
                                n++; if (y0 < 0) y0 = y; y1 = y;
                            }
                    printf("  %ld pixels differ, rows %ld to %ld\n", n, y0, y1);
                }
            }
            UC(same);
            if (a) lv_draw_buf_destroy(a);
            if (b) lv_draw_buf_destroy(b);
        }
    }
    int reused = ui_test_rows_reused() - reused0;
    UC(reused > 0);                                           /* (themes with a Home of their own: shown again) */
    printf("rows kept: %d sets shown again\n", reused);
    /* made ahead: a theme just applied, Home at rest a while, the first list opened
     * shows a set already made (no set made then), drawn as one made afresh */
    int ahead = 0, firsts = 0;
    for (int t = 0; t < g_n_themes; t++) {
        ui_set_theme(t);
        ui_show("home");
        int made0 = ui_test_rows_made_ahead();
        advance(2500);                                        /* (nothing pressed: ROWS_AHEAD_MS and the timer's step) */
        if (ui_test_rows_made_ahead() == made0) continue;     /* (Home and lists alike: nothing to make) */
        ahead++;
        int m0 = ui_test_rows_made();
        ui_show("albums");
        advance(300);
        int none_made = ui_test_rows_made() == m0;   /* (shown from the set made ahead, or the one there) */
        UC(none_made);
        if (!none_made) printf("rows made ahead: in %s, the first list made its rows\n", g_themes[t].name);
        firsts += none_made;
        lv_draw_buf_t *a = uc_screen();
        ui_test_rows_dump(da, sizeof da);
        ui_set_theme(t);
        advance(1);
        lv_draw_buf_t *b = uc_screen();
        ui_test_rows_dump(db, sizeof db);
        int same = a && b && a->header.w == b->header.w && a->header.h == b->header.h && !strcmp(da, db);
        for (uint32_t y = 0; same && y < a->header.h; y++)
            same = !memcmp(a->data + y * a->header.stride, b->data + y * b->header.stride, (size_t)a->header.w * 2);
        UC(same);
        if (!same) printf("rows made ahead: Albums in %s differs from a set made afresh\n", g_themes[t].name);
        if (a) lv_draw_buf_destroy(a);
        if (b) lv_draw_buf_destroy(b);
    }
    UC(ahead > 0);
    printf("rows made ahead: in %d themes, the first list made no rows in %d\n", ahead, firsts);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A song for uc_rows_move: a second of sound, and cover.jpg in it if `cover` */
static int uc_song_short(const char *file, const char *title, const char *artist, const char *album, int no, int cover)
{
    char path[96], num[8];
    snprintf(path, sizeof path, "uc-music/%s.flac", file);
    snprintf(num, sizeof num, "%d", no);
    FLAC__StreamEncoder *e = FLAC__stream_encoder_new();
    FLAC__stream_encoder_set_channels(e, 2);
    FLAC__stream_encoder_set_bits_per_sample(e, 16);
    FLAC__stream_encoder_set_sample_rate(e, 44100);
    FLAC__StreamMetadata *m[2];
    int nm = 0;
    m[nm] = FLAC__metadata_object_new(FLAC__METADATA_TYPE_VORBIS_COMMENT);
    const char *kv[][2] = {{"TITLE", title}, {"ARTIST", artist}, {"ALBUM", album}, {"TRACKNUMBER", num}};
    for (int k = 0; k < 4; k++) {
        FLAC__StreamMetadata_VorbisComment_Entry en;
        FLAC__metadata_object_vorbiscomment_entry_from_name_value_pair(&en, kv[k][0], kv[k][1]);
        FLAC__metadata_object_vorbiscomment_append_comment(m[nm], en, false);
    }
    nm++;
    if (cover) {
        FILE *f = fopen(FATHOM_ASSETS_DIR "/../tests/data/covers/cover.jpg", "rb");   /* (the checks run in a scratch folder) */
        static unsigned char jpg[1 << 20];
        size_t len = f ? fread(jpg, 1, sizeof jpg, f) : 0;
        if (f) fclose(f);
        if (len) {
            m[nm] = FLAC__metadata_object_new(FLAC__METADATA_TYPE_PICTURE);
            m[nm]->data.picture.type = FLAC__STREAM_METADATA_PICTURE_TYPE_FRONT_COVER;
            FLAC__metadata_object_picture_set_mime_type(m[nm], "image/jpeg", true);
            FLAC__metadata_object_picture_set_data(m[nm], jpg, (FLAC__uint32)len, true);
            nm++;
        }
    }
    FLAC__stream_encoder_set_metadata(e, m, (unsigned)nm);
    int ok = FLAC__stream_encoder_init_file(e, path, NULL, NULL) == FLAC__STREAM_ENCODER_INIT_STATUS_OK;
    if (ok) {
        static FLAC__int32 pcm[2 * 4410];
        for (int i = 0; i < 4410; i++) pcm[2 * i] = pcm[2 * i + 1] = (FLAC__int32)(3277 * sin(2 * M_PI * 440 * i / 44100.0));
        for (int i = 0; i < 10; i++) FLAC__stream_encoder_process_interleaved(e, pcm, 4410);
        FLAC__stream_encoder_finish(e);
    }
    FLAC__stream_encoder_delete(e);
    for (int k = 0; k < nm; k++) FLAC__metadata_object_delete(m[k]);
    return ok ? 0 : -1;
}

/* The screen as it is drawn now, RGB565 (NULL: none) */
static lv_draw_buf_t *uc_screen(void)
{
    lv_obj_update_layout(lv_screen_active());
    return lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
}

/* Rows moved with what they show (rows_move): a list turned this way and that,
 * fast and slow, is drawn as it would be with every row filled again. In every
 * theme, in Albums (covers: every other album has one, the rest a plain
 * square), Songs (the playing one marked, covers in themes that show them) and
 * Artists. Last of the checks: it adds 36 songs to the library. */
/* Search on a thread of its own, as the H2 has it (ui_search_worker_start):
 * the answer shown is the one for all that's typed, however the letters and
 * the answers cross, and <Menu> to the results waits for one on its way.
 * (On the UI's thread each letter froze the H2's wheel for 0.4-0.5 s with
 * 50,000 songs, 2026-12-06.) */
static int uc_search_count(const char *q)
{
    lib_search_t r;
    int n = library_search(g_lib, q, &r);
    library_search_free(&r);
    return n;
}

static int uc_search_rows_become(int rows)
{
    for (int i = 0; i < 300; i++) {               /* (the thread's own time: real time, up to 3 s) */
        int n = 0;
        ui_list_state(NULL, &n, NULL);
        if (n == rows) return 1;
        usleep(10000);
        advance(20);
    }
    return 0;
}

static void uc_search_thread(void)
{
    setenv("FATHOM_SIM_SEARCH", "d", 1);
    ui_show("search");                            /* (searched here: no thread yet) */
    advance(400);
    int n0 = 0;
    ui_list_state(NULL, &n0, NULL);
    UC(uc_search_count("d") > 0 && n0 == 1 + uc_search_count("d"));
    ui_search_worker_start();
    for (int i = 0; i < 'u' - 'e'; i++) ui_key(UI_KEY_DOWN);   /* (the wheel on e) */
    ui_key(UI_KEY_OK);                            /* "du": searched on the thread */
    UC(ty_is("du", 2));
    UC(uc_search_rows_become(1 + uc_search_count("du")));
    UC(uc_search_count("du") < uc_search_count("d"));
    ui_key(UI_KEY_UP);
    ui_key(UI_KEY_UP);
    ui_key(UI_KEY_OK);                            /* "dus", */
    ui_key(UI_KEY_MENU);                          /* and to the results at once: those of "dus" */
    int sel = 0, n = 0;
    ui_list_state(&sel, &n, NULL);
    UC(ty_is("dus", 3) && n == 1 + uc_search_count("dus") && sel == 1);
    /* a scan that finds a song while the results are open: they're the library's
     * new ones as soon as the lists are read again, not after the thread's answer */
    int before = uc_search_count("dus");
    UC(!uc_song_short("sr001", "Dusty Lanes", "Search Thread", "Search Sessions", 1, 0));
    UC(library_scan(g_lib, "uc-music", NULL, NULL) > 0);
    ui_library_changed();
    ui_list_state(NULL, &n, NULL);
    UC(uc_search_count("dus") == before + 1 && n == 1 + before + 1);
    ui_key(UI_KEY_BACK);                          /* (up to the typing row) */
    ui_key(UI_KEY_OK);                            /* (the letters again) */
    for (int i = 0; i < 3; i++) ui_key(UI_KEY_BACK);   /* all deleted, quickly: no results, at once */
    ui_list_state(NULL, &n, NULL);
    UC(ty_is("", 0) && n == 1);
    UC(uc_search_rows_become(1));                 /* (and none come in later from the letters before) */
    /* the worker stopped with an answer it hadn't given yet (the simulator stops
     * and starts it): asked again when it starts, not the list of the text before */
    ui_key(UI_KEY_OK);                            /* (a letter: "d" was typed here first) */
    const char *typed = ui_test_entry(NULL);
    char q[8];
    snprintf(q, sizeof q, "%s", typed);
    usleep(300000);                               /* (answered on the thread; not taken: no advance) */
    ui_search_worker_stop();
    ui_list_state(NULL, &n, NULL);
    UC(strlen(q) == 1 && n == 1);                 /* (the list still the empty text's) */
    ui_search_worker_start();
    UC(uc_search_count(q) > 0 && uc_search_rows_become(1 + uc_search_count(q)));
    ui_key(UI_KEY_BACK);
    UC(uc_search_rows_become(1));
    ui_search_worker_stop();
    /* stopped and started with nothing typed between, twice: nothing is asked again
     * (the second stop took the first's count for a search not yet answered) */
    ui_search_worker_start();                     /* (the empty text's answer, not taken at that stop: asked again) */
    for (int i = 0; i < 300 && ui_test_search_asked(); i++) { usleep(10000); advance(20); }
    advance(100);                                 /* (...and taken) */
    UC(!ui_test_search_asked());
    ui_search_worker_stop();
    UC(!ui_test_search_asked());
    ui_search_worker_start();
    ui_search_worker_stop();
    UC(!ui_test_search_asked());
    ui_search_worker_start();
    UC(!ui_test_search_asked());
    ui_search_worker_stop();
    setenv("FATHOM_SIM_SEARCH", "", 1);
    ui_show("home");
    advance(400);
}

static void uc_rows_move(void)
{
    static const char *const W[] = {"Lantern", "Harbour", "Willow", "Copper", "Meadow", "Ember", "Signal", "Quarry", "Thistle"};
    if (mkdir("uc-music", 0755) && errno != EEXIST) { UC(!"uc-music"); return; }
    for (int a = 0; a < 9; a++)
        for (int k = 0; k < 4; k++) {
            char file[32], title[96], artist[64], album[64];
            snprintf(file, sizeof file, "rm%02d%d", a, k);
            snprintf(title, sizeof title, k == 2 ? "%s %d, a title much too long to fit on one row of the list" : "%s %d", W[(a + k) % 9], k + 1);
            snprintf(artist, sizeof artist, "%s Players %c", W[(a * 4 + k) % 9], 'A' + k);
            snprintf(album, sizeof album, "%s Sessions", W[a]);
            if (uc_song_short(file, title, artist, album, k + 1, a % 2 == 0)) { UC(!"song"); return; }
        }
    UC(library_scan(g_lib, "uc-music", NULL, NULL) >= 48);
    ui_library_changed();
    lib_list_t all;                               /* (a song marked as playing, where the lists are turned) */
    if (library_list(g_lib, LIB_SONGS, 0, &all) > 20) { player_cue(g_player, all.ids, all.n, 14); library_list_free(&all); }
    ui_tick();
    ui_covers_reader_start();                     /* (the device's reader, on its thread: as the H2 has it) */
    int read0 = ui_test_covers_read(), prev0 = ui_test_previews();
    static const char *const LIST[] = {"albums", "songs", "artists"};
    static const int MOVES[][2] = {{12, 25}, {-4, 120}, {9, 25}, {1, 150}, {-1, 150}, {6, 40}};
    int bad = 0, moved0 = ui_test_rows_moved(), covers_seen = 0;
    unsigned kept0 = ui_test_words_kept();
    for (int t = 0; t < g_n_themes; t++) {
        ui_set_theme(t);
        for (int li = 0; li < 3; li++) {
            ui_show("home");
            advance(300);
            ui_show(LIST[li]);
            advance(600);
            int shown = 0;
            for (int m = 0; m < 6; m++) {
                int steps = MOVES[m][0], n = steps < 0 ? -steps : steps;
                for (int k = 0; k < n; k++) {
                    ui_key(steps < 0 ? UI_KEY_UP : UI_KEY_DOWN);
                    advance(MOVES[m][1]);
                }
                advance(500);                     /* (the rows at rest; the marquee not yet started: 1 s) */
                for (int w = 0; w < 200 && ui_test_covers_pending(); w++) { usleep(2000); advance(1); }   /* (covers asked while it spun: in) */
                UC(ui_test_covers_pending() == 0);
                static char da[16384], db[16384];
                lv_draw_buf_t *a = uc_screen();
                ui_test_rows_dump(da, sizeof da);
                ui_test_rows_full(1);             /* every row filled again, as before */
                ui_library_changed();             /* (the lists read again, each keeping its place: drawn whole) */
                advance(1);
                lv_draw_buf_t *b = uc_screen();
                ui_test_rows_dump(db, sizeof db);
                ui_test_rows_full(0);
                int same = a && b && a->header.h == b->header.h && a->header.stride == b->header.stride &&
                           !memcmp(a->data, b->data, (size_t)a->header.stride * a->header.h) && !strcmp(da, db);
                if (!same && bad < 3 && strcmp(da, db)) printf("rows moved:\n%s\nfilled again:\n%s\n", da, db);
                if (!same && bad++ < 6) {
                    printf("rows moved: %s in %s after move %d differ from every row filled again\n", LIST[li], g_themes[t].name, m);
                    if (getenv("FATHOM_SIM_ROWS_SHOT")) {
                        char nm[96];
                        snprintf(nm, sizeof nm, "rows-%d-%s-%d", t, LIST[li], m);
                        frame(getenv("FATHOM_SIM_ROWS_SHOT"), nm);
                    }
                }
                shown += same;
                covers_seen += strstr(db, "/1/0 play") != NULL;   /* (a row showing a cover) */
                if (a) lv_draw_buf_destroy(a);
                if (b) lv_draw_buf_destroy(b);
            }
            UC(shown == 6);
        }
    }
    UC(covers_seen > 0);                          /* (covers moved with their rows: some to move) */
    int moved = ui_test_rows_moved() - moved0;
    UC(moved > g_n_themes * 3 * 8);               /* (most scrolling steps moved the rows: the check saw rows_move) */
    UC(ui_test_words_kept() - kept0 > 0);         /* ([selection] bold's themes: their rows laid out again from the words kept) */
    int read = ui_test_covers_read() - read0, previews = ui_test_previews() - prev0;
    UC(read > 0);                                 /* (covers met while it spun came from the reader) */
    UC(previews > 0);                             /* (...their previews shown meanwhile) */
    printf("rows moved: %d steps of %d themes' lists moved their rows; %d pictures with covers; %d read meanwhile, %d previews; %u fills from kept words\n", moved, g_n_themes, covers_seen, read, previews, ui_test_words_kept() - kept0);
    ui_covers_reader_stop();
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* An idle screen isn't drawn again for nothing: the once-a-second tick (ui_tick_1s), the
 * player's (ui_tick), and putting the layers at rest (what an OK or Back does first) mark
 * no area on a screen where nothing changed. Putting them at rest marked the whole list
 * (the same place and opacity set again), and a key's copy of the screen (capture) drew
 * it first: ~7 ms of an OK's 8 on the H2. FATHOM_SIM_MARKS=1: who marked what. */
static int g_marks;
static void uc_mark_cb(lv_event_t *e)
{
    const lv_area_t *a = lv_event_get_param(e);
    g_marks++;
    if (getenv("FATHOM_SIM_MARKS") && g_marks <= 12) {
        printf("marked %d,%d %dx%d\n", a->x1, a->y1, lv_area_get_width(a), lv_area_get_height(a));
        void *bt[16];
        int n = backtrace(bt, 16);
        char **sym = backtrace_symbols(bt, n);
        for (int i = 2; sym && i < n && i < 12; i++) printf("    %s\n", sym[i]);
        free(sym);
    }
}

static int uc_idle_marks(const char *what)
{
    ui_show(what);
    advance(1500);                                /* (at rest: slides over, the marquee's wait past) */
    advance(3000);                                /* (...and a marquee's passes, if any, still going: see below) */
    lv_display_t *d = lv_display_get_default();
    g_marks = 0;
    lv_display_add_event_cb(d, uc_mark_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    ui_tick_1s();
    ui_tick();
    ui_test_at_rest();                            /* (as an OK or Back does before its picture of the screen) */
    lv_display_remove_event_cb_with_user_data(d, uc_mark_cb, NULL);
    return g_marks;
}

static void uc_idle(void)
{
    static const char *const SCREENS[] = {"home", "albums", "songs", "settings"};
    int themes[3] = {0, -1, -1};
    for (int i = 0; i < g_n_themes; i++) {
        if (!strcmp(g_themes[i].name, "Side B")) themes[1] = i;
        if (!strcmp(g_themes[i].name, "Shell")) themes[2] = i;
    }
    for (int k = 0; k < 3; k++) {
        if (themes[k] < 0) continue;
        ui_set_theme(themes[k]);
        for (int s = 0; s < 4; s++) {
            int m = uc_idle_marks(SCREENS[s]);
            UC(m == 0);
            if (m) printf("idle: %s in %s: %d areas marked by a tick or by putting it at rest\n", SCREENS[s], g_themes[themes[k]].name, m);
        }
    }
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A spinning cover (spin = 10, round): it turns while it plays, in steps (10 rpm:
 * 60 degrees a second, 7.5 a step, 8 steps a second), and holds still paused */
static void uc_spin(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_TILES)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    ui_show("nowplaying");
    player_pause(g_player, 0);
    ui_tick_1s();
    advance(200);
    int a0 = ui_test_spin();
    advance(1500);                                 /* (10 turns a minute: 90 degrees in 1.5 s) */
    int a1 = ui_test_spin(), turned = ((a1 - a0) % 3600 + 3600) % 3600;
    UC(turned >= 800 && turned <= 1000);
    if (turned < 800 || turned > 1000) printf("spin: turned %d tenths in 1.5 s\n", turned);
    UC(a1 % 75 == 0);                              /* (in steps of 7.5 degrees: 8 a second) */
    if (getenv("FATHOM_SIM_SPIN_SHOT")) frame(getenv("FATHOM_SIM_SPIN_SHOT"), "spin");
    player_pause(g_player, 1);
    ui_tick_1s();
    advance(200);
    a0 = ui_test_spin();
    advance(1000);
    UC(ui_test_spin() == a0);                      /* (paused: still) */
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* The playing mark as the layout says it, on rows and on Home's tiles. Rows: the layout's
 * picture, and its paused one once the player pauses by itself (the queue's end, the
 * headphones out: no key, and the rows' other states as they were: the playing one
 * stayed). Tiles: the picture and the line at the edge in place of the dot; mark = no,
 * none; a layout that says nothing, the dot. */
static void uc_marks(void)
{
    int a = uc_theme(UC_DRAW), b = uc_theme(UC_DRAW_B), tl = uc_theme(UC_TILES);
    UC(a >= 0 && b >= 0 && tl >= 0);
    if (a < 0 || b < 0 || tl < 0) return;
    ui_set_theme(a);
    uc_cue(0);
    player_pause(g_player, 0);
    ui_tick();
    ui_show("songs");
    advance(500);
    int playing = ui_test_mark();
    player_pause(g_player, 1);                    /* (by the player: no key) */
    ui_tick();
    ui_tick_1s();
    advance(300);
    int paused = ui_test_mark();
    UC(playing == 2 && paused == 4);
    player_pause(g_player, 0);
    ui_tick();
    ui_tick_1s();
    advance(300);
    int again = ui_test_mark();
    UC(again == 2);
    if (playing != 2 || paused != 4 || again != 2) printf("marks: rows playing %d, paused %d, playing again %d\n", playing, paused, again);
    const int th[3] = {a, b, tl}, want[3] = {2 | 8, 0, 1};
    for (int k = 0; k < 3; k++) {
        ui_set_theme(th[k]);
        ui_show("home");
        advance(400);
        int got = ui_test_mark();
        UC(got == want[k]);
        if (got != want[k]) printf("marks: tiles in %s: %d (not %d)\n", g_themes[th[k]].name, got, want[k]);
    }
    player_pause(g_player, 1);
    ui_tick();
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* Areas marked to be drawn again in ms (any: something moved) */
static int uc_marks_in(uint32_t ms)
{
    lv_display_t *d = lv_display_get_default();
    g_marks = 0;
    lv_display_add_event_cb(d, uc_mark_cb, LV_EVENT_INVALIDATE_AREA, NULL);
    advance(ms);
    lv_display_remove_event_cb_with_user_data(d, uc_mark_cb, NULL);
    return g_marks;
}

/* Nothing moves unseen. Paused on a Now Playing whose strip shows only while it plays
 * (when = playing), the meter down and the cover still: the timer sleeps (it woke 25
 * times a second, the strip counted though hidden). Under Lyrics opened from Now Playing,
 * and under a screen over everything (About > Clock), Now Playing and the header move
 * nothing: no strip, meter, turning cover or scrolling title, nothing measured for the
 * meter, nothing drawn; all of it again once they're put away. */
static void uc_still_under(void)
{
    int a = uc_theme(UC_DRAW), b = uc_theme(UC_DRAW_B);
    UC(a >= 0 && b >= 0);
    if (a < 0 || b < 0) return;
    ui_set_theme(a);
    uc_cue(0);
    ui_show("nowplaying");
    player_pause(g_player, 0);
    ui_tick_1s();
    advance(300);
    int on = ui_test_anim(), meter = ui_test_meter_on();
    UC(on && meter);
    player_pause(g_player, 1);
    ui_tick_1s();
    advance(2500);                                /* (the meter fallen) */
    int asleep = !ui_test_anim();
    UC(asleep);
    player_pause(g_player, 0);
    ui_tick_1s();
    advance(300);
    int woke = ui_test_anim();
    UC(woke);
    int menu = uc_menu("Lyrics");
    advance(500);
    int lyr = ui_test_lyrics(NULL, 0) != -2, marks = uc_marks_in(2000);
    int under = ui_test_anim(), meter_under = ui_test_meter_on();
    UC(menu == 0 && lyr && !under && !meter_under && marks == 0);
    ui_key(UI_KEY_BACK);                          /* (the lyrics put away: Now Playing) */
    advance(300);
    int back = ui_test_anim(), meter_back = ui_test_meter_on();
    UC(ui_test_lyrics(NULL, 0) == -2 && back && meter_back);
    if (!on || !meter || !asleep || !woke || menu || !lyr || under || meter_under || marks || !back || !meter_back)
        printf("still under: playing %d (meter %d), paused asleep %d, woke %d; lyrics %d/%d: timer %d, meter %d, %d areas marked in 2 s; "
               "put away: timer %d, meter %d\n", on, meter, asleep, woke, menu, lyr, under, meter_under, marks, back, meter_back);
    /* the header's strip, moving while it plays: still under About > Clock and under Lyrics opened from a list */
    ui_set_theme(b);
    ui_show("albums");
    advance(300);
    int hdr = ui_test_anim();
    ui_show("clockset");
    advance(300);
    int clock = ui_test_anim();
    ui_show("songs");
    advance(300);
    int hdr2 = ui_test_anim();
    menu = uc_menu("Lyrics");
    advance(300);
    int lyr_list = ui_test_anim();
    marks = uc_marks_in(2000);
    ui_key(UI_KEY_BACK);
    advance(300);
    int hdr3 = ui_test_anim();
    UC(hdr && !clock && hdr2 && menu == 0 && !lyr_list && marks == 0 && hdr3);
    if (!hdr || clock || !hdr2 || menu || lyr_list || marks || !hdr3)
        printf("still under: the header's strip %d, under the clock %d, again %d, under lyrics %d/%d (%d areas marked), put away %d\n",
               hdr, clock, hdr2, menu, lyr_list, marks, hdr3);
    player_pause(g_player, 1);
    ui_tick_1s();
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A title of two lines placed from the bottom (Nocturne's): it grows up, its last line where
 * it was, and what is under it stays put; a heart level_with it follows its first line. The
 * artist and album moved down onto "next" under a title of two lines (the owner's report). */
static void uc_lines_from_bottom(void)
{
    const char *was = g_sim_themes;
    g_sim_themes = "uc-themes";
    mkdir("uc-themes/Grows", 0755);
    uc_put("uc-themes/Grows/theme.ini", "[theme]\nname = Grows\nformat = 1\n[color]\nbg = #101010\nsurface = #303030\ntext = #F0F0F0\n"
                                         "text_muted = #B0B0B0\nselect_bg = #F0F0F0\nselect_fg = #101010\nsignal = #80D0FF\n");
    uc_copy(FATHOM_ASSETS_DIR "/themes/Nocturne/heart.png", "uc-themes/Grows/heart.png");
    uc_put("uc-themes/Grows/nowplaying.layout",
           "[layout]\nformat = 1\n"
           "[text title]\nx = 40\nbottom = 140\nw = 260\nlines = 2\nfont = title\ntext = Short\n"
           "text.paused = A title long enough to take two whole lines of the screen\n"
           "[image heart]\nx = 20\nlevel_with = title\nfile = heart.png\n"
           "[text artist]\nx = 40\ny = 82\nw = 260\ntext = {artist}\n");
    ui_show("themes");
    advance(400);
    int a = uc_theme("Grows");
    UC(a >= 0);
    if (a >= 0) {
        ui_set_theme(a);
        uc_cue(0);
        ui_show("nowplaying");
        player_pause(g_player, 0);
        ui_tick_1s();
        advance(300);
        int t1 = ui_test_np_y(0), h1 = ui_test_np_y(1), a1 = ui_test_np_y(2);
        player_pause(g_player, 1);
        ui_tick_1s();
        advance(300);
        int t2 = ui_test_np_y(0), h2 = ui_test_np_y(1), a2 = ui_test_np_y(2);
        int up = t2 < t1 - 20 && t1 - t2 < 50, heart = h1 > t1 && h1 - t1 < 30 && h1 - h2 == t1 - t2, stays = a1 == 82 && a2 == 82;
        UC(up && heart && stays);
        if (!(up && heart && stays))
            printf("lines from the bottom: the title at %d, then %d; the heart %d, %d; the artist %d, %d\n", t1, t2, h1, h2, a1, a2);
    }
    unlink("uc-themes/Grows/nowplaying.layout");
    unlink("uc-themes/Grows/theme.ini");
    unlink("uc-themes/Grows/heart.png");
    rmdir("uc-themes/Grows");
    ui_set_theme(0);
    ui_show("themes");
    advance(400);
    g_sim_themes = was;
    ui_show("home");
    advance(400);
}

/* A text placed by another (ends_before) that its when hides: as if it said nothing. It
 * kept the width it had when shown: the text before it stayed short. */
static void uc_hidden_width(void)
{
    int a = uc_theme(UC_DRAW);
    UC(a >= 0);
    if (a < 0) return;
    ui_set_theme(a);
    uc_cue(0);
    ui_show("nowplaying");
    player_pause(g_player, 0);
    ui_tick_1s();
    advance(300);
    int x = 0, w_play = 0, w_paused = 0;
    int s_play = ui_test_np_part(4, NULL, NULL);
    ui_test_np_part(5, &x, &w_play);
    player_pause(g_player, 1);
    ui_tick_1s();
    advance(300);
    int s_paused = ui_test_np_part(4, NULL, NULL);
    ui_test_np_part(5, NULL, &w_paused);
    UC(s_play == 1 && s_paused == 0 && w_play < 200 && w_paused == 320 - 10 - 8 - x);
    if (s_play != 1 || s_paused || w_play >= 200 || w_paused != 320 - 10 - 8 - x)
        printf("hidden width: the other shown %d, then %d; the text at %d, %d wide playing, %d paused\n", s_play, s_paused, x, w_play, w_paused);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* The Battery screen's and the EQ editor's graphs on the list's own ground: none over its
 * picture (it shows through), its colour without one; they painted the theme's bg. */
static void uc_graph_ground(void)
{
    int a = uc_theme(UC_DRAW), b = uc_theme(UC_DRAW_B);
    UC(a >= 0 && b >= 0);
    if (a < 0 || b < 0) return;
    static const char *const SCREENS[] = {"battery", "eqedit"};
    for (int s = 0; s < 2; s++) {
        uint32_t rgb = 0;
        ui_set_theme(a);
        ui_show(SCREENS[s]);
        advance(300);
        int pic = ui_test_graph_ground(NULL);
        ui_set_theme(b);
        ui_show(SCREENS[s]);
        advance(300);
        int own = ui_test_graph_ground(&rgb);
        UC(pic == 0 && own == 1 && rgb == 0x303030);
        if (pic || own != 1 || rgb != 0x303030) printf("graph ground: %s over a picture %d, on surface %d (%06x)\n", SCREENS[s], pic, own, rgb);
    }
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* The header's clock as ui_clock_text says the time now ("3 Dec 2026, 14:05": what follows the comma) */
static int uc_hdr_clock(void)
{
    for (int k = 0; k < 2; k++) {                 /* (twice: the minute may turn between the two) */
        char all[96], *t;
        ui_clock_text((int64_t)time(NULL), all, sizeof all);
        if (!(t = strstr(all, ", "))) return 0;
        t += 2;
        char *utc = strstr(t, " UTC");
        if (utc) *utc = '\0';
        if (t[0] == '0' && t[1] != ':') t++;      /* (About's 09:05 is {clock}'s 9:05) */
        ui_tick_1s();                            /* (as the H2 does each second) */
        advance(50);
        if (ui_test_hdr_text(t)) return 1;
        advance(1000);
    }
    return 0;
}

/* A header with Now Playing's calls and states (Song Check): it says the song, and another
 * when the song changes; its number shows, its genre (it has none) doesn't; the next song's
 * artist, the file and its folder; PLAYING with play and pause; the clock as Settings >
 * Interface > Clock has it (24-hour, then 12-hour, by the row) */
static void uc_song_header(void)
{
    int t = uc_theme(UC_SONG);
    UC(t >= 0);
    if (t < 0) return;
    int64_t ids[2] = {uc_id("Brook"), uc_id("Cedar")};
    UC(ids[0] >= 0 && ids[1] >= 0);
    ui_set_theme(t);
    player_cue(g_player, ids, 2, 0);
    ui_show("albums");
    advance(400);
    UC(ui_test_hdr_text("Brook") && ui_test_hdr_text("No 3") && ui_test_hdr_text("N Cat"));
    UC(ui_test_hdr_text("F Brook.flac") && ui_test_hdr_text("D uc-music"));
    UC(!ui_test_hdr_text("G ") && !ui_test_hdr_text("PLAYING"));
    ui_key(UI_KEY_PLAY);
    advance(400);
    UC(ui_test_hdr_text("PLAYING"));
    ui_key(UI_KEY_NEXT);
    advance(400);
    int changed = ui_test_hdr_text("Cedar") && ui_test_hdr_text("No 1") && ui_test_hdr_text("F Cedar.flac");
    UC(changed);
    if (!changed) printf("song header: not Cedar after the next song\n");
    ui_key(UI_KEY_PLAY);
    advance(400);
    UC(!ui_test_hdr_text("PLAYING") && ui_test_hdr_text("Cedar"));

    settings_set_int("clock.hours", 24);
    UC(uc_hdr_clock());
    ui_show("interface");
    advance(300);
    int row = ui_test_row("Clock");
    UC(row >= 0 && !strcmp(ui_test_row_meta(row), "24-hour"));
    uc_row(row);
    ui_key(UI_KEY_OK);                            /* 24-hour to 12-hour */
    advance(1100);
    UC(settings_get_int("clock.hours", 24) == 12 && !strcmp(ui_test_row_meta(row), "12-hour"));
    char all[96];
    ui_clock_text((int64_t)time(NULL), all, sizeof all);
    UC(strstr(all, " AM") || strstr(all, " PM"));
    int follows = uc_hdr_clock();
    UC(follows);
    if (!follows) printf("song header: the clock isn't 12-hour (%s)\n", all);
    ui_key(UI_KEY_OK);                            /* and back */
    advance(300);
    UC(settings_get_int("clock.hours", 24) == 24);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* Rows that open more (the opens_more state, Song Check's red): an album, a Settings page;
 * not a song, nor a setting that changes in place */
static void uc_opens_more(void)
{
    int t = uc_theme(UC_SONG);
    if (t < 0) return;
    uint32_t ink = 0;
    ui_set_theme(t);
    ui_show("albums");
    advance(400);
    uc_row(1);                                    /* (the first row not selected) */
    UC(ui_test_row_ink("Alpha", &ink) && ink == 0xFF0000);
    ui_show("songs");
    advance(400);
    uc_row(1);
    UC(ui_test_row_ink("Amber", &ink) && ink != 0xFF0000);
    ui_show("interface");
    advance(300);
    uc_row(1);
    UC(ui_test_row_ink("Theme", &ink) && ink == 0xFF0000);
    uc_row(ui_test_row("Clock") + 1);             /* (Language packs: Clock above it, not selected) */
    UC(ui_test_row_ink("Clock", &ink) && ink != 0xFF0000);
    UC(ui_test_row_ink("Language packs", &ink) && ink != 0xFF0000);   /* (selected: the selection's colour) */
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* A footer's {volume}: the volume as it is turned, under a list (it said the one before
 * until the next second) */
static void uc_footer_volume(void)
{
    int b = uc_theme(UC_DRAW_B);
    UC(b >= 0);
    if (b < 0) return;
    ui_set_theme(b);
    ui_show("albums");
    advance(300);
    ui_volume(41, 100, -2950, NULL, 1);
    advance(50);
    int said = ui_test_foot_text("vol 41");
    UC(said);
    if (!said) printf("footer volume: not 41\n");
    ui_volume(60, 100, -2000, NULL, 0);
    advance(1500);                                /* (the pop-up gone) */
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* Prev and Next lit (the prev_key and next_key states): half a second after a
 * skip, and all the while one is held to wind, then off by themselves */
static void uc_key_lights(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_TILES)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    ui_show("nowplaying");
    advance(300);
    UC(ui_test_np_text("PREV OFF") && ui_test_np_text("NEXT OFF"));
    ui_key(UI_KEY_NEXT);
    advance(100);
    UC(ui_test_np_text("NEXT ON") && ui_test_np_text("PREV OFF"));
    advance(700);
    UC(ui_test_np_text("NEXT OFF"));
    for (int i = 0; i < 8; i++) {                  /* Prev held: a wind back every 200 ms */
        ui_key(UI_KEY_SEEK_BACK);
        advance(200);
        UC(ui_test_np_text("PREV ON"));
    }
    advance(700);
    UC(ui_test_np_text("PREV OFF"));
    player_pause(g_player, 1);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* Home as tiles: the wheel walks them in reading order, a tile a step, the
 * screen moving a row of tiles at a time; OK opens the item on the tile the
 * selection is on, and Back comes back to it */
/* Menu > Hide from Home on Home's Search: one row fewer, the selection on the row that took
 * its place, home.items keeps it hidden; Settings' Menu has Edit home screen alone, which opens
 * Settings > Interface > Home screen items (Back walks out); every item's Menu ends with it;
 * Home screen items shows Search again */
static void uc_home_hide(void)
{
    int sel = -1, n = 0, n2 = 0;
    ui_show("home");
    advance(400);
    int search = ui_test_row("Search");
    uc_row(search);
    ui_list_state(&sel, &n, NULL);
    ui_key(UI_KEY_MENU);                          /* Hide from Home (its first entry) */
    advance(400);
    ui_key(UI_KEY_OK);
    advance(400);
    int depth = ui_list_state(&sel, &n2, NULL);
    UC(search > 0 && depth == 1 && n2 == n - 1 && sel == search);
    UC(strstr(settings_get("home.items", ""), "-search") != NULL);
    ui_key(UI_KEY_BACK);                          /* (the toast away) */
    advance(400);
    uc_row(n2 - 1);                               /* Settings, last: its menu has Edit home screen alone */
    ui_key(UI_KEY_MENU);
    advance(400);
    int m = 0;
    UC(ui_list_state(NULL, &m, NULL) == 2 && m == 1 && ui_test_row("Edit home screen") == 0);
    ui_key(UI_KEY_OK);                            /* ...which opens Settings > Interface > Home screen items */
    advance(800);
    UC(ui_list_state(NULL, NULL, NULL) == 4 && ui_test_row("Search") >= 0);
    for (int k = 0; k < 3; k++) {                 /* Back walks out through Interface and Settings */
        ui_key(UI_KEY_BACK);
        advance(400);
    }
    UC(ui_list_state(NULL, NULL, NULL) == 1);
    uc_row(0);                                    /* Now playing: Hide from Home, then Edit home screen, last */
    ui_key(UI_KEY_MENU);
    advance(400);
    UC(ui_list_state(NULL, &m, NULL) == 2 && ui_test_row("Hide from Home") == 0 && ui_test_row("Edit home screen") == m - 1);
    ui_key(UI_KEY_BACK);
    advance(400);
    ui_show("homeedit");
    advance(400);
    uc_row(3);
    ui_key(UI_KEY_OK);                            /* shown again */
    advance(400);
    UC(strstr(settings_get("home.items", ""), "-search") == NULL);
    ui_show("home");
    advance(400);
    UC(ui_list_state(NULL, &n2, NULL) == 1 && n2 == n);
}

/* A saved Home order from before Shuffle all albums: it comes in beside Shuffle all songs,
 * hidden (the owner's choice: an update adds no line to Home), whether that one is shown or
 * not; shown to one who shuffled by albums in 0.25 (shuffle.albums = 1). Then the cassette themes' Home screen items: the item is "Shuffle albums" there (its
 * whole name was cut, "Shuffle all alb...", and scrolled a moment later), selected, whole and
 * still; Home's own row keeps "Shuffle all albums" */
static void uc_home_shuffle_albums(void)
{
    char was[512];
    snprintf(was, sizeof was, "%s", settings_get("home.items", ""));
    settings_set("home.items", "nowplaying,-shuffle,search,albums,settings");
    ui_show("homereload");
    advance(400);
    UC(ui_test_row("Shuffle all songs") < 0 && ui_test_row("Shuffle all albums") < 0 && ui_test_row("Search") >= 0);
    settings_set("home.items", "nowplaying,shuffle,search,albums,settings");
    ui_show("homereload");
    advance(400);
    int songs = ui_test_row("Shuffle all songs");
    UC(songs >= 0 && ui_test_row("Shuffle all albums") < 0);
    int by = settings_get_int("shuffle.albums", -1);
    settings_set_int("shuffle.albums", 1);
    settings_set("home.items", "nowplaying,shuffle,search,albums,settings");
    ui_show("homereload");
    advance(400);
    songs = ui_test_row("Shuffle all songs");
    UC(songs >= 0 && ui_test_row("Shuffle all albums") == songs + 1);
    UC(strstr(settings_get("home.items", ""), "shuffle,shufflealbums") != NULL);   /* (kept) */
    settings_set_int("shuffle.albums", by < 0 ? 0 : by);
    for (int k = 0; k < 2; k++) {                 /* (shown, as one who turned it on) */
        int side = uc_theme(k ? "Side B" : "Side A");
        UC(side >= 0 || !k);                      /* (Side A: in Fathom's own code only) */
        if (side < 0) continue;
        ui_set_theme(side);
        ui_show("homeedit");
        advance(400);
        ui_key(UI_KEY_DOWN);                      /* (onto the next row, then back: the marquee armed by a key) */
        advance(200);
        ui_key(UI_KEY_UP);
        advance(200);
        int sel = -1, row = ui_test_row("Shuffle albums");
        UC(row >= 0 && ui_test_row("Shuffle all albums") < 0);
        if (row < 0) continue;
        uc_row(row);
        ui_list_state(&sel, NULL, NULL);
        UC(sel == row && !ui_test_row_scrolls());
        static char dump[4096];
        ui_test_rows_dump(dump, sizeof dump);
        UC(strstr(dump, "[Shuffle albums|") != NULL);   /* (whole before any scrolling: not "Shuffle alb...") */
        ui_show("home");
        advance(400);
        UC(ui_test_row("Shuffle all albums") >= 0 && ui_test_row("Shuffle albums") < 0);
    }
    settings_set("home.items", was);
    ui_set_theme(0);
    ui_show("homereload");
    advance(400);
}

/* Home's Shuffle all songs and Shuffle all albums have icons of their own (they shared the
 * arrows): in every theme whose Home rows have icons, the two differ, and the icon font has a
 * drawing for Shuffle all albums' (a glyph with ink); Pixel Pastel draws its own pictures */
/* An icon font from before Shuffle all albums had its own icon (0.25's, as on a card the
 * test player ran against, 2026-12-03): its tile shows the shuffle's arrows, and a code
 * point the font lacks draws nothing without a word in the log (the missing-glyph box was
 * sized by the font's 'H', which an icon font hasn't: tiny_ttf logged "cache not allocated"
 * four times for each, at every frame) */
static int uc_log_errors;
static void uc_count_log(lv_log_level_t level, const char *buf)
{
    (void)buf;
    if (level >= LV_LOG_LEVEL_WARN) uc_log_errors++;
}

static void uc_old_icon_font(void)
{
    FILE *f = fopen(FATHOM_ASSETS_DIR "/../tests/data/fonts/TablerIcons-Home-0.25.ttf", "rb");   /* (the checks run in a scratch folder) */
    static unsigned char ttf[16384];
    size_t len = f ? fread(ttf, 1, sizeof ttf, f) : 0;
    if (f) fclose(f);
    UC(len > 1000);
    lv_font_t *font = len ? ui_font_ttf(ttf, len, 20, NULL, 8) : NULL;
    UC(font != NULL);
    if (!font) return;
    uc_log_errors = 0;
    lv_log_register_print_cb(uc_count_log);
    lv_font_glyph_dsc_t albums, songs, none;
    int a = lv_font_get_glyph_dsc(font, &albums, 0xE001, 0);
    int s = lv_font_get_glyph_dsc(font, &songs, 0xF000, 0);
    UC(a && s && !albums.is_placeholder && albums.box_w == songs.box_w && albums.box_h == songs.box_h && albums.box_w > 0);
    int n = lv_font_get_glyph_dsc(font, &none, 0xE0FF, 0);   /* (in neither: nothing drawn) */
    UC(n && none.format == LV_FONT_GLYPH_FORMAT_NONE);
    lv_log_register_print_cb(NULL);
    UC(uc_log_errors == 0);
    ui_font_ttf_free(font);
}

static void uc_shuffle_icons(void)
{
    int glyphs = 0, pics = 0;
    char was[512];                                /* (Shuffle all albums shown: hidden by default) */
    snprintf(was, sizeof was, "%s", settings_get("home.items", ""));
    settings_set("home.items", "nowplaying,shuffle,shufflealbums,search,albums,settings");
    ui_show("homereload");
    advance(400);
    for (int t = 0; t < g_n_themes; t++) {
        if (g_themes[t].status == THEME_ERROR) continue;
        ui_set_theme(t);
        ui_show("home");
        advance(400);
        uint32_t songs = 0, albums = 0;
        int songs_ink = 0, albums_ink = 0;
        const void *songs_pic = NULL, *albums_pic = NULL;
        if (!ui_test_row_icon("Shuffle all songs", &songs, &songs_ink, &songs_pic) ||
            !ui_test_row_icon("Shuffle all albums", &albums, &albums_ink, &albums_pic)) continue;   /* (tiles) */
        if (songs || albums) {
            glyphs++;
            UC(songs == 0xf000 && albums == 0xe001 && songs_ink && albums_ink);
        }
        if (songs_pic || albums_pic) {
            pics++;
            UC(songs_pic && albums_pic && songs_pic != albums_pic);
        }
    }
    UC(glyphs >= 5 && pics >= 1);                 /* (Studio Mint's, Ember's, Pastel's, Hifi system's, Side B's...; Pixel Pastel's) */
    settings_set("home.items", was);
    ui_set_theme(0);
    ui_show("homereload");
    advance(400);
}

/* Settings > Interface > Home screen items: Menu moves the item at once (no menu with Move
 * alone in it, then Play), "Moving" on its right and arrows up and down in its icon's place
 * (the icon font's, or Pixel Pastel's picture), the other rows dimmed; the wheel moves it, and Menu again (or Play,
 * or Back) puts it down: "Shown" and its own icon again. In every theme with icons */
static void uc_home_move(void)
{
    char was[512];
    snprintf(was, sizeof was, "%s", settings_get("home.items", ""));
    int glyphs = 0, pics = 0;
    for (int t = 0; t < g_n_themes; t++) {
        if (g_themes[t].status == THEME_ERROR) continue;
        ui_set_theme(t);
        ui_show("homeedit");
        advance(400);
        int row = ui_test_row("Search"), sel = -1, depth = ui_list_state(NULL, NULL, NULL);
        UC(row >= 1);
        if (row < 1) continue;
        uc_row(row);
        uint32_t own = 0, cp = 0;
        int ink = 0;
        const void *own_pic = NULL, *pic = NULL;
        if (!ui_test_row_icon("Search", &own, &ink, &own_pic)) continue;
        ui_key(UI_KEY_MENU);                      /* moving, at once */
        advance(400);
        UC(ui_list_state(&sel, NULL, NULL) == depth && sel == row && !strcmp(ui_test_row_meta(row), "Moving"));
        UC(ui_test_row_icon("Search", &cp, &ink, &pic));
        if (own) { glyphs++; UC(own == 0xeb1c && cp == 0xe002 && ink); }
        if (own_pic) { pics++; UC(pic && pic != own_pic); }
        UC(ui_test_row_opa("Search") == 255 && ui_test_row_opa("Albums") > 0 && ui_test_row_opa("Albums") < 255);
        ui_key(UI_KEY_UP);                        /* up one, with the wheel */
        advance(400);
        UC(ui_list_state(&sel, NULL, NULL) == depth && sel == row - 1 && ui_test_row("Search") == row - 1);
        UC(!strcmp(ui_test_row_meta(row - 1), "Moving"));
        ui_key(UI_KEY_MENU);                      /* put down */
        advance(400);
        UC(ui_list_state(&sel, NULL, NULL) == depth && sel == row - 1 && !strcmp(ui_test_row_meta(row - 1), "Shown"));
        UC(ui_test_row_icon("Search", &cp, &ink, &pic) && cp == own && pic == own_pic);
        UC(ui_test_row_opa("Albums") == 255);
        ui_key(UI_KEY_DOWN);                      /* (the wheel moves the selection again, not the item) */
        advance(400);
        UC(ui_test_row("Search") == row - 1);
        uc_row(row - 1);
        ui_key(UI_KEY_MENU);                      /* and back down, put down with Play */
        advance(400);
        ui_key(UI_KEY_DOWN);
        advance(400);
        ui_key(UI_KEY_OK);
        advance(400);
        UC(ui_test_row("Search") == row && !strcmp(ui_test_row_meta(row), "Shown"));
    }
    UC(glyphs >= 5 && pics >= 1);
    settings_set("home.items", was);
    ui_set_theme(0);
    ui_show("homereload");
    advance(400);
}

/* Find cover on an album nothing is found for: in Pixel Pastel, "Nothing found" in the theme's
 * smaller font, all of it shown (two lines of its title font are taller than the label: it
 * read "Nothing fo..."); in Studio Mint, in the title's font as before (it fits on a line) */
static long uc_cf_none(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)url; (void)abort;
    return snprintf(buf, cap, "{\"resultCount\":0,\"results\":[],\"release-groups\":[]}");
}

static void uc_cf_status(void)
{
    int pp = uc_theme("Pixel Pastel");
    UC(pp >= 0);
    if (pp < 0) return;
    cf_set_fetch(uc_cf_none);
    cf_set_mb_gap_ms(0);
    UC(cf_start("uc-covers") == 0);
    for (int k = 0; k < 2; k++) {
        ui_set_theme(k ? pp : 0);
        ui_show("coverfind");                     /* (Albums' first album: the lookup answered, nothing in it) */
        const char *t = NULL;
        int fits = 0, small = -1;
        for (int i = 0; i < 50 && !(t && !strcmp(t, "Nothing found")); i++) {
            advance(100);
            t = ui_test_cf_title(&fits, &small);
        }
        UC(t && !strcmp(t, "Nothing found"));
        UC(fits && small == k);
        ui_key(UI_KEY_BACK);
        advance(400);
    }
    cf_stop();
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

/* Menu on a set of songs offers Shuffle songs and Shuffle albums only where they are from
 * several albums: a folder with one album's CD1 and CD2 in it has Shuffle (it had both, for
 * having folders in it), a folder of two albums' songs side by side has both (it had Shuffle);
 * one favourite artist with one album, Shuffle all, two, both. Menu on Home's Albums and
 * Songs: "Shuffle all albums", "Shuffle all songs" (both said "Shuffle all") */
static void uc_shuffle_several(void)
{
    ui_show("homealbumsmenu");
    advance(400);
    UC(ui_test_ctx_row("Shuffle all albums") >= 0 && ui_test_ctx_row("Shuffle all") < 0);
    ui_show("home");
    advance(400);
    if ((mkdir("uc-music/zz-one", 0755) && errno != EEXIST) || (mkdir("uc-music/zz-one/CD1", 0755) && errno != EEXIST) ||
        (mkdir("uc-music/zz-one/CD2", 0755) && errno != EEXIST) || (mkdir("uc-music/zz-mix", 0755) && errno != EEXIST)) {
        UC(!"folders");
        return;
    }
    if (uc_song_short("zz-one/CD1/s1", "Solo 1", "Sol", "Solo", 1, 0) || uc_song_short("zz-one/CD2/s2", "Solo 2", "Sol", "Solo", 2, 0) ||
        uc_song_short("zz-mix/m1", "Mix 1", "Max", "Mix One", 1, 0) || uc_song_short("zz-mix/m2", "Mix 2", "Max", "Mix Two", 1, 0)) {
        UC(!"songs");
        return;
    }
    UC(library_scan(g_lib, "uc-music", NULL, NULL) > 0);
    ui_library_changed();
    static const char *const DIR[] = {"zz-one", "zz-mix"};
    for (int d = 0; d < 2; d++) {
        ui_show("folders");
        advance(400);
        int row = ui_test_row(DIR[d]);
        UC(row >= 0);
        if (row < 0) continue;
        uc_row(row);
        ui_key(UI_KEY_MENU);
        advance(400);
        int albums = ui_test_ctx_row("Shuffle albums"), one = ui_test_ctx_row("Shuffle");
        UC(d == 0 ? albums < 0 && one >= 0 : albums >= 0 && one < 0);
        ui_key(UI_KEY_BACK);
        advance(400);
    }
    /* favourite artists: Sol (one album), then Max too */
    int64_t sol = 0, max = 0;
    lib_list_t ar = {0};
    library_list(g_lib, LIB_ARTISTS, 0, &ar);
    for (int i = 0; i < ar.n; i++) {
        char name[64];
        library_artist_name(g_lib, ar.ids[i], name, sizeof name);
        if (!strcmp(name, "Sol")) sol = ar.ids[i];
        if (!strcmp(name, "Max")) max = ar.ids[i];
        library_set_fav(g_lib, LIB_FAV_ARTIST, ar.ids[i], 0);   /* (from nothing) */
    }
    library_list_free(&ar);
    UC(sol && max);
    for (int k = 0; k < 2 && sol && max; k++) {
        library_set_fav(g_lib, LIB_FAV_ARTIST, k ? max : sol, 1);
        ui_show("home");
        advance(400);
        uc_row(ui_test_row("Favourites"));
        ui_key(UI_KEY_OK);
        advance(400);
        int row = ui_test_row("Artists");
        UC(row >= 0);
        uc_row(row);
        ui_key(UI_KEY_MENU);
        advance(400);
        int albums = ui_test_ctx_row("Shuffle all albums"), all = ui_test_ctx_row("Shuffle all");
        UC(k == 0 ? albums < 0 && all >= 0 : albums >= 0 && all < 0 && ui_test_ctx_row("Shuffle all songs") >= 0);
        ui_key(UI_KEY_BACK);
        advance(400);
    }
    if (sol) library_set_fav(g_lib, LIB_FAV_ARTIST, sol, 0);
    if (max) library_set_fav(g_lib, LIB_FAV_ARTIST, max, 0);
    ui_show("home");
    advance(400);
}

/* A label showing this text anywhere on the screen */
static int uc_shows(lv_obj_t *o, const char *text)
{
    if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return 0;
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), text)) return 1;
    for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
        if (uc_shows(lv_obj_get_child(o, (int32_t)i), text)) return 1;
    return 0;
}

/* A Shuffle all whose order is still being made (a big library: a few seconds): the queue
 * and Now Playing's Next line say "Shuffling..." (they said "Nothing queued after this
 * track", and had no Next line), then its songs */
static void uc_shuffling(void)
{
    player_shuffle_prefs_t sp = {0};              /* (these songs are short: none an interlude to leave out) */
    player_set_shuffle_prefs(g_player, &sp);
    player_test_shuffle_soon(1);                  /* (from one song up: started on one, the rest at the next tick) */
    player_test_shuffle_hold(1);                  /* (the worker held, as a busy H2's) */
    player_shuffle_all(g_player, 0);
    advance(400);
    UC(player_queue_pending(g_player) && player_queue_len(g_player) == 0);
    ui_show("nowplaying");
    advance(400);
    UC(ui_test_np_text("Shuffling\xE2\x80\xA6"));
    ui_show("queue");
    advance(400);
    UC(uc_shows(lv_screen_active(), "Shuffling\xE2\x80\xA6"));
    player_test_shuffle_hold(0);
    for (int w = 0; w < 400 && player_queue_pending(g_player); w++) { usleep(5000); ui_tick(); advance(20); }
    ui_tick_1s();                                 /* (the lists drawn again each second) */
    advance(200);
    UC(!player_queue_pending(g_player) && player_queue_len(g_player) > 0);
    UC(!uc_shows(lv_screen_active(), "Shuffling\xE2\x80\xA6") && !uc_shows(lv_screen_active(), "Nothing queued after this track"));
    player_test_shuffle_soon(0);
    sp = (player_shuffle_prefs_t){settings_get_int("shuffle.freshness", UI_SHUF_FRESH_DEFAULT),
                                  settings_get_int("shuffle.skip_interludes", UI_SHUF_INTERLUDES_DEFAULT),
                                  settings_get_int("shuffle.exclude_spoken", UI_EXCLUDE_SPOKEN_DEFAULT),
                                  settings_get_int("shuffle.keep_works", UI_SHUF_WORKS_DEFAULT)};
    player_set_shuffle_prefs(g_player, &sp);
    ui_show("home");
    advance(400);
}

/* The albums as a grid (albums.layout's tiles): three across, the wheel in reading order, the screen a row of tiles
 * at a time; each shown album's cover read once, at the grid's size, and kept while a list of albums is open (given
 * back at Home); an album opened from it is a list of songs as rows; another theme's albums are rows */
/* Home's pane shows the cover of what plays, and a cover found or removed for that album at once: it kept the
 * cover it had read until the song changed (covers_reset didn't tell it) */
static void uc_home_pane(void)
{
    static uint16_t large[LIB_ART_LARGE * LIB_ART_LARGE], small[LIB_ART_SMALL * LIB_ART_SMALL];
    int t = uc_theme(UC_PANE), cover = -1, cover0 = -1;
    unsigned mid = 0, mid0 = 0;
    const char *key = NULL;
    char want[32];
    player_now_t now;
    player_now(g_player, &now);
    UC(t >= 0 && now.active && !now.radio && !now.podcast);
    if (t < 0 || !now.active || now.radio || now.podcast) return;
    int64_t album = now.track.album_id;
    int had = library_album_cover(g_lib, album);
    UC(had != LIB_COVER_FOUND && had != LIB_COVER_PICKED);   /* (its own cover, or none: one is found below) */
    ui_set_theme(t);
    ui_show("home");
    advance(1200);
    snprintf(want, sizeof want, "a%lld", (long long)album);
    UC(ui_test_pane(&key, &cover0, &mid0) == 1 && key && !strcmp(key, want));
    for (size_t i = 0; i < sizeof large / sizeof large[0]; i++) large[i] = 0x07E0;   /* (green) */
    for (size_t i = 0; i < sizeof small / sizeof small[0]; i++) small[i] = 0x07E0;
    /* (from Now Playing, over Home, as its Menu's Find cover and Remove cover are) */
    ui_show("nowplaying");
    advance(400);
    UC(library_store_found_cover(g_lib, album, large, small) == 0);
    ui_test_cover_changed(album);
    ui_key(UI_KEY_BACK);
    advance(1200);
    UC(ui_test_pane(&key, &cover, &mid) == 1 && key && !strcmp(key, want) && cover == 1 && mid == 0x07E0);
    ui_show("nowplaying");
    advance(400);
    UC(library_remove_found_cover(g_lib, album) == 0);
    ui_test_cover_changed(album);
    ui_key(UI_KEY_BACK);
    advance(1200);
    UC(ui_test_pane(&key, &cover, &mid) == 1 && cover == cover0 && mid == mid0);   /* (back to what it showed) */
    ui_show("albums");                            /* (not on Home: the pane put away, its memory given back) */
    advance(400);
    UC(ui_test_pane(NULL, NULL, NULL) == 0);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
}

static void uc_album_grid(void)
{
    int t = uc_theme(UC_GRID), x, y, covers, reads0, reads, sel, n;
    long bytes;
    const char *name = NULL;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    ui_show("albums");
    advance(600);
    UC(ui_list_state(&sel, &n, NULL) == 2 && n >= 4);
    for (int i = 0; i < n && sel > 0; i++) {     /* (from the first album) */
        ui_key(UI_KEY_UP);
        advance(200);
        ui_list_state(&sel, NULL, NULL);
    }
    UC(ui_test_grid(&x, &y, &name, &covers, &reads0, &bytes) == 3 && name && name[0] && bytes > 0 && reads0 > 0);
    printf("albums' grid: %d albums, %d covers shown, %d read, %ld bytes kept\n", n, covers, reads0, bytes);
    UC(x == 6 && y == 0);
    UC(ui_test_grid_gradients() == 3);           /* ([screen] and [selection] bg_to: drawn, as on the rows and Home's tiles) */
    int first_x = x;
    /* (3 across, 2 rows: tiles of (320 - 12 - 8) / 3 = 100 px, 104 apart; 212 / 2 = 106 apart) */
    for (int i = 1; i < 9 && i < n; i++) {
        int s0 = sel;
        ui_key(UI_KEY_DOWN);
        advance(200);
        UC(ui_list_state(&sel, NULL, NULL) == 2 && sel == s0 + 1);
        UC(ui_test_grid(&x, &y, NULL, NULL, NULL, NULL) == 3);
        int k = sel - (sel / 3 < 2 ? 0 : (sel / 3 - 1) * 3);  /* (past the second row: the screen moved a row a time) */
        UC(x == first_x + k % 3 * 104 && y == k / 3 * 106);
    }
    ui_test_grid(NULL, NULL, NULL, NULL, &reads, NULL);
    UC(reads >= reads0 && reads <= reads0 + 6);   /* (two rows more at most: their covers read, none again) */
    for (int i = 1; i < 9 && i < n; i++) { ui_key(UI_KEY_UP); advance(200); }
    int back;
    ui_test_grid(NULL, NULL, NULL, NULL, &back, NULL);
    UC(back == reads);                            /* (back up: the covers kept, none read again) */
    /* a spin: a tile whose cover isn't read yet shows its preview (the colours of its cover), not a plain
     * square, and its cover is read in its place when the wheel rests */
    int seen = 0, spun = 0;
    for (int i = 0; i < 15 && i < n - 1; i++, spun++) {
        ui_key(UI_KEY_DOWN);
        advance(20);
        seen += ui_test_grid_previews();
    }
    advance(600);
    ui_test_grid(NULL, NULL, NULL, NULL, &covers, NULL);
    printf("albums' grid: a spin of %d steps: %d previews seen, %d after it\n", spun, seen, ui_test_grid_previews());
    UC(n < 13 || seen > 0);
    UC(ui_test_grid_previews() == 0);
    for (int i = 0; i < spun; i++) { ui_key(UI_KEY_UP); advance(200); }
    ui_key(UI_KEY_OK);                            /* an album: its songs, as rows */
    advance(600);
    UC(ui_list_state(NULL, NULL, NULL) == 3 && ui_test_grid(NULL, NULL, NULL, NULL, NULL, &bytes) == 0 && bytes > 0);
    ui_key(UI_KEY_BACK);
    advance(600);
    UC(ui_test_grid(NULL, NULL, NULL, NULL, NULL, NULL) == 3);
    ui_show("home");
    advance(400);
    UC(ui_test_grid(NULL, NULL, NULL, NULL, NULL, &bytes) == 0 && bytes == 0);   /* (no list of albums open: given back) */
    ui_set_theme(0);
    ui_show("albums");
    advance(600);
    UC(ui_test_grid(NULL, NULL, NULL, NULL, NULL, NULL) == 0);   /* (a theme without a grid: rows) */
    ui_show("home");
    advance(400);
}

static void uc_home_tiles(void)
{
    int t = -1;
    for (int i = 0; i < g_n_themes; i++)
        if (!strcmp(g_themes[i].name, UC_TILES)) t = i;
    UC(t >= 0);
    if (t < 0) return;
    ui_set_theme(t);
    ui_show("home");
    advance(400);
    int sel = -1, n = 0, x, y;
    const char *name = NULL;
    char names[24][64];
    uc_row(0);                                    /* (Home keeps its selection: Albums, from the checks before) */
    UC(ui_list_state(&sel, &n, NULL) == 1 && sel == 0 && n > 6 && n <= 24);
    UC(ui_test_tiles(&x, &y, &name) == 3 && x == 6 && y == 0 && name && !strcmp(name, "Now playing"));
    /* (3 across, 2 rows: tiles of (320 - 12 - 8) / 3 = 100 px, 104 apart; rows 212 / 2 = 106 apart) */
    for (int i = 0; i < n && i < 24; i++) {
        if (i) {
            ui_key(UI_KEY_DOWN);
            advance(200);
        }
        name = NULL;
        UC(ui_list_state(&sel, NULL, NULL) == 1 && sel == i);
        UC(ui_test_tiles(&x, &y, &name) == 3);
        UC(x == 6 + i % 3 * 104 && y == (i / 3 < 1 ? i / 3 : 1) * 106);   /* (past the second row: the screen moved one) */
        UC(name != NULL);
        snprintf(names[i], sizeof names[i], "%s", name ? name : "");
        for (int j = 0; j < i; j++) UC(strcmp(names[i], names[j]));   /* (a new item each step) */
    }
    /* back up to Albums, and open it */
    int albums = -1;
    for (int i = 0; i < n && i < 24; i++)
        if (!strcmp(names[i], "Albums")) albums = i;
    UC(albums > 0);
    for (int i = n - 1; i > albums; i--) { ui_key(UI_KEY_UP); advance(200); }
    UC(ui_test_tiles(&x, &y, &name) == 3 && name && !strcmp(name, "Albums"));
    ui_key(UI_KEY_OK);
    advance(600);
    UC(ui_list_state(NULL, NULL, NULL) == 2 && !strcmp(ui_test_title(), "\xe2\x80\xb9 Albums"));
    UC(ui_test_tiles(NULL, NULL, NULL) == 0);     /* (a list: rows) */
    /* the theme's albums.layout: 3 rows of 70 px, covers of 64 */
    int pitch = 0, cover = 0;
    UC(ui_test_rows(&pitch, &cover) == 3 && pitch == 70 && cover == 64);
    ui_key(UI_KEY_OK);                            /* an album: its songs, as list.layout (Fathom's) */
    advance(600);
    UC(ui_list_state(NULL, NULL, NULL) == 3 && ui_test_rows(&pitch, NULL) == 5 && pitch == 42);
    ui_key(UI_KEY_BACK);
    advance(600);
    UC(ui_list_state(NULL, NULL, NULL) == 2 && ui_test_rows(&pitch, &cover) == 3 && pitch == 70 && cover == 64);
    ui_key(UI_KEY_BACK);
    advance(600);
    UC(ui_list_state(&sel, NULL, NULL) == 1 && sel == albums);
    UC(ui_test_tiles(&x, &y, &name) == 3 && name && !strcmp(name, "Albums"));
    ui_show("settings");                          /* settings.layout: 8 rows */
    advance(600);
    UC(ui_test_rows(&pitch, NULL) == 8 && pitch == 26);
    ui_show("home");
    advance(400);
    ui_set_theme(0);
    ui_show("home");
    advance(400);
    UC(ui_test_tiles(NULL, NULL, NULL) == 0);     /* (a theme without tiles: Home's rows) */
}

static int ui_check(theme_t *themes, const ui_fonts_t *fonts)
{
    lv_tick_set_cb(fake_tick);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, null_flush);
    if (!g_player) { fprintf(stderr, "ui-checks: no player\n"); return 1; }
    ui_packs_counted(0);                          /* (as the device: said while starting, before ui_init: uc_packs_before_init) */
    uc_tiles_theme();                             /* (a theme whose Home is tiles: uc_home_tiles) */
    uc_draw_themes();                             /* (two more: what layouts draw and move, uc_marks ...) */
    uc_song_theme();                              /* (one more: a header that says what plays, uc_song_header) */
    uc_grid_theme();                              /* (one more: the albums as a grid, uc_album_grid) */
    uc_pane_theme();                              /* (one more: Home with a pane, uc_home_pane) */
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_battery(86, 0);
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
    ui_set_theme(0);
    library_set_found_covers("uc-covers");        /* (in the scratch folder, as everything here) */
    uc_packs_before_init(fonts);
    uc_empty_playlists();
    if (uc_songs()) { fprintf(stderr, "ui-checks: no scratch library\n"); return 1; }
    ui_library_changed();
    uc_asleep_marquee();
    uc_marquee_passes();
    uc_np_marquee_hidden();
    uc_typing_media();
    uc_shrink();
    uc_queue_menu();
    uc_more_menus();
    uc_favourites();
    uc_piles();
    uc_typing_kept();
    uc_wifi_joined();
    uc_wifi_starting();
    uc_line_out_warning();
    uc_covers_not_in_theme();
    uc_theme_folder_delete();
    uc_ask_time_zone();
    uc_more_rows_at_end();
    uc_net_follow();
    uc_wpa3_only();
    uc_delete_armed();
    uc_help_again();
    uc_welcome_menu();
    uc_usb_question();
    uc_uninstall_usb();
    uc_find_cover_np();
    uc_scan_still();
    uc_flow_new_cover();
    uc_flow_hidden_row();
    uc_radio_relist();
    uc_flow_under_np();
    uc_rename_long();
    uc_theme_memory();
    uc_set_text_oom();
    uc_held_toast_volume();
    uc_scrub();
    uc_scrub_paused();
    uc_levelling();
    uc_dark_keys();
    uc_radio_waiting();
    uc_update_no_net();
    uc_pack_arrives();
    uc_packs_page();
    uc_packs_told();
    uc_packs_shared();
    uc_packs_order();
    uc_packs_offer();
    uc_lyrics();
    uc_lyric_line();
    uc_lyrics_long_line();
    uc_pod_search_left();
    uc_theme_preview();
    uc_plain_square();
    uc_home_tiles();
    uc_album_grid();
    uc_home_pane();
    uc_builtin_folders();
    uc_themes_rescan();
    uc_theme_designer();
    uc_theme_list_preview();
    uc_footer_stays();
    uc_wrap();
    uc_eq_names();
    uc_still_lines();
    uc_own_volume();
    uc_dial_seek();
    uc_disc_rows();
    uc_image_state();
    uc_header_art();
    uc_header_cover();
    uc_meter();
    uc_key_lights();
    uc_spin();
    uc_marks();
    uc_still_under();
    uc_hidden_width();
    uc_lines_from_bottom();
    uc_graph_ground();
    uc_footer_volume();
    uc_song_header();
    uc_opens_more();
    uc_idle();
    uc_rows_kept();
    uc_font_pairs();
    uc_home_hide();
    uc_home_move();
    uc_rows_move();                               /* (it adds songs) */
    uc_search_thread();
    uc_home_shuffle_albums();
    uc_cf_status();
    uc_shuffle_icons();
    uc_old_icon_font();
    uc_shuffle_several();                         /* (it adds songs too) */
    uc_pod_stream_failed();                       /* (an episode left loaded: the Shuffle all next leaves it) */
    uc_theme_unchanged();                         /* (late: a theme saved reads the themes again, without the checks' own) */
    uc_shuffling();                               /* (last: it starts a Shuffle all) */
    player_pause(g_player, 1);
    printf("ui-checks: %s\n", g_uc_bad ? "FAILED" : "ok");
    return g_uc_bad ? 1 : 0;
}

static int frame(const char *dir, const char *name)
{
    lv_obj_update_layout(lv_screen_active());
    lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB888);
    if (!img) return -1;
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.bmp", dir, name);
    int r = write_bmp(path, img);
    lv_draw_buf_destroy(img);
    printf("%s\n", path);
    return r;
}

static int motion(const char *dir, theme_t *themes, const ui_fonts_t *fonts, int theme)
{
    lv_tick_set_cb(fake_tick);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_buffers(d, g_fb, NULL, sizeof g_fb, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d, null_flush);
    ui_set_new_install(getenv("SIM_NEW_INSTALL") != NULL);   /* (a fresh install's Home) */
    ui_set_music_missing(getenv("SIM_NO_MUSIC") != NULL);   /* (no Music folder) */
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_battery(86, 0);   /* the desktop has no H2 battery: a fixed sample value */
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
    ui_set_theme(theme);
    ui_show("home");
    advance(300);
    char n[32];
    /* 1. pill slides from Albums to Artists */
    ui_key(UI_KEY_DOWN);
    for (int i = 0; i < 4; i++) { snprintf(n, sizeof n, "m%d-a%d", theme, i); frame(dir, n); advance(30); }
    advance(300);
    /* 2. open Albums: the new level slides over Home */
    ui_key(UI_KEY_UP);
    advance(300);
    ui_key(UI_KEY_OK);
    for (int i = 0; i < 4; i++) { snprintf(n, sizeof n, "m%d-b%d", theme, i); advance(i ? 45 : 15); frame(dir, n); }
    advance(300);
    /* 3. scroll past the bottom */
    for (int i = 0; i < 5; i++) { ui_key(UI_KEY_DOWN); advance(i < 4 ? 20 : 0); }
    for (int i = 0; i < 4; i++) { snprintf(n, sizeof n, "m%d-c%d", theme, i); frame(dir, n); advance(30); }
    advance(300);
    /* 4. back to Home: Albums slides away to the right */
    ui_key(UI_KEY_BACK);
    for (int i = 0; i < 4; i++) { snprintf(n, sizeof n, "m%d-d%d", theme, i); advance(i ? 45 : 15); frame(dir, n); }
    advance(300);
    /* 5. Now Playing slides up, then back down */
    ui_key(UI_KEY_BACK_LONG);
    for (int i = 0; i < 4; i++) { snprintf(n, sizeof n, "m%d-e%d", theme, i); advance(i ? 55 : 15); frame(dir, n); }
    advance(300);
    ui_key(UI_KEY_BACK);
    for (int i = 0; i < 4; i++) { snprintf(n, sizeof n, "m%d-f%d", theme, i); advance(i ? 55 : 15); frame(dir, n); }
    advance(300);
    /* 6. scrolling text: a playlist's long rows, re-rendered once a second as the
     * app does; frames every 1.5 s through two back-and-forth cycles */
    ui_show("playlist");
    for (int i = 0; i < 64; i++) {                 /* every 250 ms for 16 s */
        snprintf(n, sizeof n, "m%d-g%02d", theme, i);
        frame(dir, n);
        advance(250);
        if (i % 4 == 3) ui_tick_1s();
    }
    /* 7. fast scrolling: 40 wheel steps 20 ms apart through Songs */
    ui_show("songs");
    advance(300);
    for (int i = 0; i < 40; i++) { ui_key(UI_KEY_DOWN); advance(20); }
    advance(200);
    snprintf(n, sizeof n, "m%d-h0", theme);
    frame(dir, n);
    /* 8. Lyrics: the lines slide up one (the wheel here; the song does the
     * same): the screen at rest, then every 40 ms through the slide and past it */
    lf_stop_ask();
    lf_stop_wait(2000);
    lf_start("build/sim-data/lyrics-shots");
    sim_lyrics_seed("build/sim-data/lyrics-shots");
    cue_sample();
    ui_show("lyrics");
    advance(300);
    for (int i = 0; i < 9; i++) {
        snprintf(n, sizeof n, "m%d-i%d", theme, i);
        lv_obj_update_layout(lv_layer_top());
        lv_draw_buf_t *img = lv_snapshot_take(lv_layer_top(), LV_COLOR_FORMAT_RGB888);
        if (img) {
            char path[1024];
            snprintf(path, sizeof path, "%s/%s.bmp", dir, n);
            write_bmp(path, img);
            lv_draw_buf_destroy(img);
            printf("%s\n", path);
        }
        if (i == 0) ui_key(UI_KEY_DOWN);
        advance(40);
    }
    return 0;
}

/* ---- headless bench: what the UI costs at rest and while playing ----
 * The H2's loop (device/main.c) in real time: the UI's timers, a display in
 * direct mode like the H2's, and a poll that sleeps until the next timer.
 * For each case: loop wakeups, flushes and pixels sent to the panel per second,
 * and the process's CPU (the engine's thread too). */

static unsigned long g_flushes, g_flush_px, g_still_px;   /* still: drawn with no animation running (scrolling text) */
static void every_second(lv_timer_t *t);
static void every_100ms(lv_timer_t *t);

static void count_flush(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    (void)px;
    g_flushes++;
    g_flush_px += (unsigned long)lv_area_get_size(a);
    if (!lv_anim_count_running()) g_still_px += (unsigned long)lv_area_get_size(a);
    if (getenv("FATHOM_BENCH_AREAS")) printf("  flush %d,%d %dx%d\n", (int)a->x1, (int)a->y1, (int)lv_area_get_width(a), (int)lv_area_get_height(a));
    lv_display_flush_ready(d);
}

static double cpu_s(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static unsigned long bench_case(const char *name, int seconds, int max_wait)
{
    unsigned long wakeups = 0;
    uint32_t w0 = clock_ms32();                  /* the change of screen first, not counted */
    while (clock_ms32() - w0 < 1500) { uint32_t w = lv_timer_handler(); usleep((w > 50 ? 50 : w) * 1000); }
    g_flushes = g_flush_px = g_still_px = 0;
    double c0 = cpu_s();
    uint32_t t0 = clock_ms32();
    while (clock_ms32() - t0 < (uint32_t)seconds * 1000) {
        uint32_t wait = lv_timer_handler();
        int timeout = wait > (uint32_t)max_wait ? max_wait : (int)wait;
        wakeups++;
        if (timeout > 0) usleep((useconds_t)timeout * 1000);
    }
    double c = cpu_s() - c0;
    printf("%-28s %6.1f wakeups/s %6.1f flushes/s %8.0f px/s  cpu %5.2f %%\n", name, wakeups / (double)seconds,
           g_flushes / (double)seconds, g_flush_px / (double)seconds, 100.0 * c / seconds);
    return g_still_px;
}

static uint16_t g_bench_fb[UI_W * UI_H] __attribute__((aligned(64)));   /* (LVGL asserts an aligned buffer) */

/* The panel's pixels (only the parts redrawn since) against the screen drawn
 * whole: anything a render changed without LVGL redrawing it shows here. */
static int bench_fb_check(const char *name)
{
    lv_obj_update_layout(lv_screen_active());
    lv_draw_buf_t *img = lv_snapshot_take(lv_screen_active(), LV_COLOR_FORMAT_RGB565);
    if (!img) return -1;
    long bad = 0;
    for (int y = 0; y < UI_H; y++)
        if (memcmp(img->data + (size_t)y * img->header.stride, g_bench_fb + (size_t)y * UI_W, UI_W * 2)) bad++;
    lv_draw_buf_destroy(img);
    if (bad) printf("%-28s %ld rows on the panel differ from the screen\n", name, bad);
    return bad ? 1 : 0;
}

/* (and the time the UI takes over a turn of the wheel, the key's own work
 * before anything is drawn: the rows filled, measured, coloured; the median
 * of the keys', in the thread's own time. FATHOM_BENCH_SCROLL: the scrolling
 * cases alone, the loop turning between keys instead of sleeping, for
 * comparing two builds: sleeping, the Mac ran it on its slow cores or its
 * fast ones, and the times wandered by three times) */
static int g_bench_busy;
static int cmp_long(const void *a, const void *b) { long x = *(const long *)a, y = *(const long *)b; return (x > y) - (x < y); }

static long thread_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void bench_scroll(const char *name, int seconds, int max_wait)
{
    unsigned long wakeups = 0, steps = 0;
    static long key_us[4096];
    g_flushes = g_flush_px = g_still_px = 0;
    double c0 = cpu_s();
    uint32_t t0 = clock_ms32(), next = t0;
    while (clock_ms32() - t0 < (uint32_t)seconds * 1000) {
        uint32_t now = clock_ms32();
        if ((int32_t)(now - next) >= 0) {          /* down for 2 s, up for 2 s */
            long k0 = thread_us();
            ui_key((now - t0) / 2000 % 2 ? UI_KEY_UP : UI_KEY_DOWN);
            if (steps < sizeof key_us / sizeof *key_us) key_us[steps] = thread_us() - k0;
            next += 60;
            steps++;
        }
        uint32_t wait = lv_timer_handler();
        int32_t until = (int32_t)(next - clock_ms32());
        int timeout = wait > (uint32_t)max_wait ? max_wait : (int)wait;
        if (until < timeout) timeout = until < 0 ? 0 : until;
        wakeups++;
        if (timeout > 0 && !g_bench_busy) usleep((useconds_t)timeout * 1000);
    }
    /* the last animation ends, and the list's letter shown while it scrolled goes (700 ms after
     * the last step: on the top layer, which the panel has and the screen's picture hasn't, it
     * read as 72 rows of the panel unlike the screen) */
    uint32_t w0 = clock_ms32();
    while (clock_ms32() - w0 < 800) { uint32_t w = lv_timer_handler(); usleep((w > 20 ? 20 : w) * 1000); }
    double c = cpu_s() - c0;
    size_t nk = steps < sizeof key_us / sizeof *key_us ? steps : sizeof key_us / sizeof *key_us;
    qsort(key_us, nk, sizeof *key_us, cmp_long);
    printf("%-28s %6.1f wakeups/s %6.1f flushes/s %8.0f px/s  cpu %5.2f %%  (%lu steps, %ld us a key)\n", name,
           wakeups / (double)seconds, g_flushes / (double)seconds, g_flush_px / (double)seconds,
           100.0 * c / seconds, steps, nk ? key_us[nk / 2] : 0L);
}

/* A list's keys (down a hundred rows' worth, up as many, the list drawn after each):
 * the UI's own work for each, in the thread's own time; the steadiest figure for
 * comparing two builds. Back to back (3000 of them) the wheel is turned fast, 20 rows
 * a step; 85 ms apart (300, the loop turning between them, not sleeping) a row a step,
 * as the wheel is turned slowly. */
static void bench_keys(const char *name, const char *list, uint32_t apart)
{
    int keys = apart ? 300 : 3000;
    ui_show(list);
    long us = 0;
    for (int i = 0; i < keys; i++) {
        long k0 = thread_us();
        ui_key(i / 100 % 2 ? UI_KEY_UP : UI_KEY_DOWN);
        us += thread_us() - k0;
        uint32_t t0 = clock_ms32();
        do lv_timer_handler(); while (clock_ms32() - t0 < apart);
    }
    printf("%-28s %ld us a key (%d keys, %s)\n", name, us / keys, keys, apart ? "a row a step" : "back to back");
}

static void bench_pump(uint32_t ms)
{
    uint32_t t0 = clock_ms32();
    while (clock_ms32() - t0 < ms) { lv_timer_handler(); usleep(2000); }
}

/* Lyrics, the wheel turned fast, looked at while the lines slide: every part
 * of the panel is what the screen is (the strip of lines moves as one object,
 * three times the height that shows). Needs the simulator's library: run from
 * the repository's folder. */
static int bench_lyrics(void)
{
    if (!g_lib || !g_player) return 0;
    lf_stop_ask();
    lf_stop_wait(2000);
    lf_set_fetch(sim_lf_fetch);
    lf_start("build/sim-data/lyrics-shots");
    sim_lyrics_seed("build/sim-data/lyrics-shots");
    cue_sample();
    player_pause(g_player, 1);                    /* (the lines move with the wheel alone) */
    ui_show("nowplaying");
    bench_pump(300);
    ui_key(UI_KEY_MENU);                          /* its menu > Lyrics, as a person opens it */
    bench_pump(400);
    int row = ui_test_ctx_row("Lyrics");
    for (int i = 0; i < row; i++) { ui_key(UI_KEY_DOWN); bench_pump(150); }
    ui_key(UI_KEY_OK);
    char now[64];
    for (int i = 0; i < 100 && ui_test_lyrics(now, sizeof now) == LF_LOOKING; i++) bench_pump(20);
    bench_pump(300);
    if (row < 0 || ui_test_lyrics(now, sizeof now) != LF_FOUND) {
        /* (run where there is no library, as ctest runs it: nothing to look at) */
        printf("%-28s not shown (its row %d, its state %d): not looked at\n", "lyrics, the wheel fast", row, ui_test_lyrics(now, sizeof now));
        ui_show("home");
        return 0;
    }
    long bad = 0, looks = 0;
    for (int round = 0; round < 14; round++) {
        for (int k = 0; k < 3; k++) { ui_key(round < 7 ? UI_KEY_DOWN : UI_KEY_UP); bench_pump(12); }
        bench_pump(30);                            /* (part of the way) */
        lv_refr_now(NULL);
        lv_draw_buf_t *img = lv_snapshot_take(lv_layer_top(), LV_COLOR_FORMAT_RGB565);
        if (!img) return 1;
        long rows = 0;
        for (int y = 0; y < UI_H; y++)
            if (memcmp(img->data + (size_t)y * img->header.stride, g_bench_fb + (size_t)y * UI_W, UI_W * 2)) rows++;
        lv_draw_buf_destroy(img);
        if (rows) bad++;
        looks++;
    }
    bench_pump(500);
    printf("%-28s %ld of %ld looks while the lines slid: the panel was not the screen\n", "lyrics, the wheel fast", bad, looks);
    ui_show("home");
    bench_pump(300);
    return bad ? 1 : 0;
}

static int bench(theme_t *themes, const ui_fonts_t *fonts, int seconds)
{
    uint16_t *fb = g_bench_fb;
    lv_tick_set_cb(clock_ms32);
    lv_display_t *d = lv_display_create(UI_W, UI_H);
    lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d, fb, NULL, sizeof g_bench_fb, LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(d, count_flush);
    ui_set_new_install(getenv("SIM_NEW_INSTALL") != NULL);   /* (a fresh install's Home) */
    ui_set_music_missing(getenv("SIM_NO_MUSIC") != NULL);   /* (no Music folder) */
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_battery(86, 0);
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
    int th = 0;                                    /* (FATHOM_BENCH_THEME: a theme by its name, its layouts measured) */
    for (int i = 0; getenv("FATHOM_BENCH_THEME") && i < g_n_themes; i++)
        if (!strcmp(themes[i].name, getenv("FATHOM_BENCH_THEME"))) th = i;
    ui_set_theme(th);
    lv_timer_create(every_second, 1000, NULL);
    lv_timer_create(every_100ms, 100, NULL);
    int max_wait = getenv("FATHOM_BENCH_MAX_WAIT") ? atoi(getenv("FATHOM_BENCH_MAX_WAIT")) : 1000;
    int bad = 0;

    if ((g_bench_busy = getenv("FATHOM_BENCH_SCROLL") != NULL)) goto scrolling;   /* (the lists scrolled, alone: comparing two builds) */
    if (getenv("FATHOM_BENCH_SCREENS")) {          /* every screen of the pictures, at rest: those that draw anything */
        int secs = atoi(getenv("FATHOM_BENCH_SCREENS")) > 0 ? atoi(getenv("FATHOM_BENCH_SCREENS")) : 2;
        for (size_t i = 0; i < sizeof screens / sizeof *screens; i++) {
            ui_show(screens[i]);
            unsigned long still = bench_case(screens[i], secs, max_wait);
            if (still) printf("  ^ %s drew %lu pixels at rest\n", screens[i], still);
        }
        ui_show("home");
        return 0;
    }
    ui_show("home");
    bad += bench_case("home, paused", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    bad += bench_fb_check("home, paused");
    ui_show("albums");
    bad += bench_case("albums, paused", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    bad += bench_fb_check("albums, paused");
    ui_show("nowplaying");
    bad += bench_case("now playing, paused", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    bad += bench_fb_check("now playing, paused");
    if (g_player) player_pause(g_player, 0);
    bench_case("now playing, playing", seconds, max_wait);
    bad += bench_fb_check("now playing, playing");
    ui_show("albums");
    bad += bench_case("albums, playing", seconds, max_wait) != 0;   /* a list while music plays: nothing either */
    bad += bench_fb_check("albums, playing");
    ui_show("eqedit");                             /* (the EQ's curve was drawn whole every second) */
    bad += bench_case("eq editor, paused", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    bad += bench_fb_check("eq editor, paused");
    ui_show("eqband");
    bad += bench_case("eq band, paused", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    bad += bench_fb_check("eq band, paused");
    ui_key(UI_KEY_DOWN);                           /* (its gain being turned: the curve follows it) */
    bench_pump(300);
    bad += bench_fb_check("eq band, gain turned");
    ui_show("themeedit");                          /* (its preview was drawn whole every second) */
    bad += bench_case("theme editor, paused", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    bad += bench_fb_check("theme editor, paused");
    ui_show("nowplaying");
    ui_set_awake(0);
    bad += bench_case("screen off, playing", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    if (g_player) player_pause(g_player, 1);
    bad += bench_case("screen off, paused", seconds, max_wait) != 0;   /* at rest: nothing redrawn */
    ui_set_awake(1);
    bench_case("woken, paused", 2, max_wait);
    bad += bench_fb_check("woken, paused");
scrolling:
    ui_show("songs");                              /* the wheel turned, a step every 60 ms */
    bench_scroll("songs, scrolling", seconds, max_wait);
    bad += bench_fb_check("songs, scrolling");
    ui_show("albums");                             /* ...and a list with covers in its rows */
    bench_scroll("albums, scrolling", seconds, max_wait);
    bad += bench_fb_check("albums, scrolling");
    settings_set_int("display.covers", 3);         /* ...and the songs, each with its album's (a longer list) */
    ui_show("songs");
    bench_scroll("songs, covers, scrolling", seconds, max_wait);
    bad += bench_fb_check("songs, covers, scrolling");
    if (g_bench_busy) {                            /* ...and each, the keys back to back */
        bench_keys("songs, covers, keys", "songs", 0);
        bench_keys("songs, covers, keys slowly", "songs", 85);
        settings_set_int("display.covers", UI_COVERS_DEFAULT);
        bench_keys("songs, keys", "songs", 0);
        bench_keys("songs, keys slowly", "songs", 85);
        bench_keys("albums, keys", "albums", 0);
        bench_keys("albums, keys slowly", "albums", 85);
        return 0;
    }
    settings_set_int("display.covers", UI_COVERS_DEFAULT);
    bad += bench_lyrics();
    return bad ? 1 : 0;
}

/* ---- interactive ---- */

#ifdef FATHOM_SIM_HEADLESS
/* (built without SDL: no window and no sound; the headless modes are all there is) */
int out_sdl_create(audio_output_t *out) { (void)out; return -1; }
#else
static uint32_t sdl_ticks(void) { return SDL_GetTicks(); }
#endif

static int g_theme;  /* theme shown now; T cycles from here */

static void on_key(lv_event_t *e)
{
    uint32_t k = lv_event_get_key(e);
    switch (k) {
    case LV_KEY_UP: ui_key(UI_KEY_UP); break;
    case LV_KEY_DOWN: ui_key(UI_KEY_DOWN); break;
    case LV_KEY_ENTER: ui_key(UI_KEY_OK); break;
    case LV_KEY_ESC: case LV_KEY_BACKSPACE: ui_key(UI_KEY_BACK); break;
    case LV_KEY_LEFT: ui_key(UI_KEY_PREV); break;
    case LV_KEY_RIGHT: ui_key(UI_KEY_NEXT); break;
    case 'n': case 'N': ui_key(UI_KEY_BACK_LONG); break;
    case 'm': case 'M': ui_key(UI_KEY_MENU); break;
    case 'h': case 'H': ui_key(UI_KEY_MENU_LONG); break;
    case '[': ui_key(UI_KEY_DIMMER); break;
    case ',': ui_key(UI_KEY_SEEK_BACK); break;
    case '.': ui_key(UI_KEY_SEEK_FWD); break;
    case ']': ui_key(UI_KEY_BRIGHTER); break;
    case ' ': ui_key(UI_KEY_PLAY); break;
    case 't': case 'T':
        g_theme = (g_theme + 1) % ui_theme_count();
        ui_set_theme(g_theme);
        break;
    case 'q': case 'Q': exit(0);
    default: break;
    }
}

static void every_second(lv_timer_t *t) { (void)t; ui_tick_1s(); }
static void every_100ms(lv_timer_t *t) { (void)t; (void)ui_tick(); }

static void scan_progress(int done, int total, const char *path, void *ctx)
{
    (void)ctx;
    if (total > 0) fprintf(stderr, "\rscanning %d/%d  %-50.50s", done, total, path);
}

/* Screenshots: the second album, cued (not playing) */
static void cue_sample(void)
{
    if (!g_player || !g_lib) return;
    lib_list_t albums, tracks;
    if (library_list(g_lib, LIB_ALBUMS, 0, &albums) > 1 &&
        library_list(g_lib, LIB_ALBUM_TRACKS, albums.ids[1], &tracks) > 0) {
        player_cue(g_player, tracks.ids, tracks.n, 0);
        library_list_free(&tracks);
        if (getenv("FATHOM_SIM_PLAYING")) {      /* showcase pictures: playing, a little way in */
            player_pause(g_player, 0);
            usleep(300 * 1000);
            player_seek_by(g_player, 83000);
            usleep(300 * 1000);
            player_tick(g_player);
        }
    }
    library_list_free(&albums);
}

/* Library, engine and player. Screenshots use a silent output and a cued (not playing)
 * album; with FATHOM_SIM_PLAYING set, it plays (silently, in real time) from 1:23. */
static void setup_player(const char *music, int silent)
{
    mkdir("build/sim-data", 0755);
    settings_load(silent ? "" : "build/sim-data/settings.ini");   /* screenshots: defaults, never saved */
    sim_language_set(settings_get("display.language", ""));
    /* FATHOM_SIM_DB: another library file (a copy with other names, to look at
     * other scripts); FATHOM_SIM_PACKS: where character packs are (build/packs) */
    /* FATHOM_SIM_PACK_FIRST: the pack whose shapes draw the characters several have ("zh-hans") */
    const char *db = getenv("FATHOM_SIM_DB"), *packs = getenv("FATHOM_SIM_PACKS");
    ui_packs_dir(packs ? packs : "build/packs");
    ui_packs_first(getenv("FATHOM_SIM_PACK_FIRST"));
    g_lib = library_open(db && *db ? db : DB_PATH, ART_DIR);
    if (!g_lib) return;
    library_set_playlist_dir(g_lib, "build/sim-data/playlists");
    if (music) {
        int n = library_scan(g_lib, music, scan_progress, NULL);
        fprintf(stderr, "\nlibrary: %d tracks\n", n);
    }
    static audio_output_t out;
    static out_null_stats_t stats;
    if (silent && (getenv("FATHOM_SIM_PLAYING") || g_bench)) out_clock_create(&out);   /* silent, in real time */
    else if (silent || out_sdl_create(&out)) out_null_create(&out, &stats);
    g_eng = engine_new(&out);
    g_player = g_eng ? player_new(g_lib, g_eng) : NULL;
    if (silent) cue_sample();
}

int main(int argc, char **argv)
{
    const char *shots = NULL, *motion_dir = NULL, *music = NULL, *lang_file = NULL;
    const char *stale_dir = NULL, *themes_named = NULL;
    int stale_on = 0;
    int theme = 0, zoom = 3, bench_s = 0, wifi_wait = 0, type_test = 0, ui_checks = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--screenshots") && i + 1 < argc) shots = argv[++i];
        else if (!strcmp(argv[i], "--motion") && i + 1 < argc) motion_dir = argv[++i];
        else if (!strcmp(argv[i], "--stale-check")) { stale_on = 1; theme = -1; if (i + 1 < argc && argv[i + 1][0] != '-') stale_dir = argv[++i]; }
        else if (!strcmp(argv[i], "--themes") && i + 1 < argc) themes_named = g_sim_themes = argv[++i];
        else if (!strcmp(argv[i], "--theme-shots") && i + 1 < argc) { shots = argv[++i]; g_theme_shots = 1; }
        else if (!strcmp(argv[i], "--theme") && i + 1 < argc) theme = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--zoom") && i + 1 < argc) zoom = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--music") && i + 1 < argc) music = argv[++i];
        else if (!strcmp(argv[i], "--lang-check") && i + 1 < argc) lang_file = argv[++i];
        else if (!strcmp(argv[i], "--wifi-wait")) wifi_wait = 1;
        else if (!strcmp(argv[i], "--type-test")) type_test = wifi_wait = 1;   /* (set up as that test is) */
        else if (!strcmp(argv[i], "--ui-checks")) ui_checks = wifi_wait = g_bench = 1;   /* (and its songs last, as they do on the H2) */
        else if (!strcmp(argv[i], "--bench")) { bench_s = i + 1 < argc && atoi(argv[i + 1]) > 0 ? atoi(argv[++i]) : 5; g_bench = 1; }
        else { fprintf(stderr, "usage: %s [--theme N] [--zoom Z] [--music DIR] [--themes DIR] | --screenshots DIR | --theme-shots DIR | --motion DIR | --bench [S] | --wifi-wait\n", argv[0]); return 2; }
    }

    struct stat td;
    if (themes_named && (stat(themes_named, &td) || !S_ISDIR(td.st_mode))) {
        /* (a check of the example themes would pass on the built-in ones alone) */
        fprintf(stderr, "%s: --themes %s: no such folder\n", argv[0], themes_named);
        return 2;
    }

    lv_init();
    static theme_t themes[UI_MAX_THEMES];
    g_themes = themes;
    g_n_themes = ui_load_themes(FATHOM_ASSETS_DIR, SIM_THEMES, themes, UI_MAX_THEMES);
    const ui_fonts_t *fonts = g_n_themes > 0 ? ui_theme_fonts(&themes[0]) : NULL;
    if (!fonts) return 1;
    char scratch[PATH_MAX] = "";
    if (wifi_wait && ww_scratch(scratch, sizeof scratch)) return 1;   /* (its own empty library, wherever it's run from) */
    setup_player(music, shots || motion_dir || bench_s || lang_file || wifi_wait || stale_on);
    if (bench_s) return bench(themes, fonts, bench_s);
    if (wifi_wait) {
        int bad = ui_checks ? ui_check(themes, fonts) : type_test ? type_check(themes, fonts) : wifi_wait_check(themes, fonts);
        nftw(scratch, ww_rm, 8, FTW_DEPTH | FTW_PHYS);
        return bad;
    }
    rdir_set_fetch(sim_dir_fetch);
    g_shots = shots != NULL;
    podsync_set_fetch(sim_pod_fetch);
    podsync_set_download(sim_pod_get);
    if (shots || lang_file || stale_on) sim_pod_seed("build/sim-data/podcasts-shots");
    podsync_start(shots || lang_file || stale_on ? "build/sim-data/podcasts-shots" : "build/sim-data/podcasts");
    const char *covers = shots || lang_file || stale_on ? "build/sim-data/covers-shots" : "build/sim-data/covers";
    library_set_found_covers(covers);
    cf_set_fetch(sim_cf_fetch);
    cf_set_download(sim_cf_download);
    if (shots || lang_file || stale_on) cf_set_mb_gap_ms(0);
    cf_start(covers);
    const char *lyr = shots || lang_file || stale_on ? "build/sim-data/lyrics-shots" : "build/sim-data/lyrics";
    lf_set_fetch(sim_lf_fetch);
    lf_start(lyr);
    if (shots || lang_file || stale_on) sim_lyrics_seed(lyr);
    ricon_set_fetch(sim_icon_fetch);
    ricon_start(shots || lang_file || stale_on ? "build/sim-data/radio-icons-shots" : "build/sim-data/radio-icons");
    if (shots || lang_file || stale_on) sim_icon_seed("build/sim-data/radio-icons-shots");
    if (lang_file) { g_shots = 1; return lang_check(lang_file, themes, fonts); }
    if (shots) return screenshots(shots, themes, fonts);
    if (stale_on) return stale_check(stale_dir, themes, fonts, theme);
    if (motion_dir) return motion(motion_dir, themes, fonts, theme);

#ifdef FATHOM_SIM_HEADLESS
    (void)zoom;
    (void)theme;
    (void)on_key;
    fprintf(stderr, "fathom-sim: built without SDL (FATHOM_SIM_HEADLESS): the headless modes only\n");
    return 2;
#else
    lv_tick_set_cb(sdl_ticks);
    lv_display_t *disp = lv_sdl_window_create(UI_W, UI_H);
    lv_sdl_window_set_zoom(disp, (uint8_t)(zoom < 1 ? 1 : zoom));
    lv_indev_t *kb = lv_sdl_keyboard_create();
    lv_group_t *g = lv_group_create();
    lv_indev_set_group(kb, g);

    ui_set_new_install(getenv("SIM_NEW_INSTALL") != NULL);   /* (a fresh install's Home) */
    ui_set_music_missing(getenv("SIM_NO_MUSIC") != NULL);   /* (no Music folder) */
    ui_init(lv_screen_active(), themes, g_n_themes, fonts, 1, g_lib, g_player);
    ui_set_hooks(&g_hooks);
    ui_set_battery(86, 0);   /* the desktop has no H2 battery: a fixed sample value */
    ui_volume(60, 100, -2000, NULL, 0);   /* (a sample volume: no mixer here) */
    ui_test_meter(SIM_METER);   /* (a sample of music for a spectrum meter: pictures that are the same each time) */
    g_theme = theme >= 0 && theme < g_n_themes ? theme : 0;
    ui_set_theme(g_theme);

    lv_obj_t *sink = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(sink);
    lv_obj_set_size(sink, 0, 0);
    lv_group_add_obj(g, sink);
    lv_obj_add_event_cb(sink, on_key, LV_EVENT_KEY, NULL);
    lv_timer_create(every_second, 1000, NULL);
    lv_timer_create(every_100ms, 100, NULL);

    for (;;) {
        uint32_t wait = lv_timer_handler();
        SDL_Delay(wait < 5 ? 5 : wait > 16 ? 16 : wait);
    }
#endif
}
