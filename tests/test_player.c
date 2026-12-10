/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * The player's queue, repeat modes, stop-after and saved queue, against a tiny
 * generated library: six 0.3 s FLAC files played through the real engine and a
 * silent real-time output.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "core/fsafe.h"
#include "audio/engine.h"
#include "audio/output.h"
#include "core/clock.h"
#include <sqlite3.h>

#include "library/library.h"
#include "library/playlist.h"
#include "player/player.h"
#include "test_db.h"
#include "test_flac.h"
#include "test_util.h"

#define N 6

/* 0.3 s of silence. Guests (Artists): on track 6 in the artist tag, on track 5 in the title */
static int write_flac_rate(const char *path, int track, unsigned rate)
{
    char title[64], tr[16];
    snprintf(title, sizeof title, track == 5 ? "T%d (feat. Guest Two)" : "T%d", track);
    snprintf(tr, sizeof tr, "%d", track);
    return t_write_flac(path, &(t_flac_t){.frames = 13230, .rate = rate, .tags = {
        {"TITLE", title}, {"ARTIST", track == 6 ? "Test Artist feat. Guest One" : "Test Artist"},
        {"ALBUMARTIST", "Test Artist"}, {"ALBUM", "Test Album"}, {"TRACKNUMBER", tr}}});
}

static int write_flac(const char *path, int track) { return write_flac_rate(path, track, 44100); }

/* A long silent FLAC with no tags (a podcast episode stand-in). */
static int write_flac_long(const char *path, int seconds)
{
    return t_write_flac(path, &(t_flac_t){.frames = (unsigned)seconds * 44100});
}

static uint32_t now_pos(player_t *p)
{
    player_now_t n;
    player_now(p, &n);
    return n.pos_ms;
}

/* Tick the player until `cond` holds or `ms` pass. The checks here run in
 * real time, on a computer that may be busy (or run the test at a low
 * priority): waits end as soon as their condition holds, so they're long
 * (SLOW), and a check never depends on seeing a 0.3 s track as it plays. */
#define SLOW 15000
#define WAIT_FOR(p, cond, ms) do { \
    for (int w_ = 0; w_ < (ms) / 10 && !(cond); w_++) { player_tick(p); t_sleep_ms(10); } \
    player_tick(p); \
} while (0)
/* The same without a player: until `cond` holds or SLOW passes */
#define WAIT_UNTIL(cond) do { for (int w_ = 0; w_ < SLOW / 10 && !(cond); w_++) t_sleep_ms(10); } while (0)

static uint64_t mono_ms_now(void) { return (uint64_t)clock_ms(); }

/* 1 if the file holds this text */
static int file_has(const char *path, const char *text)
{
    char *b = t_slurp(path, NULL);
    int has = b && strstr(b, text) != NULL;
    free(b);
    return has;
}

static int64_t cur_id(player_t *p)
{
    player_now_t n;
    player_now(p, &n);
    return n.track.id;
}

/* A big Shuffle all's order, made by its worker: ticks until the tick takes it */
static void tick_till_queued(player_t *p)
{
    player_tick(p);
    WAIT_UNTIL((player_tick(p), player_queue_len(p) > 0));
}

static int playing(player_t *p)
{
    player_now_t n;
    player_now(p, &n);
    return n.playing;
}

/* Where the playing track is in t[0..n-1]: -1 if it isn't */
static int idx_of_id(const int64_t *ids, int n, int64_t id)
{
    for (int i = 0; i < n; i++)
        if (ids[i] == id) return i;
    return -1;
}

static int idx_of(player_t *p, const int64_t *t, int n)
{
    int64_t id = cur_id(p);
    for (int i = 0; i < n; i++)
        if (t[i] == id) return i;
    return -1;
}

/* A short silent FLAC at a given depth and rate (engine format tests). */
static int write_flac_fmt(const char *path, int bits, unsigned rate)
{
    return t_write_flac(path, &(t_flac_t){.frames = 4410, .bits = (unsigned)bits, .rate = rate});
}

/* The output is reopened when a deeper track follows at the same rate (a 24-bit
 * track must not go out cut to 16 bits), and kept (gapless) the other way. */
static void test_engine_depth(const char *dir)
{
    char a[300], b[300], c[300];
    snprintf(a, sizeof a, "%s/f16.flac", dir);
    snprintf(b, sizeof b, "%s/f24.flac", dir);
    snprintf(c, sizeof c, "%s/g16.flac", dir);
    CHECK(write_flac_fmt(a, 16, 44100) == 0 && write_flac_fmt(b, 24, 44100) == 0 && write_flac_fmt(c, 16, 44100) == 0);
    audio_output_t out;
    out_null_stats_t st = {0};
    out_null_create(&out, &st);
    engine_t *e = engine_new(&out);
    engine_play(e, a, 1);
    engine_queue_next(e, b, 2);
    for (int i = 0; i < SLOW / 10; i++) {
        eng_status_t s;
        engine_status(e, &s);
        if (s.track_id == 2 && !s.next_queued) break;
        t_sleep_ms(10);
    }
    CHECK(st.opens == 2 && st.fmt.bits == 24);   /* 16 -> 24: reopened for 24 bits */
    engine_queue_next(e, c, 3);
    for (int i = 0; i < SLOW / 10; i++) {
        eng_status_t s;
        engine_status(e, &s);
        if (s.ended || (s.track_id == 3 && s.state == ENG_STOPPED)) break;
        t_sleep_ms(10);
    }
    CHECK(st.opens == 2);                         /* 24 -> 16: exact on the open output, kept */
    engine_free(e);
    unlink(a); unlink(b); unlink(c);
}

/* The EQ: off, a 16-bit track opens a 16-bit output (bit-perfect); on, the
 * output opens at 24 bits, also when it comes on mid-track; off again, the
 * open 24-bit output is kept (16-bit samples are exact on it). */
static void test_engine_eq(const char *dir)
{
    char a[300];
    snprintf(a, sizeof a, "%s/eq16.flac", dir);
    CHECK(write_flac_fmt(a, 16, 44100) == 0);
    audio_output_t out;
    out_null_stats_t st = {0};
    out_null_create(&out, &st);
    engine_t *e = engine_new(&out);
    engine_play(e, a, 1);
    engine_pause(e, 1);                           /* starts paused: it mustn't end first (0.1 s) */
    WAIT_UNTIL(st.opens >= 1);
    CHECK(st.opens == 1 && st.fmt.bits == 16);
    eq_profile_t p = {.preamp_db = -3, .n = 1, .band = {{EQ_PEAK, 1000, 3, 1}}};
    engine_set_eq(e, &p);
    engine_pause(e, 0);
    WAIT_UNTIL(st.opens >= 2);
    CHECK(st.opens == 2 && st.fmt.bits == 24);   /* on mid-track: reopened deeper */
    eng_status_t s;
    engine_status(e, &s);
    CHECK(s.eq == 1);
    engine_play(e, a, 2);                         /* a new track with the EQ on: 24 bits */
    WAIT_UNTIL((engine_status(e, &s), s.track_id == 2));
    CHECK(st.fmt.bits == 24);
    engine_set_eq(e, NULL);
    engine_play(e, a, 3);
    WAIT_UNTIL((engine_status(e, &s), s.track_id == 3));
    CHECK(s.eq == 0 && st.fmt.bits == 24);        /* off: the deeper output carries 16 bits exactly */
    engine_free(e);
    /* volume levelling (a gain) on a 16-bit track: 24 bits too; at 1.0, 16 */
    out_null_stats_t st2 = {0};
    out_null_create(&out, &st2);
    e = engine_new(&out);
    engine_play_gain(e, a, 1, 0.5f);
    engine_pause(e, 1);
    WAIT_UNTIL(st2.opens >= 1);
    CHECK(st2.fmt.bits == 24);
    engine_free(e);
    out_null_stats_t st3 = {0};
    out_null_create(&out, &st3);
    e = engine_new(&out);
    engine_play_gain(e, a, 1, 1.0f);
    engine_pause(e, 1);
    WAIT_UNTIL(st3.opens >= 1);
    CHECK(st3.fmt.bits == 16);
    engine_free(e);
    unlink(a);
}

/* An output that opens 44.1 kHz only (as Bluetooth can't play 22 kHz). */
static audio_output_t g_inner;
static int g_opens;
static int only44_open(void *ctx, const audio_format_t *f)
{
    g_opens++;
    return f->rate == 44100 ? g_inner.open(ctx, f) : -1;
}

/* The clock output, its frames counted as they're written (has anything
 * played?). */
static audio_output_t g_clock_out;
static unsigned long long g_written;
static long counting_write(void *ctx, const int32_t *x, long n)
{
    __atomic_add_fetch(&g_written, (unsigned long long)n, __ATOMIC_SEQ_CST);
    return g_clock_out.write(ctx, x, n);
}
static unsigned long long written(void) { return __atomic_load_n(&g_written, __ATOMIC_SEQ_CST); }

/* ...and its writes held up while g_gate is set: the engine's thread stays in
 * its write, and a play command asked meanwhile stays "starting". */
static int g_gate;
static long gated_write(void *ctx, const int32_t *x, long n)
{
    while (__atomic_load_n(&g_gate, __ATOMIC_SEQ_CST)) t_sleep_ms(1);
    return counting_write(ctx, x, n);
}

/* Tracks the output can't take are skipped, as they start or gapless; a
 * queue of nothing but those stops after one pass, even with repeat on. */
static void test_unplayable(const char *dir)
{
    char music[300], path[400], db[300], art[300];
    snprintf(music, sizeof music, "%s/rates", dir);
    snprintf(db, sizeof db, "%s/rates.db", dir);
    snprintf(art, sizeof art, "%s/rates-art", dir);
    mkdir(music, 0755);
    static const unsigned rates[] = {44100, 22050, 22050, 44100};   /* tracks 1..4 */
    for (int i = 0; i < 4; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac_rate(path, i + 1, rates[i]) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 4);
    lib_list_t albums, tr;
    CHECK(library_list(lib, LIB_ALBUMS, 0, &albums) == 1);
    CHECK(library_list(lib, LIB_ALBUM_TRACKS, albums.ids[0], &tr) == 4);
    out_null_stats_t ns;
    out_null_create(&g_inner, &ns);
    audio_output_t out = g_inner;
    out.open = only44_open;
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);

    player_play(p, tr.ids, 4, 0);                 /* 1 plays; 2 and 3 can't; on to 4 */
    WAIT_FOR(p, cur_id(p) == tr.ids[3] && !playing(p), SLOW);
    CHECK(cur_id(p) == tr.ids[3] && ns.frames == 2 * 13230);

    player_set_repeat(p, REPEAT_ALL);             /* nothing but tracks it can't play */
    player_play(p, &tr.ids[1], 2, 0);
    WAIT_FOR(p, !playing(p) && g_opens >= 2, SLOW);   /* (tried each, then gave up) */
    WAIT_FOR(p, 0, 300);
    int opens = g_opens;
    WAIT_FOR(p, 0, 300);
    CHECK(!playing(p) && g_opens == opens && opens < 10);

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_list_free(&albums);
    library_close(lib);
}

/* Songs a scan removed since the queue was made: passed over, not the end of
 * playback; one chosen that's gone: the next that's still there */
static void test_removed(const char *dir)
{
    char music[300], path[400], db[300], art[300];
    snprintf(music, sizeof music, "%s/removed", dir);
    snprintf(db, sizeof db, "%s/removed.db", dir);
    snprintf(art, sizeof art, "%s/removed-art", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 4; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac(path, i + 1) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 4);
    lib_list_t albums, tr;
    CHECK(library_list(lib, LIB_ALBUMS, 0, &albums) == 1);
    CHECK(library_list(lib, LIB_ALBUM_TRACKS, albums.ids[0], &tr) == 4);
    snprintf(path, sizeof path, "%s/02.flac", music);   /* track 2 gone */
    unlink(path);
    CHECK(library_scan(lib, music, NULL, NULL) == 3);
    out_null_stats_t ns;
    out_null_create(&g_inner, &ns);
    engine_t *eng = engine_new(&g_inner);
    player_t *p = player_new(lib, eng);

    player_play(p, tr.ids, 4, 0);                 /* 1, (2 gone), 3, 4 */
    WAIT_FOR(p, cur_id(p) == tr.ids[3] || !playing(p), SLOW);
    CHECK(cur_id(p) == tr.ids[3]);
    player_play(p, tr.ids, 4, 1);                 /* 2 chosen: 3 plays */
    WAIT_FOR(p, playing(p), SLOW);
    CHECK(playing(p) && cur_id(p) == tr.ids[2]);

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_list_free(&albums);
    library_close(lib);
}

/* Add to queue or Play next with nothing queued, while the radio plays: the
 * songs are cued under it and the station plays on (it was stopped, and
 * "Added to queue" said over the silence) */
static void test_queue_under_radio(const char *dir)
{
    char music[300], path[400], db[300], art[300];
    snprintf(music, sizeof music, "%s/underradio", dir);
    snprintf(db, sizeof db, "%s/underradio.db", dir);
    snprintf(art, sizeof art, "%s/underradio-art", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac(path, i + 1) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    lib_list_t albums, tr;
    CHECK(library_list(lib, LIB_ALBUMS, 0, &albums) == 1);
    CHECK(library_list(lib, LIB_ALBUM_TRACKS, albums.ids[0], &tr) == 2);
    out_null_stats_t ns;
    out_null_create(&g_inner, &ns);
    engine_t *eng = engine_new(&g_inner);
    player_t *p = player_new(lib, eng);

    radio_station_t rs = {.name = "A station", .url = "nothing://127.0.0.1/none"};
    player_radio_play(p, &rs, 1, 0);
    player_add_to_queue(p, tr.ids, 1);
    CHECK(player_radio(p));
    player_play_next(p, &tr.ids[1], 1);
    CHECK(player_radio(p));
    player_now_t n;
    player_now(p, &n);
    CHECK(n.radio);

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_list_free(&albums);
    library_close(lib);
}

/* A long file's place, cued after a restart (not played since) and left for
 * another song: kept (it was only in memory, lost) */
static void test_long_cued(const char *dir)
{
    char music[300], path[400], db[300], art[300], queue[300];
    snprintf(music, sizeof music, "%s/long", dir);
    snprintf(db, sizeof db, "%s/long.db", dir);
    snprintf(art, sizeof art, "%s/long-art", dir);
    snprintf(queue, sizeof queue, "%s/long-queue.txt", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/01.flac", music);
    CHECK(write_flac_long(path, 21 * 60) == 0);      /* (a long file: 20 minutes or more) */
    snprintf(path, sizeof path, "%s/02.flac", music);
    CHECK(write_flac(path, 2) == 0);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 2);
    lib_track_t lt;
    if (tr.n == 2 && library_track(lib, tr.ids[0], &lt) == 0 && lt.duration_ms < 60000) {   /* the long one first */
        int64_t x = tr.ids[0];
        tr.ids[0] = tr.ids[1];
        tr.ids[1] = x;
    }
    out_null_stats_t ns;
    out_null_create(&g_inner, &ns);
    engine_t *eng = engine_new(&g_inner);
    player_t *p = player_new(lib, eng);
    player_play(p, tr.ids, 2, 0);
    WAIT_FOR(p, playing(p), SLOW);
    player_seek_by(p, 5 * 60 * 1000);
    WAIT_FOR(p, now_pos(p) >= 5 * 60 * 1000, SLOW);
    player_pause(p, 1);
    WAIT_FOR(p, 0, 200);
    CHECK(player_save(p, queue) == 0);
    player_free(p);                                  /* (switched off) */
    engine_stop(eng);
    player_t *q = player_new(lib, eng);
    CHECK(player_restore(q, queue) == 0 && cur_id(q) == tr.ids[0] && !playing(q));
    player_play(q, &tr.ids[1], 1, 0);                /* something else, the long one never started */
    WAIT_FOR(q, playing(q), SLOW);
    uint32_t at = library_resume(lib, tr.ids[0]);
    CHECK(at >= 5 * 60 * 1000 && at < 6 * 60 * 1000);
    if (!(at >= 5 * 60 * 1000 && at < 6 * 60 * 1000)) fprintf(stderr, "long file kept at %u ms\n", at);
    player_free(q);
    engine_free(eng);
    library_list_free(&tr);
    library_close(lib);
}

/* A seek on a song that is only cued (after a restart) or paused: it moves
 * there and stays as it was, and Play goes on from there. (Cued, the seek was
 * dropped: on Now Playing the wheel moved the marker and Play did nothing.) */
static void test_seek_cued(const char *dir)
{
    char music[300], path[400], db[300], art[300], queue[300];
    snprintf(music, sizeof music, "%s/seekcue", dir);
    snprintf(db, sizeof db, "%s/seekcue.db", dir);
    snprintf(art, sizeof art, "%s/seekcue-art", dir);
    snprintf(queue, sizeof queue, "%s/seekcue-queue.txt", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/01.flac", music);
    CHECK(write_flac_long(path, 21 * 60) == 0);      /* (a long file: it remembers its place) */
    snprintf(path, sizeof path, "%s/02.flac", music);
    CHECK(write_flac_long(path, 60) == 0);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 2);
    lib_track_t lt;
    if (tr.n == 2 && library_track(lib, tr.ids[0], &lt) == 0 && lt.duration_ms > 60000) {   /* the minute first */
        int64_t x = tr.ids[0];
        tr.ids[0] = tr.ids[1];
        tr.ids[1] = x;
    }
    out_null_stats_t ns;
    out_null_create(&g_inner, &ns);
    engine_t *eng = engine_new(&g_inner);
    player_t *p = player_new(lib, eng);
    eng_status_t st;

    /* cued: the place moves, within the song, and nothing starts */
    player_cue(p, tr.ids, 2, 0);
    CHECK(cur_id(p) == tr.ids[0] && !playing(p) && now_pos(p) == 0);
    player_seek_by(p, 30000);
    CHECK(now_pos(p) == 30000);
    player_seek_by(p, -10000);
    CHECK(now_pos(p) == 20000);
    player_seek_by(p, 10 * 60 * 1000);
    CHECK(now_pos(p) == 59500);
    player_seek_by(p, -10 * 60 * 1000);
    CHECK(now_pos(p) == 0);
    player_seek_by(p, 20000);
    WAIT_FOR(p, 0, 100);
    engine_status(eng, &st);
    CHECK(!playing(p) && st.state == ENG_STOPPED && now_pos(p) == 20000);
    /* switched off and on: still there */
    CHECK(player_save(p, queue) == 0);
    player_free(p);
    p = player_new(lib, eng);
    CHECK(player_restore(p, queue) == 0 && cur_id(p) == tr.ids[0] && !playing(p) && now_pos(p) == 20000);
    player_seek_by(p, 5000);
    CHECK(now_pos(p) == 25000);
    /* Play: from there (this output takes sound faster than it would play:
     * no telling how far it has got, only that it didn't start before) */
    player_toggle_pause(p);
    engine_status(eng, &st);
    CHECK(st.starting ? st.start_ms == 25000 : st.pos_ms >= 25000);
    WAIT_FOR(p, (engine_status(eng, &st), st.state == ENG_PLAYING && !st.starting), SLOW);   /* (opened, and on it) */
    uint32_t at = now_pos(p);
    CHECK(playing(p) && st.state == ENG_PLAYING && at >= 25000);
    if (at < 25000) fprintf(stderr, "cued seek, then Play: at %u ms\n", at);

    /* paused: there, and still paused; Play: from there */
    player_pause(p, 1);
    WAIT_FOR(p, (engine_status(eng, &st), st.state == ENG_PAUSED), SLOW);
    uint32_t before = now_pos(p);
    player_seek_by(p, 15000);
    WAIT_FOR(p, now_pos(p) + 100 >= before + 15000, SLOW);
    WAIT_FOR(p, 0, 200);                             /* (and it stays there: nothing plays on) */
    engine_status(eng, &st);
    at = now_pos(p);
    CHECK(!playing(p) && st.state == ENG_PAUSED && at + 100 >= before + 15000 && at <= before + 15000);
    if (!(at + 100 >= before + 15000 && at <= before + 15000)) fprintf(stderr, "paused seek: %u -> %u ms\n", before, at);
    before = at;
    player_toggle_pause(p);
    WAIT_FOR(p, playing(p), SLOW);
    at = now_pos(p);
    CHECK(playing(p) && at >= before);
    if (at < before) fprintf(stderr, "paused seek, then Play: %u -> %u ms\n", before, at);

    /* a long file, cued where it was left, taken back to its start: Play
     * starts it there (not at the place the library remembers) */
    player_play(p, &tr.ids[1], 1, 0);
    WAIT_FOR(p, playing(p), SLOW);
    player_seek_by(p, 5 * 60 * 1000);
    WAIT_FOR(p, now_pos(p) >= 5 * 60 * 1000, SLOW);
    player_pause(p, 1);
    WAIT_FOR(p, 0, 200);
    CHECK(player_save(p, queue) == 0);
    player_free(p);
    engine_stop(eng);
    p = player_new(lib, eng);
    CHECK(player_restore(p, queue) == 0 && cur_id(p) == tr.ids[1] && !playing(p) && now_pos(p) >= 5 * 60 * 1000);
    player_seek_by(p, -10 * 60 * 1000);
    CHECK(now_pos(p) == 0 && !playing(p));
    player_toggle_pause(p);
    engine_status(eng, &st);
    CHECK(st.starting ? st.start_ms == 0 : st.pos_ms < 4 * 60 * 1000);
    WAIT_FOR(p, (engine_status(eng, &st), st.state == ENG_PLAYING && !st.starting), SLOW);
    at = now_pos(p);
    CHECK(playing(p) && at < 4 * 60 * 1000);
    if (!(at < 4 * 60 * 1000)) fprintf(stderr, "long file back to its start, then Play: at %u ms\n", at);

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_close(lib);
}

/* A song's plays and early skips, as the library has them (read beside it). */
static void counts(const char *db, int64_t id, int *plays, int *skips)
{
    sqlite3 *raw = NULL;
    sqlite3_stmt *q = NULL;
    *plays = *skips = -1;
    library_plays_wait();                             /* (the player's plays are written by the library's own thread) */
    if (sqlite3_open_v2(db, &raw, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(raw, "SELECT play_count, skip_count FROM tracks WHERE id=?", -1, &q, NULL) == SQLITE_OK) {
        sqlite3_bind_int64(q, 1, id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            *plays = sqlite3_column_int(q, 0);
            *skips = sqlite3_column_int(q, 1);
        }
    }
    sqlite3_finalize(q);
    sqlite3_close(raw);
}

static int counted(const char *db, int64_t id, int plays, int skips)
{
    int pl, sk;
    counts(db, id, &pl, &sk);
    if (pl != plays || sk != skips) fprintf(stderr, "track %lld: %d plays, %d skips (want %d, %d)\n", (long long)id, pl, sk, plays, skips);
    return pl == plays && sk == skips;
}

/* Next counts a play or an early skip only for a track that was on: not for
 * one only cued (after "stop after this track", after a restart), nor again
 * for the last of the queue once it has ended. Each made a play or a skip of
 * a song never heard (the position looked at was the track before's). */
static void test_phantom_plays(const char *dir)
{
    char music[300], path[400], db[300], art[300], queue[300];
    snprintf(music, sizeof music, "%s/phantom", dir);
    snprintf(db, sizeof db, "%s/phantom.db", dir);
    snprintf(art, sizeof art, "%s/phantom-art", dir);
    snprintf(queue, sizeof queue, "%s/phantom-queue.txt", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 5; i++) {                    /* 2 s each: time to press a key in */
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac_long(path, 2) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 5);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 5);
    int64_t *t = tr.ids;
    audio_output_t out;
    out_clock_create(&out);
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);
    eng_status_t es;

    /* a skip of a track that plays is an early skip, as before */
    player_play(p, t, 5, 0);
    WAIT_FOR(p, (engine_status(eng, &es), es.state == ENG_PLAYING && !es.starting && es.track_id == t[0]), SLOW);
    player_next(p);
    CHECK(cur_id(p) == t[1] && counted(db, t[0], 0, 1));

    /* stop after this track: the next one is cued, and Next past it counts nothing */
    player_set_stop_after(p, 1);
    WAIT_FOR(p, !playing(p) && cur_id(p) == t[2], SLOW);
    CHECK(cur_id(p) == t[2] && counted(db, t[1], 1, 0) && counted(db, t[2], 0, 0));
    player_next(p);
    CHECK(cur_id(p) == t[3] && !playing(p) && counted(db, t[2], 0, 0));
    player_next(p);
    CHECK(cur_id(p) == t[4] && counted(db, t[3], 0, 0));

    /* after a restart, the queue cued: the same */
    CHECK(player_save(p, queue) == 0);
    player_free(p);
    engine_stop(eng);
    p = player_new(lib, eng);
    CHECK(player_restore(p, queue) == 0 && cur_id(p) == t[4] && !playing(p));
    player_prev(p);
    CHECK(cur_id(p) == t[3]);
    player_next(p);
    CHECK(cur_id(p) == t[4] && counted(db, t[3], 0, 0) && counted(db, t[4], 0, 0));

    /* the end of the queue, repeat off: Next goes nowhere and counts nothing,
     * while the last track plays (its play comes at its end) and after */
    player_toggle_pause(p);
    WAIT_FOR(p, (engine_status(eng, &es), es.state == ENG_PLAYING && !es.starting && es.track_id == t[4]), SLOW);
    player_next(p);
    CHECK(cur_id(p) == t[4] && counted(db, t[4], 0, 0));
    WAIT_FOR(p, !playing(p), SLOW);
    WAIT_FOR(p, 0, 100);
    CHECK(counted(db, t[4], 1, 0));
    player_next(p);
    player_next(p);
    CHECK(cur_id(p) == t[4] && counted(db, t[4], 1, 0));

    /* Prev on the first song with Repeat all, while it plays: to the last
     * song, counting neither a play nor a skip (as Prev never does) */
    player_set_repeat(p, REPEAT_ALL);
    player_play(p, t, 5, 0);
    WAIT_FOR(p, (engine_status(eng, &es), es.state == ENG_PLAYING && !es.starting && es.track_id == t[0]), SLOW);
    player_prev(p);
    CHECK(cur_id(p) == t[4] && counted(db, t[0], 0, 1) && counted(db, t[4], 1, 0));
    WAIT_FOR(p, (engine_status(eng, &es), es.state == ENG_PLAYING && !es.starting && es.track_id == t[4]), SLOW);
    CHECK(playing(p));
    player_set_repeat(p, REPEAT_OFF);

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_close(lib);
    unlink(queue);
}

/* PATH.pos written as the player writes it: 64 bytes, the text and spaces. */
static void put_pos(const char *queue, const char *text)
{
    char posf[340], rec[64];
    snprintf(posf, sizeof posf, "%s.pos", queue);
    memset(rec, ' ', sizeof rec);
    memcpy(rec, text, strlen(text) < 62 ? strlen(text) : 62);
    rec[63] = '\n';
    FILE *f = fopen(posf, "w");
    CHECK(f && fwrite(rec, 1, sizeof rec, f) == sizeof rec);
    if (f) fclose(f);
}

/* A small file's contents (NUL-ended; "" if it can't be read), and back. */
/* (the writer let go 200 ms on, from another thread: a save meanwhile has to wait for it) */
static void *writer_release_later(void *arg)
{
    (void)arg;
    usleep(200000);
    player_test_writer_hold(0);
    return NULL;
}

static void slurp(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(buf, 1, cap - 1, f) : 0;
    buf[n] = '\0';
    if (f) fclose(f);
}

static void spit(const char *path, const char *text)
{
    CHECK(t_write_text(path, text) == 0);
}

/* What PATH.pos says: the track and the position (-1: no record). */
static long long pos_record(const char *queue, unsigned *ms)
{
    char posf[340];
    long long id = -1;
    snprintf(posf, sizeof posf, "%s.pos", queue);
    FILE *f = fopen(posf, "r");
    *ms = 0;
    if (f && fscanf(f, "fathom-pos %lld %u", &id, ms) != 2) id = -1;
    if (f) fclose(f);
    return id;
}

/* The queue saved while the engine still starts the next track (Next, and
 * the 10 s save or a power-off right behind it): the new track's id goes with
 * its own position (the start), not the old track's, which the engine still
 * reports until it has taken the command. */
static void test_save_starting(const char *dir)
{
    char music[300], path[400], db[300], art[300], queue[300];
    snprintf(music, sizeof music, "%s/starting", dir);
    snprintf(db, sizeof db, "%s/starting.db", dir);
    snprintf(art, sizeof art, "%s/starting-art", dir);
    snprintf(queue, sizeof queue, "%s/starting-queue.txt", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac_long(path, 5) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 2);
    int64_t *t = tr.ids;
    audio_output_t out;
    out_clock_create(&out);
    g_clock_out = out;
    out.write = gated_write;
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);
    eng_status_t es;
    unsigned ms = 0;

    player_play(p, t, 2, 0);
    WAIT_FOR(p, now_pos(p) >= 400, SLOW);
    CHECK(player_save(p, queue) == 0);
    CHECK(pos_record(queue, &ms) == t[0] && ms >= 400);          /* playing: where it is */
    __atomic_store_n(&g_gate, 1, __ATOMIC_SEQ_CST);              /* the thread held in its write */
    t_sleep_ms(100);
    player_next(p);
    engine_status(eng, &es);
    CHECK(es.starting && es.track_id == t[0] && es.pos_ms >= 400);   /* (still the old track's figures) */
    CHECK(cur_id(p) == t[1] && now_pos(p) == 0);
    CHECK(player_save(p, queue) == 0);
    CHECK(pos_record(queue, &ms) == t[1] && ms == 0);
    if (ms) fprintf(stderr, "saved while starting: the new track at %u ms\n", ms);
    player_set_repeat(p, REPEAT_ALL);                            /* (the queue changed: queue.txt written whole) */
    CHECK(player_save(p, queue) == 0);
    {   /* ...and in queue.txt itself (read with no record beside it) */
        char posf[340];
        snprintf(posf, sizeof posf, "%s.pos", queue);
        unlink(posf);
        audio_output_t out2;
        out_null_stats_t st2;
        out_null_create(&out2, &st2);
        engine_t *eng2 = engine_new(&out2);
        player_t *q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[1] && now_pos(q) == 0);
        player_free(q);
        engine_free(eng2);
    }
    __atomic_store_n(&g_gate, 0, __ATOMIC_SEQ_CST);
    WAIT_FOR(p, (engine_status(eng, &es), !es.starting && es.track_id == t[1] && es.pos_ms >= 200), SLOW);
    CHECK(player_save(p, queue) == 0);
    CHECK(pos_record(queue, &ms) == t[1] && ms >= 200 && ms < 4000);   /* on it: its own position again */

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_close(lib);
    unlink(queue);
}

/* Previous, or a jump, while the next track is still being opened (just after
 * Next): the engine's figures are the last track's until it starts. Previous
 * goes back to that one (it read its 3 s and more as "well into this one" and
 * started the new one again); a jump isn't worked out from them. */
static void test_keys_while_starting(const char *dir)
{
    char music[300], path[400], db[300], art[300];
    snprintf(music, sizeof music, "%s/keys", dir);
    snprintf(db, sizeof db, "%s/keys.db", dir);
    snprintf(art, sizeof art, "%s/keys-art", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac_long(path, 8) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 3);
    int64_t *t = tr.ids;
    audio_output_t out;
    out_clock_create(&out);
    g_clock_out = out;
    out.write = gated_write;
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);
    eng_status_t es;

    player_play(p, t, 3, 1);
    WAIT_FOR(p, now_pos(p) >= 3400, SLOW);
    __atomic_store_n(&g_gate, 1, __ATOMIC_SEQ_CST);              /* the thread held in its write */
    t_sleep_ms(100);
    player_next(p);
    engine_status(eng, &es);
    CHECK(es.starting && cur_id(p) == t[2]);
    player_prev(p);
    CHECK(cur_id(p) == t[1]);                                    /* back to the one it came from */
    engine_status(eng, &es);
    CHECK(es.starting && es.pos_ms >= 3400);                     /* (still the old figures) */
    player_seek_by(p, 2000);
    __atomic_store_n(&g_gate, 0, __ATOMIC_SEQ_CST);
    WAIT_FOR(p, (engine_status(eng, &es), !es.starting && es.track_id == t[1] && es.state == ENG_PLAYING), SLOW);
    t_sleep_ms(150);
    engine_status(eng, &es);
    CHECK(es.track_id == t[1] && es.pos_ms < 2000);              /* from its top: no jump from the old position */
    if (es.pos_ms >= 2000) fprintf(stderr, "a jump while starting: at %u ms\n", es.pos_ms);

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_close(lib);
}

/* A file that opens and has nothing in it to play (a header and no more),
 * with repeat one: taken as played to its end, it was lined up again and
 * "played" some 300 times a second, for ever. It is a track that couldn't be
 * played (the engine says so), and with nothing else in the queue it stops. */
static void test_empty_repeat(const char *dir)
{
    char music[300], path[400], db[300], art[300];
    snprintf(music, sizeof music, "%s/empty", dir);
    snprintf(db, sizeof db, "%s/empty.db", dir);
    snprintf(art, sizeof art, "%s/empty-art", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/01.flac", music);
    CHECK(write_flac_long(path, 2) == 0);
    {   /* its frames cut off: what's left is the "fLaC" mark and STREAMINFO (4 + 4 + 34 bytes) */
        CHECK(truncate(path, 42) == 0);
        FILE *f = fopen(path, "r+b");
        CHECK(f != NULL);
        if (f) {
            fseek(f, 4, SEEK_SET);
            fputc(0x80, f);                                      /* (STREAMINFO, and the last block) */
            fclose(f);
        }
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 1);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 1);
    audio_output_t out;
    out_null_stats_t ns;
    out_null_create(&out, &ns);
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);
    eng_status_t es;
    player_set_repeat(p, REPEAT_ONE);
    player_play(p, tr.ids, 1, 0);
    WAIT_FOR(p, 0, 1500);
    engine_status(eng, &es);
    unsigned seq = es.seq;
    WAIT_FOR(p, 0, 1000);
    engine_status(eng, &es);
    fprintf(stderr, "empty repeat: seq %u then %u, state %d error %d\n", seq, es.seq, es.state, es.error);
    CHECK(es.seq == seq && es.state == ENG_STOPPED);             /* given up: not started again and again */
    player_now_t now;
    player_now(p, &now);
    CHECK(!now.playing && now.fail_seq > 0 && now.fail_track == tr.ids[0]);   /* and said: it couldn't be played */
    /* two of them, with repeat all: each given up in turn, then the queue */
    int64_t two[2] = {tr.ids[0], tr.ids[0]};
    player_set_repeat(p, REPEAT_ALL);
    player_play(p, two, 2, 0);
    WAIT_FOR(p, 0, 1500);
    engine_status(eng, &es);
    seq = es.seq;
    WAIT_FOR(p, 0, 700);
    engine_status(eng, &es);
    CHECK(es.seq == seq && es.state == ENG_STOPPED);

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_close(lib);
}

/* The next track's file is asked for ahead of its turn: 128 KB as a track
 * starts (Next starts from memory), 512 KB once it has under 10 s left (the
 * gapless join), each once for a track and its successor; nothing with no
 * successor, nor while the radio plays. (Counted through the hook: on a Mac
 * the call itself doesn't exist.) */
static int g_warm_n;
static long g_warm_bytes;
static char g_warm_path[1024];
static void warm_counted(const char *file, long bytes)
{
    g_warm_n++;
    g_warm_bytes = bytes;
    snprintf(g_warm_path, sizeof g_warm_path, "%s", file);
}

/* A play given to the library for later (the player does, at a song's end,
 * on the UI's thread): the caller isn't kept, not even while another
 * connection holds the database for writing (a scan: the player's own
 * connection waited up to ten seconds there, the screen still); the play is
 * in once that connection lets go; and closing the library writes what waits. */
static void test_plays_later(const char *dir)
{
    char music[300], path[400], db[300], art[300];
    snprintf(music, sizeof music, "%s/later", dir);
    snprintf(db, sizeof db, "%s/later.db", dir);
    snprintf(art, sizeof art, "%s/later-art", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 2; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac_rate(path, i + 1, 44100) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 2);
    int64_t now = (int64_t)time(NULL);
    /* given, and in a moment later */
    library_played_later(lib, tr.ids[0], 0, now);
    library_played_later(lib, tr.ids[0], 1, now);
    CHECK(counted(db, tr.ids[0], 1, 1));
    lib_track_t lt;
    CHECK(library_track(lib, tr.ids[0], &lt) == 0);                  /* (and the caller's own connection reads it) */
    /* another connection writing: the caller goes on at once, the play waits its turn */
    sqlite3 *other = NULL;
    CHECK(sqlite3_open(db, &other) == SQLITE_OK && sqlite3_exec(other, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK);
    struct timeval a, b;
    gettimeofday(&a, NULL);
    library_played_later(lib, tr.ids[1], 0, now);
    gettimeofday(&b, NULL);
    long took_ms = (long)((b.tv_sec - a.tv_sec) * 1000 + (b.tv_usec - a.tv_usec) / 1000);
    CHECK(took_ms < 100);
    if (took_ms >= 100) fprintf(stderr, "a play given for later kept its caller %ld ms\n", took_ms);
    usleep(300 * 1000);
    {   /* (not in yet: read beside, without waiting for it) */
        sqlite3_stmt *q = NULL;
        int n = -1;
        if (sqlite3_prepare_v2(other, "SELECT play_count FROM tracks WHERE id=?", -1, &q, NULL) == SQLITE_OK) {
            sqlite3_bind_int64(q, 1, tr.ids[1]);
            if (sqlite3_step(q) == SQLITE_ROW) n = sqlite3_column_int(q, 0);
        }
        sqlite3_finalize(q);
        CHECK(n == 0);
    }
    CHECK(sqlite3_exec(other, "COMMIT", NULL, NULL, NULL) == SQLITE_OK);
    sqlite3_close(other);
    CHECK(counted(db, tr.ids[1], 1, 0));
    /* closed with one still to write: written first */
    library_played_later(lib, tr.ids[1], 0, now);
    library_list_free(&tr);
    library_close(lib);
    sqlite3 *raw = NULL;
    sqlite3_stmt *q = NULL;
    int n = -1;
    if (sqlite3_open_v2(db, &raw, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
        sqlite3_prepare_v2(raw, "SELECT SUM(play_count) FROM tracks", -1, &q, NULL) == SQLITE_OK && sqlite3_step(q) == SQLITE_ROW)
        n = sqlite3_column_int(q, 0);
    sqlite3_finalize(q);
    sqlite3_close(raw);
    CHECK(n == 3);
}

static void test_warm_next(const char *dir)
{
    char music[300], path[400], db[300], art[300];
    snprintf(music, sizeof music, "%s/warm", dir);
    snprintf(db, sizeof db, "%s/warm.db", dir);
    snprintf(art, sizeof art, "%s/warm-art", dir);
    mkdir(music, 0755);
    for (int i = 0; i < 3; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        CHECK(write_flac_long(path, i < 2 ? 13 : 2) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    lib_list_t tr;
    CHECK(library_list(lib, LIB_SONGS, 0, &tr) == 3);
    int64_t t[3];
    lib_track_t lt[3];
    for (int i = 0; i < 3; i++) {                    /* by length: the two long ones, then the short one */
        snprintf(path, sizeof path, "%s/%02d.flac", music, i + 1);
        for (int k = 0; k < 3; k++)
            if (library_track(lib, tr.ids[k], &lt[i]) == 0 && !strcmp(lt[i].path, path)) { t[i] = tr.ids[k]; break; }
        CHECK(!strcmp(lt[i].path, path));
    }
    audio_output_t out;
    out_clock_create(&out);
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);
    g_warm_n = 0;
    player_set_warm_hook(warm_counted);

    player_play(p, t, 3, 0);                          /* a track starts: 128 KB of the next, once */
    WAIT_FOR(p, g_warm_n >= 1, SLOW);
    WAIT_FOR(p, 0, 300);
    CHECK(g_warm_n == 1 && g_warm_bytes == 128 * 1024 && !strcmp(g_warm_path, lt[1].path));
    player_seek_by(p, 5000);                          /* under 10 s left: 512 KB, once */
    WAIT_FOR(p, g_warm_n >= 2, SLOW);
    WAIT_FOR(p, 0, 300);
    CHECK(g_warm_n == 2 && g_warm_bytes == 512 * 1024 && !strcmp(g_warm_path, lt[1].path));
    player_seek_by(p, -4000);                         /* back, and near the end again: not asked again */
    WAIT_FOR(p, 0, 200);
    player_seek_by(p, 4000);
    WAIT_FOR(p, 0, 200);
    CHECK(g_warm_n == 2);
    player_next(p);                                   /* Next: the one after it */
    WAIT_FOR(p, g_warm_n >= 3, SLOW);
    WAIT_FOR(p, 0, 200);
    CHECK(g_warm_n == 3 && g_warm_bytes == 128 * 1024 && !strcmp(g_warm_path, lt[2].path));
    player_pause(p, 1);                               /* paused: nothing asked, even near the end */
    player_seek_by(p, 11000);
    WAIT_FOR(p, 0, 200);
    CHECK(g_warm_n == 3);
    player_pause(p, 0);                               /* ...playing: asked, before the join */
    WAIT_FOR(p, g_warm_n >= 4, SLOW);
    CHECK(g_warm_n == 4 && g_warm_bytes == 512 * 1024 && !strcmp(g_warm_path, lt[2].path) && cur_id(p) == t[1]);
    WAIT_FOR(p, cur_id(p) == t[2], SLOW);             /* the last track: no successor, nothing asked */
    WAIT_FOR(p, !playing(p), SLOW);
    CHECK(cur_id(p) == t[2] && g_warm_n == 4);
    player_set_repeat(p, REPEAT_ONE);                 /* repeat one: its successor is itself, in memory already */
    player_play(p, t, 3, 2);
    WAIT_FOR(p, playing(p), SLOW);
    WAIT_FOR(p, 0, 300);
    CHECK(g_warm_n == 4);
    player_set_repeat(p, REPEAT_OFF);
    radio_station_t rs = {.name = "A station", .url = "http://127.0.0.1:9/none"};
    player_play(p, t, 3, 0);
    player_radio_play(p, &rs, 1, 0);                  /* the radio: the queue waits, nothing asked */
    int n0 = g_warm_n;
    WAIT_FOR(p, 0, 300);
    CHECK(g_warm_n == n0 && n0 <= 5);

    player_set_warm_hook(NULL);
    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_close(lib);
}

/* A queue saved against one library, then the library rebuilt (set aside as
 * damaged, or library.db deleted) with a song added that sorts first: the new
 * library numbers its songs from 1 again, so the saved ids name other songs.
 * The queue isn't restored onto them. The same library, and a queue file from
 * before the check was written, restore as before. */
static void test_rebuilt_library(const char *dir)
{
    char music[300], path[400], db[300], bad[320], art[300], queue[300];
    snprintf(music, sizeof music, "%s/rebuilt", dir);
    snprintf(db, sizeof db, "%s/rebuilt.db", dir);
    snprintf(bad, sizeof bad, "%s.bad", db);
    snprintf(art, sizeof art, "%s/rebuilt-art", dir);
    snprintf(queue, sizeof queue, "%s/rebuilt-queue.txt", dir);
    mkdir(music, 0755);
    snprintf(path, sizeof path, "%s/m.flac", music);
    CHECK(write_flac(path, 1) == 0);
    snprintf(path, sizeof path, "%s/z.flac", music);
    CHECK(write_flac(path, 2) == 0);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    lib_list_t l;
    CHECK(library_list(lib, LIB_SONGS, 0, &l) == 2);
    int64_t z = -1;
    for (int i = 0; i < l.n; i++) {
        lib_track_t t;
        if (library_track(lib, l.ids[i], &t) == 0 && strstr(t.path, "z.flac")) z = l.ids[i];
    }
    library_list_free(&l);
    CHECK(z > 0);
    out_null_stats_t ns;
    out_null_create(&g_inner, &ns);
    engine_t *eng = engine_new(&g_inner);
    player_t *p = player_new(lib, eng);
    player_cue(p, &z, 1, 0);
    CHECK(player_save(p, queue) == 0);
    player_free(p);
    /* the same library: restored */
    p = player_new(lib, eng);
    CHECK(player_restore(p, queue) == 0 && cur_id(p) == z);
    player_free(p);
    /* a queue file from before (no check line): restored as before */
    char text[2000];
    slurp(queue, text, sizeof text);
    char *chk = strstr(text, "\ncheck ");
    CHECK(chk != NULL);
    if (chk) strcpy(chk, "\n");
    spit(queue, text);
    p = player_new(lib, eng);
    CHECK(player_restore(p, queue) == 0 && cur_id(p) == z);
    CHECK(player_save(p, queue) == 0);           /* (a restored queue is the file's: nothing written) */
    player_free(p);
    p = player_new(lib, eng);
    player_cue(p, &z, 1, 0);
    CHECK(player_save(p, queue) == 0);           /* (with its check again) */
    player_free(p);
    /* the song moved on a computer (into a folder): the scan keeps its id, and the
     * queue saved before the move, its check naming the old path, restores onto it */
    char moved[420];
    snprintf(path, sizeof path, "%s/sub", music);
    mkdir(path, 0755);
    snprintf(moved, sizeof moved, "%s/sub/z.flac", music);
    snprintf(path, sizeof path, "%s/z.flac", music);
    CHECK(rename(path, moved) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == 2);
    p = player_new(lib, eng);
    CHECK(player_restore(p, queue) == 0 && cur_id(p) == z);
    {
        player_now_t n;
        player_now(p, &n);
        CHECK(strstr(n.track.path, "/sub/z.flac") != NULL);
    }
    player_free(p);
    library_close(lib);

    /* made again with the same songs: the same ids name the same files, so
     * only the library's identity tells (it was another library's queue,
     * and its plays and places aren't this one's) */
    char bad2[330];
    snprintf(bad2, sizeof bad2, "%s.first", db);
    CHECK(rename(db, bad2) == 0);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 2);
    p = player_new(lib, eng);
    CHECK(player_restore(p, queue) != 0);
    player_free(p);
    library_close(lib);
    unlink(db);
    char side[340];
    snprintf(side, sizeof side, "%s-wal", db);
    unlink(side);
    snprintf(side, sizeof side, "%s-shm", db);
    unlink(side);
    CHECK(rename(bad2, db) == 0);
    lib = library_open(db, art);                 /* (the first again: its queue restores) */
    p = player_new(lib, eng);
    CHECK(lib && player_restore(p, queue) == 0 && cur_id(p) == z);
    player_free(p);
    library_close(lib);

    /* rebuilt: set aside, a song added, scanned again */
    CHECK(rename(db, bad) == 0);
    snprintf(path, sizeof path, "%s/a.flac", music);
    CHECK(write_flac(path, 3) == 0);
    lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == 3);
    p = player_new(lib, eng);
    int r = player_restore(p, queue);
    player_now_t n;
    player_now(p, &n);
    CHECK(r != 0 || strstr(n.track.path, "z.flac"));
    if (r == 0 && !strstr(n.track.path, "z.flac")) fprintf(stderr, "rebuilt: restored onto %s\n", n.track.path);
    player_free(p);
    engine_free(eng);
    library_close(lib);
}

/* The radio and the network (player_radio_net). The station's address is one
 * no decoder takes, so every connection fails at once, as with the network
 * gone. (Not an http one nothing answers at: where the build has FFmpeg, as
 * on the H2, a refused connection is tried again inside it and takes 11 s to
 * fail, and the waits here ran out: measured 2026-11-23.) Connections are
 * counted by player_seq: one more for each connection begun, and one for
 * giving up. */
static void test_radio_net(player_t *p, const char *music)
{
    radio_station_t rs = {.name = "A station", .url = "nothing://127.0.0.1/none"};
    player_now_t n;
    uint32_t a;
    #define SEQ(from) ((int)(player_seq(p) - (from)))

    /* the network there, a station not heard yet: the first connection and
     * three more tries, then given up (the waits 50 times shorter: 0.13 s in
     * all, not 6.5 s) */
    player_radio_test_pace(50);
    player_radio_net(p, 1);
    a = player_seq(p);
    player_radio_play(p, &rs, 1, 0);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && !n.playing && !n.connecting);
    CHECK(SEQ(a) == 4 + 1);
    /* ...and so it stays when the network goes and comes back some time later */
    player_radio_test_pace(2000);                 /* ("some time": over 60 ms) */
    t_sleep_ms(150);
    player_radio_net(p, 0);
    WAIT_FOR(p, 0, 50);
    player_radio_net(p, 1);
    WAIT_FOR(p, 0, 200);
    player_now(p, &n);
    CHECK(n.radio_failed && !n.playing && SEQ(a) == 4 + 1);

    /* the network gone: the station waits, and no tries are used up */
    player_radio_test_pace(50);
    a = player_seq(p);
    player_toggle_pause(p);                       /* Play: again */
    player_radio_net(p, 0);
    WAIT_FOR(p, 0, 1500);                         /* (longer than giving up takes) */
    player_now(p, &n);
    CHECK(!n.radio_failed && n.playing && n.connecting);
    CHECK(SEQ(a) == 1);                           /* the one on its way when it went, and no more */
    /* back: connected at once, and with all its tries */
    player_radio_net(p, 1);
    CHECK(SEQ(a) == 2);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && SEQ(a) == 1 + 4 + 1);

    /* given up, and the network seen to go just after: it was the network
     * (noticed late), so the station comes back with it */
    player_radio_net(p, 0);
    WAIT_FOR(p, 0, 50);
    player_now(p, &n);
    CHECK(n.radio_failed && !n.playing);
    a = player_seq(p);
    player_radio_net(p, 1);
    player_now(p, &n);
    CHECK(!n.radio_failed && n.playing && n.connecting && SEQ(a) == 1);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && SEQ(a) == 4 + 1);

    /* waiting isn't for ever: given up after a while (0.3 s here, ten minutes
     * really), so the player can count as idle; back with the network still */
    player_radio_test_pace(2000);
    t_sleep_ms(150);                                /* (not "just after" this time) */
    a = player_seq(p);
    player_toggle_pause(p);
    player_radio_net(p, 0);
    WAIT_FOR(p, 0, 100);
    player_now(p, &n);
    CHECK(!n.radio_failed && n.playing);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && !n.playing && SEQ(a) == 1 + 1);
    CHECK(player_idle(p));
    player_radio_net(p, 1);
    player_now(p, &n);
    CHECK(!n.radio_failed && n.playing && SEQ(a) == 3);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed);

    /* stopped by hand while it waited: it stays stopped when the network is back */
    player_radio_test_pace(50);
    player_toggle_pause(p);
    player_radio_net(p, 0);
    WAIT_FOR(p, 0, 100);
    player_now(p, &n);
    CHECK(n.playing && n.connecting);
    player_pause(p, 1);
    a = player_seq(p);
    player_radio_net(p, 1);
    WAIT_FOR(p, 0, 200);
    player_now(p, &n);
    CHECK(!n.playing && !n.radio_failed && SEQ(a) == 0);

    /* Next while the network is gone: the other station waits too, and has its tries when it's back */
    radio_station_t two[2] = {rs, {.name = "Another", .url = "nothing://127.0.0.1/other"}};
    player_radio_play(p, two, 2, 0);
    player_radio_net(p, 0);
    player_next(p);
    a = player_seq(p);
    WAIT_FOR(p, 0, 1500);
    player_now(p, &n);
    CHECK(!n.radio_failed && n.playing && n.connecting && n.index == 1 && SEQ(a) == 0);
    player_radio_net(p, 1);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && n.index == 1 && SEQ(a) == 4 + 1);
    /* Next on a station that was given up: the next one is played (it was
     * wanted), not only chosen; Prev the same */
    a = player_seq(p);
    player_next(p);
    player_now(p, &n);
    CHECK(!n.radio_failed && n.playing && n.connecting && n.index == 0 && SEQ(a) == 1);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && n.index == 0 && SEQ(a) == 4 + 1);
    a = player_seq(p);
    player_prev(p);
    player_now(p, &n);
    CHECK(!n.radio_failed && n.playing && n.connecting && n.index == 1 && SEQ(a) == 1);
    /* ...but on one stopped by hand it is only chosen, as ever: nothing connects */
    player_pause(p, 1);
    a = player_seq(p);
    player_next(p);
    WAIT_FOR(p, 0, 200);
    player_now(p, &n);
    CHECK(!n.playing && !n.connecting && !n.radio_failed && n.index == 0 && SEQ(a) == 1);   /* (1: the choosing) */

    /* Another list under the station that's on (the search it was found in
     * has been left): its place and the list's length change, nothing is
     * connected again (it is given up as soon as it would have been), and one
     * that isn't the station on air changes nothing */
    {
        radio_station_t mine[3] = {{.name = "Mine", .url = "nothing://127.0.0.1/mine"}, two[1], two[0]};
        player_radio_play(p, two, 2, 0);
        a = player_seq(p);
        WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
        int plain = SEQ(a);                               /* what giving up takes, from here */
        player_radio_play(p, two, 2, 0);
        a = player_seq(p);
        player_radio_relist(p, mine, 3, 0);               /* (mine[0] isn't the one on air) */
        player_now(p, &n);
        CHECK(SEQ(a) == 0 && n.index == 0 && n.count == 2);
        player_radio_relist(p, mine, 3, 2);
        player_now(p, &n);
        const radio_station_t *on = player_radio_station(p);
        CHECK(SEQ(a) == 1 && n.index == 2 && n.count == 3 && on && !strcmp(on->url, two[0].url));
        CHECK(n.playing && n.connecting && !n.radio_failed);
        CHECK(player_radio_at(p, 0) && !strcmp(player_radio_at(p, 0)->name, "Mine"));
        WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
        CHECK(n.radio_failed && n.index == 2 && SEQ(a) == plain + 1);
        if (SEQ(a) != plain + 1) fprintf(stderr, "relist: %d steps to give up, %d without it\n", SEQ(a), plain);
        /* Next goes through the new list */
        player_next(p);
        player_now(p, &n);
        CHECK(n.index == 0 && n.count == 3 && !strcmp(player_radio_station(p)->name, "Mine"));
        /* A station by itself (not one of the user's, its search left): Next
         * and Previous do nothing while it's wanted (it was connected again:
         * a break in the sound); given up, they try it again */
        radio_station_t one = *player_radio_station(p);
        player_radio_relist(p, &one, 1, 0);
        player_now(p, &n);
        CHECK(n.count == 1 && n.index == 0 && n.playing && n.connecting);
        a = player_seq(p);
        player_next(p);
        player_prev(p);
        player_now(p, &n);
        CHECK(SEQ(a) == 0 && n.count == 1 && n.playing && n.connecting);
        WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
        CHECK(n.radio_failed);
        a = player_seq(p);
        player_next(p);
        player_now(p, &n);
        CHECK(SEQ(a) == 1 && !n.radio_failed && n.playing && n.connecting);
    }

    /* a station whose server refuses the connection (an http address nothing
     * listens at), not heard yet: given up after its first connection and
     * three more, 6.5 s of waits, at the real pace. (A minute before, the
     * screen saying "Connecting..." all the while; and where the build has
     * FFmpeg, the H2, 11 s more a connection until 2026-11-23.) */
    player_radio_test_pace(1);
    radio_station_t dead = {.name = "Nobody home", .url = "http://127.0.0.1:9/none"};
    uint64_t t0 = mono_ms_now();
    a = player_seq(p);
    player_radio_play(p, &dead, 1, 0);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), 40000);
    double took = (double)(mono_ms_now() - t0) / 1000.0;
    CHECK(n.radio_failed && SEQ(a) == 4 + 1);
    CHECK(took > 6.0 && took < 12);
    if (!(took > 6.0 && took < 12)) fprintf(stderr, "a station that refuses: given up after %.1f s\n", took);
    /* Play again on it: asked for afresh, the same short patience */
    player_radio_test_pace(50);
    a = player_seq(p);
    player_toggle_pause(p);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && SEQ(a) == 4 + 1);

    /* ...and one that takes its time to fail (nothing answers: 10 s a
     * connection on the H2) isn't tried again once it has been asked for
     * that long: here "that long" is no time at all, so the first failure
     * is the last */
    player_radio_test_new_ms(1);
    t_sleep_ms(5);
    a = player_seq(p);
    player_toggle_pause(p);
    WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
    CHECK(n.radio_failed && SEQ(a) == 1 + 1);
    player_radio_test_new_ms(0);

    /* A station that has played keeps all its tries when it drops: the first
     * connection and six more (a file stands in for the stream: it plays for
     * 2 s, is gone from the folder meanwhile, and every connection after its
     * end fails) */
    {
        radio_station_t was = {.name = "It was on"};
        snprintf(was.url, sizeof was.url, "%s/station.flac", music);
        CHECK(write_flac_long(was.url, 2) == 0);
        a = player_seq(p);
        player_radio_play(p, &was, 1, 0);
        WAIT_FOR(p, (player_now(p, &n), n.playing && !n.connecting), SLOW);
        CHECK(n.playing && !n.connecting && !n.radio_failed);
        WAIT_FOR(p, 0, 400);                          /* (heard: 0.1 s at this pace is enough) */
        unlink(was.url);
        WAIT_FOR(p, (player_now(p, &n), n.radio_failed), SLOW);
        CHECK(n.radio_failed && SEQ(a) == 7 + 1);
        if (SEQ(a) != 7 + 1) fprintf(stderr, "a station that had played: %d connections and the giving up\n", SEQ(a) - 1);
    }

    player_radio_test_pace(1);
    #undef SEQ
}

/* How many times id is the playing song or one to come */
static int occurrences(player_t *p, int64_t id)
{
    int c = cur_id(p) == id;
    for (int i = 0; i < player_queue_len(p); i++) c += player_queue_at(p, i) == id;
    return c;
}

static int queue_count(player_t *p)
{
    player_now_t n;
    player_now(p, &n);
    return n.count;
}

static void *hold_release_later(void *arg)
{
    (void)arg;
    t_sleep_ms(1500);
    player_test_shuffle_hold(0);
    return NULL;
}

/* The queue and shuffle, the night audit of 2026-12-03: every song left out
 * of a shuffle (all short: these are 0.3 s), songs taken out of Up next or
 * played next, a shuffle's flags after a restart, a move while the tick is
 * behind the engine, and Shuffle all's first song ending before its order */
static void test_queue_shuffle(const char *dir)
{
    char music[300], path[400], db[300], art[300], qf[400];
    snprintf(music, sizeof music, "%s/qshuf", dir);
    snprintf(db, sizeof db, "%s/qshuf.db", dir);
    snprintf(art, sizeof art, "%s/qshuf-art", dir);
    snprintf(qf, sizeof qf, "%s/qshuf-queue.txt", dir);
    mkdir(music, 0755);
    for (int i = 1; i <= N; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i);
        CHECK(write_flac(path, i) == 0);
    }
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == N);
    lib_list_t al, tr;
    CHECK(library_list(lib, LIB_ALBUMS, 0, &al) == 1);
    CHECK(library_list(lib, LIB_ALBUM_TRACKS, al.ids[0], &tr) == N);
    const int64_t *t = tr.ids;
    out_null_stats_t ns;
    audio_output_t out;
    out_null_create(&out, &ns);
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);           /* (the default settings: short songs left out of a shuffle) */

    /* Shuffle on, an album of short songs played: all of them (it was the one chosen, then
     * nothing), and its next cycle too; Play next after that cycle went past the order's end */
    player_set_shuffle(p, 1);
    player_set_repeat(p, REPEAT_ALL);
    player_play(p, t, N, 2);
    player_pause(p, 1);
    CHECK(cur_id(p) == t[2] && player_queue_len(p) == N - 1);
    for (int i = 0; i < N; i++) player_next(p);   /* (the next cycle) */
    CHECK(queue_count(p) == N && player_queue_len(p) == N - 1);
    player_play_next(p, &t[0], 1);
    CHECK(queue_count(p) == N + 1 && player_queue_at(p, 0) == t[0]);

    /* Play next of a song the queue has: twice in this cycle (as asked), once in the next,
     * and once after Shuffle is turned off and on */
    for (int i = 0; i < N + 1; i++) player_next(p);
    CHECKF(occurrences(p, t[0]) == 1 && queue_count(p) == N, "played next: %d times in the next cycle of %d",
           occurrences(p, t[0]), queue_count(p));
    player_play_next(p, &t[3], 1);
    player_set_shuffle(p, 0);
    CHECK(occurrences(p, t[3]) <= 1 && queue_count(p) == N);
    player_set_shuffle(p, 1);
    CHECK(occurrences(p, t[3]) == 1 && queue_count(p) == N);

    /* ...and after a restart: where the context ends is saved with the queue (restored as
     * all context, the song from Play next was in the cycle twice) */
    player_play_next(p, &t[4], 1);
    CHECK(queue_count(p) == N + 1);
    player_pause(p, 1);
    CHECK(player_save(p, qf) == 0);
    player_save_flush();
    CHECK(file_has(qf, "\nbase "));
    player_free(p);
    p = player_new(lib, eng);
    CHECK(player_restore(p, qf) == 0);
    player_set_shuffle(p, 0);
    player_set_shuffle(p, 1);
    CHECKF(occurrences(p, t[4]) == 1 && queue_count(p) == N, "played next, restored: %d times in a cycle of %d",
           occurrences(p, t[4]), queue_count(p));

    /* A song taken out of Up next stays out: Shuffle off, on, the next cycle */
    int64_t gone = player_queue_at(p, 1);
    player_queue_remove(p, 1);
    CHECK(occurrences(p, gone) == 0);
    player_set_shuffle(p, 0);
    CHECK(occurrences(p, gone) == 0 && queue_count(p) == N - 1);
    player_set_shuffle(p, 1);
    CHECK(occurrences(p, gone) == 0 && queue_count(p) == N - 1);
    int left = player_queue_len(p);
    for (int i = 0; i <= left; i++) player_next(p);
    CHECKF(occurrences(p, gone) == 0 && queue_count(p) == N - 1, "taken out: %d times in the next cycle of %d",
           occurrences(p, gone), queue_count(p));

    /* An album shuffled by name, all short: its next cycle has them all after a restart
     * too (the flags saved with the queue; it was empty) */
    CHECK(player_shuffle_these(p, t, N, 0) == N);
    player_pause(p, 1);
    CHECK(player_save(p, qf) == 0);
    player_save_flush();
    CHECK(file_has(qf, "\nchosen 1\nevery 1\n"));
    player_free(p);
    p = player_new(lib, eng);
    CHECK(player_restore(p, qf) == 0);
    player_set_repeat(p, REPEAT_ALL);
    left = player_queue_len(p);
    for (int i = 0; i <= left; i++) player_next(p);
    CHECKF(queue_count(p) == N, "restored: the next cycle has %d of %d", queue_count(p), N);

    /* A header's user_end out of range (no place record): kept within the order */
    {
        char *b = t_slurp(qf, NULL);
        char *u = b ? strstr(b, "user_end ") : NULL;
        CHECK(u != NULL);
        if (u) {
            char *e = strchr(u, '\n');
            char fixed[200000];
            snprintf(fixed, sizeof fixed, "%.*suser_end 2147483647%s", (int)(u - b), b, e);
            spit(qf, fixed);
            char pp[420];
            snprintf(pp, sizeof pp, "%s.pos", qf);
            unlink(pp);
            CHECK(player_restore(p, qf) == 0);
            player_play_next(p, &t[0], 1);                  /* (signed overflow before) */
            player_add_to_queue(p, &t[1], 1);
            /* (all of it to come was queued by hand, the header said: added after it) */
            int ql = player_queue_len(p);
            CHECKF(queue_count(p) == N + 2 && player_queue_at(p, 0) == t[0] && ql > 1 && player_queue_at(p, ql - 1) == t[1],
                   "user_end out of range: %d in the queue, next %lld, last %lld", queue_count(p),
                   (long long)player_queue_at(p, 0), (long long)player_queue_at(p, ql - 1));
        }
        free(b);
    }

    /* Up next moved while the engine has gone on to the next song (gapless) and the tick
     * hasn't seen it: the song the list showed as next is playing, so nothing moves, and
     * the one after it still plays (it was jumped over) */
    player_set_shuffle(p, 0);
    player_set_repeat(p, REPEAT_OFF);
    player_play(p, t, N, 0);
    WAIT_FOR(p, cur_id(p) == t[0] && playing(p), SLOW);
    eng_status_t st;
    for (int k = 0; k < 3000; k++) {
        engine_status(eng, &st);
        if (!st.starting && st.track_id == t[1]) break;
        t_sleep_ms(1);
    }
    if (st.track_id == t[1]) {
        player_pause(p, 1);
        player_queue_move(p, 0, +1);                  /* (the list: t[1] next, moved down) */
        CHECK(cur_id(p) == t[1] && player_queue_len(p) == N - 2 && player_queue_at(p, 0) == t[2]);
    } else fprintf(stderr, "(the engine didn't go on by itself: the move check skipped)\n");

    /* Shuffle all whose first song (an album's first track: a short one) ends before the
     * worker has made the rest: on to the next song once it has (it stopped, a queue of one) */
    player_test_shuffle_soon(1);
    player_test_shuffle_hold(1);
    player_set_repeat(p, REPEAT_OFF);
    player_shuffle_prefs_t keep_short = {0};      /* (a first song is picked among the long ones: these are all short) */
    player_set_shuffle_prefs(p, &keep_short);
    player_shuffle_all(p, 1);
    int64_t first = cur_id(p);
    CHECK(first == t[0] && player_queue_pending(p) && player_queue_len(p) == 0);
    pthread_t th;
    pthread_create(&th, NULL, hold_release_later, NULL);
    WAIT_FOR(p, cur_id(p) != first, SLOW);
    pthread_join(th, NULL);
    /* (on through the album: the null output is quicker than real time, so where it has got to varies) */
    CHECKF(cur_id(p) != first && idx_of_id(t, N, cur_id(p)) > 0 && !player_queue_pending(p) && queue_count(p) == N,
           "Shuffle all's first song ended before its order: now %lld of %d", (long long)cur_id(p), queue_count(p));
    player_set_shuffle_prefs(p, &(player_shuffle_prefs_t){.freshness = 1, .skip_interludes = 1});
    player_test_shuffle_soon(0);

    /* Songs the library knows nothing of (gone, or unreadable) in an album shuffle: each an
     * album of its own, shuffled (as album 0 they were one album, played in the order given) */
    {
        enum { G = 24 };
        int64_t ghost[G];
        for (int i = 0; i < G; i++) ghost[i] = 900001 + i;
        player_pause(p, 1);
        CHECK(player_shuffle_these(p, ghost, G, 1) == G);
        player_pause(p, 1);
        /* (missing songs are passed over as they fail to start: how many are one after the other) */
        int in_order = 0, len = player_queue_len(p);
        for (int i = 0; i + 1 < len; i++) in_order += player_queue_at(p, i + 1) == player_queue_at(p, i) + 1;
        CHECKF(len > G / 2 && in_order < len / 2, "unknown songs in an album shuffle: %d of %d in the order given",
               in_order, len);
    }

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_list_free(&al);
    library_close(lib);
}

int main(void)
{
    char dir[200];
    t_mkdtemp(dir, sizeof dir, "fathom-test-player");
    char path[256], music[300];
    snprintf(music, sizeof music, "%s/music", dir);
    mkdir(music, 0755);
    for (int i = 1; i <= N; i++) {
        snprintf(path, sizeof path, "%s/%02d.flac", music, i);
        if (write_flac(path, i)) { fprintf(stderr, "cannot write %s\n", path); return 1; }
    }
    test_engine_depth(dir);
    test_engine_eq(dir);
    test_unplayable(dir);
    test_removed(dir);
    test_queue_under_radio(dir);
    test_long_cued(dir);
    test_seek_cued(dir);
    test_phantom_plays(dir);
    test_save_starting(dir);
    test_keys_while_starting(dir);
    test_empty_repeat(dir);
    test_plays_later(dir);
    test_warm_next(dir);
    test_rebuilt_library(dir);
    test_queue_shuffle(dir);
    char db[300], art[300], queue[300];
    snprintf(db, sizeof db, "%s/lib.db", dir);
    snprintf(art, sizeof art, "%s/art", dir);
    snprintf(queue, sizeof queue, "%s/queue.txt", dir);
    library_t *lib = library_open(db, art);
    CHECK(lib && library_scan(lib, music, NULL, NULL) == N);
    lib_list_t albums, tr;
    CHECK(library_list(lib, LIB_ALBUMS, 0, &albums) == 1);
    CHECK(library_list(lib, LIB_ALBUM_TRACKS, albums.ids[0], &tr) == N);
    int64_t *t = tr.ids;   /* t[0..5] = tracks 1..6 */

    /* row text: track lists show the length, not raw milliseconds; albums their name */
    char rm[256], rmeta[32];
    CHECK(library_row(lib, LIB_ALBUM_TRACKS, t[0], rm, sizeof rm, rmeta, sizeof rmeta) == 0 &&
          !strcmp(rm, "T1") && !strcmp(rmeta, "0:00"));
    CHECK(library_row(lib, LIB_SONGS, t[1], rm, sizeof rm, rmeta, sizeof rmeta) == 0 && !strcmp(rmeta, "0:00"));
    CHECK(library_row(lib, LIB_ALBUMS, albums.ids[0], rm, sizeof rm, rmeta, sizeof rmeta) == 0 &&
          !strcmp(rm, "Test Album"));

    /* Album artists: one; Artists: everyone credited, guests too, by name */
    lib_list_t aa, ar, ca, ct;
    CHECK(library_list(lib, LIB_ALBUM_ARTISTS, 0, &aa) == 1);
    CHECK(library_list(lib, LIB_ARTISTS, 0, &ar) == 3);
    char an[3][64] = {"", "", ""};
    for (int i = 0; i < ar.n && i < 3; i++) library_artist_name(lib, ar.ids[i], an[i], sizeof an[i]);
    CHECK(!strcmp(an[0], "Guest One") && !strcmp(an[1], "Guest Two") && !strcmp(an[2], "Test Artist"));
    if (ar.n == 3) {
        int na, nc;
        library_artist_counts(lib, ar.ids[0], &na, &nc);
        CHECK(na == 0 && nc == 1);
        CHECK(library_list(lib, LIB_CREDIT_ALBUMS, ar.ids[0], &ca) == 1 && ca.ids[0] == albums.ids[0]);
        CHECK(library_list_credit_tracks(lib, ar.ids[0], albums.ids[0], &ct) == 1 && ct.ids[0] == t[5]);
        library_list_free(&ct);
        CHECK(library_list_credit_tracks(lib, ar.ids[1], albums.ids[0], &ct) == 1 && ct.ids[0] == t[4]);
        library_list_free(&ct);
        CHECK(library_list_credit_tracks(lib, ar.ids[2], albums.ids[0], &ct) == N);   /* the main artist: all */
        library_list_free(&ct);
        library_list_free(&ca);
        CHECK(library_row(lib, LIB_ARTISTS, ar.ids[2], rm, sizeof rm, rmeta, sizeof rmeta) == 0 &&
              !strcmp(rm, "Test Artist") && !strcmp(rmeta, "1"));
    }
    library_list_free(&aa);
    library_list_free(&ar);

    /* smart playlists, on a library of their own (the plays here would change
     * the player's tests below) */
    {
        char db2[300], art2[300];
        snprintf(db2, sizeof db2, "%s/smart.db", dir);
        snprintf(art2, sizeof art2, "%s/art2", dir);
        library_t *sl = library_open(db2, art2);
        CHECK(sl && library_scan(sl, music, NULL, NULL) == N);
        lib_list_t al, st, sm;
        CHECK(library_list(sl, LIB_ALBUMS, 0, &al) == 1 && library_list(sl, LIB_ALBUM_TRACKS, al.ids[0], &st) == N);
        int64_t *u = st.ids, now = (int64_t)time(NULL);
        /* nothing played: every song is never played, by album; the others empty */
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_NEVER, &sm) == N && sm.ids[0] == u[0] && sm.ids[N - 1] == u[N - 1]);
        library_list_free(&sm);
        for (int k = LIB_SMART_REPEAT; k < LIB_SMART_N; k++) {
            CHECK(library_list(sl, LIB_SMART, k, &sm) == 0);
            library_list_free(&sm);
        }
        library_played(sl, u[0], 1, now);                 /* u0: skipped early twice */
        library_played(sl, u[0], 1, now);
        library_played(sl, u[1], 0, now - 3600);          /* u1: played 3 times this month, u2 once */
        library_played(sl, u[1], 0, now - 86400);
        library_played(sl, u[1], 0, now - 10 * 86400);
        library_played(sl, u[2], 0, now);
        library_played(sl, u[3], 0, now - 100 * 86400);   /* u3: last played 100 days ago */
        library_set_favourite(sl, u[4], 1);               /* u4: a favourite never played; u2 one played today */
        library_set_favourite(sl, u[2], 1);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_NEVER, &sm) == N - 4 && sm.ids[0] == u[4]);
        library_list_free(&sm);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_SKIPPED, &sm) == 1 && sm.ids[0] == u[0]);
        library_list_free(&sm);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_REPEAT, &sm) == 1 && sm.ids[0] == u[1]);
        library_list_free(&sm);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_NOT_HEARD, &sm) == 1 && sm.ids[0] == u[3]);
        library_list_free(&sm);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_FORGOTTEN, &sm) == 1 && sm.ids[0] == u[4]);
        library_list_free(&sm);
        /* plays more than a year old fall out of the log (and of On repeat's window anyway) */
        library_played(sl, u[5], 0, now - 400 * 86400);
        library_played(sl, u[5], 0, now - 399 * 86400);
        library_played(sl, u[5], 0, now);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_REPEAT, &sm) == 1 && sm.ids[0] == u[1]);
        library_list_free(&sm);
        /* On repeat: most plays first; a song no longer in the library left out,
         * however often it was played (its plays outlast it in the log) */
        library_played(sl, u[2], 0, now - 7200);          /* u2: twice this month, after u1's three */
        library_played(sl, 999999, 0, now);
        library_played(sl, 999999, 0, now);
        library_played(sl, 999999, 0, now);
        library_played(sl, 999999, 0, now);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_REPEAT, &sm) == 2 && sm.ids[0] == u[1] && sm.ids[1] == u[2]);
        library_list_free(&sm);
        /* Playlists' counts (library_smart_count) are the lists' lengths */
        for (int k = 1; k < LIB_SMART_N; k++) {
            int n = library_list(sl, LIB_SMART, k, &sm);
            library_list_free(&sm);
            CHECK(n >= 0 && library_smart_count(sl, k) == n);
        }
        CHECK(library_list(sl, LIB_SMART, 0, &sm) == -1 && library_list(sl, LIB_SMART, LIB_SMART_N, &sm) == -1);
        CHECK(!strcmp(library_smart_name(LIB_SMART_REPEAT), "On repeat") && !strcmp(library_smart_name(99), ""));
        library_close(sl);
        /* a library from before the play log (schema 5, no plays table): the
         * next open adds it, and plays are logged from then on */
        sqlite3 *raw = NULL;
        CHECK(sqlite3_open(db2, &raw) == SQLITE_OK &&
              sqlite3_exec(raw, "DROP TABLE plays; PRAGMA user_version=5;", NULL, NULL, NULL) == SQLITE_OK);
        sqlite3_close(raw);
        sl = library_open(db2, art2);
        CHECK(sl != NULL);
        library_played(sl, u[2], 0, now);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_REPEAT, &sm) == 0);   /* (one play logged: not yet) */
        library_list_free(&sm);
        library_played(sl, u[2], 0, now);
        CHECK(library_list(sl, LIB_SMART, LIB_SMART_REPEAT, &sm) == 1 && sm.ids[0] == u[2]);
        library_list_free(&sm);
        library_list_free(&st);
        library_list_free(&al);
        library_close(sl);
    }

    /* rescans: nothing changed (no rebuild), a file added, then removed again */
    CHECK(library_scan(lib, music, NULL, NULL) == N && library_scan_changes(lib) == 0);
    CHECK(library_list(lib, LIB_ARTISTS, 0, &ar) == 3);
    library_list_free(&ar);
    snprintf(path, sizeof path, "%s/%02d.flac", music, N + 1);
    CHECK(write_flac(path, N + 1) == 0);
    CHECK(library_scan(lib, music, NULL, NULL) == N + 1 && library_scan_changes(lib) == 1);
    unlink(path);
    CHECK(library_scan(lib, music, NULL, NULL) == N && library_scan_changes(lib) == 1);
    /* the music folder gone (renamed, card away): the library is kept */
    snprintf(path, sizeof path, "%s-renamed", music);
    CHECK(library_scan(lib, path, NULL, NULL) == -1);
    CHECK(library_list(lib, LIB_SONGS, 0, &ar) == N);
    library_list_free(&ar);
    CHECK(library_list(lib, LIB_ALBUMS, 0, &aa) == 1 && aa.ids[0] == albums.ids[0]);
    library_list_free(&aa);

    /* volume levelling: track gain, clipping held off, album gain from its tracks */
    CHECK(library_rg_gain(lib, t[0], 0) == 1.0f);                          /* not known yet */
    lib_rg_t rg = {2, -6.0f, 0.5f, 0, 0, 0};
    library_rg_store(lib, t[0], &rg);
    CHECK(fabsf(library_rg_gain(lib, t[0], 0) - 0.5012f) < 0.001f);         /* -6 dB */
    CHECK(fabsf(library_rg_gain(lib, t[0], 1) - 0.5012f) < 0.001f);         /* album not complete: the track's */
    rg.track_gain = 10.0f;
    library_rg_store(lib, t[0], &rg);
    CHECK(fabsf(library_rg_gain(lib, t[0], 0) - 2.0f) < 0.001f);            /* +10 dB, held to 1/peak */
    for (int i = 0; i < N; i++) {
        lib_rg_t r = {2, i == 0 ? -6.0f : -12.0f, 0.25f, 0, 0, 0};
        library_rg_store(lib, t[i], &r);
    }
    /* one track at -12 LUFS (gain -6), five at -6 LUFS (gain -12), all the same length:
     * the album's loudness is their mean energy, its gain -18 minus that */
    double album_lufs = 10.0 * log10((pow(10, -12.0 / 10) + 5 * pow(10, -6.0 / 10)) / 6.0);
    double want_db = -18.0 - album_lufs;
    CHECK(fabs(20 * log10(library_rg_gain(lib, t[0], 1)) - want_db) < 0.01);
    int done, total;
    library_rg_progress(lib, &done, &total);
    CHECK(done == N && total == N);
    rg = (lib_rg_t){1, -3.0f, 0.5f, 1, -8.0f, 0.9f};                          /* tagged album gain wins */
    library_rg_store(lib, t[1], &rg);
    CHECK(fabsf(20 * log10f(library_rg_gain(lib, t[1], 1)) + 8.0f) < 0.01f);
    /* a tagged gain past ±24 dB a library from before kept: none (a damaged
     * tag, as a scan takes it now); its album's gain from its tracks instead */
    rg = (lib_rg_t){1, -3.0f, 0.5f, 0, 0, 0};
    library_rg_store(lib, t[1], &rg);
    float from_tracks = library_rg_gain(lib, t[1], 1);
    rg = (lib_rg_t){1, -3.0f, 0.5f, 1, 1000.0f, 0};
    library_rg_store(lib, t[1], &rg);
    CHECK(library_rg_gain(lib, t[1], 1) == from_tracks && fabsf(from_tracks - 1.0f) > 0.01f);
    rg = (lib_rg_t){1, 1000.0f, 0, 0, 0, 0};
    library_rg_store(lib, t[1], &rg);
    CHECK(library_rg_gain(lib, t[1], 0) == 1.0f);                           /* the track's own: none */
    CHECK(library_rg_gain(lib, t[0], 1) == library_rg_gain(lib, t[0], 0));   /* (the album's not all known) */
    rg = (lib_rg_t){1, -24.0f, 0, 0, 0, 0};                                  /* (the limit: kept) */
    library_rg_store(lib, t[1], &rg);
    CHECK(fabsf(20 * log10f(library_rg_gain(lib, t[1], 0)) + 24.0f) < 0.01f);

    /* search: one list, the closest names first; case and accents ignored */
    lib_search_t sr;
    CHECK(library_search(lib, "tes alb", &sr) == 1 && sr.n_albums == 1 && sr.hits[0].tier == 5);   /* (loosely: nothing closer) */
    library_search_free(&sr);
    CHECK(library_search(lib, "test alb", &sr) == 1 && sr.n_albums == 1 && sr.hits[0].tier == 2);  /* "test" whole, "alb" being typed */
    library_search_free(&sr);
    CHECK(library_search(lib, "TEST art", &sr) > 0 && sr.n_artists == 1 && sr.n_albums == 0 && sr.n_songs == 0);
    library_search_free(&sr);
    CHECK(library_search(lib, "test", &sr) > 0 && sr.n_artists == 1 && sr.n_albums == 1 && sr.n_songs == 0 &&
          sr.hits[0].kind == LIB_HIT_ARTIST && sr.hits[1].kind == LIB_HIT_ALBUM);                 /* as close: the artist first */
    library_search_free(&sr);
    CHECK(library_search(lib, "art t3", &sr) == 1 && sr.n_songs == 1 && sr.songs[0] == t[2] && sr.hits[0].tier == 6);   /* the artist, and the song */
    library_search_free(&sr);
    CHECK(library_search(lib, "alb t3", &sr) == 1 && sr.n_songs == 1 && sr.songs[0] == t[2]);     /* the album, and the song */
    library_search_free(&sr);
    CHECK(library_search(lib, "T3", &sr) == 1 && sr.n_songs == 1 && sr.songs[0] == t[2] && sr.hits[0].tier == 1);
    library_search_free(&sr);
    CHECK(library_search(lib, "t", &sr) > 0 && sr.n_songs == N && sr.songs[0] == t[0]);           /* (T1...: in their order) */
    library_search_free(&sr);
    CHECK(library_search(lib, "guest", &sr) == 3 && sr.n_artists == 2 && sr.n_songs == 1 &&      /* guests are found too, */
          sr.songs[0] == t[4] && sr.hits[0].kind == LIB_HIT_ARTIST);                              /* and the song with one in its title, after them */
    library_search_free(&sr);
    CHECK(library_search(lib, "est", &sr) == 0);              /* not the start of a word */
    library_search_free(&sr);
    {   /* how close a name is to what was typed (library_search_tier) */
        const char *BMW = "Bob Marley & The Wailers";
#define TIER(name, artist, album, lw, ...) library_search_tier(name, artist, album, (const char *[]){__VA_ARGS__}, \
            (int)(sizeof((const char *[]){__VA_ARGS__}) / sizeof(char *)), lw)
        CHECK(TIER("Exodus", BMW, "Exodus", 0, "exodus") == 1);                          /* the name itself */
        CHECK(TIER("The Wailers", NULL, NULL, 0, "wailers") == 1);                       /* (a leading The passed over) */
        CHECK(TIER("Exodus (Live)", BMW, "Babylon by Bus", 0, "exodus") == 2);           /* starts with it */
        CHECK(TIER("IAM", NULL, NULL, 0, "i") == 2 && TIER("Death in Vegas", NULL, NULL, 0, "i") == 3);
        CHECK(TIER("In the Night", "Bauhaus", "Mask", 0, "in", "the") == 2);
        CHECK(TIER("Compton\'s In The House (Remix)", "N.W.A", "Straight Outta Compton", 0, "in", "the") == 3);   /* together */
        CHECK(TIER("The Beast in Me", "Johnny Cash", "American Recordings", 0, "in", "the") == 4);                   /* all, apart */
        CHECK(TIER("Mellon Collie And The Infinite Sadness", "The Smashing Pumpkins", NULL, 0, "in", "the") == 5);  /* "in": not a word of it */
        CHECK(TIER("Dave Matthews Band", NULL, NULL, 0, "dav", "mat") == 5 && TIER("Dave Matthews Band", NULL, NULL, 0, "dave", "mat") == 2);
        CHECK(TIER("Then Came You", "X", "Y", 0, "the") == 2 && TIER("Then Came You", "X", "Y", 1, "the") == 5);   /* a space after it: a whole word (so: loosely) */
        CHECK(TIER("Exodus", BMW, "Exodus", 0, "marley", "exodus") == 6);                /* the artist and the title */
        CHECK(TIER("Jamming", BMW, "Exodus", 0, "marley", "exodus") == 0);               /* (on Exodus: not for its album) */
        CHECK(TIER("Jamming", BMW, "Exodus", 0, "exodus", "jam") == 6);                  /* the album and the title */
        CHECK(TIER("Exodus", BMW, NULL, 0, "bob", "marley") == 0);                       /* an artist's name: not their albums */
        CHECK(TIER("I Shot The Sheriff", BMW, "Burnin", 0, "the", "wailers") == 0);      /* ...nor a song for its "the" */
        CHECK(TIER("Legend - The Best Of Bob Marley And The Wailers", BMW, NULL, 0, "bob", "marley") == 3);
        CHECK(TIER("Queen", "Queen", NULL, 0, "queen") == 1 && TIER("A Night at the Opera", "Queen", NULL, 0, "queen") == 0);
        CHECK(TIER("Ab\xc3\xa9" "c\xc3\xa9" "daire des cons", "Sa\xc3\xaf" "an Supa Crew", "KLR", 0, "abe") == 2);   /* accents */
        CHECK(TIER("Cha Cha Cha", "Abelardo Barroso", NULL, 0, "abe") == 0);
        CHECK(TIER("Bob Marley", NULL, NULL, 0, "marley", "exodus") == 0);               /* an artist: by the name alone */
#undef TIER
    }
    CHECK(library_search(lib, "", &sr) == 0);
    library_search_free(&sr);

    audio_output_t out;
    out_clock_create(&out);
    g_clock_out = out;
    out.write = counting_write;
    engine_t *eng = engine_new(&out);
    player_t *p = player_new(lib, eng);

    /* play next / add to queue / move / remove / clear (order logic) */
    player_play(p, t, N, 0);
    CHECK(cur_id(p) == t[0] && player_queue_len(p) == 5);
    player_play_next(p, &t[5], 1);                      /* 1 | 6 2 3 4 5 6 */
    CHECK(player_queue_at(p, 0) == t[5] && player_queue_len(p) == 6);
    int64_t two[] = {t[4], t[3]};
    player_add_to_queue(p, two, 2);                     /* 1 | 6 5 4 2 3 4 5 6 */
    CHECK(player_queue_at(p, 1) == t[4] && player_queue_at(p, 2) == t[3] && player_queue_at(p, 3) == t[1]);
    player_add_to_queue(p, &t[2], 1);                   /* after the ones already added */
    CHECK(player_queue_at(p, 3) == t[2] && player_queue_at(p, 4) == t[1]);
    player_play_next(p, &t[0], 1);                      /* in front of everything */
    CHECK(player_queue_at(p, 0) == t[0] && player_queue_at(p, 1) == t[5]);
    player_queue_move(p, 0, +1);
    CHECK(player_queue_at(p, 0) == t[5] && player_queue_at(p, 1) == t[0]);
    player_queue_remove(p, 1);
    CHECK(player_queue_at(p, 1) == t[4]);
    player_queue_clear(p);
    CHECK(player_queue_len(p) == 0);
    CHECK(player_next(p) == 0);                         /* the end: said so, nothing done */

    /* Clear queue takes the songs already played too: Repeat all, and a
     * shuffle's new round, brought them back */
    player_play(p, t, N, 2);
    player_set_repeat(p, REPEAT_ALL);
    player_queue_clear(p);
    CHECK(player_queue_len(p) == 0 && player_next(p) == 1 && cur_id(p) == t[2]);
    player_set_shuffle(p, 1);
    player_next(p);
    CHECK(cur_id(p) == t[2]);
    player_set_shuffle(p, 0);
    /* Prev on the first song with Repeat all: the last song (as Next goes
     * round from the last to the first), and on from there backwards */
    player_play(p, t, N, 0);
    player_prev(p);
    CHECK(cur_id(p) == t[N - 1] && player_queue_len(p) == 0);
    player_prev(p);
    CHECK(cur_id(p) == t[N - 2]);
    /* shuffled: the last of the play order (this cycle's), not of the album */
    player_set_shuffle(p, 1);
    player_play(p, t, N, 2);
    CHECK(cur_id(p) == t[2] && player_queue_len(p) == N - 1);
    int64_t last_id = player_queue_at(p, N - 2), next_to_last = player_queue_at(p, N - 3);
    player_prev(p);
    CHECK(cur_id(p) == last_id && player_queue_len(p) == 0);
    player_prev(p);
    CHECK(cur_id(p) == next_to_last);
    player_set_shuffle(p, 0);
    /* Repeat off: the first song's start, as before */
    player_set_repeat(p, REPEAT_OFF);
    player_play(p, t, N, 0);
    player_prev(p);
    CHECK(cur_id(p) == t[0] && player_queue_len(p) == N - 1);

    /* Add to queue after Previous: right after the current song when nothing
     * queued by hand is still to come (it went to where the player had been,
     * two songs on) */
    player_play(p, t, N, 0);
    player_next(p);
    player_next(p);
    player_next(p);
    CHECK(cur_id(p) == t[3]);
    player_prev(p);
    player_prev(p);
    CHECK(cur_id(p) == t[1]);
    player_add_to_queue(p, &t[5], 1);                   /* 2 | 6 3 4 5 6 */
    CHECK(player_queue_at(p, 0) == t[5] && player_queue_at(p, 1) == t[2]);
    /* with one queued by hand still to come: after it, as before */
    player_play(p, t, N, 2);
    player_add_to_queue(p, &t[0], 1);                   /* 3 | 1 4 5 6 */
    player_prev(p);
    CHECK(cur_id(p) == t[1]);
    player_add_to_queue(p, &t[5], 1);                   /* 2 | 3 1 6 4 5 6 */
    CHECK(player_queue_at(p, 0) == t[2] && player_queue_at(p, 1) == t[0] && player_queue_at(p, 2) == t[5] &&
          player_queue_at(p, 3) == t[3]);
    /* once those have played, going back before them: after the current song */
    player_next(p);
    player_next(p);
    player_next(p);
    CHECK(cur_id(p) == t[5]);
    player_prev(p);
    player_prev(p);
    CHECK(cur_id(p) == t[2]);
    player_add_to_queue(p, &t[4], 1);
    CHECK(player_queue_at(p, 0) == t[4] && player_queue_at(p, 1) == t[0]);
    /* and after repeat all has started the queue over */
    player_set_repeat(p, REPEAT_ALL);
    player_play(p, t, N, 4);
    player_add_to_queue(p, &t[0], 1);                   /* 5 | 1 6 */
    player_next(p);
    player_next(p);
    CHECK(cur_id(p) == t[5]);
    player_next(p);                                     /* (the last one: round to the first) */
    CHECK(cur_id(p) == t[0]);
    player_add_to_queue(p, &t[3], 1);
    CHECK(player_queue_at(p, 0) == t[3] && player_queue_at(p, 1) == t[1]);
    player_set_repeat(p, REPEAT_OFF);
    player_queue_clear(p);

    /* stop after this track: stops, and the next track is cued */
    player_play(p, t, N, 0);
    player_set_stop_after(p, 1);
    WAIT_FOR(p, !playing(p) && cur_id(p) == t[1], SLOW);
    CHECK(!playing(p) && cur_id(p) == t[1] && !player_stop_after(p));

    /* gapless: the player follows the engine to the next track */
    player_play(p, t, N, 2);
    WAIT_FOR(p, idx_of(p, t, N) >= 3, SLOW);          /* (on from the third: past it, if slow to look) */
    CHECK(idx_of(p, t, N) >= 3);

    /* repeat one: the same track again */
    player_set_repeat(p, REPEAT_ONE);
    player_play(p, t, N, 4);
    uint32_t s0 = player_seq(p);
    WAIT_FOR(p, player_seq(p) != s0, SLOW);
    CHECK(player_seq(p) != s0 && cur_id(p) == t[4] && playing(p));

    /* repeat all: the last track wraps to the first */
    player_set_repeat(p, REPEAT_ALL);
    player_play(p, t, N, 5);
    WAIT_FOR(p, idx_of(p, t, N) >= 0 && idx_of(p, t, N) < 5, SLOW);   /* (wrapped: the first, or past it) */
    CHECK(idx_of(p, t, N) >= 0 && idx_of(p, t, N) < 5 && player_repeat(p) == REPEAT_ALL);

    /* end of album with repeat all on one album: stops at its end (it wrapped
     * and played on); and with repeat one, at the end of the track */
    player_play(p, t, N, 5);
    player_set_sleep(p, PLAYER_SLEEP_END_ALBUM);
    WAIT_FOR(p, !playing(p), SLOW);
    CHECK(!playing(p) && player_sleep_minutes(p) == 0);
    player_set_repeat(p, REPEAT_ONE);
    player_play(p, t, N, 4);
    player_set_sleep(p, PLAYER_SLEEP_END_ALBUM);
    WAIT_FOR(p, !playing(p), SLOW);
    CHECK(!playing(p) && player_sleep_minutes(p) == 0);
    player_set_repeat(p, REPEAT_ALL);

    /* repeat off: the last track ends and playback stops */
    player_set_repeat(p, REPEAT_OFF);
    player_play(p, t, N, 5);
    WAIT_FOR(p, !playing(p), SLOW);
    t_sleep_ms(100);
    player_tick(p);
    CHECK(!playing(p) && cur_id(p) == t[5]);

    /* a podcast episode: from where it was left, the skip keys, its end; the queue kept */
    {
        char ep_path[300];
        snprintf(ep_path, sizeof ep_path, "%s/episode.flac", dir);
        CHECK(write_flac_long(ep_path, 90) == 0);
        player_set_repeat(p, REPEAT_OFF);
        player_play(p, t, N, 2);
        WAIT_FOR(p, playing(p), SLOW);
        player_episode_t ep = {0};
        snprintf(ep.show, sizeof ep.show, "The Show");
        snprintf(ep.title, sizeof ep.title, "Episode 7");
        snprintf(ep.path, sizeof ep.path, "%s", ep_path);
        ep.start_ms = 40000;
        player_episode_play(p, &ep);
        player_now_t n;
        uint64_t t_start = mono_ms_now();
        WAIT_FOR(p, (player_now(p, &n), n.pos_ms >= 40000 && n.len_ms > 0 && n.playing), SLOW);
        player_now(p, &n);
        CHECK(n.podcast && !n.podcast_stream && !strcmp(n.track.title, "Episode 7") && !strcmp(n.track.artist, "The Show"));
        /* from 40 s on, by no more than the time that's passed (and a little) */
        uint32_t late = (uint32_t)(mono_ms_now() - t_start) + 500;
        if (!(n.pos_ms >= 40000 && n.pos_ms < 40000 + late && n.len_ms >= 89000 && n.len_ms <= 91000))
            fprintf(stderr, "episode pos %u len %u (%u ms on)\n", n.pos_ms, n.len_ms, late);
        CHECK(n.pos_ms >= 40000 && n.pos_ms < 40000 + late && n.len_ms >= 89000 && n.len_ms <= 91000);
        /* the skip keys: 30 s on, 15 s back, from where it was (and what's played since;
         * 100 ms either way: the player's reading of where it was, a moment apart) */
        uint32_t before = now_pos(p);
        uint64_t t_skip = mono_ms_now();
        player_next(p);                                   /* +30 s */
        WAIT_FOR(p, now_pos(p) + 100 >= before + 30000, SLOW);
        uint32_t after = now_pos(p), since = (uint32_t)(mono_ms_now() - t_skip) + 500;
        if (!(after + 100 >= before + 30000 && after < before + 30000 + since)) fprintf(stderr, "next: %u -> %u\n", before, after);
        CHECK(after + 100 >= before + 30000 && after < before + 30000 + since);
        before = after;
        t_skip = mono_ms_now();
        player_prev(p);                                   /* -15 s */
        WAIT_FOR(p, now_pos(p) < before, SLOW);
        after = now_pos(p);
        since = (uint32_t)(mono_ms_now() - t_skip) + 500;
        if (!(after + 15100 >= before && after + 15000 < before + since)) fprintf(stderr, "prev: %u -> %u\n", before, after);
        CHECK(after + 15100 >= before && after + 15000 < before + since);
        uint32_t pos = 0, len = 0;
        CHECK(player_episode(p, &pos, &len) != NULL && pos + 15100 >= before && len >= 89000);
        player_toggle_pause(p);                           /* paused: it stays */
        WAIT_FOR(p, !playing(p), SLOW);
        CHECK(!playing(p) && player_episode(p, NULL, NULL) && !player_episode_ended(p));
        /* to its end: said once, then cued from the start */
        player_seek_by(p, 31000);
        player_toggle_pause(p);
        WAIT_FOR(p, player_episode(p, NULL, NULL) && !playing(p) && now_pos(p) == 0, SLOW);
        CHECK(player_episode_ended(p) && !player_episode_ended(p));
        CHECK(player_episode(p, &pos, NULL) && pos == 0);
        /* music again: the episode is left, the queue cued where it was */
        player_toggle_pause(p);                           /* (first: it plays again, from the start) */
        WAIT_FOR(p, playing(p), SLOW);
        CHECK(playing(p) && now_pos(p) < 5000);
        player_play(p, t, N, 1);
        player_now(p, &n);
        CHECK(!n.podcast && cur_id(p) == t[1] && !player_episode(p, NULL, NULL));
        /* faster: about 3 s of it in 2 s; music as it is again after */
        player_set_speed(p, 150);
        ep.start_ms = 10000;
        player_episode_play(p, &ep);
        WAIT_FOR(p, (player_now(p, &n), n.playing && n.pos_ms >= 10000), SLOW);
        /* about 1.5 s of it for each second that passes: measured up to three
         * times (a busy computer can hold the playback thread up for a while) */
        int fast = 0;
        for (int a = 0; a < 3 && !fast; a++) {
            player_tick(p);
            uint32_t p0 = now_pos(p);
            uint64_t w0 = mono_ms_now();
            t_sleep_ms(1000);
            player_tick(p);
            double r = (double)(now_pos(p) - p0) / (double)(mono_ms_now() - w0);
            fast = r >= 1.3 && r <= 1.7;
            if (!fast) fprintf(stderr, "at 1.5x: %.2fx\n", r);
        }
        CHECK(fast);
        CHECK(player_speed(p) == 150);
        player_play(p, t, N, 1);                          /* music: not sped up */
        WAIT_FOR(p, playing(p), SLOW);
        int normal = 0;                                   /* (a slow computer only makes it slower) */
        for (int a = 0; a < 5 && !normal; a++) {
            player_tick(p);
            int64_t id0 = cur_id(p);
            uint32_t p0 = now_pos(p);
            uint64_t w0 = mono_ms_now();
            t_sleep_ms(120);
            player_tick(p);
            if (cur_id(p) != id0 || !playing(p)) continue;   /* (the 0.3 s track ended meanwhile) */
            double r = (double)(now_pos(p) - p0) / (double)(mono_ms_now() - w0);
            normal = r <= 1.2;
            if (!normal) fprintf(stderr, "music after an episode at 1.5x: %.2fx\n", r);
        }
        CHECK(normal);
        player_set_speed(p, 100);
        /* the radio leaves an episode too, and an episode the radio */
        player_episode_play(p, &ep);
        radio_station_t rs = {"A station", "http://127.0.0.1:9/none", "", "", ""};
        player_radio_play(p, &rs, 1, 0);
        CHECK(!player_episode(p, NULL, NULL) && player_radio(p));
        player_episode_play(p, &ep);
        CHECK(player_episode(p, NULL, NULL) && !player_radio(p));

        /* a streamed episode that can't be started says why (it showed as
         * stopped, nothing more): no network; with one, played again, the
         * server not reached, or not one it plays (an address with no
         * server's name in it: it fails at once, with FFmpeg as without) */
        CHECK(player_stream_why(1, DECODER_WHY_NET) == PLAYER_STREAM_NO_NET &&
              player_stream_why(1, 0) == PLAYER_STREAM_NO_NET &&
              player_stream_why(0, DECODER_WHY_NET) == PLAYER_STREAM_UNREACHABLE &&
              player_stream_why(0, DECODER_WHY_REFUSED) == PLAYER_STREAM_REFUSED &&
              player_stream_why(0, 0) == PLAYER_STREAM_FAILED && player_stream_why(0, DECODER_WHY_MEMORY) == PLAYER_STREAM_FAILED);
        /* ...and one that waits for its server says so: while it's opened,
         * and while it plays with a read that has waited; not paused or stopped */
        CHECK(player_stream_waiting(0, 1, 0) && player_stream_waiting(0, 1, 1) && player_stream_waiting(1, 0, 1) &&
              !player_stream_waiting(1, 0, 0) && !player_stream_waiting(0, 0, 1) && !player_stream_waiting(0, 0, 0));
        player_episode_t se = {0};
        snprintf(se.show, sizeof se.show, "The Show");
        snprintf(se.title, sizeof se.title, "Episode 8");
        snprintf(se.path, sizeof se.path, "http://:0/episode-8.mp3");
        player_radio_net(p, 0);
        player_episode_play(p, &se);
        WAIT_FOR(p, (player_now(p, &n), n.podcast_failed), SLOW);
        CHECK(n.podcast && n.podcast_stream && !n.playing && n.podcast_failed == PLAYER_STREAM_NO_NET && !n.podcast_waiting);
        unsigned fails = n.podcast_fail_seq;
        player_radio_net(p, 1);
        player_toggle_pause(p);                           /* (Play: tried again) */
        player_now(p, &n);
        CHECK(n.podcast && !n.podcast_failed);
        WAIT_FOR(p, (player_now(p, &n), n.podcast_failed), SLOW);
        CHECK(!n.playing && (n.podcast_failed == PLAYER_STREAM_UNREACHABLE || n.podcast_failed == PLAYER_STREAM_FAILED) &&
              n.podcast_fail_seq == fails + 1);
        /* a downloaded one that can't be played: as before (it stays cued) */
        player_episode_t de = se;
        snprintf(de.path, sizeof de.path, "%s/no-such-episode.mp3", dir);
        player_episode_play(p, &de);
        WAIT_FOR(p, 0, 300);
        player_now(p, &n);
        CHECK(n.podcast && !n.podcast_stream && !n.playing && !n.podcast_failed && !n.podcast_waiting);
        player_play(p, t, N, 0);
        player_now(p, &n);
        CHECK(!n.podcast && !n.podcast_failed);
    }

    test_radio_net(p, music);

    /* very short tracks and no tick from the UI meanwhile (busy): the engine
     * goes on through all of them by itself, gapless, and stops once, at the
     * end (with only the next one lined up, it stopped after that) */
    {
        player_play(p, t, N, 0);
        eng_status_t before, after;
        engine_status(eng, &before);
        WAIT_UNTIL((engine_status(eng, &after), after.stop_seq != before.stop_seq));   /* six 0.3 s tracks */
        t_sleep_ms(300);                                    /* (and nothing after) */
        engine_status(eng, &after);
        CHECK(after.track_id == t[5] && after.stop_seq == before.stop_seq + 1 && after.ended && !after.error);
        player_tick(p);
        CHECK(cur_id(p) == t[5]);

        /* a skip before the tick has caught up: past the track that plays
         * now, not the one the player last saw */
        player_play(p, t, N, 0);
        WAIT_UNTIL((engine_status(eng, &after), after.track_id == t[1] || after.track_id == t[2] || after.track_id == t[3]));
        engine_status(eng, &after);
        int k = 0;
        while (k < N - 1 && t[k] != after.track_id) k++;
        player_next(p);
        int nk = idx_of(p, t, N);                         /* (the engine may have gone on as it was asked) */
        CHECK(k >= 1 && k < N - 1 && (nk == k + 1 || (k + 2 < N && nk == k + 2)));
        WAIT_FOR(p, !playing(p), SLOW);
    }

    /* a damaged next track: skipped, not the end of the queue */
    {
        char bad[320];
        snprintf(bad, sizeof bad, "%s/04.flac", music);
        FILE *f = fopen(bad, "wb");
        CHECK(f && fwrite("not a flac file", 1, 15, f) == 15);
        if (f) fclose(f);
        player_set_repeat(p, REPEAT_OFF);
        player_now_t n0, n1;
        player_now(p, &n0);
        player_play(p, t, N, 2);                          /* 03, then 04 (damaged), 05 */
        WAIT_FOR(p, idx_of(p, t, N) >= 4, SLOW);          /* (05, or 06 after it) */
        CHECK(idx_of(p, t, N) >= 4);
        player_now(p, &n1);                               /* passed over, and said which (for the screen) */
        CHECK(n1.fail_seq == n0.fail_seq + 1 && n1.fail_track == t[3] && !n1.fail_output && !n1.fail_all);
        /* nothing in the queue playable (repeat on: it would go round for ever): stopped, and said so */
        player_set_repeat(p, REPEAT_ALL);
        player_play(p, &t[3], 1, 0);
        WAIT_FOR(p, (player_now(p, &n1), n1.fail_all), SLOW);
        CHECK(n1.fail_all && !playing(p));
        player_set_repeat(p, REPEAT_OFF);
        /* repeat off: a queue none of which plays is said as that too (its last
         * one was said as "skipped"), and a last one that fails after others
         * played is said as stopping there */
        unsigned seq = n1.fail_seq;
        player_play(p, &t[3], 1, 0);
        WAIT_FOR(p, (player_now(p, &n1), n1.fail_seq != seq), SLOW);
        CHECK(n1.fail_all && !n1.fail_end && !playing(p));
        seq = n1.fail_seq;
        player_play(p, &t[2], 2, 0);                      /* 03 plays, then 04 (damaged), the end */
        WAIT_FOR(p, (player_now(p, &n1), n1.fail_seq != seq), SLOW);
        WAIT_FOR(p, !playing(p), SLOW);
        player_now(p, &n1);
        CHECK(!n1.fail_all && n1.fail_end && n1.fail_track == t[3]);
        CHECK(write_flac(bad, 4) == 0);                   /* (as it was, for what follows) */
    }

    /* saved queue: restored paused on the same track, with the same queue */
    player_play(p, t, N, 1);
    player_play_next(p, &t[5], 1);
    player_pause(p, 1);
    CHECK(player_save(p, queue) == 0);
    player_t *q = player_new(lib, eng);
    CHECK(player_restore(q, queue) == 0);
    CHECK(cur_id(q) == t[1]);
    CHECK(!playing(q));
    CHECK(player_queue_len(q) == player_queue_len(p));
    if (player_queue_len(q) != player_queue_len(p))
        fprintf(stderr, "queue: restored %d, saved %d\n", player_queue_len(q), player_queue_len(p));
    CHECK(player_queue_at(q, 0) == t[5]);
    player_free(q);
    /* saved again with the queue as it was: queue.txt isn't written again (no
     * file replaced every 10 s for a power cut to catch half way); the position
     * goes to queue.txt.pos, written in place, and a restore takes it from
     * there when it's for the same track */
    {
        char posf[340], qtmp[340];
        struct stat q0, q1;
        audio_output_t out2;                         /* (an engine of its own: nothing playing on it) */
        out_null_stats_t st2;
        out_null_create(&out2, &st2);
        engine_t *eng2 = engine_new(&out2);
        snprintf(posf, sizeof posf, "%s.pos", queue);
        snprintf(qtmp, sizeof qtmp, "%s.tmp", queue);
        struct timeval was[2] = {{1000000000, 0}, {1000000000, 0}};
        CHECK(utimes(queue, was) == 0 && stat(queue, &q0) == 0 && access(posf, F_OK) == 0);
        CHECK(player_save(p, queue) == 0 && stat(queue, &q1) == 0);
        CHECK(q0.st_mtime == q1.st_mtime && q0.st_ino == q1.st_ino && access(qtmp, F_OK) != 0);
        FILE *pf = fopen(posf, "r+");
        char rec[64];
        memset(rec, ' ', sizeof rec);
        int k = snprintf(rec, sizeof rec, "fathom-pos %lld %u", (long long)t[1], 4321u);
        rec[k] = ' ';
        rec[63] = '\n';
        CHECK(pf && fwrite(rec, 1, sizeof rec, pf) == sizeof rec);
        if (pf) fclose(pf);
        player_now_t rn;
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[1]);
        player_now(q, &rn);
        CHECK(rn.pos_ms == 4321);
        player_free(q);
        /* ...another track's position is not this one's */
        pf = fopen(posf, "r+");
        k = snprintf(rec, sizeof rec, "fathom-pos %lld %u", (long long)t[4], 9999u);
        rec[k] = ' ';
        CHECK(pf && fwrite(rec, 1, sizeof rec, pf) == sizeof rec);
        if (pf) fclose(pf);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0);
        player_now(q, &rn);
        CHECK(rn.pos_ms != 9999);
        player_free(q);
        engine_free(eng2);
        /* the queue changed: written again */
        player_queue_clear(p);
        CHECK(player_save(p, queue) == 0 && stat(queue, &q1) == 0 && q1.st_mtime != q0.st_mtime);
    }
    /* Every 10 s while playing (player_save_place): the queue's hash only when it
     * was changed (QCHANGED), the place written on a thread of its own. Each kind
     * of change is written at the next save, not only at the hash's once a minute;
     * with none, queue.txt stays as it is and the record follows. */
    {
        char posf[340];
        struct stat q0, q1;
        struct timeval was[2] = {{1000000000, 0}, {1000000000, 0}};
        unsigned ms = 0;
        snprintf(posf, sizeof posf, "%s.pos", queue);
        player_set_shuffle(p, 0);
        player_set_repeat(p, REPEAT_OFF);
        player_play(p, t, N, 0);
        player_pause(p, 1);
        CHECK(player_save(p, queue) == 0);
        for (int k = 0; k < 8; k++) {             /* (more than HASH_EVERY saves: none rewrites it) */
            CHECK(utimes(queue, was) == 0 && stat(queue, &q0) == 0);
            CHECK(player_save_place(p, queue) == 0);
            player_save_flush();
            CHECK(stat(queue, &q1) == 0 && q1.st_mtime == q0.st_mtime && pos_record(queue, &ms) == t[0]);
        }
        /* The place that hasn't moved isn't written again either (the radio or an
         * episode on: the queue's place stays put, and the same record was written
         * and synced to the card every 10 s while they played); one that moved is. */
        for (int k = 0; k < 3; k++) {
            CHECK(utimes(posf, was) == 0 && stat(posf, &q0) == 0);
            CHECK(player_save_place(p, queue) == 0);
            player_save_flush();
            CHECK(stat(posf, &q1) == 0 && q1.st_mtime == q0.st_mtime && pos_record(queue, &ms) == t[0]);
        }
        player_next(p);                           /* (another track: its record, the queue as it was) */
        WAIT_FOR(p, cur_id(p) == t[1], SLOW);
        player_pause(p, 1);
        CHECK(utimes(queue, was) == 0 && stat(queue, &q0) == 0);
        CHECK(player_save_place(p, queue) == 0);
        player_save_flush();
        CHECK(stat(queue, &q1) == 0 && q1.st_mtime == q0.st_mtime && pos_record(queue, &ms) == t[1]);
        CHECK(stat(posf, &q1) == 0 && q1.st_mtime != was[0].tv_sec);
        static const char *const WHAT[] = {"repeat", "play next", "move", "remove", "shuffle", "clear", "a new queue"};
        for (int c = 0; c < 7; c++) {
            if (c == 2) CHECK(player_queue_len(p) >= 2);   /* (something to move) */
            CHECK(player_save_place(p, queue) == 0);   /* (as saved: the place only) */
            player_save_flush();
            CHECK(utimes(queue, was) == 0 && stat(queue, &q0) == 0);
            switch (c) {
            case 0: player_set_repeat(p, REPEAT_ALL); break;
            case 1: player_play_next(p, &t[5], 1); break;
            case 2: player_queue_move(p, 0, 1); break;
            case 3: player_queue_remove(p, 0); break;
            case 4: player_set_shuffle(p, 1); break;   /* (on and off again would be the same queue: nothing to write) */
            case 5: player_queue_clear(p); break;
            case 6: player_play(p, t, N, 2); player_pause(p, 1); break;
            }
            CHECK(player_save_place(p, queue) == 0);
            player_save_flush();
            int rewritten = stat(queue, &q1) == 0 && q1.st_mtime != q0.st_mtime;
            CHECK(rewritten);
            if (!rewritten) fprintf(stderr, "queue: not written again after %s\n", WHAT[c]);
        }
        player_set_shuffle(p, 0);
        player_set_repeat(p, REPEAT_OFF);
        /* a new queue written by the writer's thread is the file a player writing it
         * here writes (another player, the same queue, saved for the first time) */
        char direct[400], text_a[4096], text_b[4096];
        snprintf(direct, sizeof direct, "%s.direct", queue);
        audio_output_t out3;
        out_null_stats_t st3;
        out_null_create(&out3, &st3);
        engine_t *eng3 = engine_new(&out3);
        player_t *q2 = player_new(lib, eng3);
        player_play(p, t, N, 1);
        player_play_next(p, &t[5], 1);
        player_pause(p, 1);
        player_play(q2, t, N, 1);
        player_play_next(q2, &t[5], 1);
        player_pause(q2, 1);
        CHECK(player_save_place(p, queue) == 0);
        player_save_flush();
        CHECK(player_save(q2, direct) == 0);
        slurp(queue, text_a, sizeof text_a);
        slurp(direct, text_b, sizeof text_b);
        char *pa = strstr(text_a, "\nctx"), *pb = strstr(text_b, "\nctx");   /* (from the songs on: the place may differ by a moment) */
        CHECK(pa && pb && !strcmp(pa, pb) && !strncmp(text_a, "fathom-queue 1\nshuffle 0\nrepeat 0\npos 1", 38));
        if (!pa || !pb || strcmp(pa, pb)) fprintf(stderr, "queue: written later\n%s\nwritten here\n%s\n", text_a, text_b);
        unlink(direct);
        char dpos[420];
        snprintf(dpos, sizeof dpos, "%s.pos", direct);
        unlink(dpos);
        player_free(q2);
        engine_free(eng3);
        /* stopping waits for the writer: a new queue handed to it and held there, a save as
         * when stopping returns only once that queue is on the card (it used to return at
         * once, the queue "unchanged" as soon as it was handed over: a stop then lost it) */
        player_play(p, t, N - 1, 2);              /* (a queue unlike the next block's, which writes its own whole) */
        player_pause(p, 1);
        player_test_writer_hold(1);
        CHECK(player_save_place(p, queue) == 0);
        pthread_t rel;
        CHECK(pthread_create(&rel, NULL, writer_release_later, NULL) == 0);
        CHECK(player_save(p, queue) == 0);
        slurp(queue, text_a, sizeof text_a);
        CHECK(strstr(text_a, "\npos 2\n") != NULL);
        pthread_join(rel, NULL);
    }
    /* The place in the queue is in the record too (fathom-pos ID MS POS
     * USER_END), so a track change writes 64 bytes in place, not queue.txt
     * again (600 KB for a shuffle of 50,000, at every track). */
    {
        char posf[340], qtmp[340], text[2048], rec[80], keep_q[2048], keep_pos[80];
        struct stat q0, q1;
        struct timeval was[2] = {{1000000000, 0}, {1000000000, 0}};
        audio_output_t out2;
        out_null_stats_t st2;
        out_null_create(&out2, &st2);
        engine_t *eng2 = engine_new(&out2);
        player_now_t rn;
        unsigned ms = 0;
        snprintf(posf, sizeof posf, "%s.pos", queue);
        snprintf(qtmp, sizeof qtmp, "%s.tmp", queue);
        player_set_shuffle(p, 0);
        player_set_repeat(p, REPEAT_OFF);

        /* an album from its fourth track: written whole, its order (the
         * context's own) as a word, not six numbers */
        player_play(p, t, N, 3);
        player_pause(p, 1);
        CHECK(player_save(p, queue) == 0);
        slurp(queue, text, sizeof text);
        CHECK(strstr(text, "\npos 3\nuser_end 4\n") && strstr(text, "\norder identity\n"));
        CHECK(pos_record(queue, &ms) == t[3]);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[3] && player_queue_len(q) == 2 && player_queue_at(q, 0) == t[4]);
        player_free(q);

        /* the same album from the top: the same queue, so only the record is
         * written; a restore takes the track, the position and where the
         * hand-queued part ends from it (queue.txt still says the fourth) */
        CHECK(utimes(queue, was) == 0 && stat(queue, &q0) == 0);
        player_play(p, t, N, 0);
        player_pause(p, 1);
        CHECK(player_save(p, queue) == 0 && stat(queue, &q1) == 0);
        CHECK(q0.st_mtime == q1.st_mtime && q0.st_ino == q1.st_ino && access(qtmp, F_OK) != 0);
        slurp(posf, rec, sizeof rec);
        int rpos = -1, rend = -1;
        long long rid = -1;
        CHECK(sscanf(rec, "fathom-pos %lld %u %d %d", &rid, &ms, &rpos, &rend) == 4 && rid == t[0] && rpos == 0 && rend == 1);
        CHECK(strlen(rec) == 64);
        snprintf(rec, sizeof rec, "fathom-pos %lld 2500 0 1", (long long)t[0]);
        put_pos(queue, rec);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[0] && player_queue_len(q) == 5);
        player_now(q, &rn);
        CHECK(rn.pos_ms == 2500 && rn.index == 0);
        player_add_to_queue(q, &t[5], 1);                 /* (right after it: nothing was queued by hand) */
        CHECK(player_queue_at(q, 0) == t[5]);
        player_free(q);
        /* Next twice (paused): the same again, and restored on the third track */
        player_next(p);
        player_next(p);
        CHECK(cur_id(p) == t[2]);
        CHECK(player_save(p, queue) == 0 && stat(queue, &q1) == 0);
        CHECK(q0.st_mtime == q1.st_mtime && q0.st_ino == q1.st_ino && access(qtmp, F_OK) != 0);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[2] && player_queue_len(q) == 3 && player_queue_at(q, 0) == t[3]);
        /* ...and saved from there, the restored player writes only the record too */
        CHECK(player_save(q, queue) == 0 && stat(queue, &q1) == 0 && q0.st_mtime == q1.st_mtime && q0.st_ino == q1.st_ino);
        player_free(q);

        /* a record naming a track that isn't at that place in this queue (another
         * queue's, or damaged): left alone, the place and position are queue.txt's */
        static const char *const stray[] = {
            "fathom-pos %lld 9999 1 2",       /* the fifth track isn't second */
            "fathom-pos %lld 9999 99 100",    /* past the end */
            "fathom-pos %lld 9999 -1 0",
        };
        for (int k = 0; k < 3; k++) {
            snprintf(rec, sizeof rec, stray[k], (long long)t[4]);
            put_pos(queue, rec);
            q = player_new(lib, eng2);
            CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[3]);
            player_now(q, &rn);
            CHECK(rn.pos_ms != 9999 && rn.index == 3);
            player_free(q);
        }
        snprintf(rec, sizeof rec, "fathom-pos %lld 9999 1 2", (long long)t[3]);   /* queue.txt's track, at a place it isn't */
        put_pos(queue, rec);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[3]);
        player_now(q, &rn);
        CHECK(rn.pos_ms != 9999);
        player_free(q);
        /* a record whose hand-queued end is past the queue's: held to its end */
        snprintf(rec, sizeof rec, "fathom-pos %lld 100 2 999", (long long)t[2]);
        put_pos(queue, rec);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[2]);
        player_add_to_queue(q, &t[0], 1);
        CHECK(player_queue_len(q) == 4 && player_queue_at(q, 3) == t[0]);
        player_free(q);

        /* files from before: queue.txt with its order as numbers and no
         * record; then with a record of the old kind (the position only) */
        slurp(queue, keep_q, sizeof keep_q);
        slurp(posf, keep_pos, sizeof keep_pos);
        int k = snprintf(text, sizeof text, "fathom-queue 1\nshuffle 0\nrepeat 2\npos 2\nuser_end 4\nposition_ms 1234\nctx %d", N);
        for (int i = 0; i < N; i++) k += snprintf(text + k, sizeof text - (size_t)k, " %lld", (long long)t[i]);
        snprintf(text + k, sizeof text - (size_t)k, "\norder 6 0 1 5 2 3 4\n");   /* T1 T2 | T6 T3 T4 T5 */
        spit(queue, text);
        unlink(posf);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[5] && player_repeat(q) == REPEAT_ONE);
        player_now(q, &rn);
        CHECK(rn.pos_ms == 1234 && rn.index == 2 && player_queue_len(q) == 3 && player_queue_at(q, 0) == t[2]);
        player_add_to_queue(q, &t[0], 1);                 /* (after the one queued by hand: user_end 4) */
        CHECK(player_queue_at(q, 1) == t[0]);
        player_free(q);
        snprintf(rec, sizeof rec, "fathom-pos %lld 777", (long long)t[5]);
        put_pos(queue, rec);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[5]);
        player_now(q, &rn);
        CHECK(rn.pos_ms == 777 && rn.index == 2);
        player_free(q);
        snprintf(rec, sizeof rec, "fathom-pos %lld 777", (long long)t[1]);   /* another track's */
        put_pos(queue, rec);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[5]);
        player_now(q, &rn);
        CHECK(rn.pos_ms == 1234);
        /* ...and a save from there leaves the old queue.txt as it is: the record only */
        CHECK(utimes(queue, was) == 0 && stat(queue, &q0) == 0);
        player_next(q);
        CHECK(cur_id(q) == t[2] && player_save(q, queue) == 0 && stat(queue, &q1) == 0);
        CHECK(q0.st_mtime == q1.st_mtime && q0.st_ino == q1.st_ino);
        player_free(q);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[2] && player_queue_len(q) == 2);
        player_free(q);
        /* a queue.txt that isn't one: nothing restored, as before */
        spit(queue, "fathom-queue 1\nshuffle 0\nrepeat 0\npos 0\nuser_end 1\nposition_ms 0\nctx 2 1 2\norder some\n");
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) != 0);
        player_free(q);
        spit(queue, keep_q);
        spit(posf, keep_pos);

        /* A cut between the two writes of a save that changes the queue.
         * queue.txt new, the record still the old queue's: its place isn't
         * in the new queue (or isn't that track there), so the new queue
         * is restored where queue.txt says */
        player_play(p, t, N, 4);                          /* the old queue: the album, on its fifth track */
        player_pause(p, 1);
        CHECK(player_save(p, queue) == 0);
        slurp(queue, keep_q, sizeof keep_q);
        slurp(posf, keep_pos, sizeof keep_pos);
        int64_t rev[3] = {t[3], t[2], t[1]};
        player_play(p, rev, 3, 1);                        /* the new one: three tracks, on its second */
        player_pause(p, 1);
        CHECK(player_save(p, queue) == 0);
        spit(posf, keep_pos);                             /* (the record's write never happened) */
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[2] && player_queue_len(q) == 1 && player_queue_at(q, 0) == t[1]);
        player_free(q);
        /* ...an old record that does fit the new queue (the same track at the
         * same place): there, a place that exists */
        snprintf(rec, sizeof rec, "fathom-pos %lld 3000 0 1", (long long)t[3]);
        put_pos(queue, rec);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[3] && player_queue_len(q) == 2);
        player_free(q);
        /* the other way round (the record new, queue.txt still the old
         * queue): the old queue, where it was when queue.txt was last
         * written whole (on its fourth track: going to the fifth wrote the
         * record only) */
        CHECK(player_save(p, queue) == 0);                /* (the record: the new queue's second track) */
        spit(queue, keep_q);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[3] && player_queue_len(q) == 2);
        player_free(q);
        /* no record at all (lost, or a first save cut before it): queue.txt alone */
        unlink(posf);
        q = player_new(lib, eng2);
        CHECK(player_restore(q, queue) == 0 && cur_id(q) == t[3]);
        player_free(q);
        engine_free(eng2);
        player_play(p, t, N, 0);                          /* (and a queue.txt that is p's again) */
        player_pause(p, 1);
        player_set_repeat(p, REPEAT_ALL);
        CHECK(player_save(p, queue) == 0);
        player_set_repeat(p, REPEAT_OFF);
    }

    /* your own playlists: written relative to their folder, read back, kept by a rescan */
    char pldir[300], plfile[400];
    snprintf(pldir, sizeof pldir, "%s/playlists", dir);
    library_set_playlist_dir(lib, pldir);
    int64_t pl = library_playlist_create(lib, "My List");
    CHECK(pl > 0 && library_playlist_writable(lib, pl));
    int64_t three[] = {t[2], t[0], t[4]};
    CHECK(library_playlist_add(lib, pl, three, 3) == 0);
    snprintf(plfile, sizeof plfile, "%s/My List.m3u8", pldir);
    m3u_t m;
    CHECK(m3u_read(plfile, &m) == 0 && m.n == 3 && !strcmp(m.name, "My List"));
    lib_track_t lt;
    if (m.n == 3 && library_track(lib, t[2], &lt) == 0) CHECK(!strcmp(m.paths[0], lt.path));
    CHECK(m.n == 3 && m.infos[0] && strstr(m.infos[0], "T3"));
    m3u_free(&m);
    CHECK(library_scan(lib, music, NULL, NULL) == N);       /* the rescan keeps it, editable */
    lib_list_t pls, items;
    CHECK(library_list(lib, LIB_PLAYLISTS, 0, &pls) == 1);
    CHECK(pls.n == 1 && library_playlist_writable(lib, pls.ids[0]));
    CHECK(pls.n == 1 && library_list(lib, LIB_PLAYLIST_TRACKS, pls.ids[0], &items) == 3);
    library_list_free(&items);
    if (pls.n == 1) {
        pl = pls.ids[0];
        CHECK(library_playlist_move(lib, pl, 0, +1) == 0);    /* T1 T3 T5 */
        CHECK(library_playlist_remove_track(lib, pl, 2, t[0]) == 1);   /* (not the song there: nothing removed) */
        CHECK(library_list(lib, LIB_PLAYLIST_TRACKS, pl, &items) == 3);
        library_list_free(&items);
        CHECK(library_playlist_remove_track(lib, pl, 2, t[4]) == 0);   /* T1 T3 */
        CHECK(library_list(lib, LIB_PLAYLIST_TRACKS, pl, &items) == 2 && items.ids[0] == t[0] && items.ids[1] == t[2]);
        library_list_free(&items);
        {   /* entries not in the library that it hasn't noted (just after the schema-11
             * upgrade, before a scan): its file can't be written, so an edit is refused
             * before it changes the rows (made, the next scan undid it) */
            int64_t one[] = {t[1]};
            CHECK(t_db_exec(db, "UPDATE playlists SET nmissing=1") == 0);
            CHECK(library_playlist_add(lib, pl, one, 1) != 0 && library_playlist_remove(lib, pl, 0) != 0 &&
                  library_playlist_move(lib, pl, 0, +1) != 0 && library_playlist_rename(lib, pl, "Other") != 0);
            CHECK(library_list(lib, LIB_PLAYLIST_TRACKS, pl, &items) == 2 && items.ids[0] == t[0] && items.ids[1] == t[2]);
            library_list_free(&items);
            CHECK(t_db_exec(db, "UPDATE playlists SET nmissing=0") == 0);
        }
        {   /* the query for its songs failing (no memory, a read error: here a column it
             * names is away for a moment) is not the list's end: the file was rewritten
             * with what had come, the header alone, and the next scan dropped the songs */
            sqlite3 *x = NULL;
            int64_t one[] = {t[1]};
            CHECK(sqlite3_open(db, &x) == SQLITE_OK &&
                  sqlite3_exec(x, "ALTER TABLE tracks RENAME COLUMN duration_ms TO d_ms", NULL, NULL, NULL) == SQLITE_OK);
            CHECK(library_playlist_add(lib, pl, one, 1) != 0);
            CHECK(sqlite3_exec(x, "ALTER TABLE tracks RENAME COLUMN d_ms TO duration_ms", NULL, NULL, NULL) == SQLITE_OK);
            sqlite3_close(x);
            CHECK(m3u_read(plfile, &m) == 0 && m.n == 2);       /* as it was */
            m3u_free(&m);
            CHECK(library_playlist_remove(lib, pl, 2) == 0);    /* (the one that did go into the library: out again, and the file written) */
            CHECK(m3u_read(plfile, &m) == 0 && m.n == 2);
            m3u_free(&m);
        }
        char renamed[400];
        snprintf(renamed, sizeof renamed, "%s/Late Night.m3u8", pldir);
        CHECK(library_playlist_rename(lib, pl, "Late Night") == 0 && access(renamed, F_OK) == 0 &&
              access(plfile, F_OK) != 0);
        {   /* a "?" (the wheel has it, the card's FAT refuses it): "-" in the file's name only;
             * a change of case alone: the same file, not "late night 2" */
            char qf[400], lower[400];
            snprintf(qf, sizeof qf, "%s/Late Night-.m3u8", pldir);
            snprintf(lower, sizeof lower, "%s/late night 2.m3u8", pldir);
            CHECK(library_playlist_rename(lib, pl, "Late Night?") == 0 && access(qf, F_OK) == 0 && access(renamed, F_OK) != 0);
            CHECK(m3u_read(qf, &m) == 0 && !strcmp(m.name, "Late Night?"));
            m3u_free(&m);
            CHECK(library_playlist_rename(lib, pl, "Late Night") == 0 && access(renamed, F_OK) == 0);
            CHECK(library_playlist_rename(lib, pl, "late night") == 0 && access(lower, F_OK) != 0);
            CHECK(library_playlist_rename(lib, pl, "Late Night") == 0 && access(lower, F_OK) != 0);
        }
        CHECK(m3u_read(renamed, &m) == 0 && !strcmp(m.name, "Late Night") && m.n == 2);
        m3u_free(&m);
        {   /* an entry not in the library (a song moved, a folder not scanned yet): kept in the
             * file when the list is changed on the player, not dropped */
            FILE *af = fopen(renamed, "a");
            CHECK(af != NULL);
            if (af) { fputs("#EXTINF:12,Gone - Away\n/nowhere/gone.flac\n", af); fclose(af); }
            CHECK(library_scan(lib, music, NULL, NULL) == N);   /* (read again: its size changed) */
            CHECK(library_list(lib, LIB_PLAYLIST_TRACKS, pl, &items) == 2);
            library_list_free(&items);
            CHECK(library_playlist_move(lib, pl, 0, +1) == 0);    /* written again */
            CHECK(m3u_read(renamed, &m) == 0 && m.n == 3 && m.paths && strstr(m.paths[2], "nowhere/gone.flac") &&
                  m.infos[2] && !strcmp(m.infos[2], "Gone - Away"));
            m3u_free(&m);
            CHECK(library_playlist_move(lib, pl, 0, +1) == 0);    /* ...and again: once, not twice */
            CHECK(m3u_read(renamed, &m) == 0 && m.n == 3);
            m3u_free(&m);
        }
        char nm[64];
        CHECK(library_playlist_name(lib, pl, nm, sizeof nm) == 0 && !strcmp(nm, "Late Night"));
        CHECK(library_playlist_delete(lib, pl) == 0 && access(renamed, F_OK) != 0);
    }
    library_list_free(&pls);
    {
        /* a new playlist's name: never one a playlist has (two made, the first deleted:
         * "Playlist 2" again by the count, which the second still is) */
        char nm[48];
        library_playlist_new_name(lib, nm, sizeof nm);
        int64_t a = library_playlist_create(lib, nm);
        library_playlist_new_name(lib, nm, sizeof nm);
        int64_t b = library_playlist_create(lib, nm);
        CHECK(a > 0 && b > 0);
        char na[48] = "", nb[48] = "";
        library_playlist_name(lib, a, na, sizeof na);
        library_playlist_name(lib, b, nb, sizeof nb);
        CHECK(strcmp(na, nb) != 0);
        CHECK(library_playlist_delete(lib, a) == 0);
        library_playlist_new_name(lib, nm, sizeof nm);
        CHECK(strcmp(nm, nb) != 0);
        library_playlist_delete(lib, b);
    }

    /* Menu > Shuffle on an album or an artist (player_shuffle_these): every
     * song once, the Shuffle setting as it was (off); its songs mixed, or with
     * Shuffle albums its albums whole (here one: in order); these 0.3 s tracks
     * are all "interludes", so they play rather than nothing */
    player_set_shuffle(p, 0);
    player_shuffle_prefs_t sp = {.freshness = 1, .skip_interludes = 1, .exclude_spoken = 1};
    player_set_shuffle_prefs(p, &sp);
    int in_order = 0;
    for (int k = 0; k < 8; k++) {
        CHECK(player_shuffle_these(p, t, N, 0) == N && !player_shuffle(p) && player_queue_len(p) == N - 1);
        int64_t seq[N];
        seq[0] = cur_id(p);
        for (int i = 1; i < N; i++) seq[i] = player_queue_at(p, i - 1);
        int each = 1;
        for (int i = 0; i < N; i++) each &= idx_of_id(seq, N, t[i]) >= 0;
        CHECK(each);
        in_order += !memcmp(seq, t, sizeof seq);
    }
    CHECK(in_order < 8);                                  /* (all 8 in order: 1 in 720^8) */
    CHECK(player_shuffle_these(p, t, N, 1) == N && cur_id(p) == t[0] && player_queue_at(p, 0) == t[1]);
    CHECK(player_shuffle_these(p, t, 0, 1) == 0);
    /* Shuffle all on a big library (here: any): one song at once, the whole
     * order at the next tick, around it; a key before that tick finds the
     * whole queue; something else started meanwhile isn't overwritten */
    {
        player_shuffle_prefs_t all = {.freshness = 1};
        player_set_shuffle_prefs(p, &all);
        player_test_shuffle_soon(1);
        for (int k = 0; k < 6; k++) {
            player_shuffle_all(p, 0);
            int64_t first = cur_id(p);
            CHECK(player_shuffle(p) && first > 0 && player_queue_len(p) == 0);     /* (the one song) */
            tick_till_queued(p);                                                   /* (its worker's order) */
            CHECK(cur_id(p) == first && player_queue_len(p) == N - 1);
            int each = idx_of_id(t, N, first) >= 0;
            for (int i = 0; i < N - 1; i++) {
                int64_t qi = player_queue_at(p, i);
                each &= idx_of_id(t, N, qi) >= 0 && qi != first;
                for (int j = 0; j < i; j++) each &= player_queue_at(p, j) != qi;
            }
            CHECK(each);                                                           /* every song once */
        }
        player_shuffle_all(p, 0);
        int64_t first = cur_id(p);
        player_next(p);                                   /* (before any tick) */
        CHECK(cur_id(p) != first && idx_of_id(t, N, cur_id(p)) >= 0 && player_queue_len(p) == N - 2);
        player_shuffle_all(p, 0);
        player_set_shuffle(p, 0);                         /* shuffle off at once: all the songs, in order: */
        {                                                 /* those after the one that's on (none, when it's the last:
                                                           * one start in six, and "> 0" failed then) */
            int at = idx_of_id(t, N, cur_id(p));
            CHECK(!player_shuffle(p) && at >= 0 && player_queue_len(p) == N - 1 - at);
            if (at < N - 1) CHECK(player_queue_at(p, 0) == t[at + 1]);
        }
        player_shuffle_all(p, 0);
        player_play(p, t, 3, 0);                          /* an album started instead: it stays */
        player_tick(p);
        CHECK(cur_id(p) == t[0] && player_queue_len(p) == 2);
        player_shuffle_all(p, 1);                         /* Shuffle all albums: from the album's first track */
        CHECK(cur_id(p) == t[0]);
        tick_till_queued(p);
        CHECK(cur_id(p) == t[0] && player_queue_len(p) == N - 1 && player_queue_at(p, 0) == t[1]);
        {                                                 /* ...and still whole albums after a restart */
            char qf[PATH_MAX];
            snprintf(qf, sizeof qf, "%s/albums-queue.txt", dir);
            CHECK(player_save(p, qf) == 0);
            player_save_flush();
            CHECK(file_has(qf, "\nalbums 1\n"));
            player_shuffle_all(p, 0);                     /* (another queue meanwhile) */
            tick_till_queued(p);
            CHECK(player_save(p, qf) == 0);
            player_save_flush();
            CHECK(!file_has(qf, "albums"));               /* (Shuffle all songs: the line not written) */
            player_shuffle_all(p, 1);
            tick_till_queued(p);
            CHECK(player_save(p, qf) == 0);
            player_save_flush();
            player_play(p, t, 3, 0);
            CHECK(player_restore(p, qf) == 0);
            player_set_shuffle(p, 0);                     /* shuffle off and on: built again, whole albums */
            player_set_shuffle(p, 1);
            int64_t c = cur_id(p);
            int at = idx_of_id(t, N, c);
            CHECK(at >= 0 && player_queue_len(p) == N - 1 && (at == N - 1 || player_queue_at(p, 0) == t[at + 1]));
            /* a queue from 0.25 with Shuffle by Albums on (no "albums" line then): whole albums too */
            player_shuffle_all(p, 0);
            tick_till_queued(p);
            CHECK(player_save(p, qf) == 0);
            player_save_flush();
            CHECK(!file_has(qf, "albums"));
            CHECK(player_restore(p, qf) == 0);
            player_restore_albums(p);
            player_set_shuffle(p, 0);
            player_set_shuffle(p, 1);
            c = cur_id(p);                                /* (the album on from the song that's on) */
            at = idx_of_id(t, N, c);
            CHECK(at >= 0 && (at == N - 1 || player_queue_at(p, 0) == t[at + 1]));
            CHECK(player_save(p, qf) == 0);
            player_save_flush();
            CHECK(file_has(qf, "\nalbums 1\n"));
        }
        player_shuffle_all(p, 1);                         /* a second before the first's order is taken: */
        player_shuffle_all(p, 1);                         /* (the first's worker dropped, its order unused) */
        tick_till_queued(p);
        CHECK(player_queue_len(p) == N - 1);
        player_test_shuffle_soon(0);
        player_shuffle_all(p, 1);                         /* (a small library: all at once, as before) */
        CHECK(player_queue_len(p) == N - 1);
    }
    player_set_shuffle_prefs(p, &sp);
    CHECK(player_shuffle_these(p, t, N, 0) == N);           /* songs: all interludes, all played */
    player_pause(p, 1);
    /* an artist's songs: an album artist's albums whole; a guest's, only theirs */
    lib_list_t at, arts;
    CHECK(library_list(lib, LIB_ALBUM_ARTISTS, 0, &aa) == 1);
    CHECK(aa.n == 1 && library_artist_tracks(lib, aa.ids[0], 0, &at) == N && at.ids[0] == t[0] && at.ids[N - 1] == t[N - 1]);
    library_list_free(&at);
    library_list_free(&aa);
    CHECK(library_list(lib, LIB_ARTISTS, 0, &arts) == 3);   /* Guest One, Guest Two, Test Artist */
    if (arts.n == 3) {
        CHECK(library_artist_tracks(lib, arts.ids[0], 1, &at) == 1 && at.ids[0] == t[5]);
        library_list_free(&at);
        CHECK(library_artist_tracks(lib, arts.ids[2], 1, &at) == N);
        library_list_free(&at);
    }
    library_list_free(&arts);

    /* Next and Prev while paused: another track, still paused (a press in a
     * pocket starts nothing); and with nothing started (a restored queue),
     * only cued, which Play then starts */
    {
        player_set_shuffle(p, 0);
        player_set_repeat(p, REPEAT_OFF);
        player_play(p, t, N, 1);
        player_pause(p, 1);
        eng_status_t ps;
        WAIT_FOR(p, (engine_status(eng, &ps), ps.state == ENG_PAUSED && !ps.starting), SLOW);
        unsigned long long w0 = written();
        player_next(p);
        WAIT_FOR(p, 0, 600);                              /* (two 0.3 s tracks' time) */
        CHECK(cur_id(p) == t[2] && !playing(p));
        player_prev(p);
        WAIT_FOR(p, 0, 600);
        CHECK(cur_id(p) == t[1] && !playing(p));
        /* ...and nothing of either was played meanwhile (the new track
         * sounded for a moment at each press), nor counted as heard */
        for (int k = 0; k < 6; k++) {
            player_next(p);
            WAIT_FOR(p, 0, 30);
            player_prev(p);
            WAIT_FOR(p, 0, 30);
        }
        CHECK(written() == w0 && cur_id(p) == t[1] && !playing(p));
        if (written() != w0) fprintf(stderr, "skips while paused: %llu frames played\n", written() - w0);
        player_pause(p, 0);                               /* the resume: now it plays */
        WAIT_FOR(p, written() > w0, SLOW);
        CHECK(written() > w0);
        player_play(p, t, N, 1);                          /* (the second track, paused, for what follows) */
        player_pause(p, 1);
        WAIT_FOR(p, (engine_status(eng, &ps), ps.state == ENG_PAUSED && !ps.starting), SLOW);
        CHECK(player_save(p, queue) == 0);
        engine_stop(eng);
        player_t *c = player_new(lib, eng);
        CHECK(player_restore(c, queue) == 0 && cur_id(c) == t[1] && !playing(c));
        player_next(c);
        player_next(c);
        player_prev(c);
        WAIT_FOR(c, 0, 600);
        eng_status_t es;
        engine_status(eng, &es);
        CHECK(cur_id(c) == t[2] && !playing(c) && es.state == ENG_STOPPED);
        player_toggle_pause(c);                           /* Play: from there */
        WAIT_FOR(c, cur_id(c) != t[2], SLOW);
        CHECK(cur_id(c) != t[2]);
        player_free(c);
    }

    player_free(p);
    engine_free(eng);
    library_list_free(&tr);
    library_list_free(&albums);
    library_close(lib);
    if (t_rm_rf(dir) != 0) fprintf(stderr, "could not remove %s\n", dir);

    return t_result();
}
