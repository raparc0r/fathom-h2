/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Fetching over HTTP(S) (http.h): FFmpeg's avio, as the radio uses it. */
#include "net/http.h"
#include "core/thread.h"
#include "net/netclock.h"
#include "net/dnscache.h"
#include "core/fsafe.h"
#include "core/clock.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>

/* Who's asking: Fathom, its version and where it's from (MusicBrainz asks
 * apps to say so, and is stricter with those that don't) */
static char g_ua[160] = "Fathom (HiFi Walker H2; https://github.com/raparc0r/fathom-h2)";

void http_set_version(const char *version)
{
    snprintf(g_ua, sizeof g_ua, "Fathom/%s (HiFi Walker H2; https://github.com/raparc0r/fathom-h2)",
             version && *version ? version : "dev");
}

long http_get_result(size_t n, int64_t total, int cut, int failed, int aborted)
{
    if (aborted) return -1;
    if (failed && !n) return -1;
    if (cut) return -2;
    /* fewer bytes than the server said it had: the connection went partway.
     * (An error with all of it here is a server that hangs up untidily.) */
    if (total > 0 && (int64_t)n < total) return -1;
    return (long)n;
}

int http_over_cap(uint64_t done, int64_t total, uint64_t most)
{
    return most && (done > most || (total > 0 && (uint64_t)total > most));
}

static int is_https(const char *u) { return u && !strncasecmp(u, "https://", 8); }

int http_downgraded(const char *asked, const char *got)
{
    return is_https(asked) && got && *got && !is_https(got);
}

void http_host(const char *url, char *out, size_t cap)
{
    if (!cap) return;
    out[0] = '\0';
    if (!url) return;
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    size_t n = strcspn(p, "/?#");                    /* the authority: [login@]host[:port] */
    for (size_t i = 0; i < n; i++) if (p[i] == '@') { p += i + 1; n -= i + 1; i = (size_t)-1; }
    size_t h = 0;
    if (n && p[0] == '[') { while (h < n && p[h] != ']') h++; if (h < n) h++; }   /* ("[::1]:8080") */
    else while (h < n && p[h] != ':') h++;
    if (h >= cap) h = cap - 1;
    for (size_t i = 0; i < h; i++) out[i] = (char)(p[i] >= 'A' && p[i] <= 'Z' ? p[i] + 32 : p[i]);
    out[h] = '\0';
}

void http_log_failed(const char *url, const char *why)
{
    char host[128];
    http_host(url, host, sizeof host);
    fprintf(stderr, "http: %s: request failed (%s)\n", host[0] ? host : "?", why && *why ? why : "no reason given");
}

int http_too_slow(http_slow_t *w, uint64_t done, int64_t now_ms)
{
    int64_t ms = now_ms - w->since_ms;
    if (ms < HTTP_SLOW_MS) return 0;
    if ((done - w->since_done) * 1000 < (uint64_t)ms * HTTP_SLOW_BPS) return 1;
    w->since_ms = now_ms;                            /* fast enough: counted afresh from here */
    w->since_done = done;
    return 0;
}

#ifdef FATHOM_HAVE_FFMPEG
#include <libavformat/avio.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
#include <libavutil/opt.h>

#include "audio/ff_util.h"

#define HTTP_TIMEOUT_US "15000000"

/* What ends a fetch from outside its reads: the caller's flag, and the time
 * by which it has taken too long (http.h; 0: none) */
typedef struct { const volatile int *abort; int64_t until_ms; } watch_t;

static int interrupted(void *ctx)
{
    const watch_t *w = ctx;
    return flag_get(w->abort) || (w->until_ms && clock_ms() >= w->until_ms);
}

/* *gone: the server said it isn't there (HTTP 4xx: not found, forbidden...),
 * as opposed to not reaching it (a name that didn't resolve, a timeout).
 * file: a download to the card, which FFmpeg takes up again by itself when
 * its connection goes partway. public: what's meant to stay public (http.h:
 * http_get_public), refused (*gone) once its redirects have taken it from
 * https to plain http. */
static AVIOContext *open_url(const char *url, const watch_t *w, int *gone, int file, int public)
{
    const volatile int *abort = w->abort;
    AVIOContext *pb = NULL;
    AVIOInterruptCB icb = {interrupted, (void *)w};  /* (w: the caller's own, there until the fetch is closed) */
    AVDictionary *opt = NULL;
    av_dict_set(&opt, "rw_timeout", HTTP_TIMEOUT_US, 0);
    av_dict_set(&opt, "user_agent", g_ua, 0);
    if (file) {
        /* Wi-Fi gone for a moment 30 MB into an episode: FFmpeg connects
         * again and asks for the rest (a Range request from where it was),
         * waiting 0, 1, 3, 7 and 15 s between its tries, where the whole
         * file used to be started again. Only for a server that says how
         * long the file is and takes ranges; with any other the read fails
         * as before (not reconnect_streamed: that starts a live stream again
         * from its start, which here would be the file's beginning written
         * after its middle). A connection that can't be opened is tried
         * again by FFmpeg in the same way (reconnect_on_network_error),
         * before this try is given up. */
        av_dict_set(&opt, "reconnect", "1", 0);
        av_dict_set(&opt, "reconnect_on_network_error", "1", 0);
        av_dict_set(&opt, "reconnect_delay_max", "30", 0);
    }
    /* (FFmpeg follows redirects by itself.) Only the network: a podcast
     * feed's enclosure or image is a URL from anyone, and file:, a device
     * path or a bare tcp: to a LAN host would be opened as readily */
    av_dict_set(&opt, "protocol_whitelist", "http,https,tls,tcp,httpproxy", 0);
    /* A public fetch: each redirect hop off https refused by FFmpeg itself
     * (our patch 0004, no_downgrade), so https -> http -> https is caught
     * too; the look at where they ended, below, stays as a second guard */
    if (public) av_dict_set(&opt, "no_downgrade", "1", 0);
    ff_tls_options(&opt);
    if (dnscache_abort) dnscache_abort(abort);       /* (its name's lookup: not waited on once this is set) */
    int r = avio_open2(&pb, url, AVIO_FLAG_READ, &icb, &opt);
    if (dnscache_abort) dnscache_abort(NULL);
    av_dict_free(&opt);
    if (r < 0 && !flag_get(abort) && netclock_net_failed) netclock_net_failed(url);   /* (a clock days behind may be why: the time is asked for) */
    if (r < 0 && r != AVERROR_EXIT && !flag_get(abort)) {   /* (not one stopped: by its caller, or late, which has its own line) */
        char why[AV_ERROR_MAX_STRING_SIZE];
        http_log_failed(url, av_make_error_string(why, sizeof why, r));
    }
    if (gone) *gone = r == AVERROR_HTTP_BAD_REQUEST || r == AVERROR_HTTP_UNAUTHORIZED || r == AVERROR_HTTP_FORBIDDEN ||
                      r == AVERROR_HTTP_NOT_FOUND || r == AVERROR_HTTP_OTHER_4XX ||
                      (public && r == AVERROR(EACCES));   /* (a redirect off https, refused) */
    if (r < 0) return NULL;
    /* Where the redirects led (FFmpeg's "location": the address it reads
     * from, the one asked for when there were none), looked at before
     * anything of it is read */
    uint8_t *loc = NULL;
    if (public && av_opt_get(pb, "location", AV_OPT_SEARCH_CHILDREN, &loc) >= 0 &&
        http_downgraded(url, (const char *)loc)) {
        fprintf(stderr, "http: %s: refused, sent on to plain http (%s)\n", url, (const char *)loc);
        av_free(loc);
        avio_closep(&pb);
        if (gone) *gone = 1;
        return NULL;
    }
    av_free(loc);
    return pb;
}

static long fetch(const char *url, char *buf, size_t cap, const volatile int *abort, int public)
{
    if (!buf || cap < 1) return -1;
    buf[0] = '\0';
    int gone = 0;
    watch_t w = {abort, clock_ms() + HTTP_GET_MS};   /* (the whole of it: the name, the connection, the body) */
    AVIOContext *pb = open_url(url, &w, &gone, 0, public);
    if (!pb) return gone ? -3 : -1;
    int64_t total = avio_size(pb);                   /* (its Content-Length; negative when it gave none) */
    size_t n = 0;
    int cut = 0;
    for (;;) {
        if (n + 1 >= cap) {                          /* full: is there more? */
            unsigned char extra;
            cut = avio_read(pb, &extra, 1) > 0;
            break;
        }
        int k = avio_read(pb, (unsigned char *)buf + n, (int)(cap - 1 - n));
        if (k <= 0) break;
        n += (size_t)k;
    }
    int failed = pb->error < 0 && pb->error != AVERROR_EOF;
    /* cut at its minute: as one cancelled, whatever of it is here (with no
     * length given, the part would be taken for the whole) */
    int late = failed && clock_ms() >= w.until_ms;
    avio_closep(&pb);
    buf[n] = '\0';
    if (late) fprintf(stderr, "http: %s: given up after %d s\n", url, HTTP_GET_MS / 1000);
    return http_get_result(n, total, cut, failed, late || flag_get(abort));
}

long http_get(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    return fetch(url, buf, cap, abort, 0);
}

long http_get_public(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    return fetch(url, buf, cap, abort, 1);
}

/* A download stops before the card has less than this free: a server that
 * never stops sending (a live stream given as an episode or a cover, with no
 * length) would fill it, and the library, settings and an update with it */
#define DOWNLOAD_FLOOR (32ULL * 1024 * 1024)

static int card_nearly_full(FILE *f)
{
    struct statvfs v;
    return fstatvfs(fileno(f), &v) == 0 && (unsigned long long)v.f_bavail * v.f_frsize < DOWNLOAD_FLOOR;
}

static int64_t download(const char *url, const char *path, uint64_t most, http_progress_fn progress, void *ctx,
                        const volatile int *abort, int public)
{
    int gone = 0;
    watch_t w = {abort, clock_ms() + HTTP_SLOW_MS};
    AVIOContext *pb = open_url(url, &w, &gone, 1, public);
    if (!pb) return gone ? -3 : -1;
    char part[1024];
    snprintf(part, sizeof part, "%s.part", path);
    /* (each call its own: the podcasts' and the covers' workers download at once) */
    enum { CHUNK = 32768 };
    unsigned char *chunk = malloc(CHUNK);
    if (!chunk) { avio_closep(&pb); return -1; }
    FILE *f = fopen(part, "wbe");
    if (!f) {
        fprintf(stderr, "http: download not started: %s can't be written\n", part);
        free(chunk);
        avio_closep(&pb);
        return HTTP_ERR_WRITE;
    }
    int64_t total = avio_size(pb);
    uint64_t done = 0;
    int ok = 1, card = 0;                            /* card: what failed was the card (HTTP_ERR_*), not the network */
    int slow = 0;                                    /* given up for its speed (http.h) */
    int big = http_over_cap(0, total, most);         /* more than asked for: said by the server, or sent */
    http_slow_t speed = {clock_ms(), 0};
    if (big) ok = 0;
    while (ok) {
        /* (a chunk not here within the minute is under the least speed by
         * itself, whatever came before: its read is cut there) */
        w.until_ms = clock_ms() + HTTP_SLOW_MS;
        int k = avio_read(pb, chunk, CHUNK);
        if (k == AVERROR_EOF || k == 0) break;
        slow = clock_ms() >= w.until_ms;
        if (k < 0 || slow || flag_get(abort)) { ok = 0; break; }
        if (http_over_cap(done + (uint64_t)k, total, most)) { ok = 0; big = 1; break; }
        if (fwrite(chunk, 1, (size_t)k, f) != (size_t)k) { ok = 0; card = HTTP_ERR_WRITE; break; }
        done += (uint64_t)k;
        if (http_too_slow(&speed, done, clock_ms())) { ok = 0; slow = 1; break; }
        /* Each MB to the card and out of the page cache: a 16 MB download
         * would otherwise push out the player's own code (run from the card,
         * in 24 MB of RAM) and leave it all to write at once. */
        if ((done & 0xFFFFF) < (uint64_t)k) {
            if (fflush(f) || fdatasync(fileno(f))) card = HTTP_ERR_WRITE;
            else if (card_nearly_full(f)) card = HTTP_ERR_FULL;
            if (card) {
                fprintf(stderr, "http: download stopped: %s\n",
                        card == HTTP_ERR_FULL ? "the card is nearly full" : "the card can't be written");
                ok = 0;
                break;
            }
        }
        if ((done & 0xFFFFF) < (uint64_t)k) file_drop_cache(fileno(f), 0, 0);
        if (progress) progress(done, total > 0 ? (uint64_t)total : 0, ctx);
    }
    avio_closep(&pb);
    free(chunk);
    if (slow) fprintf(stderr, "http: download given up: under %d KB/s for a minute\n", HTTP_SLOW_BPS / 1024);
    if (big) fprintf(stderr, "http: download given up: over the %llu bytes expected\n", (unsigned long long)most);
    if (big && !card) card = HTTP_ERR_TOO_BIG;
    if (fclose(f) && ok) { ok = 0; card = HTTP_ERR_WRITE; }
    if (ok && total > 0 && done != (uint64_t)total) ok = 0;   /* cut short */
    if (ok && file_replace(part, path)) { ok = 0; card = HTTP_ERR_WRITE; }
    if (!ok) { remove(part); return card ? card : -1; }
    return (int64_t)done;
}

int64_t http_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                      const volatile int *abort)
{
    return download(url, path, 0, progress, ctx, abort, 0);
}

int64_t http_download_public(const char *url, const char *path, http_progress_fn progress, void *ctx,
                             const volatile int *abort)
{
    return download(url, path, 0, progress, ctx, abort, 1);
}

int64_t http_download_cap(const char *url, const char *path, uint64_t most, http_progress_fn progress, void *ctx,
                          const volatile int *abort)
{
    return download(url, path, most, progress, ctx, abort, 0);
}

#else   /* no FFmpeg (the desktop build): no network */

long http_get(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    (void)url; (void)abort;
    if (buf && cap) buf[0] = '\0';
    return -1;
}

int64_t http_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                      const volatile int *abort)
{
    (void)url; (void)path; (void)progress; (void)ctx; (void)abort;
    return -1;
}

int64_t http_download_cap(const char *url, const char *path, uint64_t most, http_progress_fn progress, void *ctx,
                          const volatile int *abort)
{
    (void)most;
    return http_download(url, path, progress, ctx, abort);
}

long http_get_public(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    return http_get(url, buf, cap, abort);
}

int64_t http_download_public(const char *url, const char *path, http_progress_fn progress, void *ctx,
                             const volatile int *abort)
{
    return http_download(url, path, progress, ctx, abort);
}

#endif

/* ---- tries (http.h): the same for both builds ---- */

static http_get_fn g_get_once;
static http_download_fn g_download_once;
static int g_wait_ms[2] = {2000, 5000};

void http_test_tries(http_get_fn get, http_download_fn download, int wait1_ms, int wait2_ms)
{
    g_get_once = get;
    g_download_once = download;
    g_wait_ms[0] = wait1_ms;
    g_wait_ms[1] = wait2_ms;
}

/* 1 if *abort was set (now or while waiting) */
static int wait_or_abort(int ms, const volatile int *abort)
{
    for (int t = 0; t < ms && !flag_get(abort); t += 50) {
        struct timespec ts = {0, 50 * 1000 * 1000L};
        nanosleep(&ts, NULL);
    }
    return flag_get(abort);
}

long http_get_retry(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    long n = -1;
    for (int i = 0; i < 3; i++) {
        n = (g_get_once ? g_get_once : http_get)(url, buf, cap, abort);
        if (n != -1 || i == 2 || wait_or_abort(g_wait_ms[i], abort)) break;
        fprintf(stderr, "http: %s: trying again\n", url);
    }
    return n;
}

int64_t http_download_retry(const char *url, const char *path, http_progress_fn progress, void *ctx,
                            const volatile int *abort)
{
    return http_download_retry_cap(url, path, 0, progress, ctx, abort);
}

int64_t http_download_retry_cap(const char *url, const char *path, uint64_t most, http_progress_fn progress,
                                void *ctx, const volatile int *abort)
{
    int64_t n = -1;
    for (int i = 0; i < 3; i++) {
        n = g_download_once ? g_download_once(url, path, progress, ctx, abort)   /* (the tests' try: no cap) */
                            : http_download_cap(url, path, most, progress, ctx, abort);
        if (n != -1 || i == 2 || wait_or_abort(g_wait_ms[i], abort)) break;
        fprintf(stderr, "http: %s: trying again\n", url);
    }
    return n;
}
