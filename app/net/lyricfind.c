/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "net/lyricfind.h"

#include <ctype.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "core/clock.h"
#include "core/thread.h"
#include "net/json.h"
#include "net/neturl.h"

#define ANSWER_MAX (96 * 1024)     /* LRCLIB's answer for a song: its lyrics three times over, about 12 KB */
#define SEARCH_MAX (512 * 1024)    /* its search: up to 20 recordings, each with its words three times (lyricsfile: word by word,
                                    * the most of it); 225 KB for a six-minute song (2026-12). A longer one: not used */
#define SAME_S 3                   /* timed lyrics are for one recording: ours within this many seconds */
#define NONE_DAYS 7                /* "looked for and not found" is said for this long */
#define PLAIN_DAYS 30              /* words alone kept, and none timed then: asked again after this long */

/* ---------- asking ---------- */

void lf_url(const lf_song_t *s, int with_album, char *out, size_t cap)
{
    size_t o = (size_t)snprintf(out, cap, "https://lrclib.net/api/get?artist_name=");
    if (o >= cap) return;
    o = net_url_put(out, o, cap, s->artist, 1);
    o += (size_t)snprintf(out + o, cap - o, "&track_name=");
    if (o >= cap) return;
    o = net_url_put(out, o, cap, s->title, 1);
    if (with_album && s->album[0]) {
        o += (size_t)snprintf(out + o, cap - o, "&album_name=");
        if (o >= cap) return;
        o = net_url_put(out, o, cap, s->album, 1);
    }
    if (s->duration_s > 0 && o < cap) snprintf(out + o, cap - o, "&duration=%d", s->duration_s);
}

void lf_search_url(const lf_song_t *s, char *out, size_t cap)
{
    size_t o = (size_t)snprintf(out, cap, "https://lrclib.net/api/search?artist_name=");
    if (o >= cap) return;
    o = net_url_put(out, o, cap, s->artist, 1);
    o += (size_t)snprintf(out + o, cap - o, "&track_name=");
    if (o >= cap) return;
    net_url_put(out, o, cap, s->title, 1);
}

/* A member's text, malloc'd (NULL: it has none, or it is empty) */
static char *member_text(json_t o, const char *name, size_t *len)
{
    json_t v;
    if (!json_member(o, name, &v) || json_type(v) != JSON_STRING || v.n > LYRICS_MAX_BYTES * 2) return NULL;
    char *t = malloc(v.n + 1);
    if (!t) return NULL;
    long n = json_string(v, t, v.n + 1);
    if (n > 0) n = (long)strlen(t);                /* (a \u0000 in it: the text ends there) */
    while (n > 0 && isspace((unsigned char)t[n - 1])) n--;
    if (n <= 0 || n > LYRICS_MAX_BYTES) { free(t); return NULL; }
    t[n] = '\0';
    *len = (size_t)n;
    return t;
}

/* A length in seconds, rounded (LRCLIB gives 203.9: 204, not 203); 0 none */
static long long secs(json_t v)
{
    char buf[32], *e;
    if (json_type(v) != JSON_NUMBER || v.n >= sizeof buf) return json_int(v, 0);
    memcpy(buf, v.s, v.n);
    buf[v.n] = '\0';
    double x = strtod(buf, &e);
    return e == buf || !(x > 0 && x < 1e9) ? 0 : (long long)(x + 0.5);
}

/* A name as words, to compare: letters and digits in lower case (other bytes than ASCII as they are), one space
 * between words; for a title, what is in brackets and after " - " left out ("Roxanne - Remastered 2003",
 * "Roxanne (Live)": Roxanne); an apostrophe left out (Don't, Don’t, Dont); for an artist, & , + / ; a word of
 * their own (the artists joined) */
static void name_words(const char *in, int title, char *out, size_t cap)
{
    size_t o = 0;
    int gap = 0;
    for (const unsigned char *c = (const unsigned char *)in; *c && o + 3 < cap; c++) {
        if (title && (*c == '(' || *c == '[' || (*c == '-' && c > (const unsigned char *)in && c[-1] == ' ' && c[1] == ' ')))
            break;
        if (*c == '\'' || (c[0] == 0xE2 && c[1] == 0x80 && (c[2] == 0x98 || c[2] == 0x99))) {   /* (' and ’: in the word) */
            if (*c != '\'') c += 2;
            continue;
        }
        if (isalnum(*c) || *c >= 0x80) {
            if (gap && o) out[o++] = ' ';
            out[o++] = (char)(*c < 0x80 ? tolower(*c) : *c);
            gap = 0;
        } else if (!title && strchr("&,+/;", *c)) {
            if (o) out[o++] = ' ';
            out[o++] = '&';
            gap = 1;
        } else {
            gap = 1;
        }
    }
    out[o] = '\0';
}

/* ...an artist's as its first artist's alone: the words before one that joins another ("Somebody & Co",
 * "Somebody feat. Other": Somebody) */
static void lead_artist(char *w)
{
    static const char *const join[] = {"&", "feat", "ft", "featuring", "with", "and", "vs"};
    for (char *c = w; (c = strchr(c, ' ')); c++)
        for (size_t i = 0; i < sizeof join / sizeof join[0]; i++) {
            size_t n = strlen(join[i]);
            if (!strncmp(c + 1, join[i], n) && (c[1 + n] == ' ' || c[1 + n] == '\0')) { *c = '\0'; return; }
        }
}

/* A recording LRCLIB's search gave is of our song: the same title, and the same first artist ("Somebody",
 * "Somebody & Co" and "Somebody feat. Other"; not "Somebody Else"). Its search matches words, and gives other
 * songs of the artist with a word of ours in their title too: their lyrics, of a length near ours, were taken
 * and kept as ours. */
static int same_song(json_t r, const lf_song_t *s)
{
    char ours[256], theirs[256], *t;
    size_t n;
    int same = 0;
    if ((t = member_text(r, "trackName", &n))) {
        name_words(s->title, 1, ours, sizeof ours);
        name_words(t, 1, theirs, sizeof theirs);
        same = ours[0] && !strcmp(ours, theirs);
        free(t);
    }
    if (!same || !(t = member_text(r, "artistName", &n))) return 0;
    name_words(s->artist, 0, ours, sizeof ours);
    name_words(t, 0, theirs, sizeof theirs);
    free(t);
    lead_artist(ours);
    lead_artist(theirs);
    return ours[0] && !strcmp(ours, theirs);
}

int lf_parse(const char *json, size_t len, int duration_s, char **text, size_t *text_len)
{
    *text = NULL;
    *text_len = 0;
    json_t root = json_root(json, len), v;
    if (json_type(root) != JSON_OBJECT || !json_member(root, "trackName", &v)) return -1;
    /* timed ones are for one recording: taken when its length is ours (the
     * site matches within two seconds; an answer further off is another cut) */
    long long theirs = json_member(root, "duration", &v) ? secs(v) : 0;
    int same = duration_s > 0 && theirs > 0 && theirs - duration_s <= SAME_S && duration_s - theirs <= SAME_S;
    if (same && (*text = member_text(root, "syncedLyrics", text_len))) return 1;
    if ((*text = member_text(root, "plainLyrics", text_len))) return 1;
    return json_member(root, "instrumental", &v) && json_bool(v, 0) ? 2 : 0;
}

int lf_pick_timed(const char *json, size_t len, const lf_song_t *s, char **text, size_t *text_len)
{
    *text = NULL;
    *text_len = 0;
    json_t root = json_root(json, len), r, v;
    if (json_type(root) != JSON_ARRAY) return -1;
    int duration_s = s->duration_s;
    if (duration_s <= 0) return 0;
    json_t best = {0};
    long long off = SAME_S + 1;
    size_t at = 0;
    while (json_next(root, &at, &r)) {
        if (json_type(r) != JSON_OBJECT || !json_member(r, "syncedLyrics", &v) || json_type(v) != JSON_STRING) continue;
        long long theirs = json_member(r, "duration", &v) ? secs(v) : 0;
        if (theirs <= 0 || !same_song(r, s)) continue;
        long long d = theirs > duration_s ? theirs - duration_s : duration_s - theirs;
        if (theirs > 0 && d < off) { off = d; best = r; }   /* (the nearest; the first of those as near) */
    }
    if (!best.s) return 0;
    *text = member_text(best, "syncedLyrics", text_len);
    if (*text && !lyrics_looks_synced(*text, *text_len)) { free(*text); *text = NULL; *text_len = 0; }
    return *text ? 1 : 0;
}

/* ---------- the worker ---------- */

typedef struct {
    lf_song_t song;
    int online;
    volatile int abort;
} job_t;

static struct {
    pthread_mutex_t mu;
    char store[900];
    http_get_fn fetch;
    int started;
    int running;               /* a thread is at work (on `now`) */
    job_t *now, *pending;
    /* the last ask's answer */
    int state, online, tried;
    int64_t track;
    lyrics_t found;
    int from;
    int later;                 /* found: timed ones, come after the words alone were handed over */
} L = {.mu = PTHREAD_MUTEX_INITIALIZER, .state = LF_IDLE};

void lf_set_fetch(http_get_fn fn) { L.fetch = fn; }

static long fetch(const char *url, char *buf, size_t cap, const volatile int *abort)
{
    return L.fetch ? L.fetch(url, buf, cap, abort) : http_get_retry(url, buf, cap, abort);
}

/* LRCLIB's other recordings of the song: timed lyrics for one of our length (1 and
 * *text), 0 none (or an answer too long to use), -1 they couldn't be asked (our
 * length not known, no network, no memory: the words already found do, and
 * they're asked another time) */
static int search_timed(job_t *j, char **text, size_t *text_len)
{
    const lf_song_t *s = &j->song;
    *text = NULL;
    if (s->duration_s <= 0 || flag_get(&j->abort)) return -1;
    char *buf = malloc(SEARCH_MAX), url[2048];
    if (!buf) return -1;
    lf_search_url(s, url, sizeof url);
    long n = fetch(url, buf, SEARCH_MAX, &j->abort);
    int r = n == -3 || n == -2 ? 0 : n > 0 ? lf_pick_timed(buf, (size_t)n, s, text, text_len) : -1;
    free(buf);
    return r < 0 && n > 0 ? 0 : r;                 /* (an answer that isn't a list: asked, none there) */
}

/* The job's answer, if it is still the one waited for */
static void answer(job_t *j, int state, lyrics_t *found, int from, int tried)
{
    pthread_mutex_lock(&L.mu);
    if (L.now == j && !flag_get(&j->abort)) {
        lyrics_free(&L.found);
        if (found) { L.found = *found; memset(found, 0, sizeof *found); }
        L.from = from;
        L.tried = tried;
        L.state = state;
    }
    pthread_mutex_unlock(&L.mu);
    if (found) lyrics_free(found);
}

/* Timed lyrics found after the words alone were handed over: the same song's, if it is still the one */
static void answer_timed(job_t *j, lyrics_t *found)
{
    pthread_mutex_lock(&L.mu);
    if (L.now == j && !flag_get(&j->abort) && L.state == LF_FOUND) {
        lyrics_free(&L.found);
        L.found = *found;
        memset(found, 0, sizeof *found);
        L.later = 1;
    }
    pthread_mutex_unlock(&L.mu);
    lyrics_free(found);
}

/* Words alone found online before (kept): LRCLIB's other recordings asked for
 * timed ones (at most every PLAIN_DAYS), which are kept and come after */
static void look_timed(job_t *j, const char *store, const lyrics_song_t *ls)
{
    char *text;
    size_t tl;
    lyrics_t l;
    int r = search_timed(j, &text, &tl);
    if (r < 0 || flag_get(&j->abort)) { free(text); return; }
    int ok = r == 1 && lyrics_parse(text, tl, &l) == 0;
    if (ok) lyrics_store_save(store, ls, text, tl);   /* (not kept: shown all the same) */
    else lyrics_store_plain(store, ls);
    free(text);
    if (ok) answer_timed(j, &l);
}

/* One song: what it has; then, asked to, what LRCLIB has */
static void look(job_t *j, const char *store)
{
    const lf_song_t *s = &j->song;
    lyrics_song_t ls = {s->path, s->artist, s->title, s->album};
    lyrics_t l;
    int from = 0;
    if (lyrics_local(store, &ls, &l, &from) == 0) {
        /* (only LRCLIB's own words: a .lrc or tags beside the song are its owner's) */
        int timed_too = j->online == LF_ASK_TIMED && from == LYRICS_FROM_STORE && !l.synced && s->artist[0] && s->title[0] &&
                        !lyrics_store_plain_asked(store, &ls, PLAIN_DAYS);
        answer(j, LF_FOUND, &l, from, 0);
        if (timed_too) look_timed(j, store, &ls);
        return;
    }
    int tried = lyrics_store_tried(store, &ls, NONE_DAYS);
    if (j->online != 1 || flag_get(&j->abort)) { answer(j, LF_NONE, NULL, 0, tried); return; }
    if (!store[0] || !s->artist[0] || !s->title[0]) { answer(j, LF_NOT_FOUND, NULL, 0, tried); return; }
    char *buf = malloc(ANSWER_MAX), url[2048];
    if (!buf) { answer(j, LF_FAILED, NULL, 0, tried); return; }
    int state = LF_NOT_FOUND;
    for (int with_album = s->album[0] ? 1 : 0; with_album >= 0 && !flag_get(&j->abort); with_album--) {
        lf_url(s, with_album, url, sizeof url);
        long n = fetch(url, buf, ANSWER_MAX, &j->abort);
        if (n == -3 || n == -2) continue;           /* not there under that album (or an answer too long to be one) */
        if (n < 0) { state = LF_FAILED; break; }
        char *text;
        size_t tl;
        int r = lf_parse(buf, (size_t)n, s->duration_s, &text, &tl);
        if (r == 2) state = LF_INSTRUMENTAL;
        if (r != 1) continue;
        char *timed;
        size_t ttl;
        int searched = lyrics_looks_synced(text, tl) ? -1 : search_timed(j, &timed, &ttl);   /* (its words alone: timed elsewhere?) */
        if (searched == 1) {
            free(text);
            text = timed;
            tl = ttl;
        }
        if (flag_get(&j->abort)) { free(text); break; }
        int ok = lyrics_parse(text, tl, &l) == 0;
        /* (not kept: shown all the same, and asked again another day; kept as
         * words alone, the search had none timed: noted, not searched again soon) */
        if (ok && lyrics_store_save(store, &ls, text, tl) == 0 && searched == 0) lyrics_store_plain(store, &ls);
        free(text);
        if (!ok) continue;
        free(buf);
        answer(j, LF_FOUND, &l, LYRICS_FROM_STORE, 0);
        return;
    }
    free(buf);
    if (flag_get(&j->abort)) return;
    if (state != LF_FAILED) lyrics_store_none(store, &ls);
    answer(j, state, NULL, 0, state != LF_FAILED);
}

static void *run(void *arg)
{
    job_t *j = arg;
    thread_nice(10);
    for (;;) {
        char store[sizeof L.store];
        pthread_mutex_lock(&L.mu);
        snprintf(store, sizeof store, "%s", L.store);
        pthread_mutex_unlock(&L.mu);
        look(j, store);
        pthread_mutex_lock(&L.mu);
        if (L.now == j) L.now = NULL;
        free(j);
        j = L.pending;
        L.pending = NULL;
        if (j) L.now = j;
        else L.running = 0;
        pthread_mutex_unlock(&L.mu);
        if (!j) return NULL;
    }
}

void lf_start(const char *store)
{
    pthread_mutex_lock(&L.mu);
    snprintf(L.store, sizeof L.store, "%s", store ? store : "");
    L.started = 1;
    pthread_mutex_unlock(&L.mu);
}

int lf_ask(const lf_song_t *s, int online)
{
    job_t *j = calloc(1, sizeof *j);
    if (!j) return -1;
    j->song = *s;
    j->online = online;
    pthread_mutex_lock(&L.mu);
    if (!L.started) { pthread_mutex_unlock(&L.mu); free(j); return -1; }
    lyrics_free(&L.found);
    L.state = LF_LOOKING;
    L.online = online == 1;
    L.tried = 0;
    L.later = 0;
    L.track = s->track;
    if (L.running) {                               /* after the one at work, which is told to give up */
        if (L.now) flag_set(&L.now->abort, 1);
        free(L.pending);
        L.pending = j;
        pthread_mutex_unlock(&L.mu);
        return 0;
    }
    L.running = 1;
    L.now = j;
    pthread_mutex_unlock(&L.mu);
    if (thread_detached(run, j, 128 * 1024)) {       /* (as the radio's fetches) */
        pthread_mutex_lock(&L.mu);
        L.running = 0;
        L.now = NULL;
        L.state = LF_IDLE;
        pthread_mutex_unlock(&L.mu);
        free(j);
        return -1;
    }
    return 0;
}

int lf_state(int64_t *track, int *online, int *tried)
{
    pthread_mutex_lock(&L.mu);
    int st = L.state;
    if (track) *track = L.track;
    if (online) *online = L.online;
    if (tried) *tried = L.tried;
    pthread_mutex_unlock(&L.mu);
    return st;
}

int lf_take(lyrics_t *out, int *from)
{
    int r = -1;
    pthread_mutex_lock(&L.mu);
    if (L.state == LF_FOUND && L.found.n) {
        *out = L.found;
        memset(&L.found, 0, sizeof L.found);
        if (from) *from = L.from;
        L.later = 0;
        r = 0;
    }
    pthread_mutex_unlock(&L.mu);
    return r;
}

int lf_take_timed(int64_t track, lyrics_t *out)
{
    int r = -1;
    pthread_mutex_lock(&L.mu);
    if (L.later && L.track == track && L.state == LF_FOUND && L.found.n) {
        *out = L.found;
        memset(&L.found, 0, sizeof L.found);
        L.later = 0;
        r = 0;
    }
    pthread_mutex_unlock(&L.mu);
    return r;
}

void lf_stop_ask(void)
{
    pthread_mutex_lock(&L.mu);
    L.started = 0;
    if (L.now) flag_set(&L.now->abort, 1);
    free(L.pending);
    L.pending = NULL;
    lyrics_free(&L.found);
    L.later = 0;
    L.state = LF_IDLE;
    pthread_mutex_unlock(&L.mu);
}

int lf_stop_wait(int ms)
{
    int64_t until = clock_ms() + ms;
    for (;;) {
        pthread_mutex_lock(&L.mu);
        int running = L.running;
        pthread_mutex_unlock(&L.mu);
        if (!running) return 1;
        if (ms >= 0 && clock_ms() >= until) return 0;
        struct timespec ts = {0, 20 * 1000000};
        nanosleep(&ts, NULL);
    }
}
