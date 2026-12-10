/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * A small coverage-guided fuzzer for Fathom's parsers (macOS's clang has no
 * libFuzzer): the libraries are built with -fsanitize-coverage=trace-pc-guard
 * and ASan/UBSan (tools/fuzz/build.sh); this program keeps every input that
 * reaches a new edge and mutates the kept ones.
 *
 *   fuzz TARGET SECONDS SEED... -> crash-TARGET-PID-TIME (the input) on a crash
 *   fuzz TARGET -run FILE...    -> run inputs once (to reproduce)
 *
 * TARGET: json feed opml search chapters dates cue m3u theme layout stream rfmeta rdir
 * cover mp3 flac ogg opus dsf dff wav aiff fat play art zip settings lang wifitxt batlog
 * radio release clock (and TZ rules) keys upt stage url http pods wifi font. Seeds: the files in
 * tests/data and tests/fixtures, and a few music files' first 64-400 KB.
 * FUZZ_TMP: where the file targets write their input (default /tmp);
 * FUZZ_CORPUS: a folder each new input is kept in, to seed the next run.
 * Run with ASAN_OPTIONS=detect_leaks=0 (macOS has no leak checker).
 * Found on 2026-11-21: a PNG of 0-bit samples (8 % 0), nonsense podcast
 * lengths and chapter times (overflow).
 */
#include <dirent.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "audio/decoder.h"
#include "audio/dsd.h"
#include "audio/streamlist.h"
#include "core/batlog.h"
#include "core/lang.h"
#include "core/pods.h"
#include "core/settings.h"
#include "core/tz.h"
#include "core/wifictry.h"
#include "core/wifitxt.h"
#include "core/wifiwhy.h"
#include "library/keys.h"
#include "library/artdec.h"
#include "library/cue.h"
#include "library/fatwalk.h"
#include "library/playlist.h"
#include "library/tags.h"
#include "library/scripts.h"
#include "net/coverfind.h"
#include "library/lyrics.h"
#include "net/lyricfind.h"
#include "net/json.h"
#include "net/netclock.h"
#include "net/neturl.h"
#include "net/podcast.h"
#include "net/portal.h"
#include "net/radioicon.h"
#include "net/radiodir.h"
#include "net/unzip.h"
#include "net/update.h"
#include "player/radio.h"
#include "player/rfmeta.h"
#include "sys/hibyupt.h"
#include "ui/glyphpack.h"
#include "ui/layout.h"
#include "ui/theme.h"

/* ---------- coverage ---------- */

static uint8_t *g_hit, *g_seen;
static uint32_t g_n_guards;

void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop);
void __sanitizer_cov_trace_pc_guard(uint32_t *guard);
void __sanitizer_set_death_callback(void (*cb)(void));

void __sanitizer_cov_trace_pc_guard_init(uint32_t *start, uint32_t *stop)
{
    if (start == stop || *start) return;
    for (uint32_t *g = start; g < stop; g++) *g = ++g_n_guards;
}

void __sanitizer_cov_trace_pc_guard(uint32_t *guard)
{
    if (g_hit) g_hit[*guard] = 1;
}

/* ---------- the targets ---------- */

static char g_tmp[512];   /* a file for the targets that read one */

static const char *as_file(const uint8_t *d, size_t n, const char *ext)
{
    snprintf(g_tmp, sizeof g_tmp, "%s/fuzz-in.%s", getenv("FUZZ_TMP") ? getenv("FUZZ_TMP") : "/tmp", ext);
    FILE *f = fopen(g_tmp, "wb");
    if (!f) { perror(g_tmp); exit(2); }
    fwrite(d, 1, n, f);
    fclose(f);
    return g_tmp;
}

static void json_walk(json_t v, int depth)
{
    if (depth > 64) return;
    char s[64];
    json_string(v, s, sizeof s);
    json_int(v, 0);
    json_bool(v, 0);
    size_t at = 0;
    json_t c;
    if (json_type(v) == JSON_ARRAY || json_type(v) == JSON_OBJECT)
        while (json_next(v, &at, &c)) json_walk(c, depth + 1);
    json_member(v, "name", &c);
}

static char *exact(const char *s, size_t n);

/* (in a block exactly its size: json.h says it never reads past the text) */
static void t_json(const char *s, size_t n)
{
    char *b = exact(s, n);
    json_walk(json_root(b, n), 0);
    free(b);
}

/* (the feed, OPML and search readers too: given a length, they read no further) */
static void t_feed(const char *s, size_t n)
{
    static pod_show_t show;
    static pod_episode_t eps[POD_MAX_EPISODES];
    memset(&show, 0, sizeof show);
    char *b = exact(s, n);
    pod_parse_feed(b, n, &show, eps, POD_MAX_EPISODES);
    pod_feed_complete(b, n);
    free(b);
}

static void t_opml(const char *s, size_t n)
{
    static pod_show_t out[POD_MAX_SHOWS];
    char *b = exact(s, n);
    pod_parse_opml(b, n, out, POD_MAX_SHOWS);
    free(b);
}

static void t_search(const char *s, size_t n)
{
    static pod_show_t out[POD_SEARCH_MAX];
    char *b = exact(s, n);
    pod_parse_search(b, n, out, POD_SEARCH_MAX);
    free(b);
}

static void t_chapters(const char *s, size_t n)
{
    static pod_chapter_t out[64];
    pod_parse_chapters(s, n, out, 64);
}

static void t_dates(const char *s, size_t n)
{
    (void)n;
    pod_parse_date(s);
    pod_parse_duration(s);
}

static void t_cue(const char *s, size_t n)
{
    static cue_sheet_t sh;
    cue_parse(s, n, &sh);
    size_t ol;
    free(cue_to_utf8(s, n, &ol));
    char file[256];
    uint32_t a, b;
    cue_part_parse(s, file, sizeof file, &a, &b);
}

static void t_m3u(const char *s, size_t n)
{
    m3u_t m;
    memset(&m, 0, sizeof m);
    if (m3u_parse(s, n, "/mnt/sd/Music/Some Folder", "fallback", &m) == 0) m3u_free(&m);
    char k[256];
    path_loose_key(s, 2, k, sizeof k);
    text_loose_key(s, k, sizeof k);
    text_search_fold(s, k, sizeof k);
    char p[1024];
    snprintf(p, sizeof p, "%s", s);
    path_normalize(p);
}

static void t_theme(const char *s, size_t n)
{
    (void)n;
    theme_t t;
    char err[256], out[8192];
    if (theme_parse(s, &t, err, sizeof err) == 0) {
        theme_validate(&t, err, sizeof err);
        theme_format(&t, out, sizeof out);
    }
}

/* A layout file (the theme engine's): its first byte picks the screen it is read for, the rest
 * is the file; read, then warned about with Studio Mint's colours (run from the repository) */
static void t_layout(const char *s, size_t n)
{
    static theme_t th;
    static int have;
    if (!have) {
        char e[256];
        have = theme_load_file("assets/themes/studio-mint.theme", &th, e, sizeof e) == 0 ? 1 : -1;
    }
    if (n < 1) return;
    static layout_t l;                          /* (zeroed once: read into again, its elements given back) */
    char err[2048], msg[4096];
    layout_screen_t screen = (layout_screen_t)((unsigned char)s[0] % LAYOUT_N);
    if (layout_parse(s + 1, screen, &l, err, sizeof err) == 0 && have > 0) {
        layout_validate(&l, &th, msg, sizeof msg);
        const char *pics[64];
        layout_pictures(&l, pics, 64);
    }
    layout_release(&l);
}

static void t_stream(const char *s, size_t n)
{
    char out[1024];
    streamlist_first(s, n, "http://example.com/a/b.m3u", out, sizeof out);
    streamlist_hls_pick(s, n, "https://example.com/live/master.m3u8", out, sizeof out);
}

static void t_rfmeta(const char *s, size_t n)
{
    (void)n;
    char a[128], t[128], v[256];
    rf_parse(s, a, sizeof a, t, sizeof t, v, sizeof v);
}

static void t_rdir(const char *s, size_t n)
{
    static radio_station_t st[200];
    static rdir_meta_t meta[200];
    static rdir_country_t c[300];
    rdir_parse_stations(s, n, st, meta, 200);
    rdir_parse_countries(s, n, c, 300);
}

static void t_cover(const char *s, size_t n)
{
    cf_album_t a;
    memset(&a, 0, sizeof a);
    snprintf(a.title, sizeof a.title, "OK Computer");
    snprintf(a.artist, sizeof a.artist, "Radiohead");
    a.year = 1997;
    static cf_match_t m[16];
    int k = cf_parse_mb(s, n, &a, m, 16);
    if (k > 0) cf_pick(&a, m, k);
    k = cf_parse_apple(s, n, &a, m, 16);
    if (k > 0) cf_pick(&a, m, k);
    char norm[256];
    cf_norm(s, 1, norm, sizeof norm);
    cf_norm(s, 0, norm, sizeof norm);
}

/* Lyrics: a text's lines and times (an .lrc, a tag's, LRCLIB's), and LRCLIB's answer */
static void t_lyrics(const uint8_t *d, size_t n)
{
    lyrics_t l;
    lyrics_looks_synced((const char *)d, n);
    if (lyrics_parse((const char *)d, n, &l)) return;
    for (int i = 0; i < l.n; i++) {
        if (strlen(lyrics_line(&l, i)) > 3 * n) abort();          /* (Windows-1252 read as UTF-8: three times at most, for € ™ …) */
        if (l.synced && i && l.line[i].ms < l.line[i - 1].ms) abort();
        if (l.synced && l.line[i].ms < 0) abort();
    }
    static const int32_t at[] = {-5, 0, 1, 999, 60000, 3600000, INT32_MAX};
    for (size_t k = 0; k < sizeof at / sizeof at[0]; k++) {
        int i = lyrics_at(&l, at[k]);
        if (i < -1 || i >= l.n) abort();
    }
    lyrics_free(&l);
}

static void t_lyricfind(const char *s, size_t n)
{
    static const int dur[] = {0, 1, 180, 100000};
    for (size_t k = 0; k < sizeof dur / sizeof dur[0]; k++) {
        char *text = NULL;
        size_t tl = 0;
        for (int search = 0; search < 2; search++) {   /* (the song's answer; the search's list) */
            lf_song_t song = {.artist = "Somebody", .title = "A song", .duration_s = dur[k]};
            int r = search ? lf_pick_timed(s, n, &song, &text, &tl) : lf_parse(s, n, dur[k], &text, &tl);
            if ((r == 1) != (text != NULL)) abort();
            if (text) {
                lyrics_t l;
                if (strlen(text) != tl) abort();
                if (lyrics_parse(text, tl, &l) == 0) lyrics_free(&l);
                free(text);
                text = NULL;
            }
        }
    }
}

static void t_tags(const uint8_t *d, size_t n, const char *ext)
{
    tags_t t;
    tags_read(as_file(d, n, ext), &t);
    char *cue = NULL;
    size_t cl;
    if (tags_cuesheet(g_tmp, &cue, &cl) == 0) free(cue);
    unsigned char *pic = NULL;
    size_t pl;
    if (tags_picture(g_tmp, &pic, &pl) == 0) free(pic);
    long off, len;
    tags_picture_at(g_tmp, &off, &len);
    char *ly = NULL;
    size_t ll;
    if (tags_lyrics(g_tmp, &ly, &ll) == 0) {
        lyrics_t l;
        if (lyrics_parse(ly, ll, &l) == 0) lyrics_free(&l);
        free(ly);
    }
    pod_chapter_t ch[32];
    pod_file_chapters(g_tmp, ch, 32);
}

static void t_art(const uint8_t *d, size_t n)
{
    art_limits_t lim = {4 << 20, 4LL << 20, 4 << 20, 0};
    unsigned char *rgb = NULL;
    int w, h;
    if (art_decode_mem(d, n, 120, &lim, &rgb, &w, &h) == 0) free(rgb);
}

static void t_dsd(const uint8_t *d, size_t n, const char *ext)
{
    audio_format_t fmt;
    dsd_dec_t *x = dsd_open(as_file(d, n, ext), 0, &fmt);
    if (!x) return;
    static int32_t out[4096 * 8];
    for (int i = 0; i < 8; i++) if (dsd_read(x, out, 512) <= 0) break;
    dsd_seek(x, 1000);
    dsd_read(x, out, 512);
    dsd_close(x);
}

/* A file played as the engine plays it (decoder.c, the formats it reads
 * without FFmpeg, by what the file starts with): read a while, a seek to its
 * middle and back to the start. It must end, never hang or read past what
 * the decoder said it would give. */
static void t_play(const uint8_t *d, size_t n)
{
    const char *ext = n >= 4 && !memcmp(d, "fLaC", 4) ? "flac" : n >= 4 && !memcmp(d, "OggS", 4) ? "ogg"
                    : n >= 4 && !memcmp(d, "DSD ", 4) ? "dsf" : n >= 4 && !memcmp(d, "FRM8", 4) ? "dff" : "mp3";
    audio_format_t f;
    decoder_t *x = decoder_open(as_file(d, n, ext), &f);
    if (!x) return;
    if (f.channels < 1 || f.channels > 8 || !f.rate) abort();
    static int32_t out[4096 * 8 + 1];
    out[4096 * f.channels] = 0x5a5a5a5a;           /* (past the most it may write) */
    long r;
    for (int i = 0; i < 64 && (r = decoder_read(x, out, 4096)) > 0; i++)
        if (r > 4096) abort();
    if (f.total_frames && decoder_seek(x, f.total_frames / 2) == 0) decoder_read(x, out, 4096);
    if (decoder_seek(x, 0) == 0) decoder_read(x, out, 1000);
    if (out[4096 * f.channels] != 0x5a5a5a5a) abort();
    decoder_close(x);
}

static int zsink(const void *data, size_t len, void *ctx) { (void)data; (void)len; (void)ctx; return 0; }

static void t_zip(const uint8_t *d, size_t n)
{
    zip_t z;
    if (zip_open(&z, as_file(d, n, "zip"))) return;
    zip_entry_t e;
    for (int i = 0; i < 16 && zip_next(&z, &e) > 0; i++)
        if (e.usize < (1u << 20)) zip_extract(&z, &e, zsink, NULL, NULL);
    zip_close(&z);
}

static void t_settings(const uint8_t *d, size_t n)
{
    const char *path = as_file(d, n, "ini");
    settings_load(path);
    settings_get("a.b", "x");
    settings_get_int("volume", 3);
    settings_get_i64("clock.last", 0);
    /* ...and saved with a change, and read back: what it held is still there */
    char was[64];
    snprintf(was, sizeof was, "%s", settings_get("a.b", ""));
    settings_set("fuzz.changed", "1");
    if (settings_save() == 0) {
        settings_load(path);
        if (strncmp(settings_get("a.b", ""), was, sizeof was - 1) || strcmp(settings_get("fuzz.changed", ""), "1")) abort();
    }
}

static void t_lang(const uint8_t *d, size_t n)
{
    lang_load(as_file(d, n, "lang"));
    tr("Settings");
    char out[128];
    tr_fill(out, sizeof out, "%s tracks", "12", NULL);
}

static void t_wifitxt(const char *s, size_t n)
{
    wifitxt_net_t nets[WIFITXT_MAX];
    int bad = 0;
    int k = wifitxt_parse(s, n, nets, WIFITXT_MAX, &bad);
    for (int i = 0; i < k; i++)                  /* (each a string that ends inside its array) */
        if (strlen(nets[i].ssid) > 32 || strlen(nets[i].pass) > 64) abort();
}

static void t_batlog(const uint8_t *d, size_t n)
{
    /* the file as a cut or a bad card left it, read back and reported both ways */
    batrec_t *r = NULL;
    int k = batlog_load(as_file(d, n, "bat"), NULL, 1000, &r);
    if (k > 0) {
        static batrep_t rep;
        batlog_report(r, k, 1, &rep);
        batlog_report(r, k, 7, &rep);
    }
    free(r);
    /* ...and taken on by a start: trimmed, noted, written */
    static batlog_t b;
    batlog_open(&b, g_tmp, 1795000000, 5);
    batlog_note(&b, 20, 80, 0);
    batlog_clock_set(&b, 1795003600, 30);
    batlog_off(&b, 40);
}

/* What headphones send (AirPods' packets, a Bose stream's frames: from
 * outside, over Bluetooth), the state written for the player and read back
 * (the same), and the buds' in and out as the player follows them */
static void t_pods(const char *s, size_t n)
{
    const uint8_t *d = (const uint8_t *)s;
    pods_t p, q;
    pods_init(&p);
    pods_packet(&p, d, n);
    size_t at = 0, f;
    while (at < n && (f = pods_bmap_frame(d + at, n - at)) > 0) {
        if (f > n - at) abort();
        pods_bmap_packet(&p, d + at, f);
        at += f;
    }
    char text[256], bat[64];
    pods_format(&p, text, sizeof text);
    if (pods_parse(&q, text) || memcmp(&p, &q, sizeof p)) abort();
    pods_battery_text(&p, 1, bat, sizeof bat);
    pods_battery_text(&p, 0, bat, 8);
    pods_parse(&q, s);
    pods_ear_t e;
    pods_ear_reset(&e);
    for (size_t i = 0; i < n && i < 64; i++) pods_ear_step(&e, (int)(d[i] % 4) - 1, d[i] & 4, (uint32_t)i * 997u, d[i] & 8);
}

/* wpa_supplicant's lines (what a network said, and a beacon's elements as
 * hex: from outside, over the air), a line at a time */
static void t_wifi(const char *s, size_t n)
{
    char *b = malloc(n + 1);
    memcpy(b, s, n + 1);
    wifiwhy_info_t w;
    wifiwhy_init(&w);
    wifictry_t t;
    wifictry_init(&t);
    for (char *l = b, *e; l; l = e ? e + 1 : NULL) {
        e = strchr(l, '\n');
        if (e) *e = '\0';
        wifiwhy_line(&w, l);
        char cc[3];
        if (wifictry_from_ies(l, cc)) {
            if (strlen(cc) != 2 || cc[0] < 'A' || cc[0] > 'Z' || cc[1] < 'A' || cc[1] > 'Z') abort();
            wifictry_vote(&t, cc, 1 + (int)(strlen(l) % 3));
        } else if (cc[0]) abort();
    }
    if (w.channel < 0 || w.channel > 180) abort();
    const char *c = wifictry_pick(&t);
    if (c && strlen(c) != 2) abort();
    free(b);
}

static void t_radio(const char *s, size_t n)
{
    (void)n;
    static radio_station_t st[64];
    int k = radio_parse(s, st, 64);
    char line[1024], a[128], t[128];
    for (int i = 0; i < k; i++) radio_line(&st[i], line, sizeof line);
    radio_split_meta(s, a, sizeof a, t, sizeof t);
    radio_icon_ok(s);
}

static void t_release(const char *s, size_t n)
{
    update_release_t r;
    update_parse_release(s, n, &r);
    int v[3];
    update_parse_version(s, v);
    update_is_newer(s, "0.21.0");
    update_is_newer("v0.21.0", s);
}

static void t_clock(const char *s, size_t n)
{
    netclock_parse_date(s, n);
    tz_find(s);
    /* the input as a POSIX TZ rule, around a year and at its ends */
    static const int64_t at[] = {0, 1767225600LL, 1782000000LL, 1798761599LL, 4102444800LL};
    for (size_t i = 0; i < sizeof at / sizeof at[0]; i++) tz_rule_offset(s, at[i]);
}

/* A copy of s in a block exactly its size (no NUL after it): a reader of a
 * span that reads past it stops the run under ASan */
static char *exact(const char *s, size_t n)
{
    char *b = malloc(n ? n : 1);
    memcpy(b, s, n);
    return b;
}

/* out (a block of cap bytes) as the writers promise it: a string within it,
 * one line (no control character) when line is set */
static void check_out(const char *out, size_t cap, int line)
{
    size_t k = strnlen(out, cap);
    if (k >= cap) abort();
    for (size_t i = 0; line && i < k; i++)
        if ((unsigned char)out[i] < 0x20 || out[i] == 0x7f) abort();
}

/* Addresses and names from answers (net/neturl.c), a stream given to the
 * directory and a page's links (net/radioicon.c): the input's first line is
 * one address (or name), the rest another */
static void t_url(const char *s, size_t n)
{
    const char *nl = memchr(s, '\n', n);
    size_t al = nl ? (size_t)(nl - s) : n;
    char *a = malloc(al + 1), *b = strdup(nl ? nl + 1 : "");
    memcpy(a, s, al);
    a[al] = '\0';
    for (int cap = 1; cap < 600; cap += cap < 16 ? 1 : 97) {
        if (net_url_ok(a, (size_t)cap, 0)) {
            if (strlen(a) >= (size_t)cap || strncmp(a, "http", 4)) abort();
            for (const char *c = a; *c; c++) if ((unsigned char)*c <= ' ' || *c == '|' || *c == 0x7f) abort();
        }
        net_url_ok(a, (size_t)cap, NET_URL_PUBLIC);
    }
    net_host_public(a, 0);
    net_host_public(a, 1);
    net_same_host(a, b);
    if (net_name_ok(a) && (strlen(a) >= NET_NAME_MAX || strchr(a, '/') || !strcmp(a, ".."))) abort();
    static const size_t CAPS[] = {1, 2, 3, 4, 5, 7, 64};
    for (size_t k = 0; k < sizeof CAPS / sizeof *CAPS; k++) {
        char *o = malloc(CAPS[k]);
        size_t w = net_url_put(o, 0, CAPS[k], a, (int)(k & 1));
        check_out(o, CAPS[k], 1);
        if (w != strlen(o)) abort();
        net_one_line(o, CAPS[k], a);
        check_out(o, CAPS[k], 1);
        ricon_test_join(a, b, o, CAPS[k]);
        free(o);
    }
    char j[420];
    if (ricon_test_join(b, a, j, sizeof j) == 0) {       /* (an address to fetch, not to keep: no blank or control byte) */
        check_out(j, sizeof j, 0);
        for (const char *c = j; *c; c++) if ((unsigned char)*c <= ' ') abort();
    }
    ricon_stream_askable(a);
    free(a);
    free(b);
}

/* HTTP answers read by hand: the sign-in check's (net/portal.c) and the
 * clock's Date (net/netclock.c), each given n bytes and no more */
static void t_http(const char *s, size_t n)
{
    char *b = exact(s, n);
    portal_verdict(b, n);
    netclock_parse_date(b, n);
    free(b);
}

static void t_keys(const char *s, size_t n)
{
    char out[256], names[KEY_CREDIT_MAX][KEY_CREDIT_LEN];
    key_artist(s, "", out, sizeof out);
    key_artist("", s, out, sizeof out);
    key_artist(s, s, out, 8);
    key_credits(s, s + n / 2, names);
    key_is_various(s);
}

/* A card's FAT32 partition as the fast walk reads it (fatwalk.c): the whole
 * tree, and down to a start folder by name; every path it gives is a string
 * that ends within its limit */
static int fat_file(const char *path, int64_t mtime, int64_t size, void *ctx)
{
    (void)mtime, (void)size;
    if (strlen(path) >= 2048) abort();
    return ++*(int *)ctx > 100000;                /* (enough: a walk that names more is going round) */
}

static void t_fat(const uint8_t *d, size_t n)
{
    int count = 0;
    fatwalk(as_file(d, n, "img"), "/mnt/sd", "", fat_file, &count);
    count = 0;
    fatwalk(g_tmp, "/mnt/sd", "Music/A", fat_file, &count);
}

/* A character pack from outside (a download, a copy from a computer): opened,
 * and every character it says it has looked up and its cells read end to end
 * (a number or a place the checks let through would be read off the mapping) */
static void t_glyphpack(const uint8_t *d, size_t n)
{
    glyphpack_t *p = glyphpack_open(as_file(d, n, "bin"));
    if (!p) return;
    int px[GLYPHPACK_MAX_SIZES], ns = glyphpack_sizes(p, px), count = glyphpack_count(p);
    volatile unsigned sink = 0;
    for (uint32_t cp = 0; cp < 0x10400; cp++) {
        int half = 0, num = glyphpack_find(p, cp, &half);
        if (num < 0) continue;
        if (num >= count) abort();
        for (int s = 0; s < ns; s++) {
            int row = 0;
            const uint8_t *c = glyphpack_cell(p, s, num, &row);
            if (!c || row != (px[s] + 1) / 2) abort();
            sink += c[0] + c[(size_t)row * (size_t)px[s] - 1];
            if (glyphpack_foot(p, s) > 0) abort();
        }
    }
    for (int want = 0; want < 80; want++) {
        int s = glyphpack_size_for(p, want);
        if (s < 0 || s >= ns) abort();
    }
    glyphpack_close(p);
    (void)sink;
}

/* A name from a tag, any bytes: which writing it is in, alone and into a library's count */
static void t_scripts(const char *s, size_t n)
{
    lib_scripts_t c;
    int w[WANT_N];
    memset(&c, 0, sizeof c);
    unsigned has = script_of(s);
    if (has & ~(unsigned)(SCRIPT_KANA | SCRIPT_HANGUL | SCRIPT_HAN | SCRIPT_SIMPLIFIED | SCRIPT_TRADITIONAL)) abort();
    scripts_add(&c, s, s + n / 2, s + n / 3);
    scripts_add(&c, s + n / 4, NULL, s);
    scripts_want(&c, w);
    for (int i = 0; i < WANT_N; i++)
        if (w[i] < 0 || w[i] > 2) abort();
    if (c.simplified_chars > 1060 || c.traditional_chars > 1389) abort();
}

/* The file as it is on disk now is d's n bytes */
static int file_is(const char *path, const uint8_t *d, size_t n)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t *b = malloc(n + 1);
    size_t k = fread(b, 1, n + 1, f);
    fclose(f);
    int same = k == n && !memcmp(b, d, n);
    free(b);
    return same;
}

static void t_upt(const uint8_t *d, size_t n)
{
    static upt_t u;
    const char *path = as_file(d, n, "upt");
    if (upt_open(&u, path, 0) == 0) {
        upt_file(&u, "update.txt");
        upt_check(&u, NULL, NULL);
    }
    upt_close(&u);
    /* Uninstall Fathom's change, on whatever layout opens as HiBy's (the
     * images' MD5s taken as checked: random bytes never match them): once
     * patched, the file reads as patched, its update.txt the one written;
     * undone, it is byte for byte what it was. */
    char undo[600];
    snprintf(undo, sizeof undo, "%s.undo", path);
    unlink(undo);
    if (upt_open(&u, path, 1) == 0 && u.kind == UPT_HIBY && upt_file(&u, "uboot.bin")) {
        u.checked = 1;
        memset(u.uboot_md5, 'a', 32);
        u.uboot_md5[32] = '\0';
        upt_err_t e = upt_patch(&u, undo);
        char want[sizeof u.manifest];
        snprintf(want, sizeof want, "%s", u.manifest);
        upt_close(&u);
        if (e == UPT_OK) {
            static upt_t v;
            if (upt_open(&v, path, 0) != UPT_OK || v.kind != UPT_HIBY_PATCHED || strcmp(v.manifest, want)) abort();
            upt_close(&v);
        }
        if (access(undo, F_OK) == 0 && (upt_undo(path, undo) != UPT_OK || !file_is(path, d, n))) abort();
    } else {
        upt_close(&u);
    }
    unlink(undo);
}

/* A walk of what's under dir: 0 if everything is in the two folders made
 * for it (a/b/c/d/stage and a/b/c/d/card, below) */
static int only_inside(const char *dir, int depth)
{
    static const char *const way[] = {"a", "b", "c", "d"};
    DIR *dd = opendir(dir);
    if (!dd) return 0;
    struct dirent *e;
    int bad = 0;
    while (!bad && (e = readdir(dd))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (depth < 4) {
            char sub[1024];
            snprintf(sub, sizeof sub, "%s/%s", dir, e->d_name);
            bad = strcmp(e->d_name, way[depth]) || only_inside(sub, depth + 1);
        } else {
            bad = strcmp(e->d_name, "stage") && strcmp(e->d_name, "card");
        }
    }
    closedir(dd);
    return bad;
}

/* An update over Wi-Fi from a damaged or hostile zip: staged (its paths,
 * its checksums), then installed onto a card of its own. Nothing may land
 * outside the stage and the card. */
static void t_stage(const uint8_t *d, size_t n)
{
    const char *tmp = getenv("FUZZ_TMP") ? getenv("FUZZ_TMP") : "/tmp";
    char root[600], stage[700], card[700];
    snprintf(root, sizeof root, "%s/fuzz-stage", tmp);
    update_remove_tree(root);
    snprintf(card, sizeof card, "%s/a/b/c/d/card/fathom/bin/", root);
    for (char *s = card + 1; *s; s++)
        if (*s == '/') { *s = '\0'; mkdir(card, 0755); *s = '/'; }
    snprintf(card, sizeof card, "%s/a/b/c/d/card", root);
    snprintf(stage, sizeof stage, "%s/a/b/c/d/stage", root);
    const char *zip = as_file(d, n, "zip");
    update_stage_needs(zip, 32768, 0);
    if (update_stage(zip, stage, NULL, NULL, NULL) == UPDATE_OK) update_install(card, stage);
    if (only_inside(root, 0)) abort();
}

void t_font(const uint8_t *d, size_t n);   /* fuzz_font.c: a font the check takes, read by stb_truetype */

static const char *g_target;

static void run_one(const uint8_t *d, size_t n)
{
    char *s = malloc(n + 1);   /* as the callers give them: NUL after the end */
    memcpy(s, d, n);
    s[n] = 0;
    const char *t = g_target;
    if (!strcmp(t, "json")) t_json(s, n);
    else if (!strcmp(t, "feed")) t_feed(s, n);
    else if (!strcmp(t, "opml")) t_opml(s, n);
    else if (!strcmp(t, "search")) t_search(s, n);
    else if (!strcmp(t, "chapters")) t_chapters(s, n);
    else if (!strcmp(t, "dates")) t_dates(s, n);
    else if (!strcmp(t, "cue")) t_cue(s, n);
    else if (!strcmp(t, "m3u")) t_m3u(s, n);
    else if (!strcmp(t, "theme")) t_theme(s, n);
    else if (!strcmp(t, "layout")) t_layout(s, n);
    else if (!strcmp(t, "stream")) t_stream(s, n);
    else if (!strcmp(t, "rfmeta")) t_rfmeta(s, n);
    else if (!strcmp(t, "rdir")) t_rdir(s, n);
    else if (!strcmp(t, "cover")) t_cover(s, n);
    else if (!strcmp(t, "mp3")) t_tags(d, n, "mp3");
    else if (!strcmp(t, "flac")) t_tags(d, n, "flac");
    else if (!strcmp(t, "ogg")) t_tags(d, n, "ogg");
    else if (!strcmp(t, "opus")) t_tags(d, n, "opus");
    else if (!strcmp(t, "dsf")) { t_tags(d, n, "dsf"); t_dsd(d, n, "dsf"); }
    else if (!strcmp(t, "dff")) { t_tags(d, n, "dff"); t_dsd(d, n, "dff"); }
    else if (!strcmp(t, "play")) t_play(d, n);
    else if (!strcmp(t, "wav")) t_tags(d, n, "wav");
    else if (!strcmp(t, "aiff")) t_tags(d, n, "aiff");
    else if (!strcmp(t, "fat")) t_fat(d, n);
    else if (!strcmp(t, "art")) t_art(d, n);
    else if (!strcmp(t, "zip")) t_zip(d, n);
    else if (!strcmp(t, "settings")) t_settings(d, n);
    else if (!strcmp(t, "lang")) t_lang(d, n);
    else if (!strcmp(t, "wifitxt")) t_wifitxt(s, n);
    else if (!strcmp(t, "batlog")) t_batlog(d, n);
    else if (!strcmp(t, "radio")) t_radio(s, n);
    else if (!strcmp(t, "release")) t_release(s, n);
    else if (!strcmp(t, "clock")) t_clock(s, n);
    else if (!strcmp(t, "keys")) t_keys(s, n);
    else if (!strcmp(t, "upt")) t_upt(d, n);
    else if (!strcmp(t, "stage")) t_stage(d, n);
    else if (!strcmp(t, "glyphpack")) t_glyphpack(d, n);
    else if (!strcmp(t, "scripts")) t_scripts(s, n);
    else if (!strcmp(t, "lyrics")) t_lyrics(d, n);
    else if (!strcmp(t, "lyricfind")) t_lyricfind(s, n);
    else if (!strcmp(t, "url")) t_url(s, n);
    else if (!strcmp(t, "http")) t_http(s, n);
    else if (!strcmp(t, "pods")) t_pods(s, n);
    else if (!strcmp(t, "wifi")) t_wifi(s, n);
    else if (!strcmp(t, "font")) t_font(d, n);
    else { fprintf(stderr, "unknown target %s\n", t); exit(2); }
    free(s);
}

/* ---------- the corpus and mutations ---------- */

typedef struct { uint8_t *d; size_t n; } input_t;
static input_t *g_corp;
static int g_nc, g_capc;
static const uint8_t *g_cur;
static size_t g_cur_n;

static void dump_current(void)
{
    char p[256];
    snprintf(p, sizeof p, "crash-%s-%d-%ld", g_target, getpid(), (long)time(NULL));
    FILE *f = fopen(p, "wb");
    if (f) { fwrite(g_cur, 1, g_cur_n, f); fclose(f); fprintf(stderr, "fuzz: input saved to %s\n", p); }
}

static void on_alarm(int sig)
{
    (void)sig;
    fprintf(stderr, "fuzz: timeout (an input took over 10 s)\n");
    dump_current();
    _exit(3);
}

/* a target's own check failing (abort): the input kept as for a crash */
static void on_abort(int sig)
{
    (void)sig;
    fprintf(stderr, "fuzz: a check failed (abort)\n");
    dump_current();
    _exit(4);
}

static void add(const uint8_t *d, size_t n)
{
    if (g_nc == g_capc) { g_capc = g_capc ? g_capc * 2 : 64; g_corp = realloc(g_corp, (size_t)g_capc * sizeof *g_corp); }
    g_corp[g_nc].d = malloc(n ? n : 1);
    memcpy(g_corp[g_nc].d, d, n);
    g_corp[g_nc++].n = n;
}

static uint64_t g_r = 88172645463325252ull;
static uint64_t rnd(void) { g_r ^= g_r << 13; g_r ^= g_r >> 7; g_r ^= g_r << 17; return g_r; }
static size_t rn(size_t n) { return n ? (size_t)(rnd() % n) : 0; }

static const char *const DICT[] = {
    "<", ">", "</", "/>", "<![CDATA[", "]]>", "&amp;", "&#", "&#x", ";", "&lt;", "=\"", "\"", "'",
    "<item>", "</item>", "<entry>", "<enclosure url=\"", "<title>", "</title>", "<itunes:duration>",
    "<pubDate>", "<guid>", "<podcast:chapters url=\"", "<outline xmlUrl=\"", "<link href=\"", "<channel>",
    "{", "}", "[", "]", ":", ",", "\"\\u", "\\\"", "null", "true", "-", "1e999", "99999999999999999999",
    "\"startTime\":", "\"title\":", "\"feedUrl\":", "\"results\":", "\"releases\":", "\"id\":",
    "\xc3\xa9", "\xe2\x80\x99", "\xf0\x9f\x8e\xb5", "\xff", "\xc3", "\xe2\x80", "\n", "\r\n", " ", "\t", "\0",
    "FILE \"", "\" WAVE\n", "TRACK 01 AUDIO\n", "INDEX 01 ", "00:00:00", "99:59:74", "TITLE \"", "PERFORMER \"",
    "REM GENRE ", "#EXTM3U\n", "#EXTINF:", "#PLAYLIST:", "#EXT-X-STREAM-INF:BANDWIDTH=", "http://", "../", "\\",
    "background = ", "accent = ", "#", "0x", "selection = bar", "font = ",
    "ID3", "TIT2", "APIC", "CHAP", "CTOC", "COMM", "TXXX", "fLaC", "OggS", "OpusTags", "\x03vorbis",
    "METADATA_BLOCK_PICTURE=", "DSD ", "fmt ", "data", "FRM8", "DSD ", "PROP", "SND ", "PK\x03\x04", "PK\x01\x02",
    "PK\x05\x06", "\x89PNG\r\n\x1a\n", "IHDR", "IDAT", "\xff\xd8\xff", "\xff\xc2", "\xff\xc0",
    "https://", "//", "@", "[::1]", ":8080", "%2F", "%", ".local", ".", "127.0.0.1", "192.168.1.1", "0x7f",
    "HTTP/1.1 ", "HTTP/1.0 200 OK\r\n", "Location: ", "Date: ", "Transfer-Encoding: chunked\r\n", "\r\n\r\n",
    "Sun, 06 Nov 1994 08:49:37 GMT", " GMT", "success\n",
};

static size_t mutate(uint8_t *b, size_t n, size_t cap)
{
    int k = 1 + (int)rn(6);
    while (k--) {
        switch (rn(11)) {
        case 0: if (n) b[rn(n)] ^= (uint8_t)(1 << rn(8)); break;
        case 1: if (n) b[rn(n)] = (uint8_t)rnd(); break;
        case 2: if (n) { static const uint8_t iv[] = {0, 1, 0x7f, 0x80, 0xff, 0xfe, '0', '9', ' '}; b[rn(n)] = iv[rn(sizeof iv)]; } break;
        case 3: if (n > 1) { size_t a = rn(n), l = 1 + rn(n - a < 64 ? n - a : 64); memmove(b + a, b + a + l, n - a - l); n -= l; } break;
        case 4: if (n + 16 < cap) { size_t a = rn(n + 1), l = 1 + rn(16); memmove(b + a + l, b + a, n - a); for (size_t i = 0; i < l; i++) b[a + i] = (uint8_t)rnd(); n += l; } break;
        case 5: case 6: {
            const char *w = DICT[rn(sizeof DICT / sizeof *DICT)];
            size_t l = strlen(w);
            if (!l) l = 1;
            if (n + l < cap) { size_t a = rn(n + 1); memmove(b + a + l, b + a, n - a); memcpy(b + a, w, l); n += l; }
            break;
        }
        case 7: if (n > 2) { size_t a = rn(n), l = 1 + rn(n - a), at = rn(n + 1); if (n + l < cap) { uint8_t *t = malloc(l); memcpy(t, b + a, l); memmove(b + at + l, b + at, n - at); memcpy(b + at, t, l); free(t); n += l; } } break;
        case 8: if (g_nc) { input_t *o = &g_corp[rn((size_t)g_nc)]; if (o->n) { size_t a = rn(o->n), l = 1 + rn(o->n - a); size_t at = rn(n + 1); if (n + l < cap) { memmove(b + at + l, b + at, n - at); memcpy(b + at, o->d + a, l); n += l; } } } break;
        case 9: if (n >= 4) { size_t a = rn(n - 3); uint32_t v = (uint32_t)rnd(); static const uint32_t iv[] = {0, 0xffffffff, 0x7fffffff, 0x80000000, 0x10000, 0xffff}; if (rn(2)) v = iv[rn(6)]; memcpy(b + a, &v, 4); } break;
        case 10: if (n) n = rn(n) + 1; break;   /* cut short */
        }
    }
    return n;
}

static int run_count_new(const uint8_t *d, size_t n)
{
    memset(g_hit, 0, g_n_guards + 1);
    g_cur = d;
    g_cur_n = n;
    alarm(10);
    run_one(d, n);
    alarm(0);
    int fresh = 0;
    for (uint32_t i = 1; i <= g_n_guards; i++)
        if (g_hit[i] && !g_seen[i]) { g_seen[i] = 1; fresh++; }
    return fresh;
}

static uint8_t *read_file(const char *p, size_t *n)
{
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long l = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (l < 0) l = 0;
    if (l > (1 << 20)) l = 1 << 20;
    uint8_t *b = malloc((size_t)l + 1);
    *n = fread(b, 1, (size_t)l, f);
    fclose(f);
    return b;
}

/* A small valid character pack (tests/test_glyphpack.c's): 16 KB, five
 * characters at sizes 8 and 12, the index at page 1. Without it the
 * glyphpack target never got past the size check (8 edges in 12 M runs:
 * a pack is 8 KB or more with a dozen fields that must agree). */
static void le16w(uint8_t *p, unsigned v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void le32w(uint8_t *p, uint32_t v) { le16w(p, v & 0xffff); le16w(p + 2, v >> 16); }
static uint8_t *pack_seed(size_t len)
{
    static const unsigned cp[5] = {0x3042, 0x4E00, 0x6771, 0xFF71, 0xFF9F}, num[5] = {1, 0, 4, 2 | 0x8000, 3 | 0x8000};
    uint8_t *b = calloc(1, len);
    if (!b) return NULL;
    memcpy(b, "FATHGLY1", 8);
    le32w(b + 8, 5);
    le16w(b + 12, 2);
    le32w(b + 16, 4096);
    le32w(b + 20, (uint32_t)len);
    uint8_t *h = b + 24;
    le16w(h, 8); le16w(h + 2, 4); le32w(h + 4, 32); le32w(h + 8, 2 * 4096); h[12] = (uint8_t)-1; h[13] = 4;
    h += 16;
    le16w(h, 12); le16w(h + 2, 6); le32w(h + 4, 72); le32w(h + 8, 3 * 4096); h[12] = (uint8_t)-2; h[13] = 4;
    for (int i = 0; i < 5; i++) { le16w(b + 4096 + i * 4, cp[i]); le16w(b + 4096 + i * 4 + 2, num[i]); }
    for (int k = 0; k < 5; k++) { memset(b + 2 * 4096 + k * 32, (k + 1) * 0x11, 32); memset(b + 3 * 4096 + k * 72, (k + 1) * 0x11, 72); }
    return b;
}

/* A small sound FAT32 card (tests/test_fatwalk.c's, with 512-byte clusters:
 * its 2.6 MB image is past the fuzzer's 1 MB cap): 47 KB, a file in the root,
 * Music/A with long names over two chained clusters. Without it the fat
 * target stopped at the boot sector (7 edges in 7 M runs). */
enum { FS_SPC = 1, FS_RES = 32, FS_FATSZ = 1, FS_DATA = FS_RES + FS_FATSZ, FS_CLUSTERS = 60 };
static void fs_entry(uint8_t *img, uint32_t c, int i, const char *name11, int folder, uint32_t first, uint32_t size)
{
    uint8_t *e = img + (size_t)(FS_DATA + (c - 2) * FS_SPC) * 512 + 32 * (size_t)i;
    memcpy(e, name11, 11);
    e[11] = folder ? 0x10 : 0x20;
    le16w(e + 20, first >> 16);
    le16w(e + 26, first & 0xffff);
    le32w(e + 28, size);
}
static void fs_long(uint8_t *img, uint32_t c, int i, const char *ascii, const char *name11)
{
    static const int at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
    uint8_t *e = img + (size_t)(FS_DATA + (c - 2) * FS_SPC) * 512 + 32 * (size_t)i, sum = 0;
    int n = (int)strlen(ascii);
    for (int k = 0; k < 11; k++) sum = (uint8_t)(((sum & 1) << 7) + (sum >> 1) + (uint8_t)name11[k]);
    e[0] = 0x41;
    e[11] = 0x0f;
    e[13] = sum;
    for (int k = 0; k < 13; k++) le16w(e + at[k], k < n ? (uint8_t)ascii[k] : k == n ? 0 : 0xffff);
}
static uint8_t *fat_seed(size_t *len)
{
    *len = (size_t)(FS_DATA + FS_CLUSTERS * FS_SPC) * 512;
    uint8_t *b = calloc(1, *len);
    if (!b) return NULL;
    le16w(b + 11, 512);
    b[13] = FS_SPC;
    le16w(b + 14, FS_RES);
    b[16] = 1;
    le32w(b + 32, FS_DATA + FS_CLUSTERS * FS_SPC);
    le32w(b + 36, FS_FATSZ);
    le32w(b + 44, 2);
    memcpy(b + 82, "FAT32   ", 8);
    b[510] = 0x55, b[511] = 0xAA;
    uint8_t *fat = b + FS_RES * 512;
    le32w(fat + 4 * 2, 0x0FFFFFFF);                 /* root */
    le32w(fat + 4 * 3, 0x0FFFFFFF);                 /* Music */
    le32w(fat + 4 * 4, 5);                          /* Music/A: 4 then 5 */
    le32w(fat + 4 * 5, 0x0FFFFFFF);
    fs_long(b, 2, 0, "Read me.txt", "README~1TXT");
    fs_entry(b, 2, 1, "README~1TXT", 0, 0, 5);
    fs_long(b, 2, 2, "Music", "MUSIC      ");
    fs_entry(b, 2, 3, "MUSIC      ", 1, 3, 0);
    fs_entry(b, 3, 0, "A          ", 1, 4, 0);
    for (int i = 0; i < 16; i += 2) {               /* Music/A: 8 songs a cluster, each with its long name */
        char n11[12], longn[16];
        snprintf(n11, sizeof n11, "SONG%02d~1FLA", i);
        snprintf(longn, sizeof longn, "Song %02d.flac", i);
        fs_long(b, 4, i, longn, n11);
        fs_entry(b, 4, i + 1, n11, 0, 0, 1000 + (uint32_t)i);
        snprintf(n11, sizeof n11, "SONG%02d~1FLA", 16 + i);
        snprintf(longn, sizeof longn, "Song %02d.flac", 16 + i);
        fs_long(b, 5, i, longn, n11);
        fs_entry(b, 5, i + 1, n11, 0, 0, 2000 + (uint32_t)i);
    }
    return b;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "fuzz TARGET SECONDS SEED... | fuzz TARGET -run FILE...\n"); return 2; }
    g_target = argv[1];
    g_hit = calloc(g_n_guards + 2, 1);
    g_seen = calloc(g_n_guards + 2, 1);
    __sanitizer_set_death_callback(dump_current);
    signal(SIGALRM, on_alarm);
    signal(SIGABRT, on_abort);
    if (!strcmp(argv[2], "-run")) {
        for (int i = 3; i < argc; i++) {
            size_t n;
            uint8_t *b = read_file(argv[i], &n);
            if (!b) { perror(argv[i]); continue; }
            run_count_new(b, n);
            free(b);
        }
        printf("ran %d inputs\n", argc - 3);
        return 0;
    }
    double secs = atof(argv[2]);
    g_r ^= (uint64_t)getpid() * 2654435761u;
    for (int i = 3; i < argc; i++) {
        size_t n;
        uint8_t *b = read_file(argv[i], &n);
        if (!b) continue;
        run_count_new(b, n);
        add(b, n);
        free(b);
    }
    if (!strcmp(g_target, "glyphpack")) {          /* a valid pack to start from (random bytes never get one) */
        size_t n = 4 * 4096;
        uint8_t *b = pack_seed(n);
        if (b) { run_count_new(b, n); add(b, n); free(b); }
    }
    if (!strcmp(g_target, "fat")) {
        size_t n;
        uint8_t *b = fat_seed(&n);
        if (b) { run_count_new(b, n); add(b, n); free(b); }
    }
    if (!g_nc) add((const uint8_t *)"", 0);
    size_t cap = 1 << 20;
    uint8_t *b = malloc(cap + 64);
    time_t t0 = time(NULL), last = t0;
    long iters = 0;
    while (difftime(time(NULL), t0) < secs) {
        input_t *src = &g_corp[rn((size_t)g_nc)];
        size_t n = src->n < cap ? src->n : cap;
        memcpy(b, src->d, n);
        n = mutate(b, n, cap);
        if (run_count_new(b, n)) {
            add(b, n);
            const char *cd = getenv("FUZZ_CORPUS");   /* kept for the next run */
            if (cd) {
                char p[600];
                snprintf(p, sizeof p, "%s/%s-%d-%d", cd, g_target, getpid(), g_nc);
                FILE *f = fopen(p, "wb");
                if (f) { fwrite(b, 1, n, f); fclose(f); }
            }
        }
        iters++;
        if (time(NULL) - last >= 30) {
            last = time(NULL);
            uint32_t cov = 0;
            for (uint32_t i = 1; i <= g_n_guards; i++) cov += g_seen[i];
            fprintf(stderr, "fuzz %s: %ld runs, corpus %d, %u edges\n", g_target, iters, g_nc, cov);
        }
    }
    uint32_t cov = 0;
    for (uint32_t i = 1; i <= g_n_guards; i++) cov += g_seen[i];
    printf("fuzz %s: %ld runs, corpus %d, %u edges\n", g_target, iters, g_nc, cov);
    return 0;
}
