/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "player.h"
#include "core/fsafe.h"
#include "core/lat.h"
#include "core/clock.h"
#include "core/hash.h"
#include "core/thread.h"

#include <pthread.h>
#include "library/cue.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#endif

#include "core/rng.h"
#include "shuffle/shuffle.h"

#define SEAM 30
#define EARLY_SKIP_MS 30000
#define RESTART_MS 3000
#define SLEEP_FADE_MS 10000
#define LONG_FILE_MS (20 * 60 * 1000)   /* files this long remember where they were left */
#define LONG_FILE_EDGE_MS 30000         /* ...unless that's within 30 s of either end */

struct player {
    library_t *lib;
    engine_t *eng;

    int64_t *ctx;          /* track ids; the context, then anything queued (append-only); 0: one
                              taken out of Up next (gone at the next build_order) */
    int      n, cap_ctx;
    int      n_base;       /* ctx[0..n_base): the context; after it, what was queued by hand */
    int     *order;        /* play order: indices into ctx */
    int      n_order, cap_order;
    int      pos;          /* index into order */
    int      user_start;   /* order positions user_start .. user_end-1 were queued by hand and */
    int      user_end;     /*   are still to come (none: both pos+1); only user_end is saved */
    int      shuffle;
    repeat_t repeat;
    int      stop_after;
    levelling_t levelling;    /* volume levelling: off (bit-perfect), track or album */

    uint32_t eng_seq;      /* engine seq we last acted on */
    unsigned eng_stop;     /* engine stop_seq we last acted on */
    int      own_start;    /* we asked the engine to start a track: its next seq is ours */
    int      fails;        /* tracks in a row that couldn't be played */
    unsigned fail_seq;     /* player_now_t's: one more for each passed over */
    int64_t  fail_track;
    int      fail_output, fail_memory, fail_cover, fail_all, fail_end;
    uint32_t seq;          /* our track-change counter (for the UI) */
    uint64_t saved_hash;   /* player_save: the queue as last written (0: not yet) */
    uint32_t qgen;         /* one more at every change of the queue (QCHANGED): its hash only when it moved */
    uint32_t saved_qgen;   /* (...as last written) */
    unsigned hash_skips;   /* saves that took qgen's word for it (the hash every HASH_EVERY anyway) */
    char     saved_rec[64];   /* the place's record as last written (or handed to the writer), "" = none, */
    uint32_t saved_rec_path;  /* ...to which file (path_hash): the same again isn't written */
    struct { int pos; uint32_t tag; } ahead[ENGINE_AHEAD];   /* lined up in the engine: order positions */
    int      n_ahead;
    uint32_t last_tag;
    char     next_path[sizeof ((lib_track_t *)0)->path];   /* the first lined up (n_ahead > 0): its file, */
    int64_t  next_id;                                      /* ...and what of it was read ahead (warm_next) */
    uint32_t warm_seq;
    int64_t  warm_id;
    int      warm_level;
    lib_track_t cur;
    int      have_cur;
    uint32_t resume_ms;    /* cued track: start here (restored queue) */

    int      sleep_min;    /* sleep timer setting, 0 = off, PLAYER_SLEEP_END_ALBUM */
    int64_t  sleep_album;  /* end of album: the album playing when it was set */
    uint64_t sleep_at;     /* monotonic ms when it pauses */
    player_shuffle_prefs_t sprefs;   /* Settings > Playback */
    int      ctx_chosen;      /* the context was chosen to shuffle (an album, an artist):
                                 spoken tracks stay in; ctx_albums: whole albums shuffled, each
                                 in order (Shuffle all albums, Shuffle albums), not songs;
                                 ctx_all: short ones too (they were all it had) */
    int      ctx_albums, ctx_all;
    int      all_pending;     /* Shuffle all started on one song: the whole order follows (shuffle_all_rest) */
    struct shuf_job *job;     /* ...being made by its worker (NULL: built here at the next tick) */

    /* internet radio */
    int      radio;        /* on: the engine plays rst[ri] */
    radio_station_t *rst;
    int      rn, ri;
    int64_t  r_eid;        /* the engine's id for the station it was last asked to play (its place in
                            * the list then: the list can change under it, player_radio_relist) */
    int      r_want;       /* it should be playing (reconnect if it stops) */
    int      r_tries;      /* reconnects since it last played steadily */
    int      r_heard;      /* it has played since it was asked for: a drop gets all the tries (else: RADIO_TRIES_NEW) */
    uint64_t r_asked_at;   /* when it was asked for (Play, Next, the network back) */
    uint64_t r_sound_at;   /* since when it has been playing without a break, 0 = it isn't */
    int      r_failed;
    uint64_t r_retry_at;   /* monotonic ms of the next reconnect, 0 = none */
    uint64_t r_since;      /* when the stream last (re)started */
    int      r_down;       /* the network is gone (player_radio_net): nothing is tried */
    int      r_began_down; /* ...and was when the last connection was begun */
    uint64_t r_parked_at;  /* ...since when a station wanted has waited for it, 0 = it isn't */
    uint64_t r_failed_at;  /* when it was given up with the network there */
    int      r_lost;       /* given up for want of the network: it comes back with it */
    uint64_t r_sleep_at;   /* the sleep timer's time at the last look (radio_tick) */
    unsigned r_meta_seq;
    char     r_meta[256], r_meta_url[512];
    char     r_artist[256], r_title[256], r_art[512];   /* player_radio_set_info; title "" = none */

    /* a podcast episode */
    int      pod;          /* on: the engine plays ep */
    player_episode_t ep;
    uint32_t ep_pos;       /* where it was last seen (playing), or cued */
    uint32_t ep_from;      /* where its last start was to be (pod_start) */
    int      ep_ended;     /* it played to its end: said once */
    int      ep_failed;    /* a streamed one couldn't be started: why (PLAYER_STREAM_*), until it's tried again */
    unsigned ep_fail_seq;  /* ...+1 each time */
    int      speed;        /* episodes' speed, percent */
};

#define POD_ENGINE_ID (-1000)   /* the engine's id for an episode */

static int64_t now_s(void) { return (int64_t)time(NULL); }

/* An address on the network (http or https), not a file */
static int is_http(const char *u) { return !strncmp(u, "http://", 7) || !strncmp(u, "https://", 8); }

player_t *player_new(library_t *lib, engine_t *eng)
{
    player_t *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->lib = lib;
    p->eng = eng;
    eng_status_t st;                   /* (an engine that played before: what's past isn't ours) */
    engine_status(eng, &st);
    p->eng_seq = st.seq;
    p->eng_stop = st.stop_seq;
    p->sprefs = (player_shuffle_prefs_t){.freshness = 1, .skip_interludes = 1};   /* the defaults */
    return p;
}

static void shuf_job_drop(player_t *p);

void player_free(player_t *p)
{
    if (!p) return;
    player_save_flush();                 /* (nothing of its queue still being written) */
    shuf_job_drop(p);
    free(p->ctx);
    free(p->order);
    free(p->rst);
    free(p);
}

static int grow(void **v, int *cap, int need, size_t elem)
{
    if (need <= *cap) return 0;
    int nc = *cap ? *cap : 64;
    while (nc < need) nc *= 2;
    void *nv = realloc(*v, (size_t)nc * elem);
    if (!nv) return -1;
    *v = nv;
    *cap = nc;
    return 0;
}

/* The queue (its songs, order, shuffle or repeat) changed: player_save writes it whole
 * next time, without hashing 50,000 songs every 10 s to find out (14 ms on the H2) */
#define QCHANGED(p) ((p)->qgen++)
#define HASH_EVERY 6                     /* (a change not marked is still found within a minute) */

static void set_ctx(player_t *p, const int64_t *ids, int n)
{
    QCHANGED(p);
    p->n = 0;
    p->n_ahead = 0;                     /* (positions in the old order) */
    if (grow((void **)&p->ctx, &p->cap_ctx, n ? n : 1, sizeof *p->ctx)) return;
    memcpy(p->ctx, ids, (size_t)n * sizeof *p->ctx);
    p->n = p->n_base = n;
    p->ctx_chosen = p->ctx_albums = p->ctx_all = 0;
}

/* How an order is shuffled besides its songs: the settings and what the
 * context was (a Shuffle all's worker takes a copy) */
typedef struct {
    player_shuffle_prefs_t sp;
    int ctx_chosen, ctx_albums, ctx_all;
} order_how_t;

static order_how_t order_how(const player_t *p)
{
    return (order_how_t){.sp = p->sprefs, .ctx_chosen = p->ctx_chosen, .ctx_albums = p->ctx_albums, .ctx_all = p->ctx_all};
}

/* The shuffled order of the n songs ctx names, read through lib, into out
 * (room for n): ctx indexes, how many (0: none made). Index `first` (or -1)
 * plays first and the songs in `tail` (ids that ended the previous cycle)
 * stay away from the start. On any thread, given a connection of its own. */
static long shuffle_order(library_t *lib, const int64_t *ctx, int n, const order_how_t *h, int first,
                          const uint32_t *tail, size_t tail_n, uint32_t *out, int (*gone)(void *), void *gone_arg)
{
    int64_t us0 = clock_us(), us1, us2;
    shuf_track_t *t = NULL;
    /* A few songs of a big library (an album, a playlist, an artist): theirs
     * alone are read, by id. Every song's rows were read and sorted to look
     * these up: over a second on the H2 with 50,000 songs, to shuffle twelve. */
    if (n < 4000 && (int64_t)n * 8 < library_top_track(lib)) {
        if (!(t = malloc((size_t)n * sizeof *t))) return 0;
        if (library_shuffle_tracks_for(lib, ctx, n, t) != n) {
            free(t);
            t = NULL;
        }
    }
    if (t) us1 = us2 = clock_us();
    else {
        /* every song's row, then the context's put in its order in the same
         * array: a second array of them (Shuffle all: every song's row twice)
         * was 1.6 MB more at the peak with 50,000 songs */
        int room = n;
        int na = library_shuffle_tracks_room(lib, &t, &room);
        us1 = clock_us();
        if (na < 0) {                                /* (the songs couldn't be read: n of nothing known) */
            free(t);
            na = 0;
            room = n;
            if (!(t = malloc((size_t)(n > 0 ? n : 1) * sizeof *t))) return 0;
        }
        if (library_shuffle_in_order(t, na, room, ctx, n) != n) { free(t); return 0; }
        if (room > n + 1024) {                       /* (a big playlist's: the rest of the library's rows back) */
            shuf_track_t *less = realloc(t, (size_t)(n > 0 ? n : 1) * sizeof *t);
            if (less) t = less;
        }
        us2 = clock_us();
    }
    if (gone && gone(gone_arg)) { free(t); return 0; }   /* (a worker's order no longer wanted) */

    shuf_opts_t o;
    shuf_default_opts(&o, now_s());
    o.first = first;
    o.mode = h->ctx_albums ? SHUF_MODE_ALBUMS : SHUF_MODE_SONGS;
    o.freshness = h->sp.freshness;
    o.skip_interludes = h->sp.skip_interludes && !h->ctx_all;
    o.exclude_spoken = h->sp.exclude_spoken && !h->ctx_chosen;
    o.keep_units = h->sp.keep_works;
    long c = shuf_build(t, (size_t)n, &o, rng_os_seed(), tail, tail_n, out);
    int64_t us3 = clock_us();
    if (us3 - us0 >= 200000)                         /* (a big library: where a slow shuffle's time goes) */
        fprintf(stderr, "player: shuffle of %d: %ld ms (songs read %ld, matched %ld, ordered %ld)\n", n,
                (long)((us3 - us0) / 1000), (long)((us1 - us0) / 1000), (long)((us2 - us1) / 1000), (long)((us3 - us2) / 1000));
    free(t);
    return c > 0 ? c : 0;
}

/* The context made whole again before an order is built over it: songs
 * taken out of Up next (0) go, and a song queued by hand that the context
 * has already (Play next on one of its own songs) is there once. Neither
 * came back, nor played twice in a row, at the next cycle or when Shuffle
 * was turned on or off. What was queued by hand is part of the context from
 * then on. Returns where ctx index `keep` is now (-1: none). */
static int ctx_compact(player_t *p, int keep)
{
    int any = p->n > p->n_base;
    for (int i = 0; i < p->n && !any; i++) any = p->ctx[i] <= 0;
    if (!any) return keep;
    unsigned char *drop = calloc((size_t)p->n, 1);
    if (!drop) return keep;                          /* (no memory: as it was) */
    for (int i = 0; i < p->n; i++) drop[i] = p->ctx[i] <= 0 && i != keep;
    /* (each song queued by hand against those before it: bounded, a few hundred queued in 50,000) */
    if ((int64_t)(p->n - p->n_base) * p->n <= 20000000)
        for (int i = p->n_base; i < p->n; i++) {
            if (drop[i]) continue;
            for (int j = 0; j < i; j++)
                if (!drop[j] && p->ctx[j] == p->ctx[i]) {
                    if (i == keep) drop[j] = 1;      /* (the one playing stays: the other goes) */
                    else drop[i] = 1;
                    break;
                }
        }
    int w = 0, kept = -1;
    for (int i = 0; i < p->n; i++) {
        if (drop[i]) continue;
        if (i == keep) kept = w;
        p->ctx[w++] = p->ctx[i];
    }
    free(drop);
    p->n = p->n_base = w;
    return kept;
}

/* Build the play order over the whole context (shuffled: see shuffle_order),
 * ctx index `first` first (or -1). Returns where that song is in ctx now
 * (ctx_compact). An order is never empty while the context isn't: a shuffle
 * that leaves out every song but the one asked for (all short, all spoken
 * word) takes them all, and one that can't be made (no memory) is the
 * context in order from `first`; unshuffled, the context in order. (Empty, Next said "End of queue" over the
 * song still playing, and Play next went past the order's end.) */
static int build_order(player_t *p, int first, const uint32_t *tail, size_t tail_n)
{
    QCHANGED(p);
    first = ctx_compact(p, first);
    p->n_order = 0;
    if (p->n == 0 || grow((void **)&p->order, &p->cap_order, p->n, sizeof *p->order)) return first;
    long c = 0;
    uint32_t *out = p->shuffle ? malloc((size_t)p->n * sizeof *out) : NULL;
    if (out) {
        order_how_t h = order_how(p);
        c = shuffle_order(p->lib, p->ctx, p->n, &h, first, tail, tail_n, out, NULL, NULL);
        if (c <= (first >= 0) && c < p->n && !(p->ctx_all && p->ctx_chosen)) {
            p->ctx_all = p->ctx_chosen = 1;          /* (kept: the next cycle takes them all too) */
            h = order_how(p);
            c = shuffle_order(p->lib, p->ctx, p->n, &h, first, tail, tail_n, out, NULL, NULL);
        }
        for (long i = 0; i < c; i++) p->order[p->n_order++] = (int)out[i];
        free(out);
    }
    if (p->n_order == 0) {
        int from = p->shuffle && first >= 0 ? first : 0;   /* (unshuffled: the context as it is) */
        for (int i = 0; i < p->n; i++) p->order[p->n_order++] = (from + i) % p->n;
    }
    return first;
}

/* A new queue: these songs, in order (shuffled: ctx index `first` first, or
 * -1), with nothing queued by hand. */
static void new_queue(player_t *p, const int64_t *ids, int n, int first)
{
    set_ctx(p, ids, n);
    build_order(p, first, NULL, 0);
    p->user_start = p->user_end = 0;
}

static int64_t id_at(const player_t *p, int order_pos)
{
    return (order_pos >= 0 && order_pos < p->n_order) ? p->ctx[p->order[order_pos]] : -1;
}

/* Volume levelling (ReplayGain): the factor to play a track at. */
static float track_gain(player_t *p, int64_t id)
{
    return p->levelling == LEVEL_OFF ? 1.0f : library_rg_gain(p->lib, id, p->levelling == LEVEL_ALBUM);
}

/* The order position that plays after `pos` by itself, or -1. */
static int after(const player_t *p, int pos)
{
    if (p->stop_after) return -1;
    if (p->repeat == REPEAT_ONE) return pos;
    if (pos + 1 < p->n_order) return pos + 1;
    if (p->repeat == REPEAT_ALL && !p->shuffle && p->n_order > 0) return 0;   /* wrap */
    return -1;
}

/* Line up what plays after the current track, for gapless playback: the next
 * one, and more after it while they add up to less than AHEAD_MS. The engine
 * goes on through them by itself, so a run of very short tracks stays gapless
 * however late the UI's tick comes to line up more (a busy H2: a scan). */
#define AHEAD_MS 30000
static void catch_up(player_t *p);
static void shuffle_all_rest(player_t *p);
static void queue_next(player_t *p)
{
    if (p->radio || p->pod) return;    /* the queue waits for the radio (or an episode) to be left */
    engine_track_t q[ENGINE_AHEAD];
    char path[ENGINE_AHEAD][sizeof ((lib_track_t *)0)->path];
    int n = 0;
    uint32_t ms = 0;
    int looked = 0;
    for (int was = p->pos, np = after(p, p->pos);
         np >= 0 && n < ENGINE_AHEAD && ms < AHEAD_MS && looked++ < p->n_order + ENGINE_AHEAD;
         was = np, np = after(p, np)) {
        lib_track_t t;
        /* one a scan has removed since the queue was made: passed over (it
         * stopped the lining up there, and playback with it) */
        if (library_track(p->lib, id_at(p, np), &t) != 0) continue;
        /* sleep timer, end of album: the next is another album, or the same
         * one again (repeat one, or all on one album: it would never end) */
        if (p->sleep_album && (t.album_id != p->sleep_album || np <= was)) break;
        if (!++p->last_tag) p->last_tag = 1;   /* (0 is engine_play's) */
        snprintf(path[n], sizeof path[n], "%s", t.path);
        q[n] = (engine_track_t){path[n], t.id, track_gain(p, t.id), p->last_tag};
        p->ahead[n].pos = np;
        p->ahead[n].tag = p->last_tag;
        ms += t.duration_ms;
        n++;
    }
    p->n_ahead = n;
    p->next_id = n ? q[0].id : -1;
    snprintf(p->next_path, sizeof p->next_path, "%s", n ? path[0] : "");
    engine_queue_ahead(p->eng, q, n);
}

/* ---------- the next track's file, read ahead ----------
 * The engine first touches the next track's file when the current one ends,
 * with about 200 ms of audio queued: on a card that has to be read for it (the
 * folder, the FAT, the file's first blocks) that is most of the margin of a
 * gapless join. So the kernel is asked for the file's start beforehand: 512 KB
 * once the current track has under 10 s left, and 128 KB as each track starts,
 * so that Next starts from memory too. Only asked (an open and an advisory
 * call: the kernel reads in its own time, this thread reads nothing), once
 * for each track and successor; files on the card only, never a stream. */
#define WARM_END_MS 10000
#define WARM_END_BYTES (512 * 1024)
#define WARM_START_BYTES (128 * 1024)

static void (*warm_hook)(const char *file, long bytes);

void player_set_warm_hook(void (*hook)(const char *file, long bytes)) { warm_hook = hook; }

/* A track's file: a CUE track's is the file it's a part of. */
static const char *track_file(const char *path, char *buf, size_t cap)
{
    const char *file = cue_part_file(path, buf, cap);
    return file ? file : path;
}

#ifdef POSIX_FADV_WILLNEED
typedef struct { char file[sizeof ((lib_track_t *)0)->path]; long bytes; } warm_t;

static void *warm_thread(void *arg)
{
    warm_t *w = arg;
    uint32_t t0 = clock_ms32();
    int fd = open(w->file, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        /* (in pieces: the kernel reads at most max(read-ahead, the card's largest
         * request) for one WILLNEED -- 256 KB since S02sysctl set max_sectors_kb,
         * so one call for 512 KB brought in half) */
        for (off_t at = 0; at < (off_t)w->bytes; at += 128 * 1024)
            posix_fadvise(fd, at, 128 * 1024, POSIX_FADV_WILLNEED);
        close(fd);
    }
    LAT("player: next file asked for ahead, %ld KB in %u ms: %s", w->bytes / 1024, clock_ms32() - t0, w->file);
    free(w);
    return NULL;
}
#endif

static void warm_file(const char *file, long bytes)
{
    if (file[0] != '/' || strstr(file, "://")) return;   /* (a file on the card: nothing is fetched for this) */
    if (warm_hook) warm_hook(file, bytes);
#ifdef POSIX_FADV_WILLNEED
    /* On a thread of its own: finding the file in its folder and asking for
     * it took 5 to 125 ms on the H2, on the UI's thread, at a song's start
     * and again near its end (2026-11-25). Nothing waits for it. */
    warm_t *w = malloc(sizeof *w);
    if (!w) return;
    snprintf(w->file, sizeof w->file, "%s", file);
    w->bytes = bytes;
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, warm_thread, w)) free(w);
    pthread_attr_destroy(&at);
#endif
}

/* From the tick, the engine playing the current track: the successor's file
 * asked for, a little at the start and more near the end. */
static void warm_next(player_t *p, const eng_status_t *st)
{
    if (!p->n_ahead || !p->next_path[0] || !p->have_cur) return;
    if (st->state != ENG_PLAYING || st->starting || st->track_id != p->cur.id) return;
    int level = st->len_ms && st->pos_ms + WARM_END_MS >= st->len_ms ? 2 : 1;
    if (p->warm_seq == st->seq && p->warm_id == p->next_id && p->warm_level >= level) return;
    p->warm_seq = st->seq;
    p->warm_id = p->next_id;
    p->warm_level = level;
    char nf[sizeof p->next_path], cf[sizeof p->cur.path];
    const char *next = track_file(p->next_path, nf, sizeof nf), *cur = track_file(p->cur.path, cf, sizeof cf);
    if (!strcmp(next, cur)) return;     /* (the same file: repeat one, the next part of a CUE album) */
    warm_file(next, level == 2 ? WARM_END_BYTES : WARM_START_BYTES);
}

/* The songs queued by hand, after the place moved or the order changed: the
 * ones played aren't to come any more, and with none left "Add to queue" is
 * right after the current song again. (user_end was only ever raised: after
 * Previous, or repeat all starting the queue over, it stayed where the
 * player had been, and a song added to the queue went there, any number of
 * songs away.) */
static void user_norm(player_t *p)
{
    int next = p->pos + 1;
    if (p->user_start < next) p->user_start = next;
    if (p->user_end <= p->user_start) p->user_start = p->user_end = next;
}

static void set_pos(player_t *p, int order_pos)
{
    p->pos = order_pos;
    user_norm(p);
}

/* Leaving a long file: keep its position for next time (st: the engine's
 * status, if the caller has it: asked for here only for a long file). */
static void remember_position_st(player_t *p, const eng_status_t *st)
{
    if (!p->have_cur || p->cur.duration_ms < LONG_FILE_MS) return;
    eng_status_t mine;
    if (!st) {
        engine_status(p->eng, &mine);
        st = &mine;
    }
    uint32_t at;
    if (st->state != ENG_STOPPED && st->track_id == p->cur.id) at = st->pos_ms;
    /* cued, not started (a restored queue: switched off in an audiobook): its
     * place was only in resume_ms, lost when something else was played */
    else if (st->state == ENG_STOPPED && p->resume_ms && !p->radio && !p->pod) at = p->resume_ms;
    else return;
    if (at < LONG_FILE_EDGE_MS || at + LONG_FILE_EDGE_MS > p->cur.duration_ms) at = 0;
    library_set_resume(p->lib, p->cur.id, at);
}

static void remember_position(player_t *p) { remember_position_st(p, NULL); }

/* The radio or an episode takes over from the queue's track: the queue is
 * kept, cued where it was (saved queues too), and nothing of it stays lined
 * up in the engine. */
static void queue_park(player_t *p, int was_on)
{
    if (was_on) {
        eng_status_t es;
        engine_status(p->eng, &es);
        remember_position_st(p, &es);
        if (es.state != ENG_STOPPED && es.track_id == p->cur.id) p->resume_ms = es.pos_ms;
    }
    engine_queue_next(p->eng, NULL, -1);
    p->n_ahead = 0;
}

/* Start the track at order_pos; a long file resumes where it was left (if `resume`). */
static void radio_leave(player_t *p);
static void radio_asked(player_t *p, int afresh);
static void pod_leave(player_t *p);

/* The radio or an episode, if one is on, stopped and left (the queue is to be changed under it) */
static void stream_stop(player_t *p)
{
    if (p->radio) { engine_stop(p->eng); radio_leave(p); }
    if (p->pod) { engine_stop(p->eng); pod_leave(p); }
}

/* How a track is gone to: started, started paused, or only cued (the engine
 * left stopped, as after a restart: Play starts it). */
enum { GO_PLAY, GO_PAUSED, GO_CUE };

/* resume: a long file from where it was left (library_resume); at: from there (ms; 0 none).
 * Returns 1 when it went to a track, 0 when there was none to go to. */
static int go_to(player_t *p, int order_pos, int resume, uint32_t at, int how)
{
    if (order_pos < 0 || order_pos >= p->n_order) return 0;
    radio_leave(p);
    pod_leave(p);
    /* a track a scan has removed since: the next one still there (none:
     * left as it was, rather than an empty Now Playing that Play can't start) */
    lib_track_t t;
    while (order_pos < p->n_order && library_track(p->lib, id_at(p, order_pos), &t) != 0) order_pos++;
    if (order_pos >= p->n_order) return 0;
    remember_position(p);
    p->fails = 0;
    set_pos(p, order_pos);
    p->cur = t;
    p->have_cur = 1;
    p->resume_ms = 0;
    p->own_start = 1;
    /* end of album, set for one and another chosen: the end of this one (the
     * old one's id would stop it after its first track) */
    if (p->sleep_album && p->cur.album_id) p->sleep_album = p->cur.album_id;
    if (how == GO_CUE) {                /* (a long file's place: start_cued looks it up) */
        if (!resume && p->cur.duration_ms >= LONG_FILE_MS) library_set_resume(p->lib, p->cur.id, 0);
        p->own_start = 0;
        p->resume_ms = at;
        p->seq++;
        return 1;
    }
    if (!at && resume && p->cur.duration_ms >= LONG_FILE_MS) at = library_resume(p->lib, p->cur.id);
    /* from there: nothing before it heard; paused: nothing of it at all until
     * the resume (said with the play: a pause after it came too late) */
    engine_play_at(p->eng, p->cur.path, p->cur.id, track_gain(p, p->cur.id), at, how == GO_PAUSED);
    p->seq++;
    queue_next(p);
    return 1;
}

static void start_at_opt(player_t *p, int order_pos, int resume, uint32_t at)
{
    go_to(p, order_pos, resume, at, GO_PLAY);
}

static void start_at(player_t *p, int order_pos) { start_at_opt(p, order_pos, 1, 0); }

void player_play(player_t *p, const int64_t *ids, int n, int start)
{
    p->all_pending = 0;
    new_queue(p, ids, n, p->shuffle ? start : -1);
    start_at(p, p->shuffle ? 0 : start);   /* shuffled: the chosen track is first */
}

static void cue_queue(player_t *p, const int64_t *ids, int n, int start);

void player_cue(player_t *p, const int64_t *ids, int n, int start)
{
    stream_stop(p);
    cue_queue(p, ids, n, start);
}

/* A queue, cued (whatever streams, the radio or a podcast, plays on over it) */
static void cue_queue(player_t *p, const int64_t *ids, int n, int start)
{
    p->all_pending = 0;
    new_queue(p, ids, n, p->shuffle ? start : -1);
    set_pos(p, p->shuffle ? 0 : start);
    p->resume_ms = 0;                   /* (from its top: not where a track cued before it was) */
    if (library_track(p->lib, id_at(p, p->pos), &p->cur) == 0) {
        p->have_cur = 1;
        p->seq++;
    }
}

/* ---- Shuffle all on a big library: a song at once, the order after ----
 * Every song is listed, read and put in order before the first one could
 * start: 2.6 s on the H2 with 50,000 songs, in silence, on Home. Instead a
 * first song is picked from a dozen taken at random (one the order could
 * start with: not an interlude or spoken word where those are left out, the
 * longest unheard of them when freshness counts, its album's first track
 * when whole albums are shuffled) and started as a queue of one; the whole
 * order is built around it at the next tick (shuffle_all_rest), the way
 * turning shuffle on rebuilds around the playing track. Anything that looks
 * at the queue before then builds it first. */
#define SHUFFLE_SOON_MIN 5000   /* (songs: below, the whole build is a fraction of a second) */
static int64_t shuffle_soon_min = SHUFFLE_SOON_MIN;

void player_test_shuffle_soon(int min_songs) { shuffle_soon_min = min_songs > 0 ? min_songs : SHUFFLE_SOON_MIN; }

static int64_t shuffle_first(player_t *p, int albums)
{
    int64_t top = library_top_track(p->lib);
    if (top < shuffle_soon_min) return 0;
    enum { TRIES = 12 };
    int64_t ids[TRIES];
    shuf_track_t t[TRIES];
    int n = 0;
    uint64_t r = rng_os_seed() | 1;
    for (int i = 0; i < TRIES; i++) {
        /* An id drawn that is a song's: each song as likely. (The first song from
         * the id drawn on, taken at once, made a song after a gap of g deleted
         * ids g + 1 times as likely.) A few draws, then the next song as before. */
        int64_t id = 0;
        for (int d = 0; d < 8; d++) {
            r ^= r << 13; r ^= r >> 7; r ^= r << 17;  /* (xorshift: which dozen, nothing more) */
            int64_t want = 1 + (int64_t)(r % (uint64_t)top);
            id = library_track_from(p->lib, want);
            if (id == want) break;
        }
        if (id > 0) ids[n++] = id;
    }
    if (n == 0 || library_shuffle_tracks_for(p->lib, ids, n, t) != n) return 0;
    shuf_opts_t o;
    shuf_default_opts(&o, now_s());
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (!t[i].duration_ms) continue;                                        /* (gone, or nothing known of it) */
        if (p->sprefs.exclude_spoken && (t[i].flags & SHUF_F_SPOKEN)) continue;
        if (p->sprefs.skip_interludes && t[i].duration_ms < o.interlude_ms) continue;
        if (best < 0 || (p->sprefs.freshness && t[i].last_played < t[best].last_played)) best = i;
    }
    if (best < 0) return 0;
    int64_t id = ids[best];
    if (albums) {                                      /* whole albums: from its first track */
        lib_list_t al;
        if (library_list(p->lib, LIB_ALBUM_TRACKS, t[best].album, &al) > 0) id = al.ids[0];
        library_list_free(&al);
    }
    return id;
}

/* The rest of a Shuffle all that started on one song (all_pending), built
 * on a thread of its own with a connection of its own: on the UI's thread it
 * was 2.6 s with 50,000 songs on the H2, a frozen screen and keys unanswered
 * just after the slide to Now Playing. Below the UI's priority, so it takes
 * what the screen leaves. The tick takes the order when it's made
 * (shuffle_all_rest_soon); anything that needs the whole queue before then
 * waits for it (shuffle_all_rest). */
typedef struct shuf_job {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int done, abandoned;   /* (under mu) */
    library_t *lib;        /* the worker's reader */
    int64_t cur;           /* the song playing: first */
    order_how_t how;
    lib_list_t songs;      /* made: every song, */
    uint32_t *out;         /* ...their order (indexes in songs) */
    long c;
} shuf_job_t;

static void shuf_job_free(shuf_job_t *j)
{
    library_list_free(&j->songs);
    free(j->out);
    pthread_cond_destroy(&j->cv);
    pthread_mutex_destroy(&j->mu);
    free(j);
}

/* (a worker dropped: it stops at its next step) */
static int shuf_job_gone(void *arg)
{
    shuf_job_t *j = arg;
    pthread_mutex_lock(&j->mu);
    int gone = j->abandoned;
    pthread_mutex_unlock(&j->mu);
    return gone;
}

/* One worker at a time: with 50,000 songs one holds 7 to 8 MB at its peak,
 * and Shuffle all pressed again starts another (the first, dropped, stops
 * at its next step: this waits for it) */
static pthread_mutex_t g_shuf_one = PTHREAD_MUTEX_INITIALIZER;
static volatile int shuf_hold;   /* (tests: the worker waits before it starts, as a busy H2's does) */

void player_test_shuffle_hold(int on) { __atomic_store_n(&shuf_hold, on, __ATOMIC_SEQ_CST); }

static void *shuf_job_run(void *arg)
{
    shuf_job_t *j = arg;
#ifdef __linux__
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);   /* (this thread alone: below the UI's) */
#endif
    while (__atomic_load_n(&shuf_hold, __ATOMIC_SEQ_CST) && !shuf_job_gone(j)) usleep(5000);
    pthread_mutex_lock(&g_shuf_one);
    if (!shuf_job_gone(j) && library_list(j->lib, LIB_SONGS, 0, &j->songs) > 0 && !shuf_job_gone(j)) {
        int at = -1;
        for (int i = 0; i < j->songs.n; i++)
            if (j->songs.ids[i] == j->cur) { at = i; break; }
        if (at >= 0 && (j->out = malloc((size_t)j->songs.n * sizeof *j->out)))   /* (removed meanwhile: none) */
            j->c = shuffle_order(j->lib, j->songs.ids, j->songs.n, &j->how, at, NULL, 0, j->out, shuf_job_gone, j);
        if (j->c > 0 && j->out[0] != (uint32_t)at) j->c = 0;
    }
    if (shuf_job_gone(j)) {                            /* (what it made goes now, not when it's freed) */
        library_list_free(&j->songs);
        free(j->out);
        j->out = NULL;
        j->c = 0;
    }
    pthread_mutex_unlock(&g_shuf_one);
    library_close(j->lib);
    j->lib = NULL;
    pthread_mutex_lock(&j->mu);
    j->done = 1;
    int gone = j->abandoned;
    pthread_cond_broadcast(&j->cv);
    pthread_mutex_unlock(&j->mu);
    if (gone) shuf_job_free(j);
    return NULL;
}

/* The worker's order no longer wanted: it goes, now or when it's made */
static void shuf_job_drop(player_t *p)
{
    shuf_job_t *j = p->job;
    if (!j) return;
    p->job = NULL;
    pthread_mutex_lock(&j->mu);
    int done = j->done;
    j->abandoned = 1;
    pthread_mutex_unlock(&j->mu);
    if (done) shuf_job_free(j);
}

/* The rest built on the UI's thread, as before the worker (it couldn't
 * start); 0 if the queue of one stays */
static int shuffle_all_rest_here(player_t *p)
{
    int64_t cur = p->ctx[0];
    lib_list_t l;
    if (library_list(p->lib, LIB_SONGS, 0, &l) <= 0) return 0;
    int at = -1;
    for (int i = 0; i < l.n; i++)
        if (l.ids[i] == cur) { at = i; break; }
    if (at < 0) { library_list_free(&l); return 0; }  /* (removed meanwhile: the queue of one stays) */
    int albums = p->ctx_albums;                        /* (set_ctx forgets it: Shuffle all albums') */
    set_ctx(p, l.ids, l.n);
    p->ctx_albums = albums;
    library_list_free(&l);
    build_order(p, at, NULL, 0);
    if (p->n_order == 0 || p->order[0] != at) {        /* (no order made, no memory: the one song again) */
        set_ctx(p, &cur, 1);
        p->ctx_albums = albums;
        build_order(p, 0, NULL, 0);
    }
    return 1;
}

/* The queue's arrays, which only grow, back to a small size: a queue of one
 * after a big one (a restored 50,000: 0.6 MB, held while the worker makes
 * the order that replaces it) */
static void queue_shrink(player_t *p)
{
    enum { SMALL = 64 };
    if (p->n > SMALL || p->n_order > SMALL) return;
    if (p->cap_ctx > SMALL) {
        int64_t *c = realloc(p->ctx, SMALL * sizeof *c);
        if (c) { p->ctx = c; p->cap_ctx = SMALL; }
    }
    if (p->cap_order > SMALL) {
        int *o = realloc(p->order, SMALL * sizeof *o);
        if (o) { p->order = o; p->cap_order = SMALL; }
    }
}

/* Started with the one song (player_shuffle_all) */
static void shuffle_all_begin(player_t *p)
{
    shuf_job_drop(p);
    p->all_pending = 1;
    queue_shrink(p);
    shuf_job_t *j = calloc(1, sizeof *j);
    if (!j) return;                                    /* (no worker: built at the next tick, here) */
    j->cur = p->ctx[0];
    j->how = order_how(p);
    library_release_memory(p->lib);                    /* (the main connection's cache back: the worker's comes on top) */
    j->lib = library_open_reader(p->lib);
    pthread_mutex_init(&j->mu, NULL);
    pthread_cond_init(&j->cv, NULL);
    pthread_t th;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (!j->lib || pthread_create(&th, &at, shuf_job_run, j)) {
        library_close(j->lib);
        j->lib = NULL;
        shuf_job_free(j);
    } else p->job = j;
    pthread_attr_destroy(&at);
}

/* The whole order in place of the queue of one: wait for the worker's (or,
 * with none, build it here); with !wait, only if it's made */
static void shuffle_all_take(player_t *p, int wait)
{
    if (!p->all_pending) { shuf_job_drop(p); return; }   /* (something else was started since) */
    shuf_job_t *j = p->job;
    if (j) {
        pthread_mutex_lock(&j->mu);
        if (!j->done && !wait) { pthread_mutex_unlock(&j->mu); return; }
        while (!j->done) pthread_cond_wait(&j->cv, &j->mu);
        pthread_mutex_unlock(&j->mu);
        p->job = NULL;
    }
    p->all_pending = 0;
    int still = !p->radio && !p->pod && p->shuffle && p->n == 1 && p->n_order == 1;
    if (still && j && j->c > 0 && j->songs.ids[j->out[0]] == p->ctx[0] &&
        !grow((void **)&p->order, &p->cap_order, j->songs.n, sizeof *p->order)) {
        p->n_ahead = 0;                                /* (as set_ctx, but the worker's list of songs is taken, not copied) */
        QCHANGED(p);
        p->ctx_chosen = p->ctx_all = 0;
        p->ctx_albums = j->how.ctx_albums;             /* (Shuffle all albums: still whole albums at the next cycle) */
        free(p->ctx);
        p->ctx = j->songs.ids;
        p->n = p->n_base = p->cap_ctx = j->songs.n;
        j->songs.ids = NULL;
        j->songs.n = 0;
        for (long i = 0; i < j->c; i++) p->order[i] = (int)j->out[i];
        p->n_order = (int)j->c;
    } else if (still) {
        /* no worker, or it made nothing (no memory then, perhaps not now: what
         * it held is given back first): here. Removed meanwhile: the queue of
         * one stays. (It stopped after its one song, without a word.) */
        if (j) { shuf_job_free(j); j = NULL; }
        still = shuffle_all_rest_here(p);
    }
    if (j) shuf_job_free(j);
    if (!still) return;
    p->pos = 0;
    p->user_start = p->user_end = 0;
    p->seq++;
    queue_next(p);
}

static void shuffle_all_rest(player_t *p) { if (p->all_pending || p->job) shuffle_all_take(p, 1); }
static void shuffle_all_rest_soon(player_t *p) { if (p->all_pending || p->job) shuffle_all_take(p, 0); }

void player_shuffle_all(player_t *p, int albums)
{
    p->all_pending = 0;
    int64_t first = shuffle_first(p, albums);
    if (first > 0) {
        p->shuffle = 1;
        set_ctx(p, &first, 1);
        p->ctx_albums = albums;
        build_order(p, 0, NULL, 0);
        if (p->n_order == 1) {
            p->user_start = p->user_end = 0;
            start_at(p, 0);
            shuffle_all_begin(p);
            return;
        }
    }
    lib_list_t l;
    if (library_list(p->lib, LIB_SONGS, 0, &l) <= 0) return;
    p->shuffle = 1;
    set_ctx(p, l.ids, l.n);
    p->ctx_albums = albums;
    library_list_free(&l);
    build_order(p, -1, NULL, 0);
    p->user_start = p->user_end = 0;
    start_at(p, 0);
}

int player_shuffle_these(player_t *p, const int64_t *ids, int n, int albums)
{
    p->all_pending = 0;
    if (n <= 0) return 0;
    /* these alone are shuffled: the Shuffle setting stays as it was (it was
     * turned on, and every album after played shuffled) */
    int was = p->shuffle;
    p->shuffle = 1;
    set_ctx(p, ids, n);
    p->ctx_chosen = 1;
    p->ctx_albums = albums;
    build_order(p, -1, NULL, 0);                /* (only interludes: those, then) */
    p->shuffle = was;
    if (p->n_order == 0) return 0;
    p->user_start = p->user_end = 0;
    start_at(p, 0);
    return p->n_order;
}

/* Start the cued track (from where a restored queue left off). */
static void start_cued(player_t *p)
{
    start_at_opt(p, p->pos, 1, p->resume_ms);
}

static void radio_connect(player_t *p);
static void pod_start(player_t *p);

/* A track or an episode (not the radio) paused or played on as asked, the
 * engine's status in hand: about to start, it starts paused or not; stopped
 * and asked to play, what is cued starts (an episode from where it was left,
 * or its start). */
static void pause_as(player_t *p, const eng_status_t *st, int on)
{
    if (st->starting) engine_pause(p->eng, on);
    else if (on && st->state == ENG_PLAYING) engine_pause(p->eng, 1);
    else if (!on && st->state == ENG_PAUSED) engine_pause(p->eng, 0);
    else if (!on && st->state == ENG_STOPPED) {
        if (p->pod) pod_start(p);
        else if (p->have_cur) start_cued(p);
    }
}

void player_toggle_pause(player_t *p)
{
    if (p->radio) { player_pause(p, p->r_want); return; }
    eng_status_t st;
    engine_status(p->eng, &st);
    pause_as(p, &st, st.starting ? !st.start_paused : st.state == ENG_PLAYING);   /* (about to start: flip how) */
}

void player_pause(player_t *p, int on)
{
    if (p->radio) {                     /* live: stop, and connect again to go on */
        if (on && p->r_want) {
            p->r_want = 0;
            p->r_retry_at = 0;
            engine_stop(p->eng);
        } else if (!on && !p->r_want) {
            p->r_tries = 0;
            radio_asked(p, 1);
            radio_connect(p);
        }
        return;
    }
    eng_status_t st;
    engine_status(p->eng, &st);
    pause_as(p, &st, on);
}

/* The current track is being left: record it as played or as an early skip.
 * In two halves for a skip: what it was taken before the next track starts,
 * and written (the database, on the card) once the engine has it, so the
 * next track doesn't wait for the write.
 * A skip counts only for a track the engine is on: one that is only cued
 * (after "stop after this track" or a sleep timer's end, after a restart),
 * one still starting, or the last of the queue after it ended (its play is
 * counted already) was never heard, and the engine's position is the track
 * before's: it made a play, or an early skip, of a song nobody listened to. */
typedef struct { int64_t id; int early, valid; } played_t;

static played_t record_take(player_t *p, int skipped_by_user)
{
    played_t r = {0};
    if (!p->have_cur || p->radio || p->pod) return r;
    if (skipped_by_user) {              /* (only then is the engine asked: a track that ended needs nothing of it) */
        eng_status_t st;
        engine_status(p->eng, &st);
        if (st.state == ENG_STOPPED || st.starting || st.track_id != p->cur.id) return r;
        r.early = st.pos_ms < EARLY_SKIP_MS;
    }
    r.id = p->cur.id;
    r.valid = 1;
    return r;
}

static void record_put(player_t *p, const played_t *r)
{
    /* (written by the library's own thread: on this one, the UI's, it held the screen at every song's end) */
    if (r->valid) library_played_later(p->lib, r->id, r->early, now_s());
}

static void record(player_t *p, int skipped_by_user)
{
    played_t r = record_take(p, skipped_by_user);
    record_put(p, &r);
}

/* Start a new shuffle cycle after the last one ran out (repeat all). */
static int new_cycle(player_t *p)
{
    if (!p->shuffle || p->n_order == 0) return -1;
    uint32_t tail[SEAM];
    size_t tn = 0;
    for (int i = p->n_order - SEAM < 0 ? 0 : p->n_order - SEAM; i < p->n_order; i++)
        tail[tn++] = (uint32_t)id_at(p, i);
    build_order(p, -1, tail, tn);
    p->user_start = p->user_end = 0;
    return 0;
}

static void radio_station(player_t *p, int i);

/* How Next and Prev go to a track: playing on if it was playing, and paused
 * if it was paused (a press in a pocket starts nothing), or only cued if
 * nothing was started (as after a restart, or the queue at its end). */
static int skip_how(player_t *p)
{
    eng_status_t st;
    engine_status(p->eng, &st);
    if (st.starting) return st.start_paused ? GO_PAUSED : GO_PLAY;
    if (st.state == ENG_PAUSED) return GO_PAUSED;
    if (st.state == ENG_STOPPED) return GO_CUE;
    return GO_PLAY;
}

/* What was known of the station's song goes with the station */
static void radio_forget_song(player_t *p)
{
    p->r_meta[0] = p->r_meta_url[0] = p->r_artist[0] = p->r_title[0] = p->r_art[0] = '\0';
}

/* Radio: the station before or after; stopped by hand (not connected), only
 * chosen. One that was given up ("Can't reach the station") was wanted: the
 * next is played, as it would have been a moment before (it was only chosen,
 * "Stopped", and Play had to follow: seen on the H2, 2026-11-24). */
static void radio_skip(player_t *p, int by)
{
    /* The only one (a station from a search that has been left, a list of
     * one): nothing to go to. It was connected again, a break in the sound
     * for nothing. One that was given up is still tried again. */
    if (p->rn == 1 && !p->r_failed) return;
    int i = (p->ri + p->rn + by) % p->rn;
    if (p->r_want || p->r_failed) { radio_station(p, i); return; }
    p->ri = i;
    p->r_tries = 0;
    p->r_failed = 0;
    p->r_lost = 0;
    radio_forget_song(p);
    p->seq++;
}

int player_next(player_t *p)
{
    shuffle_all_rest(p);
    if (p->radio) { radio_skip(p, 1); return 1; }
    if (p->pod) { player_seek_by(p, PLAYER_SKIP_FWD_MS); return 1; }
    if (!p->have_cur) return 1;
    catch_up(p);
    int how = skip_how(p);
    played_t was = record_take(p, 1);
    int went = 0, more = p->pos + 1 < p->n_order || p->repeat == REPEAT_ALL;
    if (p->pos + 1 < p->n_order) went = go_to(p, p->pos + 1, 1, 0, how);
    else if (p->repeat == REPEAT_ALL) {
        new_cycle(p);                   /* (shuffled: a fresh order; not: the same again) */
        went = go_to(p, 0, 1, 0, how);
    }
    if (went) record_put(p, &was);      /* (the end of the queue, repeat off: nothing was left) */
    return more;
}

void player_prev(player_t *p)
{
    shuffle_all_rest(p);
    if (p->radio) { radio_skip(p, -1); return; }
    if (p->pod) { player_seek_by(p, -PLAYER_SKIP_BACK_MS); return; }
    if (!p->have_cur) return;
    catch_up(p);
    int how = skip_how(p);
    eng_status_t st;
    engine_status(p->eng, &st);
    /* (a track still being opened, just after Next: where it will start, not
     * where the one before it had got to, which read as "well into this one:
     * back to its top") */
    uint32_t in = how == GO_CUE ? p->resume_ms : st.starting ? st.start_ms : st.pos_ms;
    if (in <= RESTART_MS && p->pos > 0) { go_to(p, p->pos - 1, 1, 0, how); return; }
    /* the first song with Repeat all: round to the last one (of the play
     * order: shuffled, this cycle's last), as Next goes round from the last
     * to the first; one a scan has removed since: this one restarted */
    if (in <= RESTART_MS && p->repeat == REPEAT_ALL && p->n_order > 1 && go_to(p, p->n_order - 1, 1, 0, how)) return;
    go_to(p, p->pos, 0, 0, how);        /* restart: from the top */
}

/* Where a jump of delta_ms from `from` lands in something len_ms long: not
 * before its start, nor in its last half second */
static uint32_t seek_target(uint32_t from, int delta_ms, uint32_t len_ms)
{
    int64_t to = (int64_t)from + delta_ms;
    if (to > (int64_t)len_ms - 500) to = (int64_t)len_ms - 500;
    return to < 0 ? 0 : (uint32_t)to;
}

/* A seek on what is only cued (the engine stopped: after a restart, after
 * "stop after this track"): there is no sound to move, so the place Play will
 * start it from moves, and it stays cued. (Now Playing shows it as paused, the
 * marker moved with the wheel, and Play did nothing.) */
static void seek_cued(player_t *p, int delta_ms)
{
    uint32_t *at, len;
    if (p->pod) {
        at = &p->ep_pos;
        len = p->ep.len_ms;
    } else {
        if (!p->have_cur) return;
        at = &p->resume_ms;
        len = p->cur.duration_ms;
    }
    if (!len) return;
    uint32_t to = seek_target(*at, delta_ms, len);
    *at = to;
    /* a long file taken back to its start: its remembered place goes too
     * (start_cued looks that up when it is given no place) */
    if (!p->pod && !to && p->cur.duration_ms >= LONG_FILE_MS) library_set_resume(p->lib, p->cur.id, 0);
}

void player_seek_by(player_t *p, int delta_ms)
{
    if (p->radio) return;
    eng_status_t st;
    engine_status(p->eng, &st);
    if (st.starting) return;            /* (the position and length are still the last track's: no jump worked out from those) */
    if (st.state == ENG_STOPPED) { seek_cued(p, delta_ms); return; }
    /* (a streamed episode too, its server asked for the file from there: its
     * length is the feed's, the stream says none) */
    uint32_t len = st.len_ms ? st.len_ms : p->pod ? p->ep.len_ms : 0;
    if (!len) return;
    engine_seek_ms(p->eng, seek_target(st.pos_ms, delta_ms, len));
}

void player_set_shuffle_prefs(player_t *p, const player_shuffle_prefs_t *prefs)
{
    if (p && prefs) p->sprefs = *prefs;
}

void player_set_shuffle(player_t *p, int on)
{
    shuffle_all_rest(p);
    if (p->shuffle == on) return;
    catch_up(p);
    p->shuffle = on;
    QCHANGED(p);
    if (!p->have_cur || p->n == 0 || p->pos >= p->n_order) return;
    /* keep the current track playing; rebuild the order around it */
    int cur_ctx = build_order(p, p->order[p->pos], NULL, 0);   /* (off: `first` is only kept track of) */
    p->pos = 0;
    if (!on)
        for (int i = 0; i < p->n_order; i++)
            if (p->order[i] == cur_ctx) { p->pos = i; break; }
    p->user_start = p->user_end = p->pos + 1;   /* what was queued by hand is now part of the order */
    queue_next(p);
}

int player_shuffle(const player_t *p) { return p->shuffle; }

void player_set_repeat(player_t *p, repeat_t r)
{
    shuffle_all_rest(p);
    catch_up(p);
    p->repeat = r;
    QCHANGED(p);
    if (p->have_cur) queue_next(p);
}

repeat_t player_repeat(const player_t *p) { return p->repeat; }

void player_set_stop_after(player_t *p, int on)
{
    catch_up(p);                        /* ("this track" is the one playing) */
    p->stop_after = !!on;
    if (p->have_cur) queue_next(p);
}

int player_stop_after(const player_t *p) { return p->stop_after; }

void player_set_sleep(player_t *p, int minutes)
{
    catch_up(p);
    int was_album = p->sleep_album != 0;
    p->sleep_album = 0;
    if (minutes == PLAYER_SLEEP_END_ALBUM && p->have_cur && p->cur.album_id) {
        p->sleep_min = PLAYER_SLEEP_END_ALBUM;     /* stops when the next track is from another album */
        p->sleep_at = 0;
        p->sleep_album = p->cur.album_id;
    } else {
        p->sleep_min = minutes > 0 ? minutes : 0;
        p->sleep_at = minutes > 0 ? (uint64_t)clock_ms() + (uint64_t)minutes * 60000 : 0;
    }
    engine_set_fade(p->eng, 1.0f);
    if ((was_album || p->sleep_album) && p->have_cur) queue_next(p);   /* line up (or not) the next track */
}

int player_sleep_minutes(const player_t *p) { return p->sleep_min; }

uint32_t player_sleep_left_ms(const player_t *p)
{
    if (!p->sleep_at) return 0;
    uint64_t now = (uint64_t)clock_ms();
    return p->sleep_at > now ? (uint32_t)(p->sleep_at - now) : 0;
}

/* ---------- the queue ---------- */

static int insert_at(player_t *p, int at, const int64_t *ids, int n)
{
    if (n <= 0) return 0;
    if (grow((void **)&p->ctx, &p->cap_ctx, p->n + n, sizeof *p->ctx) ||
        grow((void **)&p->order, &p->cap_order, p->n_order + n, sizeof *p->order))
        return -1;
    QCHANGED(p);
    memmove(&p->order[at + n], &p->order[at], (size_t)(p->n_order - at) * sizeof *p->order);
    for (int i = 0; i < n; i++) {
        p->ctx[p->n] = ids[i];
        p->order[at + i] = p->n++;
    }
    p->n_order += n;
    return 0;
}

/* Nothing loaded yet: the added tracks become the queue, cued. The radio or a
 * podcast playing plays on: the queue waits under it, as one made before it did
 * (they stopped it, and "Added to queue" was said over the silence). */
static int start_queue_if_empty(player_t *p, const int64_t *ids, int n)
{
    if (p->have_cur) return 0;
    cue_queue(p, ids, n, 0);
    return 1;
}

void player_play_next(player_t *p, const int64_t *ids, int n)
{
    shuffle_all_rest(p);
    if (start_queue_if_empty(p, ids, n)) return;
    catch_up(p);                        /* (after what plays now) */
    user_norm(p);
    int at = p->pos + 1 < p->n_order ? p->pos + 1 : p->n_order;   /* (an order a cycle left empty: its end) */
    if (insert_at(p, at, ids, n)) return;
    p->user_start = at;         /* (with the ones queued before, wherever they are) */
    p->user_end += n;
    queue_next(p);
}

void player_add_to_queue(player_t *p, const int64_t *ids, int n)
{
    shuffle_all_rest(p);
    if (start_queue_if_empty(p, ids, n)) return;
    catch_up(p);
    user_norm(p);
    int at = p->user_end > p->pos + 1 ? p->user_end : p->pos + 1;
    if (at > p->n_order) at = p->n_order;
    if (insert_at(p, at, ids, n)) return;
    p->user_end = at + n;
    queue_next(p);
}

int player_queue_pending(const player_t *p) { return p->all_pending || p->job; }

int player_queue_len(const player_t *p)
{
    return p->have_cur && p->n_order > p->pos + 1 ? p->n_order - p->pos - 1 : 0;
}

int64_t player_queue_at(const player_t *p, int i)
{
    return id_at(p, p->pos + 1 + i);
}

void player_queue_move(player_t *p, int i, int dir)
{
    shuffle_all_rest(p);
    /* i counts from the song playing as the list showed it: where that is in
     * the order is taken before catching up with the engine, which may be on
     * the next song already (gapless, the tick not there yet). That song,
     * playing now, isn't moved, nor one past it. (Without catching up it
     * jumped over the song moved after it, and that one never played.) */
    int a = p->pos + 1 + i, b = a + dir;
    catch_up(p);
    if (a <= p->pos || b <= p->pos || a >= p->n_order || b >= p->n_order) return;
    QCHANGED(p);
    int t = p->order[a];
    p->order[a] = p->order[b];
    p->order[b] = t;
    queue_next(p);
}

void player_queue_remove(player_t *p, int i)
{
    shuffle_all_rest(p);
    int a = p->pos + 1 + i;             /* (as player_queue_move) */
    catch_up(p);
    if (a <= p->pos || a >= p->n_order) return;
    QCHANGED(p);
    p->ctx[p->order[a]] = 0;            /* (out of the context too: not back at the next cycle, or with Shuffle turned on or off) */
    memmove(&p->order[a], &p->order[a + 1], (size_t)(p->n_order - a - 1) * sizeof *p->order);
    p->n_order--;
    if (p->user_end > a) p->user_end--;
    if (p->user_start > a) p->user_start--;
    user_norm(p);
    queue_next(p);
}

void player_queue_clear(player_t *p)
{
    shuffle_all_rest(p);
    if (!p->have_cur) return;
    catch_up(p);
    if (p->pos >= p->n_order) return;   /* (a shuffle that left every song out: no order to keep the playing one from) */
    /* everything but the song playing, those already played too (they stayed
     * in the order: Repeat all brought them back, and a shuffle's new round
     * all the context) */
    QCHANGED(p);
    p->ctx[0] = p->ctx[p->order[p->pos]];
    p->n = p->n_base = 1;
    p->order[0] = 0;
    p->n_order = 1;
    p->pos = 0;
    p->user_start = p->user_end = 1;
    queue_next(p);
}

void player_queue_jump(player_t *p, int i)
{
    shuffle_all_rest(p);
    int a = p->pos + 1 + i;
    if (a <= p->pos || a >= p->n_order) return;
    played_t was = record_take(p, 1);
    if (go_to(p, a, 1, 0, GO_PLAY)) record_put(p, &was);
}

/* ---------- saved queue ----------
 * queue.txt: the queue (shuffle, repeat, the context and the play order). It's
 * written again only when one of those changed (a new file renamed over the
 * old: core/fsafe.h): not at every track change, which for a shuffle of
 * 50,000 songs was 600 KB printed and synced on the UI thread each time.
 * Where playback is in it goes to PATH.pos, a small record written over
 * itself in place (at every track change, and every 10 s while playing: no
 * file replaced, nothing for a power cut to leave half done):
 *   fathom-pos ID MS POS USER_END
 * the track, the position in it, its place in the order, and where what was
 * queued by hand ends. Restoring takes the place from the record when the
 * track at POS in the restored order is ID; otherwise (no record, one from
 * another queue, a cut between the two writes) from queue.txt, which has the
 * place as it was when the queue was last written. A record from before
 * (fathom-pos ID MS) gives the position when ID is the track at queue.txt's
 * place. An order that is just the context, first to last (shuffle off,
 * nothing queued by hand), is written as "order identity". */

/* The order is the context itself, each track once and in its own order. */
static int order_is_identity(const player_t *p)
{
    if (p->n_order != p->n) return 0;
    for (int i = 0; i < p->n_order; i++)
        if (p->order[i] != i) return 0;
    return 1;
}

static uint64_t queue_hash(const player_t *p)
{
    const int head[8] = {p->shuffle, (int)p->repeat, p->n, p->n_order, p->ctx_albums, p->ctx_chosen, p->ctx_all, p->n_base};   /* (not the place: that's PATH.pos's) */
    uint64_t h = fnv64(FNV64_START, head, sizeof head);
    h = fnv64(h, p->ctx, (size_t)p->n * sizeof *p->ctx);
    h = fnv64(h, p->order, (size_t)p->n_order * sizeof *p->order);
    return h | 1;
}

/* ---------- the queue's file and its place, on the card ----------
 * PATH (the queue, whole) and PATH.pos (where in it: 64 bytes written in place). Every
 * 10 s while playing the place is saved, and a new queue (an album played, a Shuffle
 * all) whole: both by one writer on a thread of its own, the card's write and sync off
 * the UI's thread (the place's sync 2-11 ms and over 200 ms with the card busy; a queue
 * of 50,000 songs 53-88 ms and as much again formatting it). The writer always writes a
 * queue before its place (a cut between them leaves the old queue and its own place,
 * player_restore's rule), and doesn't write the place of a queue it couldn't write. A
 * queue goes to it as a copy (12 bytes a song) up to QW_MAX songs; bigger ones are
 * written here, as before (the copy at the moment memory is lowest). A save here (as
 * when stopping: player_save) waits for the writer first (player_save_flush). */
#define QW_MAX 20000
/* A few of the queue's songs and their paths (a hash of each), written with
 * it: the ids are the library's row numbers, and a library made again (one
 * set aside as damaged, library.db deleted or swapped on a computer) numbers
 * its songs from 1 again, so a saved queue named other songs there, and their
 * plays and skips were counted on them. A restore refuses a queue whose
 * songs, where this library has them, are other files. The first, the middle
 * and the last of the queue: three lookups when a whole queue is written. (A
 * queue file without the line, from before, is restored as it was.) */
#define QCHECK 3
typedef struct { int n; int64_t id[QCHECK]; uint32_t hash[QCHECK]; int64_t lib; } qcheck_t;   /* (lib: library_identity, 0 = none) */
typedef struct { int shuffle, repeat, pos, user_end, n, n_order, identity; uint32_t at; qcheck_t chk; int albums, chosen, every, base; } qhead_t;
typedef struct qjob {
    char path[600];
    int has_queue;                 /* a queue to write (h, ctx, order), then the place */
    qhead_t h;
    int64_t *ctx;
    int *order;
    int has_pos;
    char rec[64];                  /* the place's record */
} qjob_t;
static struct {
    pthread_mutex_t m;
    pthread_cond_t c;
    int on, busy, failed, hold;    /* (hold: tests, the writer waits before writing) */
    int pos_failed;                /* a place's record it couldn't write (the next save writes it again) */
    qjob_t *job;                   /* waiting: a newer place replaces its place, a newer queue its queue */
} g_qw = {.m = PTHREAD_MUTEX_INITIALIZER, .c = PTHREAD_COND_INITIALIZER};

static void pos_path(const char *path, char *out, size_t cap) { snprintf(out, cap, "%s.pos", path); }

static uint32_t path_hash(const char *path) { return fnv32(FNV32_START, path, strlen(path)); }

static void queue_check(const player_t *p, qcheck_t *c)
{
    const int at[QCHECK] = {0, p->n / 2, p->n - 1};
    c->n = 0;
    c->lib = library_identity(p->lib);
    for (int i = 0; i < QCHECK && p->n > 0; i++) {
        lib_track_t t;
        if ((i && at[i] == at[i - 1]) || library_track(p->lib, p->ctx[at[i]], &t) != 0) continue;
        c->id[c->n] = p->ctx[at[i]];
        c->hash[c->n++] = path_hash(t.path);
    }
}

/* Track id was at the path whose hash is `hash` before a scan found it moved
 * or renamed (it kept its id): 1 */
static int was_at(library_t *lib, int64_t id, uint32_t hash)
{
    char old[sizeof ((lib_track_t *)0)->path];
    for (int k = 0; library_track_old_path(lib, id, k, old, sizeof old) == 0; k++)
        if (path_hash(old) == hash) return 1;
    return 0;
}

/* 1: the queue was saved with another library (one made again: its ids
 * start over), or a song the check names is another file in this library
 * (a song moved or renamed since is the same one) */
static int queue_check_differs(library_t *lib, const qcheck_t *c)
{
    int64_t now = c->lib ? library_identity(lib) : 0;
    if (now && now != c->lib) return 1;
    for (int i = 0; i < c->n; i++) {
        lib_track_t t;
        if (library_track(lib, c->id[i], &t) == 0 && path_hash(t.path) != c->hash[i] && !was_at(lib, c->id[i], c->hash[i]))
            return 1;
    }
    return 0;
}

static int queue_write(const char *path, const qhead_t *h, const int64_t *ctx, const int *order)
{
    char tmp[620];
    if (file_tmp_name(tmp, sizeof tmp, path)) return -1;
    FILE *f = fopen(tmp, "we");
    if (!f) return -1;
    fprintf(f, "fathom-queue 1\nshuffle %d\nrepeat %d\npos %d\nuser_end %d\nposition_ms %u\nctx %d",
            h->shuffle, h->repeat, h->pos, h->user_end, h->at, h->n);
    /* the numbers written out here, a chunk at a time: a queue of 50,000 songs
     * was 100,000 fprintf calls, ~260 ms on the UI's thread on the H2 at every
     * new queue (a Shuffle all, an album played) */
    char buf[4096];
    size_t bn = 0;
    for (int part = 0; part < 2; part++) {
        int cnt = part == 0 ? h->n : h->identity ? 0 : h->n_order;
        if (part == 1) {
            fwrite(buf, 1, bn, f);
            bn = 0;
            if (h->identity) fputs("\norder identity", f);
            else fprintf(f, "\norder %d", h->n_order);
        }
        for (int i = 0; i < cnt; i++) {
            int64_t x = part == 0 ? ctx[i] : order[i];
            if (x < 0 || x > UINT32_MAX) bn += (size_t)snprintf(buf + bn, sizeof buf - bn, " %lld", (long long)x);
            else {                                      /* (32 bits: no 64-bit division on the H2) */
                uint32_t v = (uint32_t)x;
                char d[12];
                int k = 0;
                do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
                buf[bn++] = ' ';
                while (k) buf[bn++] = d[--k];
            }
            if (bn > sizeof buf - 32) { fwrite(buf, 1, bn, f); bn = 0; }
        }
    }
    fwrite(buf, 1, bn, f);
    fprintf(f, "\ncheck %d", h->chk.n);
    for (int i = 0; i < h->chk.n; i++) fprintf(f, " %lld %08x", (long long)h->chk.id[i], (unsigned)h->chk.hash[i]);
    if (h->chk.lib) fprintf(f, "\nlibrary %lld", (long long)h->chk.lib);
    if (h->albums) fputs("\nalbums 1", f);         /* (whole albums shuffled: so after a restart too; older players stop before it) */
    /* (chosen: spoken word kept in, an audiobook shuffled by name; every: short songs too, all
     * it had. Lost at a restart, the next cycle left out every song: an empty order. Words
     * that start with letters of their own: a word fscanf fails on takes nothing of the next) */
    if (h->chosen) fputs("\nchosen 1", f);
    if (h->every) fputs("\nevery 1", f);
    /* (where the context ends, songs queued by hand after it: restored as context, a
     * song from Play next was in the cycle twice, ctx_compact's once only lost) */
    if (h->base < h->n) fprintf(f, "\nbase %d", h->base);
    fputc('\n', f);
    return file_commit(f, 1, tmp, path);
}

static void qjob_queue_free(qjob_t *j)
{
    free(j->ctx);
    free(j->order);
    j->ctx = NULL;
    j->order = NULL;
    j->has_queue = 0;
}

static void qjob_free(qjob_t *j)
{
    if (!j) return;
    qjob_queue_free(j);
    free(j);
}

static void *qw_thread(void *arg)
{
    (void)arg;
    pthread_mutex_lock(&g_qw.m);
    for (;;) {
        while (!g_qw.job || g_qw.hold) pthread_cond_wait(&g_qw.c, &g_qw.m);
        qjob_t *j = g_qw.job;
        g_qw.job = NULL;
        g_qw.busy = 1;
        pthread_mutex_unlock(&g_qw.m);
        int bad = j->has_queue && queue_write(j->path, &j->h, j->ctx, j->order) != 0, pos_bad = 0;
        if (j->has_pos && !bad) {                 /* (the place after its queue, never one for a queue not written) */
            char pp[620];
            pos_path(j->path, pp, sizeof pp);
            pos_bad = file_put_small(pp, j->rec, 1) != 0;
        }
        qjob_free(j);
        pthread_mutex_lock(&g_qw.m);
        g_qw.busy = 0;
        if (bad) g_qw.failed = 1;                 /* (the next save writes it whole again) */
        if (pos_bad) g_qw.pos_failed = 1;
        pthread_cond_broadcast(&g_qw.c);
    }
    return NULL;
}

void player_save_flush(void)
{
    pthread_mutex_lock(&g_qw.m);
    while (g_qw.job || g_qw.busy) pthread_cond_wait(&g_qw.c, &g_qw.m);
    pthread_mutex_unlock(&g_qw.m);
}

void player_test_writer_hold(int on)
{
    pthread_mutex_lock(&g_qw.m);
    g_qw.hold = on;
    pthread_cond_broadcast(&g_qw.c);
    pthread_mutex_unlock(&g_qw.m);
}

int player_save_failed(void)
{
    pthread_mutex_lock(&g_qw.m);
    int f = g_qw.failed;
    pthread_mutex_unlock(&g_qw.m);
    return f;
}

/* Handed to the writer: the place (rec, if any) and the queue as it is (q, if any: copied).
 * 0, or -1 (too big, no memory, no thread: the caller writes them itself) */
static int qw_hand(const player_t *p, const char *path, const qhead_t *q, const char *rec)
{
    qjob_t *add = NULL;
    if (q) {
        if (q->n > QW_MAX || q->n_order > QW_MAX) return -1;
        if (!(add = calloc(1, sizeof *add))) return -1;
        add->h = *q;
        add->ctx = malloc((size_t)(q->n ? q->n : 1) * sizeof *add->ctx);
        add->order = q->identity ? NULL : malloc((size_t)(q->n_order ? q->n_order : 1) * sizeof *add->order);
        if (!add->ctx || (!q->identity && !add->order)) { qjob_free(add); return -1; }
        memcpy(add->ctx, p->ctx, (size_t)q->n * sizeof *add->ctx);
        if (!q->identity) memcpy(add->order, p->order, (size_t)q->n_order * sizeof *add->order);
        add->has_queue = 1;
    }
    pthread_mutex_lock(&g_qw.m);
    if (!g_qw.on) {
        if (thread_detached(qw_thread, NULL, 64 * 1024) != 0) { pthread_mutex_unlock(&g_qw.m); qjob_free(add); return -1; }
        g_qw.on = 1;
    }
    qjob_t *j = g_qw.job;
    if (!j || strcmp(j->path, path)) {            /* (another queue file's: written first) */
        while (g_qw.job) pthread_cond_wait(&g_qw.c, &g_qw.m);
        if (!add && !(add = calloc(1, sizeof *add))) { pthread_mutex_unlock(&g_qw.m); return -1; }
        j = add;
        add = NULL;
        snprintf(j->path, sizeof j->path, "%s", path);
        g_qw.job = j;
    } else if (add) {                             /* a newer queue for the job waiting */
        qjob_queue_free(j);
        j->h = add->h;
        j->ctx = add->ctx;
        j->order = add->order;
        j->has_queue = 1;
        add->ctx = NULL;
        add->order = NULL;
        qjob_free(add);
    }
    if (rec) {
        snprintf(j->rec, sizeof j->rec, "%s", rec);
        j->has_pos = 1;
    }
    pthread_cond_broadcast(&g_qw.c);
    pthread_mutex_unlock(&g_qw.m);
    return 0;
}

static void pos_record(const player_t *p, uint32_t at, char *rec, size_t cap)
{
    snprintf(rec, cap, "fathom-pos %lld %u %d %d", (long long)p->cur.id, at, p->pos, p->user_end);   /* (at most 57 characters: file_put_small takes 62) */
}

/* Where the queue's current track is, for the saved queue: the engine's
 * position only when the engine is on that track (player_now()'s rule). While
 * it still starts, the engine's figures are the track before's: saved then, a
 * power cut restored the new track at the old one's position. Cued or about
 * to start: where it starts. The radio or an episode on: where the queue was
 * left. */
static uint32_t queue_position(const player_t *p, const eng_status_t *st)
{
    if (p->radio || p->pod) return p->resume_ms;
    if (st->state != ENG_STOPPED && !st->starting && st->track_id == p->cur.id) return st->pos_ms;
    if (st->starting && st->start_ms) return st->start_ms;
    return st->state == ENG_STOPPED || st->starting ? p->resume_ms : 0;
}

void player_settle(player_t *p) { shuffle_all_rest(p); }

/* The place's record just written (or handed to the writer, which says so if
 * it couldn't: pos_failed) to the file named by path_hash rec_path */
static void rec_saved(player_t *p, const char *rec, uint32_t rec_path)
{
    snprintf(p->saved_rec, sizeof p->saved_rec, "%s", rec);
    p->saved_rec_path = rec_path;
}

static int queue_save(player_t *p, const char *path, int later)
{
    if (!later) player_save_flush();              /* (here: after anything the writer has, never under it) */
    /* (a worker making a Shuffle all's order: the queue of one is saved, not
     * waited on, every 10 s while playing; the whole one at the next save) */
    shuffle_all_rest_soon(p);
    if (!p->have_cur || !p->n_order) return 0;
    pthread_mutex_lock(&g_qw.m);
    int failed = g_qw.failed, pos_failed = g_qw.pos_failed;
    g_qw.failed = g_qw.pos_failed = 0;
    pthread_mutex_unlock(&g_qw.m);
    if (failed) p->saved_hash = 0;                /* (the writer's last didn't make it: whole again) */
    if (failed || pos_failed) p->saved_rec[0] = '\0';
    eng_status_t st;
    engine_status(p->eng, &st);
    uint32_t at = queue_position(p, &st);
    char rec[64], pp[620];
    pos_record(p, at, rec, sizeof rec);
    pos_path(path, pp, sizeof pp);
    uint32_t rec_path = path_hash(path);
    /* the same queue: where it is, only. Unchanged as far as QCHANGED knows: no hash
     * (but every HASH_EVERY-th time, in case a change wasn't marked) */
    int same = p->saved_hash && p->qgen == p->saved_qgen && ++p->hash_skips % HASH_EVERY;
    uint64_t hash = 0;
    if (!same) {
        hash = queue_hash(p);
        same = hash == p->saved_hash;
        if (same) p->saved_qgen = p->qgen;
    }
    if (same) {
        /* (nor the place, if it hasn't moved: the radio or an episode on, the
         * queue's place stays put, and the same 64 bytes were written and
         * synced to the card every 10 s for as long as they played) */
        if (rec_path == p->saved_rec_path && !strcmp(rec, p->saved_rec)) return 0;
        if ((later && qw_hand(p, path, NULL, rec) == 0) || file_put_small(pp, rec, 1) == 0) rec_saved(p, rec, rec_path);
        return 0;
    }
    qhead_t h = {p->shuffle, (int)p->repeat, p->pos, p->user_end, p->n, p->n_order, order_is_identity(p), at, {0}, p->ctx_albums, p->ctx_chosen, p->ctx_all, p->n_base};
    queue_check(p, &h.chk);
    if (later && qw_hand(p, path, &h, rec) == 0) {
        p->saved_hash = hash;
        p->saved_qgen = p->qgen;
        rec_saved(p, rec, rec_path);
        return 0;
    }
    player_save_flush();                          /* (one handed over, older, not after this one) */
    p->saved_rec[0] = '\0';                       /* (whatever happens to the file now) */
    if (queue_write(path, &h, p->ctx, p->order)) return -1;
    p->saved_hash = hash;
    p->saved_qgen = p->qgen;
    if (file_put_small(pp, rec, 1) == 0) rec_saved(p, rec, rec_path);
    return 0;
}

int player_save(player_t *p, const char *path) { return queue_save(p, path, 0); }
int player_save_place(player_t *p, const char *path) { return queue_save(p, path, 1); }

int player_restore(player_t *p, const char *path)
{
    p->all_pending = 0;
    FILE *f = fopen(path, "re");
    if (!f) return -1;
    int version = 0, shuffle = 0, repeat = 0, pos = 0, user_end = 0, n = 0, no = 0;
    unsigned at = 0;
    int ok = fscanf(f, "fathom-queue %d shuffle %d repeat %d pos %d user_end %d position_ms %u ctx %d",
                    &version, &shuffle, &repeat, &pos, &user_end, &at, &n) == 7 &&
             version == 1 && n > 0 && n < 1000000;
    int64_t *ctx = ok ? malloc((size_t)n * sizeof *ctx) : NULL;
    for (int i = 0; ok && i < n; i++) {
        long long v;
        ok = ctx && fscanf(f, "%lld", &v) == 1;
        if (ok) ctx[i] = v;
    }
    char word[16] = "";                              /* the order: how many and each, or "identity" */
    ok = ok && fscanf(f, " order %15s", word) == 1;
    int identity = ok && !strcmp(word, "identity");
    if (identity) {
        no = n;
    } else if (ok) {
        char *end;
        long v = strtol(word, &end, 10);
        ok = end != word && !*end && v > 0 && v < 2000000;
        no = ok ? (int)v : 0;
    }
    int *order = ok ? malloc((size_t)no * sizeof *order) : NULL;
    for (int i = 0; ok && i < no; i++) {
        if (identity && order) order[i] = i;
        else ok = order && fscanf(f, "%d", &order[i]) == 1 && order[i] >= 0 && order[i] < n;
    }
    qcheck_t chk = {0};                              /* (none in a file from before) */
    if (ok && fscanf(f, " check %d", &chk.n) == 1) {
        ok = chk.n >= 0 && chk.n <= QCHECK;
        for (int i = 0; ok && i < chk.n; i++) {
            long long id;
            unsigned hash;
            ok = fscanf(f, "%lld %x", &id, &hash) == 2;
            chk.id[i] = id;
            chk.hash[i] = hash;
        }
        long long lid;
        if (ok && fscanf(f, " library %lld", &lid) == 1) chk.lib = lid;
    }
    int albums = 0, chosen = 0, every = 0;           /* (an album shuffle's queue: whole albums at its next cycle too) */
    if (ok && fscanf(f, " albums %d", &albums) != 1) albums = 0;
    if (ok && fscanf(f, " chosen %d", &chosen) != 1) chosen = 0;
    if (ok && fscanf(f, " every %d", &every) != 1) every = 0;
    int base = n;                                    /* (none written: all context, as before) */
    if (ok && (fscanf(f, " base %d", &base) != 1 || base < 1 || base > n)) base = n;
    fclose(f);
    if (ok && queue_check_differs(p->lib, &chk)) {
        fprintf(stderr, "player: the saved queue's songs are other files in this library (made again?): not restored\n");
        ok = 0;
    }
    if (ok) {   /* where it was, as last noted (player_save) */
        char posf[620];
        long long pid = 0;
        unsigned ms = 0;
        int rpos = -1, rend = -1;
        snprintf(posf, sizeof posf, "%s.pos", path);
        FILE *pf = fopen(posf, "re");
        int got = pf ? fscanf(pf, "fathom-pos %lld %u %d %d", &pid, &ms, &rpos, &rend) : 0;
        if (pf) fclose(pf);
        if (got == 4) {
            /* the place too, when it's this queue's: that track is there */
            if (rpos >= 0 && rpos < no && (long long)ctx[order[rpos]] == pid) {
                pos = rpos;
                user_end = rend < pos + 1 ? pos + 1 : rend > no ? no : rend;
                at = ms;
            }
        } else if (got >= 2 && pos >= 0 && pos < no && (long long)ctx[order[pos]] == pid) {
            at = ms;                                 /* (a record from before: the position only) */
        }
    }
    ok = ok && pos >= 0 && pos < no;
    lib_track_t t;
    ok = ok && library_track(p->lib, ctx[order[pos]], &t) == 0;   /* the track must still exist */
    if (!ok) { free(ctx); free(order); return -1; }

    stream_stop(p);
    free(p->ctx);
    free(p->order);
    p->ctx = ctx; p->n = p->cap_ctx = n;
    p->n_base = base;
    p->n_ahead = 0;
    p->order = order; p->n_order = p->cap_order = no;
    p->shuffle = !!shuffle;
    p->ctx_chosen = chosen == 1;
    p->ctx_all = every == 1;
    p->ctx_albums = albums == 1;
    p->repeat = repeat >= REPEAT_OFF && repeat <= REPEAT_ONE ? (repeat_t)repeat : REPEAT_OFF;
    p->pos = pos;
    /* (a header's own, its place's record not this queue's: kept within the order, as that record's is) */
    p->user_end = user_end < pos + 1 ? pos + 1 : user_end > no ? no : user_end;
    p->user_start = pos + 1;
    p->cur = t;
    p->have_cur = 1;
    p->resume_ms = at;
    p->saved_hash = queue_hash(p);                   /* (as the file has it) */
    p->saved_qgen = p->qgen;
    p->seq++;
    return 0;
}

void player_restore_albums(player_t *p)
{
    if (!p->shuffle || p->ctx_albums) return;
    p->ctx_albums = 1;
    QCHANGED(p);                                     /* (saved with "albums 1" from now on) */
}

/* ---------- internet radio ---------- */

#define RADIO_STEADY_MS 30000   /* playing this long: a later drop starts the retries afresh */
#define RADIO_TRIES 6
/* A station that hasn't played yet since it was asked for (Play on it, Next,
 * Play again after it was given up) is given up sooner: one that fails at
 * once (its server refuses, its name doesn't exist) after the first
 * connection and three more, 6.5 s; one that takes its time to fail (nothing
 * answers: 10 s a connection) at the first failure 20 s or more after it was
 * asked for. It said "Connecting..." for a minute, and two, before. A station
 * that was playing and dropped keeps all its tries: that's where waiting
 * helps. */
#define RADIO_TRIES_NEW 3
#define RADIO_NEW_MS 20000
#define RADIO_HEARD_MS 5000     /* playing this long without a break: it has "played" */
/* With the network gone (player_radio_net) a station that's wanted waits for
 * it without trying, this long: then it's given up, so that the player counts
 * as idle and can turn itself off. It comes back with the network all the
 * same. */
#define RADIO_OFFLINE_MS (10 * 60000)
/* A station given up this soon before the network was seen to go was lost to
 * it too: the link is noticed gone some time after it stops carrying anything. */
#define RADIO_LAG_MS 120000
static int radio_pace = 1;      /* tests: all these waits so many times shorter */

static int radio_new_ms = RADIO_NEW_MS;   /* (not shortened with the waits: a test sets it) */

void player_radio_test_pace(int times) { radio_pace = times > 0 ? times : 1; }
void player_radio_test_new_ms(int ms) { radio_new_ms = ms > 0 ? ms : RADIO_NEW_MS; }

/* The station is asked for afresh (by the listener, or by the network coming
 * back to one not heard yet): its short patience starts now. */
static void radio_asked(player_t *p, int afresh)
{
    if (afresh) p->r_heard = 0;
    p->r_asked_at = (uint64_t)clock_ms();
    p->r_sound_at = 0;
}

static void radio_connect(player_t *p)
{
    const radio_station_t *s = &p->rst[p->ri];
    p->r_want = 1;
    p->r_failed = 0;
    p->r_lost = 0;
    p->r_parked_at = 0;
    p->r_began_down = p->r_down;
    p->r_sleep_at = p->sleep_at;
    p->r_retry_at = 0;
    p->r_since = (uint64_t)clock_ms();
    p->own_start = 1;
    p->r_eid = -2 - p->ri;
    engine_play(p->eng, s->url, p->r_eid);
    p->seq++;
}

static void radio_station(player_t *p, int i)
{
    if (i < 0 || i >= p->rn) return;
    p->ri = i;
    p->r_tries = 0;
    radio_asked(p, 1);
    radio_forget_song(p);
    radio_connect(p);
}

void player_radio_play(player_t *p, const radio_station_t *st, int n, int i)
{
    shuffle_all_rest(p);                /* (the queue it comes back to: whole) */
    if (n <= 0 || i < 0 || i >= n) return;
    if (n > RADIO_MAX) n = RADIO_MAX;
    radio_station_t *copy = malloc((size_t)n * sizeof *copy);
    if (!copy) return;
    memcpy(copy, st, (size_t)n * sizeof *copy);
    pod_leave(p);
    queue_park(p, !p->radio && p->have_cur);
    free(p->rst);
    p->rst = copy;
    p->rn = n;
    p->radio = 1;
    radio_station(p, i);
}

/* The list Next and Previous go through changes under the station that's on
 * (the search it was found in has been left: the user's own stations if it is
 * one of them, else that station alone). st[i] must be that station; nothing
 * is stopped or connected again, and what's known of the song stays. */
void player_radio_relist(player_t *p, const radio_station_t *st, int n, int i)
{
    if (!p->radio || !st || n <= 0 || n > RADIO_MAX || i < 0 || i >= n) return;
    if (strcmp(st[i].url, p->rst[p->ri].url)) return;
    radio_station_t *copy = malloc((size_t)n * sizeof *copy);
    if (!copy) return;
    memcpy(copy, st, (size_t)n * sizeof *copy);     /* (st may be in the list that goes) */
    free(p->rst);
    p->rst = copy;
    p->rn = n;
    p->ri = i;
    p->seq++;
}

static void radio_leave(player_t *p)
{
    if (!p->radio) return;
    p->radio = 0;
    p->r_want = 0;
    p->r_lost = 0;
    p->r_retry_at = 0;
    p->seq++;
}

/* The network came or went. Gone, a station that's wanted waits (radio_tick);
 * back, it connects at once with its tries afresh, and so does one that was
 * given up for want of the network. One stopped by hand, or given up with the
 * network there (a dead address), stays as it is. */
void player_radio_net(player_t *p, int up)
{
    if (p->r_down == !up) return;
    p->r_down = !up;
    if (!p->radio) return;
    if (!up) {
        if (p->r_failed && !p->r_want && (uint64_t)clock_ms() - p->r_failed_at <= (uint64_t)(RADIO_LAG_MS / radio_pace)) p->r_lost = 1;
        if (p->r_want || p->r_lost) fprintf(stderr, "radio: the network went: the station waits for it\n");
        return;
    }
    if (!p->r_want && !p->r_lost) return;
    fprintf(stderr, "radio: the network is back%s\n", p->r_lost ? ": the station given up without it is tried again" : "");
    p->r_tries = 0;
    radio_asked(p, 0);                  /* (one that was playing before it went keeps all its tries) */
    eng_status_t st;
    engine_status(p->eng, &st);
    int on_its_way = st.starting || (st.state != ENG_STOPPED && st.connecting);
    if (p->r_want && st.state != ENG_STOPPED && !on_its_way) return;   /* it never stopped: what it had lasted */
    if (p->r_want && on_its_way && !p->r_began_down) return;           /* begun with the network there: left to it */
    radio_connect(p);                   /* (one begun while the network was gone is begun again) */
}

int player_radio(const player_t *p) { return p->radio; }

const radio_station_t *player_radio_station(const player_t *p)
{
    return p->radio ? &p->rst[p->ri] : NULL;
}

const radio_station_t *player_radio_at(const player_t *p, int i)
{
    return p->radio && i >= 0 && i < p->rn ? &p->rst[i] : NULL;
}

void player_radio_set_info(player_t *p, const char *artist, const char *title, const char *art_url)
{
    if (!p->radio) return;
    const char *a = artist ? artist : "", *t = title ? title : "", *u = art_url ? art_url : "";
    if (!strcmp(a, p->r_artist) && !strcmp(t, p->r_title) && !strcmp(u, p->r_art)) return;
    snprintf(p->r_artist, sizeof p->r_artist, "%s", a);
    snprintf(p->r_title, sizeof p->r_title, "%s", t);
    snprintf(p->r_art, sizeof p->r_art, "%s", u);
    p->seq++;
}

/* A URL that names an image (http(s), ending .jpg/.jpeg/.png before any query). */
static int image_url(const char *u)
{
    if (!is_http(u)) return 0;
    size_t n = strcspn(u, "?#");
    static const char *const ext[] = {".jpg", ".jpeg", ".png"};
    for (int i = 0; i < 3; i++) {
        size_t k = strlen(ext[i]);
        if (n > k && !strncasecmp(u + n - k, ext[i], k)) return 1;
    }
    return 0;
}

static void radio_tick(player_t *p, const eng_status_t *st)
{
    p->eng_seq = st->seq;
    p->eng_stop = st->stop_seq;
    p->own_start = 0;
    if (st->meta_seq != p->r_meta_seq) {
        p->r_meta_seq = st->meta_seq;
        if (strcmp(st->meta, p->r_meta) || strcmp(st->meta_url, p->r_meta_url)) {
            snprintf(p->r_meta, sizeof p->r_meta, "%s", st->meta);
            snprintf(p->r_meta_url, sizeof p->r_meta_url, "%s", st->meta_url);
            p->seq++;
        }
    }
    uint64_t now = (uint64_t)clock_ms();
    /* The sleep timer ran out (it wasn't taken off): with the stream stopped,
     * between tries or waiting for the network, pausing the engine did
     * nothing, and the station came back later. */
    int slept = !p->sleep_at && p->r_sleep_at && now >= p->r_sleep_at;
    p->r_sleep_at = p->sleep_at;
    if (slept) p->r_lost = 0;
    if (!p->r_want) return;
    if (st->state == ENG_PAUSED || slept) {   /* the sleep timer, or the output went away */
        p->r_want = 0;
        p->r_retry_at = 0;
        engine_stop(p->eng);
        engine_set_fade(p->eng, 1.0f);
        p->seq++;
        return;
    }
    if (st->state == ENG_PLAYING && now - p->r_since > (uint64_t)(RADIO_STEADY_MS / radio_pace)) p->r_tries = 0;
    if (st->state == ENG_PLAYING && !st->connecting && !st->starting) {
        if (!p->r_sound_at) p->r_sound_at = now ? now : 1;
        else if (now - p->r_sound_at >= (uint64_t)(RADIO_HEARD_MS / radio_pace)) p->r_heard = 1;
    } else {
        p->r_sound_at = 0;
    }
    if (st->state != ENG_STOPPED || st->starting) return;
    /* the stream stopped (it dropped, or it couldn't connect) */
    if (p->r_down) {
        /* no network: nothing to try, and no try counted. It waits (shown as
         * connecting) for player_radio_net, though not for ever. */
        p->r_retry_at = 0;
        if (!p->r_parked_at) p->r_parked_at = now ? now : 1;
        else if (now - p->r_parked_at >= (uint64_t)(RADIO_OFFLINE_MS / radio_pace)) {
            p->r_want = 0;
            p->r_failed = 1;
            p->r_lost = 1;
            p->seq++;
            fprintf(stderr, "radio: no network for %d s: given up until it's back\n", RADIO_OFFLINE_MS / radio_pace / 1000);
        }
        return;
    }
    p->r_parked_at = 0;
    /* try again, waiting longer each time */
    if (!p->r_retry_at) {
        static const int wait_ms[RADIO_TRIES] = {500, 2000, 4000, 8000, 15000, 30000};
        int over = p->r_heard ? p->r_tries >= RADIO_TRIES
                              : p->r_tries >= RADIO_TRIES_NEW || now - p->r_asked_at >= (uint64_t)radio_new_ms;
        if (over) {
            p->r_want = 0;
            p->r_failed = 1;
            p->r_failed_at = now;
            p->seq++;
            return;
        }
        p->r_retry_at = now + (uint64_t)(wait_ms[p->r_tries++] / radio_pace);
    } else if (now >= p->r_retry_at) {
        radio_connect(p);
    }
}

/* ---------- podcast episodes ---------- */

static void pod_start(player_t *p)
{
    engine_set_speed(p->eng, p->speed ? p->speed : 100);
    p->own_start = 1;
    p->ep_ended = 0;
    p->ep_failed = 0;
    p->ep_from = p->ep_pos;
    engine_play_at(p->eng, p->ep.path, POD_ENGINE_ID, 1.0f, p->ep_pos, 0);   /* (from there: nothing before it heard; streamed too) */
    p->seq++;
}

void player_episode_play(player_t *p, const player_episode_t *e)
{
    shuffle_all_rest(p);                /* (the queue it comes back to: whole) */
    int from_queue = !p->radio && !p->pod && p->have_cur;
    if (p->radio) radio_leave(p);
    queue_park(p, from_queue);
    eng_status_t now;
    engine_status(p->eng, &now);
    p->eng_stop = now.stop_seq;                   /* (a stop before this one isn't its end) */
    p->pod = 1;
    p->ep = *e;
    p->ep_pos = e->start_ms;
    pod_start(p);
}

static void pod_leave(player_t *p)
{
    if (!p->pod) return;
    engine_set_speed(p->eng, 100);                /* music as it is */
    p->pod = 0;
    p->ep_ended = 0;
    p->ep_failed = 0;
    p->seq++;
}

const player_episode_t *player_episode(player_t *p, uint32_t *pos_ms, uint32_t *len_ms)
{
    if (!p->pod) return NULL;
    if (!pos_ms && !len_ms) return &p->ep;        /* (which episode, only: the engine isn't asked) */
    eng_status_t st;
    engine_status(p->eng, &st);
    int theirs = st.state != ENG_STOPPED && !st.starting && st.track_id == POD_ENGINE_ID;
    if (pos_ms) *pos_ms = theirs ? st.pos_ms : p->ep_pos;
    if (len_ms) *len_ms = theirs && st.len_ms ? st.len_ms : p->ep.len_ms;
    return &p->ep;
}

void player_set_speed(player_t *p, int pct)
{
    p->speed = pct < 50 ? 50 : pct > 300 ? 300 : pct;
    if (p->pod) engine_set_speed(p->eng, p->speed);
}

int player_speed(const player_t *p) { return p->speed ? p->speed : 100; }

uint32_t player_episode_start_missed(player_t *p)
{
    if (!p->pod || !is_http(p->ep.path)) return 0;
    eng_status_t st;
    engine_status(p->eng, &st);
    return st.track_id == POD_ENGINE_ID && st.start_missed ? p->ep_from : 0;
}

int player_episode_ended(player_t *p)
{
    if (!p->pod || !p->ep_ended) return 0;
    p->ep_ended = 0;
    return 1;
}

int player_stream_why(int net_down, int decoder_why)
{
    if (net_down) return PLAYER_STREAM_NO_NET;        /* (whatever the decoder made of it) */
    if (decoder_why == DECODER_WHY_NET) return PLAYER_STREAM_UNREACHABLE;
    if (decoder_why == DECODER_WHY_REFUSED) return PLAYER_STREAM_REFUSED;
    return PLAYER_STREAM_FAILED;
}

int player_stream_waiting(int playing, int starting, int connecting)
{
    return starting || (playing && connecting);
}

static void pod_tick(player_t *p, const eng_status_t *st)
{
    p->eng_seq = st->seq;
    p->own_start = 0;
    if (st->starting) return;
    /* a streamed one that couldn't be opened: stopped with an error, as the
     * radio finds its station's (no stop counted: it never started). Said
     * why, where it showed as stopped and nothing more. */
    if (is_http(p->ep.path) && !p->ep_failed && st->state == ENG_STOPPED && st->error && !st->connecting) {
        p->ep_failed = player_stream_why(p->r_down, st->error_why);
        p->ep_fail_seq++;
        p->seq++;
        return;
    }
    if (st->state != ENG_STOPPED && st->track_id == POD_ENGINE_ID) {
        p->ep_pos = st->pos_ms;
        if (st->len_ms) p->ep.len_ms = st->len_ms;
    }
    if (st->stop_seq == p->eng_stop || st->state != ENG_STOPPED) return;
    p->eng_stop = st->stop_seq;
    if (st->track_id != POD_ENGINE_ID) return;    /* (what played before it) */
    if (st->error) { p->seq++; return; }          /* (it couldn't be played: it stays cued) */
    /* Not its end: the connection went (Wi-Fi gone past FFmpeg's reconnects),
     * or a start that couldn't jump ended before its place (a failed jump can
     * leave FFmpeg at the end). It was marked played and its place lost; it
     * stays cued where it was, and says why. */
    int short_of = st->start_missed && p->ep_pos < p->ep_from;
    if (st->net_lost || short_of) {
        if (short_of) p->ep_pos = p->ep_from;
        p->ep_failed = player_stream_why(p->r_down, DECODER_WHY_NET);
        p->ep_fail_seq++;
        p->seq++;
        return;
    }
    p->ep_pos = 0;                                /* played to its end */
    p->ep_ended = 1;
    p->seq++;
}

/* ---------- following the engine ---------- */

static void run_sleep_timer(player_t *p)
{
    if (!p->sleep_at) return;
    uint64_t now = (uint64_t)clock_ms();
    if (now >= p->sleep_at) {
        engine_pause(p->eng, 1);
        engine_set_fade(p->eng, 1.0f);
        p->sleep_min = 0;
        p->sleep_at = 0;
    } else if (p->sleep_at - now < SLEEP_FADE_MS) {
        engine_set_fade(p->eng, (float)(p->sleep_at - now) / SLEEP_FADE_MS);
    }
}

/* The current track played to its end. */
static void finished(player_t *p)
{
    record(p, 0);
    if (p->cur.duration_ms >= LONG_FILE_MS) library_set_resume(p->lib, p->cur.id, 0);
}

/* The current track couldn't be played (gone, damaged, a format the output
 * can't take: a 22 kHz MP3 over Bluetooth, 5.1): on to the next one. Not for
 * ever: after a whole queue's worth in a row (an output that takes none of
 * them, with repeat on), it stops there. */
static void skip_failed(player_t *p)
{
    int np = p->pos + 1 < p->n_order ? p->pos + 1 : p->repeat == REPEAT_ALL ? 0 : -1;
    p->fails++;                         /* (the last one counted too: a queue none of which played) */
    int stop = np < 0 || p->fails >= p->n_order;
    eng_status_t st;
    engine_status(p->eng, &st);
    p->fail_seq++;                      /* (said on the screen) */
    p->fail_track = p->cur.id;
    p->fail_output = st.error_output;
    p->fail_memory = st.error_memory;
    p->fail_cover = st.error_cover;
    p->fail_all = p->fails >= p->n_order;   /* every one in the queue, in a row */
    p->fail_end = stop && !p->fail_all;     /* the last one, others before it played: stopped there */
    fprintf(stderr, "player: track %lld couldn't be played: %s\n", (long long)p->cur.id, stop ? "stopped" : "skipped");
    if (stop) return;
    if (np == 0 && p->shuffle && new_cycle(p)) return;
    int fails = p->fails;
    start_at(p, np);
    p->fails = fails;
}

/* The engine started a track since we last looked: which one in the queue. */
static void follow(player_t *p, const eng_status_t *st)
{
    if (st->starting || st->seq == p->eng_seq) return;
    p->eng_seq = st->seq;
    int ours = p->own_start, j = -1;
    p->own_start = 0;
    for (int i = 0; st->tag && i < p->n_ahead && j < 0; i++)
        if (p->ahead[i].tag == st->tag && id_at(p, p->ahead[i].pos) == st->track_id) j = i;
    if (j >= 0) {
        /* it moved on by itself (gapless) through what we lined up: maybe
         * several tracks, if they were short */
        uint32_t t0 = clock_ms32(), t1 = t0, t2 = t0;
        for (int i = 0; i <= j; i++) {
            finished(p);
            t1 = clock_ms32();
            set_pos(p, p->ahead[i].pos);
            library_track(p->lib, id_at(p, p->pos), &p->cur);
            t2 = clock_ms32();
        }
        p->seq++;
        queue_next(p);
        LAT("player: a track's end taken up in %u ms: its play recorded %u, the next looked up %u, what follows lined up %u",
            clock_ms32() - t0, t1 - t0, t2 - t1, clock_ms32() - t2);
    } else if (ours && st->track_id == p->cur.id) {
        /* the track we started ourselves */
    } else if (st->track_id >= 0 && st->track_id != p->cur.id) {
        /* the queue changed while the engine switched: find the track it plays */
        for (int i = p->pos + 1; i < p->n_order; i++)
            if (id_at(p, i) == st->track_id) { set_pos(p, i); break; }
        library_track(p->lib, st->track_id, &p->cur);
        p->seq++;
        queue_next(p);
    }
}

/* Before a change to the queue or a skip: the engine may have gone on since
 * the last tick (short tracks; keys come before the tick after a busy spell),
 * and "next" is after what plays now. */
static void catch_up(player_t *p)
{
    if (p->radio || p->pod) return;
    eng_status_t st;
    engine_status(p->eng, &st);
    follow(p, &st);
}

static void tick_part_said(const char *what, int64_t since_us)
{
    long ms = (long)((clock_us() - since_us) / 1000);
    if (ms >= 100) fprintf(stderr, "player: tick: %s took %ld ms\n", what, ms);
}

void player_tick(player_t *p)
{
    /* (a part that keeps the UI waiting 100 ms or more says so: what makes a
     * slide jerk, found with /tmp/fathom-slides) */
#define TICK_PART(what, call) do { int64_t t0_ = clock_us(); call; tick_part_said(what, t0_); } while (0)
    TICK_PART("the rest of a shuffle", shuffle_all_rest_soon(p));
    run_sleep_timer(p);
    engine_tick(p->eng);                /* (a long pause: the output's memory for its queue given back) */
    eng_status_t st;
    int busy = 0;
    TICK_PART("the engine's status", busy = engine_status_try(p->eng, &st) != 0);
    if (busy) return;                   /* (the engine starting a track: at the next tick, not held up here) */
    if (p->radio) { radio_tick(p, &st); return; }
    if (p->pod) { pod_tick(p, &st); return; }
    if (st.starting) return;            /* (what it says is still about the last track) */
    if (st.state == ENG_PLAYING && st.pos_ms) p->fails = 0;   /* (something of it heard: a file with nothing in it "plays" too) */
    TICK_PART("following the engine", follow(p, &st));
    TICK_PART("the next track's file read ahead", warm_next(p, &st));
#undef TICK_PART
    /* playback stopped by itself: once for each time */
    if (st.stop_seq == p->eng_stop || st.state != ENG_STOPPED) return;
    p->eng_stop = st.stop_seq;
    if (!p->have_cur) return;
    if (st.error) {
        skip_failed(p);
    } else if (p->stop_after || p->sleep_album) {
        /* stopped as asked: cue the next track, so Play carries on */
        p->stop_after = 0;
        p->sleep_album = 0;
        if (p->sleep_min == PLAYER_SLEEP_END_ALBUM) p->sleep_min = 0;
        finished(p);
        if (p->pos + 1 < p->n_order) {
            set_pos(p, p->pos + 1);
            library_track(p->lib, id_at(p, p->pos), &p->cur);
            p->resume_ms = 0;
            p->seq++;
        }
        engine_stop(p->eng);
    } else if ((p->all_pending || p->job) && p->pos + 1 >= p->n_order) {
        /* the first song of a Shuffle all ended before the rest of its order
         * was made (a short one: an album's first track; the H2 busy): wait
         * for it, then on. (Playback stopped there, a queue of one.) */
        finished(p);
        shuffle_all_rest(p);
        if (p->pos + 1 < p->n_order) start_at(p, p->pos + 1);
    } else if (p->repeat == REPEAT_ALL && p->shuffle && p->pos + 1 >= p->n_order) {
        finished(p);                    /* shuffle cycle ran out: a fresh one */
        if (new_cycle(p) == 0) start_at(p, 0);
    } else if (p->n_ahead > 0) {
        /* it played all it had lined up before we came to line up more (more
         * than ENGINE_AHEAD tracks, or AHEAD_MS, while the UI was held up):
         * on with the next, after a gap rather than stopping */
        finished(p);
        start_at(p, p->ahead[0].pos);
    } else {
        finished(p);                    /* the end of the queue */
    }
}

int player_idle(player_t *p)
{
    if (p->sleep_at || (p->radio && p->r_want)) return 0;
    eng_status_t st;
    engine_status(p->eng, &st);
    return st.state != ENG_PLAYING && !st.starting && st.seq == p->eng_seq &&
           (st.stop_seq == p->eng_stop || st.state != ENG_STOPPED);
}

/* now's track as a stream's (a station, an episode): nothing of the library's,
 * its address, and the format the engine says it is playing */
static lib_track_t *now_stream(player_now_t *now, const eng_status_t *st, const char *url)
{
    lib_track_t *t = &now->track;
    memset(t, 0, sizeof *t);
    t->id = t->album_id = t->artist_id = -1;
    snprintf(t->path, sizeof t->path, "%s", url);
    snprintf(t->codec, sizeof t->codec, "%s", st->fmt.codec);
    t->sample_rate = st->fmt.rate;
    t->bits = st->fmt.bits;
    t->channels = st->fmt.channels;
    now->active = 1;
    return t;
}

void player_meter_on(player_t *p, int on) { if (p && p->eng) engine_meter_on(p->eng, on); }
int player_meter(player_t *p, uint8_t *bands) { return p && p->eng ? engine_meter(p->eng, bands) : 0; }
int player_level(player_t *p, uint8_t out[3]) { return p && p->eng ? engine_level(p->eng, out) : 0; }

void player_now(player_t *p, player_now_t *now)
{
    memset(now, 0, sizeof *now);
    eng_status_t st;
    engine_status(p->eng, &st);
    now->active = p->have_cur;
    now->playing = st.starting ? !st.start_paused : st.state == ENG_PLAYING;
    now->stopped = !p->have_cur || (st.state == ENG_STOPPED && st.ended);
    now->track = p->cur;
    now->fail_seq = p->fail_seq;
    now->fail_track = p->fail_track;
    now->fail_output = p->fail_output;
    now->fail_memory = p->fail_memory;
    now->fail_cover = p->fail_cover;
    now->fail_all = p->fail_all;
    now->fail_end = p->fail_end;
    /* The engine's figures are for what it plays: not yet this item while it
     * starts, or another one (from a radio station to an album, the station's
     * time showed against the track's length until the album began). */
    int64_t want = p->radio ? p->r_eid : p->pod ? POD_ENGINE_ID : p->cur.id;
    int theirs = st.state != ENG_STOPPED && !st.starting && st.track_id == want;
    /* not started yet (or stopped): where it starts (an episode's own place: below) */
    uint32_t parked = st.starting && st.start_ms ? st.start_ms : p->resume_ms;
    now->pos_ms = theirs ? st.pos_ms : !p->radio && (st.state == ENG_STOPPED || st.starting) ? parked : 0;
    now->len_ms = theirs && st.len_ms ? st.len_ms : p->cur.duration_ms;
    now->shuffle = p->shuffle;
    now->repeat = p->repeat;
    now->stop_after = p->stop_after;
    now->sleep_s = p->sleep_at ? (int)((player_sleep_left_ms(p) + 999) / 1000) : -1;
    now->index = p->pos;
    now->count = p->n_order;
    now->fmt = st.fmt;
    if (p->radio) {
        const radio_station_t *s = &p->rst[p->ri];
        lib_track_t *t = now_stream(now, &st, s->url);
        snprintf(t->album, sizeof t->album, "%s", s->name);
        if (p->r_title[0]) {
            snprintf(t->artist, sizeof t->artist, "%s", p->r_artist);
            snprintf(t->title, sizeof t->title, "%s", p->r_title);
            snprintf(now->art_url, sizeof now->art_url, "%s", p->r_art);
        } else if (p->r_meta[0]) {
            radio_split_meta(p->r_meta, t->artist, sizeof t->artist, t->title, sizeof t->title);
            if (image_url(p->r_meta_url)) snprintf(now->art_url, sizeof now->art_url, "%s", p->r_meta_url);
        }
        if (!t->title[0]) snprintf(t->title, sizeof t->title, "%s", s->name);
        now->radio = 1;
        now->playing = p->r_want;
        now->stopped = !p->r_want;
        now->connecting = p->r_want && (st.connecting || st.starting || p->r_retry_at || st.state != ENG_PLAYING);
        now->radio_failed = p->r_failed;
        now->pos_ms = p->r_want && st.state == ENG_PLAYING ? st.pos_ms : 0;
        now->len_ms = 0;
        now->index = p->ri;
        now->count = p->rn;
        now->stop_after = 0;
    }
    if (p->pod) {
        lib_track_t *t = now_stream(now, &st, p->ep.path);
        snprintf(t->title, sizeof t->title, "%s", p->ep.title);
        snprintf(t->artist, sizeof t->artist, "%s", p->ep.show);
        snprintf(t->album, sizeof t->album, "%s", p->ep.show);
        now->podcast = 1;
        now->podcast_stream = is_http(p->ep.path);
        /* (it showed "Streaming" all through a Wi-Fi gap: it waits and goes on
         * by itself, and said nothing meanwhile) */
        now->podcast_waiting = now->podcast_stream && !p->ep_failed &&
                               player_stream_waiting(st.state == ENG_PLAYING, st.starting, st.connecting);
        now->podcast_failed = p->ep_failed;
        now->podcast_fail_seq = p->ep_fail_seq;
        now->stopped = st.state == ENG_STOPPED && !st.starting;
        now->pos_ms = theirs ? st.pos_ms : p->ep_pos;
        now->len_ms = theirs && st.len_ms ? st.len_ms : p->ep.len_ms;
        t->duration_ms = now->len_ms;
        now->index = 0;
        now->count = 1;
        now->stop_after = 0;
    }
}

uint32_t player_seq(const player_t *p) { return p->seq; }

void player_set_levelling(player_t *p, levelling_t mode)
{
    catch_up(p);
    p->levelling = mode;
    queue_next(p);   /* the next track, lined up already, takes the new setting */
}

levelling_t player_levelling(const player_t *p) { return p->levelling; }
