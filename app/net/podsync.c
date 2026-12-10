/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Podcasts over the network: one worker, one job at a time (podsync.h). */
#include "net/podsync.h"
#include "core/thread.h"
#include "core/fsafe.h"
#include "core/clock.h"

#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "library/library.h"   /* library_art_decode_file: a show's cover */
#include "net/update.h"   /* update_free_space */

enum { J_REFRESH, J_SUBSCRIBE, J_UNSUBSCRIBE, J_IMPORT, J_SEARCH, J_DOWNLOAD, J_AUTO };

#define MAX_JOBS 160
#define SEARCH_ANSWER (256 * 1024)
#define MIN_FREE (200LL * 1024 * 1024)   /* downloads stop with less free on the card */

typedef struct job {
    struct job *next;
    int kind;
    char id[13];
    char url[512];
    char title[128];
    pod_episode_t ep;         /* J_DOWNLOAD */
    pod_show_t show;          /* J_SUBSCRIBE */
    int64_t now;              /* J_AUTO: */
    int wifi, charging, keep, clean_days;
    int automatic;            /* J_REFRESH of every show: nobody asked (podsync_auto), so what's asked for goes between its shows */
    int by_hand;              /* J_DOWNLOAD: the user asked for it (not the automatic downloads) */
} job_t;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    pthread_t th;
    int started, stop;
    pthread_cond_t done_cv;
    int done;                 /* the worker has ended (under mu; done_cv tells) */
    int left;                 /* a stop gave up waiting for it (podsync_stop_wait) */
    char dir[512];
    job_t *head, *tail;
    int n_jobs;
    job_t *cur;               /* the job under way (owned by the worker) */
    job_t *round;             /* an automatic round waiting while what was asked for meanwhile is done (asked_first) */
    volatile int abort;       /* the job under way gives up */
    volatile int img_abort;   /* a show's image being downloaded gives up (cover_download) */
    int pct;                  /* its download's progress */
    unsigned changed;
    int last_failed;
    unsigned failed_seq;
    char failed_what[64];
    int imported;
    unsigned import_seq;
    /* the search */
    int search_state;         /* -1 none, 0 running, 1 done, -2 failed */
    unsigned search_gen;      /* the one asked last */
    pod_show_t *found;
    int n_found;
    int64_t auto_refreshed;   /* podsync_auto: the last time it read the feeds */
} P = {.mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER, .done_cv = PTHREAD_COND_INITIALIZER,
     .search_state = -1};

static http_get_fn g_fetch_once = http_get;
static http_download_fn g_download_once = http_download;
static http_download_fn g_image_once = http_download_public;   /* (a show's picture: meant to stay public, http.h) */

/* A name lookup or a connection fails now and then (a home router slow to
 * answer for a name it hasn't cached: "Try again"), and a download goes
 * through several hosts' redirects: up to 3 tries, 2 s and 5 s apart. */
static int g_wait[2] = {2000, 5000};
void podsync_set_retry_waits(int first_ms, int second_ms) { g_wait[0] = first_ms; g_wait[1] = second_ms; }

static int wait_abortable(int ms)
{
    for (int t = 0; t < ms && !flag_get(&P.abort) && !flag_get(&P.stop); t += 100) {
        struct timespec ts = {0, 100 * 1000 * 1000L};
        nanosleep(&ts, NULL);
    }
    return flag_get(&P.abort) || flag_get(&P.stop);
}

static long g_fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    long n = -1;
    for (int i = 0; i < 3; i++) {
        n = g_fetch_once(url, buf, cap, abort);
        if (n >= 0 || n == -2 || n == -3 || i == 2 || wait_abortable(g_wait[i])) break;   /* (-3: not there) */
    }
    return n;
}

static int64_t g_download(const char *url, const char *path, http_progress_fn progress, void *ctx,
                          const volatile int *abort)
{
    int64_t n = -1;
    for (int i = 0; i < 3; i++) {
        n = g_download_once(url, path, progress, ctx, abort);
        /* (again only for want of the network: not when the server answered,
         * with nothing or that it isn't there, nor when the card stopped it:
         * HTTP_ERR_FULL had a second and a third go fill it again) */
        if (n != -1 || i == 2 || wait_abortable(g_wait[i])) break;
    }
    return n;
}

/* Episodes whose download failed, remembered until the player restarts, for
 * the automatic downloads: podsync_auto is called every ten minutes, and one
 * that can't be had (not there any more, a "file" that is a live stream and
 * fills the card, 4 GB on a card that takes no file that long) was started
 * again each time, with its notice. Left for an hour after the first
 * failure, then 4, 16, and a day at a time. One asked for by hand is always
 * tried. (The worker's own: no lock.) */
#define BAD_MAX 32
static struct { char id[13], key[13]; int fails; int64_t at; } g_bad[BAD_MAX];
static unsigned g_bad_next;

static int bad_find(const char *id, const char *key)
{
    for (int i = 0; i < BAD_MAX; i++)
        if (g_bad[i].fails && !strcmp(g_bad[i].id, id) && !strcmp(g_bad[i].key, key)) return i;
    return -1;
}

static void bad_note(const char *id, const char *key, int failed_now)
{
    int i = bad_find(id, key);
    if (!failed_now) {
        if (i >= 0) g_bad[i].fails = 0;
        return;
    }
    if (i < 0) {
        i = (int)(g_bad_next++ % BAD_MAX);
        snprintf(g_bad[i].id, sizeof g_bad[i].id, "%s", id);
        snprintf(g_bad[i].key, sizeof g_bad[i].key, "%s", key);
        g_bad[i].fails = 0;
    }
    g_bad[i].fails++;
    g_bad[i].at = (int64_t)time(NULL);
}

/* 1 while an automatic download of it should wait (now: the caller's clock) */
static int bad_wait(const char *id, const char *key, int64_t now)
{
    int i = bad_find(id, key);
    if (i < 0) return 0;
    int64_t wait = 3600;
    for (int k = 1; k < g_bad[i].fails && wait < 86400; k++) wait *= 4;
    if (wait > 86400) wait = 86400;
    return now >= g_bad[i].at && now - g_bad[i].at < wait;   /* (a clock set back: tried) */
}
void podsync_set_fetch(http_get_fn fn) { g_fetch_once = fn ? fn : http_get; }
void podsync_set_download(http_download_fn fn)
{
    g_download_once = fn ? fn : http_download;
    g_image_once = fn ? fn : http_download_public;
}
const char *podsync_dir(void) { return P.dir; }

static void failed(const char *what)
{
    pthread_mutex_lock(&P.mu);
    P.last_failed = 1;
    P.failed_seq++;
    snprintf(P.failed_what, sizeof P.failed_what, "%s", what ? what : "");
    pthread_mutex_unlock(&P.mu);
}

static void touched(void)
{
    pthread_mutex_lock(&P.mu);
    P.changed++;
    pthread_mutex_unlock(&P.mu);
}

/* ---------- the jobs ---------- */

/* ---------- a show's picture ----------
 * Kept small on the card: cover.565 for Now Playing (pod_cover_path),
 * thumb.565 for the list of shows (pod_thumb_path), and cover.url, the address
 * of the image last dealt with: made into those two, or found to be no use
 * (not there, too big, not a picture), so that one isn't downloaded again at
 * every refresh. An image that couldn't be reached leaves no mark: the next
 * refresh tries again. */
#define COVER_MAX_FILE (8LL * 1024 * 1024)
#define COVER_BYTES ((size_t)LIB_ART_LARGE * LIB_ART_LARGE * 2)
#define THUMB_BYTES ((size_t)LIB_ART_SMALL * LIB_ART_SMALL * 2)

/* path written whole: beside (path.tmp), then moved over. 0, -1 */
static int file_is(const char *path, size_t bytes)
{
    struct stat st;
    return stat(path, &st) == 0 && (size_t)st.st_size == bytes;
}

/* The address in a show's cover.url ("": it has none) */
static void marker_read(const char *path, char *out, size_t cap)
{
    out[0] = '\0';
    FILE *f = fopen(path, "rbe");
    if (!f) return;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = '\0';
    out[strcspn(out, "\r\n")] = '\0';
}

/* The list's thumbnail from the cover already on the card (each block of
 * pixels averaged): a show subscribed to before there were thumbnails gets
 * its own without the network. 0, -1 */
static int thumb_from_cover(const char *cover_path, const char *thumb_path)
{
    enum { BIG = LIB_ART_LARGE, SMALL = LIB_ART_SMALL, K = BIG / SMALL };
    uint16_t *px = malloc(COVER_BYTES), *out = malloc(THUMB_BYTES);
    FILE *f = px && out ? fopen(cover_path, "rbe") : NULL;
    int ok = f && fread(px, 1, COVER_BYTES, f) == COVER_BYTES;
    if (f) fclose(f);
    if (ok) {
        const unsigned n = K * K;
        for (int y = 0; y < SMALL; y++)
            for (int x = 0; x < SMALL; x++) {
                unsigned r = 0, g = 0, b = 0;
                for (int v = 0; v < K; v++)
                    for (int u = 0; u < K; u++) {
                        unsigned p = px[(y * K + v) * BIG + x * K + u];
                        r += p >> 11, g += (p >> 5) & 63, b += p & 31;
                    }
                out[y * SMALL + x] = (uint16_t)(((r + n / 2) / n) << 11 | ((g + n / 2) / n) << 5 | (b + n / 2) / n);
            }
        ok = file_write_whole(thumb_path, out, THUMB_BYTES, NULL, 0) == 0;
    }
    free(px);
    free(out);
    return ok ? 0 : -1;
}

/* The image's download gives up once it's over the cap (a feed can name
 * anything as its image), or when the worker is stopping */
static void cover_progress(uint64_t done, uint64_t total, void *ctx)
{
    int *over = ctx;
    if (done > (uint64_t)COVER_MAX_FILE || total > (uint64_t)COVER_MAX_FILE) *over = 1;
    if (*over || flag_get(&P.abort) || flag_get(&P.stop)) flag_set(&P.img_abort, 1);
}

/* Up to 3 tries as g_download, but not again for one that's too big */
static int64_t cover_download(const char *url, const char *img, int *over)
{
    static const int WAIT[] = {2000, 5000};
    int64_t n = -1;
    *over = 0;
    pthread_mutex_lock(&P.mu);
    flag_set(&P.img_abort, flag_get(&P.stop) || flag_get(&P.abort));                 /* (podsync_stop sets it too: a stalled download ends at once) */
    pthread_mutex_unlock(&P.mu);
    for (int i = 0; i < 3; i++) {
        n = g_image_once(url, img, cover_progress, over, &P.img_abort);
        if (n >= 0 || n == -3 || *over || i == 2 || wait_abortable(WAIT[i])) break;
    }
    return n;
}

static void cover(const pod_show_t *s, const char *old_image)
{
    if (!s->image[0]) return;
    char path[800], thumb[800], mark[800], img[820], was[sizeof s->image];
    pod_cover_path(P.dir, s->id, path, sizeof path);
    pod_thumb_path(P.dir, s->id, thumb, sizeof thumb);
    snprintf(mark, sizeof mark, "%s/%s/cover.url", P.dir, s->id);
    marker_read(mark, was, sizeof was);
    int have = file_is(path, COVER_BYTES);
    /* A cover from before there were marks is its image's (it was fetched
     * whenever the address changed), unless the address changed just now */
    int legacy = !was[0] && have && !strcmp(s->image, old_image);
    if (legacy || !strcmp(was, s->image)) {          /* nothing to fetch */
        int made = have && !file_is(thumb, THUMB_BYTES) && thumb_from_cover(path, thumb) == 0;
        if (legacy) file_write_whole(mark, s->image, strlen(s->image), NULL, 0);
        if (made) touched();
        return;
    }
    snprintf(img, sizeof img, "%s.img", path);
    int over = 0, written = 0;
    int64_t got = cover_download(s->image, img, &over);
    struct stat st;
    if (got > 0 && stat(img, &st) == 0 && st.st_size > COVER_MAX_FILE) over = 1;   /* (a download that didn't say how far it was) */
    /* the server answered (it isn't there, it's too big, or here it is): this
     * image is dealt with, whatever it turns out to be */
    int answered = over || got == -3 || got >= 0;
    if (got > 0 && !over) {
        uint16_t *large = malloc(COVER_BYTES), *small = malloc(THUMB_BYTES);
        if (!large || !small) answered = 0;
        else if (library_art_decode_file(img, large, small) == 0) {
            /* the thumbnail, the cover, then the mark: a cut between them leaves no mark, and it's fetched again */
            written = file_write_whole(thumb, small, THUMB_BYTES, NULL, 0) == 0 && file_write_whole(path, large, COVER_BYTES, NULL, 0) == 0;
            if (!written) answered = 0;              /* (the card wouldn't take them: not this image's fault) */
        }
        free(large);
        free(small);
    }
    remove(img);
    if (answered) file_write_whole(mark, s->image, strlen(s->image), NULL, 0);
    if (written) touched();
}

/* Read a show's feed: its details and newest episodes onto the card. 0, -1,
 * or -2: no server was reached (the network, as far as can be told). */
static int refresh_one(const char *url)
{
    pod_show_t was;                     /* the show as the card has it (its own files read, not every show's) */
    char *buf = malloc(POD_FEED_MAX);
    pod_episode_t *eps = calloc(POD_MAX_EPISODES, sizeof *eps);
    int r = -1;
    if (!buf || !eps) goto out;
    if (!pod_show_find(P.dir, url, &was)) goto out;  /* unsubscribed meanwhile */
    long n = g_fetch(url, buf, POD_FEED_MAX, &P.abort);
    if (n == -1) r = -2;
    if (n == -2) n = (long)strlen(buf);              /* too big: the episodes before the cut */
    else if (n > 0 && !pod_feed_complete(buf, (size_t)n)) n = -1;   /* cut off: the list stays as it was */
    if (n <= 0) { failed(was.title); goto out; }
    pod_show_t s = was, parsed = s;
    int m = pod_parse_feed(buf, (size_t)n, &parsed, eps, POD_MAX_EPISODES);
    if (m < 0) { failed(was.title); goto out; }
    pod_feed_reach(url, &parsed, eps, m);            /* (its cover and chapters: not a home network's host) */
    if (parsed.author[0]) snprintf(s.author, sizeof s.author, "%s", parsed.author);
    if (parsed.image[0]) snprintf(s.image, sizeof s.image, "%s", parsed.image);
    /* show.txt keeps the feed's own title (shows.txt the one it was added with) */
    if (parsed.title[0]) snprintf(s.title, sizeof s.title, "%s", parsed.title);
    if (!s.refreshed) pod_show_seen(P.dir, s.id, m > 1 ? eps[1].date : 0);   /* just added: only its newest is new */
    s.refreshed = (int64_t)time(NULL);
    s.latest = m ? eps[0].date : 0;
    char old_image[384];
    snprintf(old_image, sizeof old_image, "%s", was.image);
    if (pod_episodes_save(P.dir, s.id, eps, m) == 0 && pod_show_save(P.dir, &s) == 0) r = 0;
    if (r == 0) cover(&s, old_image);
out:
    free(buf);
    free(eps);
    if (r == 0) touched();
    return r;
}

/* Every show's feed. Wi-Fi up with no internet behind it: each show took its
 * three tries and their waits, 64 shows held the one worker (downloads,
 * searches) for many minutes. So the round stops once OFFLINE_RUN shows in a
 * row have reached no server, and the next one starts after those: shows
 * whose servers have gone, at the top of the list, don't keep the rest from
 * ever being read. */
#define OFFLINE_RUN 3
static void asked_first(job_t *round);

/* round: the job itself when it's an automatic round (NULL: one asked for) */
static void refresh_all(job_t *round)
{
    static int from;                    /* (the worker's own) where the next round starts */
    pod_show_t *shows = calloc(POD_MAX_SHOWS, sizeof *shows);
    if (!shows) return;
    int n = pod_shows_list(P.dir, shows, POD_MAX_SHOWS), run = 0, start = n > 0 ? from % n : 0;   /* (their addresses) */
    from = 0;
    for (int k = 0; k < n && !flag_get(&P.abort) && !flag_get(&P.stop); k++) {
        int i = (start + k) % n;
        if (round) asked_first(round);
        if (flag_get(&P.stop)) break;
        run = refresh_one(shows[i].url) == -2 ? run + 1 : 0;
        if (run >= OFFLINE_RUN && k + 1 < n) {
            fprintf(stderr, "podcasts: no server reached for %d shows running: the other %d left for the next time\n",
                    run, n - k - 1);
            from = i + 1;
            break;
        }
    }
    free(shows);
}

static void progress(uint64_t done, uint64_t total, void *ctx)
{
    const job_t *j = ctx;
    uint64_t all = total ? total : (uint64_t)j->ep.size;
    int pct = all ? (int)(done * 100 / all) : 1;
    pthread_mutex_lock(&P.mu);
    P.pct = pct < 1 ? 1 : pct > 99 ? 99 : pct;
    pthread_mutex_unlock(&P.mu);
}

/* The show is still subscribed to (a download queued before an unsubscribe
 * would make its folder again, and fill it with what nothing lists) */
static int subscribed(const char *id)
{
    pod_show_t *shows = calloc(POD_MAX_SHOWS, sizeof *shows);
    if (!shows) return 1;
    int n = pod_shows_list(P.dir, shows, POD_MAX_SHOWS), yes = 0;
    for (int i = 0; i < n; i++) yes |= !strcmp(shows[i].id, id);
    free(shows);
    return yes;
}

/* What was saved is a web page, not sound: after a byte-order mark and
 * blanks, it starts with '<' (a hotel's or a cafe's sign-in page, answered
 * for any address until signed in). No sound file starts so (ID3, a frame's
 * 0xFF, fLaC, OggS, RIFF, an MP4's length). */
static int is_page(const char *path)
{
    unsigned char b[64];
    FILE *f = fopen(path, "rbe");
    size_t n = f ? fread(b, 1, sizeof b, f) : 0, i = 0;
    if (f) fclose(f);
    if (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) i = 3;
    while (i < n && (b[i] == ' ' || b[i] == '\t' || b[i] == '\r' || b[i] == '\n')) i++;
    return i < n && b[i] == '<';
}

static void download(job_t *j)
{
    if (pod_downloaded(P.dir, j->id, &j->ep) || !subscribed(j->id)) return;
    char path[800], sd[700];
    snprintf(sd, sizeof sd, "%s/%s", P.dir, j->id);
    mkdir(P.dir, 0755);
    mkdir(sd, 0755);
    long cluster;
    int64_t free_b = update_free_space(P.dir, &cluster);
    /* (the size is the feed's word: a huge or negative one mustn't wrap the sum) */
    if (free_b >= 0 && (free_b < MIN_FREE || (j->ep.size > 0 && free_b - MIN_FREE < j->ep.size))) {
        failed("The card is nearly full");
        bad_note(j->id, j->ep.key, 1);           /* (the automatic downloads don't ask again, and say so again, every ten minutes) */
        touched();
        return;
    }
    pod_episode_path(P.dir, j->id, &j->ep, path, sizeof path);
    int64_t got = g_download(j->ep.url, path, progress, j, &P.abort);
    /* (kept, it showed as downloaded, was never asked for again and didn't
     * play: as a server not reached, so it's tried again later) */
    if (got > 0 && is_page(path)) { remove(path); got = -1; }
    if (got > 0 && j->ep.chapters[0]) {          /* the feed's chapters, kept beside it */
        char *buf = malloc(128 * 1024), cp[820];
        long n = buf ? g_fetch(j->ep.chapters, buf, 128 * 1024, &P.abort) : -1;
        pod_chapter_t one;
        if (n > 0 && pod_parse_chapters(buf, (size_t)n, &one, 1) > 0) {
            pod_chapters_path(P.dir, j->id, j->ep.key, cp, sizeof cp);
            /* (whole or not at all: cut short by a full card or the power,
             * it no longer parses and the episode had only its own chapters) */
            if (file_write_whole(cp, buf, (size_t)n, NULL, 0))
                fprintf(stderr, "podcasts: chapters not kept\n");
        }
        free(buf);
    }
    if (got <= 0) {
        if (!flag_get(&P.abort)) failed(j->ep.title);
        char part[820];
        snprintf(part, sizeof part, "%s.part", path);
        remove(part);
        if (got == 0) remove(path);              /* (a server's empty answer: not an episode on the card) */
    }
    if (got > 0 || !flag_get(&P.abort)) bad_note(j->id, j->ep.key, got <= 0);
    touched();
}

static void search(job_t *j, unsigned gen)
{
    char url[600];
    pod_search_url(url, sizeof url, j->title);
    char *buf = malloc(SEARCH_ANSWER);
    pod_show_t *found = calloc(POD_SEARCH_MAX, sizeof *found);
    int n = -1;
    if (buf && found) {
        long len = g_fetch(url, buf, SEARCH_ANSWER, &P.abort);
        if (len == -2) len = (long)strlen(buf);
        if (len > 0) n = pod_parse_search(buf, (size_t)len, found, POD_SEARCH_MAX);
        if (n > 0) n = pod_search_filter(j->title, found, n);   /* (a word half typed: Apple's unrelated shows out) */
    }
    free(buf);
    pthread_mutex_lock(&P.mu);
    if (gen == P.search_gen) {                      /* (not replaced by a newer search) */
        free(P.found);
        P.found = n >= 0 ? found : NULL;
        P.n_found = n >= 0 ? n : 0;
        P.search_state = n >= 0 ? 1 : -2;
        if (n >= 0) found = NULL;                   /* (kept; a failed one's freed below) */
    }
    pthread_mutex_unlock(&P.mu);
    free(found);
}

static void import(job_t *j)
{
    FILE *f = fopen(j->url, "rbe");
    char *t = NULL;
    long n = -1;
    if (f) {
        fseek(f, 0, SEEK_END);
        n = ftell(f);
        fseek(f, 0, SEEK_SET);
        t = n > 0 && n < 2 * 1024 * 1024 ? malloc((size_t)n + 1) : NULL;
        n = t ? (long)fread(t, 1, (size_t)n, f) : -1;
        fclose(f);
    }
    int added = -1;
    pod_show_t *s = calloc(POD_MAX_SHOWS, sizeof *s);
    if (t && s && n > 0) {
        t[n] = '\0';
        int k = pod_parse_opml(t, (size_t)n, s, POD_MAX_SHOWS);
        added = 0;
        int run = 0;                     /* (as refresh_all: added all the same, read at the next refresh) */
        for (int i = 0; i < k; i++)
            if (pod_shows_add(P.dir, &s[i]) == 1) {
                added++;
                touched();
                if (run < OFFLINE_RUN && !flag_get(&P.stop)) run = refresh_one(s[i].url) == -2 ? run + 1 : 0;   /* (stopping: added, not read) */
            }
    }
    free(t);
    free(s);
    pthread_mutex_lock(&P.mu);
    P.imported = added;
    P.import_seq++;
    pthread_mutex_unlock(&P.mu);
}

static int queued_download(const char *id, const char *key);
static int enqueue(job_t *j);

/* Stage 2: downloads to queue and old ones to clean up, show by show */
static void auto_job(job_t *j)
{
    pod_show_t *shows = calloc(POD_MAX_SHOWS, sizeof *shows);
    pod_episode_t *eps = calloc(POD_MAX_EPISODES, sizeof *eps);
    pod_state_t *st = calloc(400, sizeof *st);
    if (!shows || !eps || !st) goto out;
    int ns = pod_shows_load(P.dir, shows, POD_MAX_SHOWS);
    for (int i = 0; i < ns && !flag_get(&P.stop); i++) {
        int ne = pod_episodes_load(P.dir, shows[i].id, eps, POD_MAX_EPISODES);
        int nst = pod_state_load(P.dir, shows[i].id, st, 400), want = 0;
        for (int e = 0; e < ne; e++) {
            pod_state_t s;
            pod_state_find(st, nst, eps[e].key, &s);
            int on_card = pod_downloaded(P.dir, shows[i].id, &eps[e]);
            if (s.played && on_card && j->clean_days > 0 && s.played_at &&
                s.played_at + (int64_t)j->clean_days * 86400 < j->now) {
                pod_delete_download(P.dir, shows[i].id, &eps[e]);   /* played a while ago */
                touched();
                continue;
            }
            if (j->charging && j->wifi && !s.played && want < j->keep) {
                want++;                                  /* the newest unplayed ones */
                pthread_mutex_lock(&P.mu);
                int dup = queued_download(shows[i].id, eps[e].key);
                pthread_mutex_unlock(&P.mu);
                if (!on_card && !dup && !bad_wait(shows[i].id, eps[e].key, j->now)) {
                    job_t *d = calloc(1, sizeof *d);
                    if (!d) continue;
                    d->kind = J_DOWNLOAD;
                    snprintf(d->id, sizeof d->id, "%s", shows[i].id);
                    d->ep = eps[e];
                    if (enqueue(d)) free(d);
                }
            }
        }
    }
out:
    free(shows);
    free(eps);
    free(st);
}

static void run(job_t *j, unsigned search_gen)
{
    switch (j->kind) {
    case J_REFRESH:
        pthread_mutex_lock(&P.mu);
        P.last_failed = 0;
        pthread_mutex_unlock(&P.mu);
        if (j->url[0]) refresh_one(j->url);
        else refresh_all(j->automatic ? j : NULL);
        break;
    case J_SUBSCRIBE: {
        int added = pod_shows_add(P.dir, &j->show);
        if (added < 0) break;
        touched();
        /* found in the directory: its picture from there at once, so the show
         * has one in the list a moment after it's added (its feed's own takes
         * its place once the feed is read: a big feed and a big image take a while) */
        if (added == 1 && j->show.image[0]) {
            pod_hash(j->show.url, j->show.id);
            cover(&j->show, "");
        }
        refresh_one(j->show.url);
        break;
    }
    case J_UNSUBSCRIBE: pod_shows_remove(P.dir, j->url); touched(); break;
    case J_IMPORT: import(j); break;
    case J_SEARCH: search(j, search_gen); break;
    case J_DOWNLOAD: download(j); break;
    case J_AUTO: auto_job(j); break;
    default: break;
    }
}

/* What a download or a cover cut short left (the player killed, the card
 * pulled, the power gone): KEY.mp3.part, KEY.json.tmp, cover.565.img(.part),
 * cover.565.tmp, thumb.565.tmp, cover.url.tmp. Only this worker writes those, so at its start
 * none is under way. And a show with a cover from before there were
 * thumbnails gets its thumbnail now (no network needed for that). */
static void sweep(void)
{
    static const char *const LEFT[] = {"cover.565.tmp", "cover.565.img", "thumb.565.tmp", "cover.url.tmp"};
    DIR *d = opendir(P.dir);
    struct dirent *e;
    char sd[1200], f[1500], t[1500];
    while (d && (e = readdir(d))) {
        if (e->d_name[0] == '.' || strlen(e->d_name) != 12) continue;   /* the shows' folders: 12 hex */
        snprintf(sd, sizeof sd, "%s/%s", P.dir, e->d_name);
        DIR *s = opendir(sd);
        struct dirent *g;
        while (s && (g = readdir(s))) {
            size_t n = strlen(g->d_name);
            /* (only the worker's own: the UI may be writing a state.txt.tmp now) */
            int left = (n > 5 && !strcmp(g->d_name + n - 5, ".part")) ||
                       (n > 9 && !strcmp(g->d_name + n - 9, ".json.tmp"));   /* (a chapters file's) */
            for (size_t k = 0; k < sizeof LEFT / sizeof LEFT[0]; k++) left |= !strcmp(g->d_name, LEFT[k]);
            if (left) {
                snprintf(f, sizeof f, "%s/%s", sd, g->d_name);
                remove(f);
            }
        }
        if (!s) continue;
        closedir(s);
        snprintf(f, sizeof f, "%s/cover.565", sd);
        snprintf(t, sizeof t, "%s/thumb.565", sd);
        if (file_is(f, COVER_BYTES) && !file_is(t, THUMB_BYTES) && thumb_from_cover(f, t) == 0) touched();
    }
    if (d) closedir(d);
}

/* (with P.mu held, and held again on return) j, out of the queue, is the
 * job under way until it's done */
static void run_job(job_t *j)
{
    P.cur = j;
    flag_set(&P.abort, 0);
    P.pct = j->kind == J_DOWNLOAD ? 1 : 0;
    unsigned gen = P.search_gen;
    pthread_mutex_unlock(&P.mu);
    run(j, gen);
    pthread_mutex_lock(&P.mu);
    P.cur = NULL;
    free(j);
}

static int list_job(int kind);

/* What the user asked for and is waiting to see (not a round of the feeds,
 * nor the automatic downloads and their clean-up) */
static int asked(const job_t *j)
{
    return list_job(j->kind) || j->kind == J_SEARCH || (j->kind == J_DOWNLOAD && j->by_hand);
}

/* Between the shows of an automatic round (round: its job): what the user
 * has asked for meanwhile is done first, in the order asked: a search, a
 * download asked for by hand, shows.txt's work. They waited for the whole
 * round, a feed's server that's slow holding each show's turn for a minute:
 * "Find podcasts" answered nothing until every feed had been read. The
 * round then carries on with its next show. */
static void asked_first(job_t *round)
{
    pthread_mutex_lock(&P.mu);
    P.round = round;
    while (!flag_get(&P.stop)) {
        job_t **pp = &P.head;
        while (*pp && !asked(*pp)) pp = &(*pp)->next;
        job_t *j = *pp;
        if (!j) break;
        *pp = j->next;
        P.tail = NULL;
        for (job_t *q = P.head; q; q = q->next) P.tail = q;
        P.n_jobs--;
        run_job(j);
    }
    P.round = NULL;
    P.cur = round;                                   /* the round is the job under way again */
    flag_set(&P.abort, flag_get(&P.stop));                                /* (what ended the job asked for doesn't end the round) */
    pthread_mutex_unlock(&P.mu);
}

static void *worker(void *arg)
{
    (void)arg;
    sweep();
    pthread_mutex_lock(&P.mu);
    while (!flag_get(&P.stop)) {
        if (!P.head) { pthread_cond_wait(&P.cv, &P.mu); continue; }
        job_t *j = P.head;
        P.head = j->next;
        if (!P.head) P.tail = NULL;
        P.n_jobs--;
        run_job(j);
    }
    P.done = 1;
    pthread_cond_broadcast(&P.done_cv);
    pthread_mutex_unlock(&P.mu);
    return NULL;
}

/* (with P.mu held, or from the worker) */
static int queued_download(const char *id, const char *key)
{
    for (job_t *q = P.head; q; q = q->next)
        if (q->kind == J_DOWNLOAD && !strcmp(q->id, id) && !strcmp(q->ep.key, key)) return 1;
    return P.cur && P.cur->kind == J_DOWNLOAD && !strcmp(P.cur->id, id) && !strcmp(P.cur->ep.key, key);
}

/* Queue j (taken over on success): 0, or -1 (full, or not started). */
static int enqueue_locked(job_t *j)
{
    if (!P.started || P.n_jobs >= MAX_JOBS) return -1;
    j->next = NULL;
    if (P.tail) P.tail->next = j;
    else P.head = j;
    P.tail = j;
    P.n_jobs++;
    pthread_cond_signal(&P.cv);
    return 0;
}

/* shows.txt's work (subscribe, unsubscribe, import): what the UI has said is
 * done when it's asked ("Unsubscribed"), so it goes before everything else
 * waiting, and podsync_stop does what's left of it. At the queue's tail,
 * behind a refresh of every show or a download, the player stopped
 * meanwhile lost it. */
static int list_job(int kind) { return kind == J_SUBSCRIBE || kind == J_UNSUBSCRIBE || kind == J_IMPORT; }

/* enqueue_locked for a list job: ahead of the rest, behind the list jobs
 * already waiting (they keep the order asked) */
static int enqueue_first_locked(job_t *j)
{
    if (!P.started || P.n_jobs >= MAX_JOBS) return -1;
    job_t **pp = &P.head;
    while (*pp && list_job((*pp)->kind)) pp = &(*pp)->next;
    j->next = *pp;
    *pp = j;
    if (!j->next) P.tail = j;
    P.n_jobs++;
    pthread_cond_signal(&P.cv);
    return 0;
}

static int enqueue(job_t *j)
{
    pthread_mutex_lock(&P.mu);
    int r = list_job(j->kind) ? enqueue_first_locked(j) : enqueue_locked(j);
    pthread_mutex_unlock(&P.mu);
    return r;
}

static int add(int kind, const char *id, const char *url, const char *title)
{
    job_t *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->kind = kind;
    if (id) snprintf(j->id, sizeof j->id, "%s", id);
    if (url) snprintf(j->url, sizeof j->url, "%s", url);
    if (title) snprintf(j->title, sizeof j->title, "%s", title);
    if (enqueue(j)) { free(j); return -1; }
    return 0;
}

/* ---------- the UI's side ---------- */

int podsync_start(const char *dir)
{
    if (P.started) return 0;
    if (P.left) {                                    /* a worker the last stop left at its fetch */
        pthread_mutex_lock(&P.mu);
        int done = P.done;
        pthread_mutex_unlock(&P.mu);
        if (!done) return -1;                        /* (still there: not a second one beside it) */
        pthread_join(P.th, NULL);
        P.left = 0;
    }
    snprintf(P.dir, sizeof P.dir, "%s", dir);
    flag_set(&P.stop, 0);
    P.done = 0;
    if (pthread_create(&P.th, NULL, worker, NULL)) return -1;
    P.started = 1;
    return 0;
}

void podsync_stop_ask(void)
{
    if (!P.started) return;
    pthread_mutex_lock(&P.mu);
    flag_set(&P.stop, 1);
    flag_set(&P.abort, 1);
    flag_set(&P.img_abort, 1);
    pthread_cond_signal(&P.cv);
    pthread_mutex_unlock(&P.mu);
}

/* (with P.mu held) Wait for the worker to end, ms at most (under 0: as long
 * as it takes): 1 it has, 0 not yet. In steps of 100 ms counted on the clock
 * that only goes forward: a condition's wait goes by the wall clock, which
 * is set days ahead (or back) when the network first gives the time. */
static int wait_done(int ms)
{
    int64_t until = clock_ms() + ms;
    while (!P.done) {
        if (ms < 0) { pthread_cond_wait(&P.done_cv, &P.mu); continue; }
        int64_t rest = until - clock_ms();
        if (rest <= 0) break;
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += (rest < 100 ? (long)rest : 100) * 1000000L;
        if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
        pthread_cond_timedwait(&P.done_cv, &P.mu, &ts);
    }
    return P.done;
}

int podsync_stop_wait(int ms)
{
    if (!P.started) return 1;
    pthread_mutex_lock(&P.mu);
    int back = wait_done(ms);
    /* Not back: it's inside a name lookup, which nothing interrupts, and is
     * left there (the player is stopping: it ends with it; the .part of a
     * download it was at is removed when the worker next starts: sweep). The
     * work waiting is taken from it all the same, unless the job it's in is
     * shows.txt's own: it may be writing the file, and two writers of one
     * file would spoil it. */
    int mine = back || !(P.cur && list_job(P.cur->kind));
    job_t *q = P.head;
    P.head = P.tail = NULL;
    P.n_jobs = 0;
    P.started = 0;
    P.left = !back;
    free(P.found);
    P.found = NULL;
    pthread_mutex_unlock(&P.mu);
    if (back) pthread_join(P.th, NULL);
    while (q) {
        job_t *j = q;
        q = j->next;
        /* shows.txt's work the worker didn't reach: done now, on the card
         * only (a show added is read at the next refresh) */
        if (mine && j->kind == J_UNSUBSCRIBE) pod_shows_remove(P.dir, j->url);
        else if (mine && j->kind == J_SUBSCRIBE) pod_shows_add(P.dir, &j->show);
        else if (mine && j->kind == J_IMPORT) import(j);
        free(j);
    }
    return back;
}

void podsync_stop(void)
{
    podsync_stop_ask();
    podsync_stop_wait(-1);
}

/* automatic: a round nobody asked for (what's asked for goes between its shows) */
static int refresh(const char *url, int automatic)
{
    pthread_mutex_lock(&P.mu);
    int dup = 0;   /* the same refresh already waiting */
    for (job_t *q = P.head; q; q = q->next)
        if (q->kind == J_REFRESH && !strcmp(q->url, url)) {
            dup = 1;
            if (!automatic) q->automatic = 0;        /* (asked for now: the user's) */
        }
    pthread_mutex_unlock(&P.mu);
    if (dup) return 0;
    job_t *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->kind = J_REFRESH;
    snprintf(j->url, sizeof j->url, "%s", url);
    j->automatic = automatic;
    if (enqueue(j)) { free(j); return -1; }
    return 0;
}

int podsync_refresh(const char *url) { return refresh(url ? url : "", 0); }
int podsync_refresh_auto(void) { return refresh("", 1); }

int podsync_subscribe(const pod_show_t *s)
{
    job_t *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->kind = J_SUBSCRIBE;
    j->show = *s;
    if (enqueue(j)) { free(j); return -1; }
    return 0;
}

int podsync_unsubscribe(const char *url)
{
    /* Its downloads first: the one under way given up, those waiting taken
     * away (they ran before the unsubscribe, into a folder about to go). Its
     * folder's name: as loaded (an older show's may be named otherwise). */
    if (!P.started) return -1;
    char id[13];
    pod_hash(url, id);
    pod_show_t *shows = calloc(POD_MAX_SHOWS, sizeof *shows);
    int n = shows ? pod_shows_list(P.dir, shows, POD_MAX_SHOWS) : 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(shows[i].url, url)) memcpy(id, shows[i].id, sizeof id);
    free(shows);
    job_t *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->kind = J_UNSUBSCRIBE;
    snprintf(j->url, sizeof j->url, "%s", url);
    pthread_mutex_lock(&P.mu);
    for (job_t **pp = &P.head; *pp;) {
        job_t *q = *pp;
        if (q->kind == J_DOWNLOAD && !strcmp(q->id, id)) {
            *pp = q->next;
            P.n_jobs--;
            free(q);
        } else {
            pp = &q->next;
        }
    }
    P.tail = NULL;
    for (job_t *q = P.head; q; q = q->next) P.tail = q;
    if (P.cur && P.cur->kind == J_DOWNLOAD && !strcmp(P.cur->id, id)) flag_set(&P.abort, 1);
    int r = enqueue_first_locked(j);
    pthread_mutex_unlock(&P.mu);
    if (r) free(j);
    return r;
}
int podsync_import_opml(const char *path) { return add(J_IMPORT, NULL, path, NULL); }

int podsync_search(const char *term)
{
    pthread_mutex_lock(&P.mu);
    /* one search at a time: a waiting one is replaced, one under way is dropped */
    for (job_t **pp = &P.head; *pp;) {
        if ((*pp)->kind == J_SEARCH) {
            job_t *d = *pp;
            *pp = d->next;
            if (P.tail == d) P.tail = NULL;
            P.n_jobs--;
            free(d);
        } else {
            pp = &(*pp)->next;
        }
    }
    if (!P.tail) for (job_t *q = P.head; q; q = q->next) P.tail = q;
    if (P.cur && P.cur->kind == J_SEARCH) flag_set(&P.abort, 1);
    P.search_gen++;
    P.search_state = 0;
    free(P.found);
    P.found = NULL;
    P.n_found = 0;
    pthread_mutex_unlock(&P.mu);
    if (add(J_SEARCH, NULL, NULL, term)) {
        pthread_mutex_lock(&P.mu);
        P.search_state = -2;
        pthread_mutex_unlock(&P.mu);
        return -1;
    }
    return 0;
}

int podsync_search_result(pod_show_t *out, int max, int *n)
{
    pthread_mutex_lock(&P.mu);
    int st = P.search_state;
    *n = 0;
    if (st == 1)
        for (int i = 0; i < P.n_found && i < max; i++) out[(*n)++] = P.found[i];
    pthread_mutex_unlock(&P.mu);
    return st;
}

int podsync_download(const char *id, const pod_episode_t *e)
{
    pthread_mutex_lock(&P.mu);
    int dup = queued_download(id, e->key);
    for (job_t *q = P.head; q; q = q->next)          /* (one the automatic downloads queued: the user's now) */
        if (q->kind == J_DOWNLOAD && !strcmp(q->id, id) && !strcmp(q->ep.key, e->key)) q->by_hand = 1;
    pthread_mutex_unlock(&P.mu);
    if (dup) return 0;
    job_t *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->kind = J_DOWNLOAD;
    j->by_hand = 1;
    snprintf(j->id, sizeof j->id, "%s", id);
    j->ep = *e;
    if (enqueue(j)) { free(j); return -1; }
    return 0;
}

void podsync_cancel_download(const char *id, const char *key)
{
    pthread_mutex_lock(&P.mu);
    for (job_t **pp = &P.head; *pp;) {
        job_t *q = *pp;
        if (q->kind == J_DOWNLOAD && !strcmp(q->id, id) && !strcmp(q->ep.key, key)) {
            *pp = q->next;
            P.n_jobs--;
            free(q);
        } else {
            pp = &q->next;
        }
    }
    P.tail = NULL;
    for (job_t *q = P.head; q; q = q->next) P.tail = q;
    if (P.cur && P.cur->kind == J_DOWNLOAD && !strcmp(P.cur->id, id) && !strcmp(P.cur->ep.key, key)) flag_set(&P.abort, 1);
    pthread_mutex_unlock(&P.mu);
}

int podsync_download_state(const char *id, const char *key)
{
    pthread_mutex_lock(&P.mu);
    int r = -1;
    if (P.cur && P.cur->kind == J_DOWNLOAD && !strcmp(P.cur->id, id) && !strcmp(P.cur->ep.key, key)) r = P.pct;
    else
        for (job_t *q = P.head; q; q = q->next)
            if (q->kind == J_DOWNLOAD && !strcmp(q->id, id) && !strcmp(q->ep.key, key)) r = 0;
    pthread_mutex_unlock(&P.mu);
    return r;
}

void podsync_status(podsync_status_t *st)
{
    pthread_mutex_lock(&P.mu);
    st->busy = P.cur != NULL;
    st->queued = P.n_jobs;
    st->changed = P.changed;
    st->refreshing = P.round || (P.cur && (P.cur->kind == J_REFRESH || P.cur->kind == J_SUBSCRIBE || P.cur->kind == J_IMPORT));
    for (job_t *q = P.head; q && !st->refreshing; q = q->next) st->refreshing = q->kind == J_REFRESH;
    st->last_failed = P.last_failed;
    st->failed_seq = P.failed_seq;
    snprintf(st->failed_what, sizeof st->failed_what, "%s", P.failed_what);
    st->imported = P.imported;
    st->import_seq = P.import_seq;
    pthread_mutex_unlock(&P.mu);
}

int podsync_auto(int64_t now, int wifi, int charging, int every_s, int keep, int clean_days)
{
    if (!P.started) return 0;
    int queued = 0;
    pthread_mutex_lock(&P.mu);
    int auto_waiting = 0, refresh_waiting = 0, dl_waiting = 0;
    for (job_t *q = P.head; q; q = q->next) {
        auto_waiting |= q->kind == J_AUTO;
        refresh_waiting |= q->kind == J_REFRESH;
        dl_waiting |= q->kind == J_DOWNLOAD;
    }
    if (!P.auto_refreshed) {                        /* since the feeds were last read (after a restart) */
        pod_show_t *s = calloc(POD_MAX_SHOWS, sizeof *s);
        int n = s ? pod_shows_load(P.dir, s, POD_MAX_SHOWS) : 0;
        /* (the newest: the last round's time. Only a feed that was read
         * sets its show's, so the oldest was a show whose feed has died, and
         * every start read every feed again) */
        int64_t newest = 0;
        for (int i = 0; i < n; i++)
            if (s[i].refreshed > newest) newest = s[i].refreshed;
        P.auto_refreshed = n ? newest : now;
        free(s);
    }
    int due = wifi && every_s > 0 && (now - P.auto_refreshed >= every_s || now < P.auto_refreshed);
    pthread_mutex_unlock(&P.mu);
    if (due && !refresh_waiting && podsync_refresh_auto() == 0) {
        P.auto_refreshed = now;
        queued = 1;
    }
    /* downloads and clean-up after the feeds: an AUTO job behind them */
    if (!auto_waiting && !dl_waiting && (clean_days > 0 || (charging && wifi))) {
        job_t *j = calloc(1, sizeof *j);
        if (j) {
            j->kind = J_AUTO;
            j->now = now;
            j->wifi = wifi;
            j->charging = charging;
            j->keep = keep;
            j->clean_days = clean_days;
            if (enqueue(j)) free(j);
            else queued = 1;
        }
    }
    return queued;
}
