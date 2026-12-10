/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * Player: the play queue on top of the engine. A context (album, artist, all
 * songs, a playlist) is played in natural order or as a shuffle cycle.
 * Tracks can be put in front of the rest: "play next" right
 * after the current one, "add to queue" after the ones already added.
 * Call player_tick() regularly (the UI does, ~10x per second): it follows the
 * engine across gapless track changes, lines up the next track, runs the sleep
 * timer and records history.
 */
#ifndef FATHOM_PLAYER_H
#define FATHOM_PLAYER_H

#include <stdint.h>

#include "audio/engine.h"
#include "library/library.h"
#include "player/radio.h"

typedef struct player player_t;

typedef enum { REPEAT_OFF, REPEAT_ALL, REPEAT_ONE } repeat_t;
/* Volume levelling (ReplayGain 2.0): off keeps playback bit-perfect. */
typedef enum { LEVEL_OFF, LEVEL_TRACK, LEVEL_ALBUM } levelling_t;

typedef struct {
    int         active;       /* something is loaded */
    int         playing;      /* not paused/stopped */
    int         stopped;      /* nothing loaded, or the queue played to its end (a cued track is "paused") */
    lib_track_t track;
    uint32_t    pos_ms, len_ms;
    int         shuffle;
    repeat_t    repeat;
    int         stop_after;   /* stop when the current track ends */
    int         sleep_s;      /* sleep timer: seconds left, -1 = off */
    int         index, count; /* position in the queue (radio: the station, of how many) */
    audio_format_t fmt;
    /* Internet radio: track.album is the station, track.title/.artist what it
     * says is playing (title = the station's name until it says), pos_ms the
     * time listened, len_ms 0. */
    int         radio;
    int         connecting;   /* connecting, or reconnecting after the stream dropped */
    int         radio_failed; /* gave up reconnecting (Play tries again) */
    char        art_url[512]; /* the song's cover (an http(s) image), "" = none */
    /* A podcast episode: track.title is the episode, track.artist and
     * .album the show; pos_ms/len_ms its own. */
    int         podcast;
    int         podcast_stream;   /* ...streamed (not downloaded) */
    int         podcast_waiting;  /* ...and waiting for its server: connecting, or the network has gone quiet */
    int         podcast_failed;   /* ...and it couldn't be started: why (PLAYER_STREAM_*; 0: it didn't fail) */
    unsigned    podcast_fail_seq; /* ...+1 each time */
    /* A song that couldn't be played and was passed over: +1 each time */
    unsigned    fail_seq;
    int64_t     fail_track;   /* ...the last one */
    int         fail_output;  /* ...because the output can't take its format */
    int         fail_memory;  /* ...because it needs more memory to open than there is (hours of AAC in one file) */
    int         fail_cover;   /* ...because its cover picture is too big for the memory there is (Ogg Vorbis) */
    int         fail_all;     /* ...and nothing in the queue could play: stopped */
    int         fail_end;     /* ...the last in the queue (others played): stopped there */
} player_now_t;

/* Why a stream couldn't be started (player_now_t.podcast_failed): no
 * network, its server not reached, its server's answer an error, or none of
 * those (it was reached and isn't one the player plays) */
enum { PLAYER_STREAM_FAILED = 1, PLAYER_STREAM_NO_NET, PLAYER_STREAM_UNREACHABLE, PLAYER_STREAM_REFUSED };
/* Which, from whether the network was down (player_radio_net) and the
 * decoder's why (DECODER_WHY_*, eng_status_t.error_why) */
int player_stream_why(int net_down, int decoder_why);
/* A streamed episode is waiting for its server: being opened, or playing with
 * a read that has waited a while (the engine's `connecting`). Not while paused
 * (nothing is read then), nor once it has stopped. `playing`: the engine's
 * state is ENG_PLAYING. */
int player_stream_waiting(int playing, int starting, int connecting);

player_t *player_new(library_t *lib, engine_t *eng);
void      player_free(player_t *p);

/* Play `ids` (a copy is kept) starting at ids[start]. With shuffle on, the
 * chosen track plays first and the rest of the context is shuffled after it. */
void player_play(player_t *p, const int64_t *ids, int n, int start);
/* Load a queue and its current track without starting playback (resume, previews). */
void player_cue(player_t *p, const int64_t *ids, int n, int start);
/* Shuffle every song in the library; albums: whole albums instead, each played
 * in order (Shuffle all albums), and so again at each new cycle. */
void player_shuffle_all(player_t *p, int albums);
/* (tests) Shuffle all starts on one song and builds the order at the next tick
 * from this many songs up (0: the usual 5,000) */
void player_test_shuffle_soon(int min_songs);
/* Tests: hold a Shuffle all's worker before it starts (a busy H2), or let it go */
void player_test_shuffle_hold(int on);
/* Shuffle `ids` (an album's or an artist's songs; a copy is kept) and play,
 * with shuffle on. Asked for by name, so audiobooks and podcasts aren't left
 * out, nor short interludes when they're all there is; albums: shuffle their
 * albums, each played in order (Shuffle albums on an artist, a genre), not
 * the songs. Returns how many will play (0: n was 0). */
int  player_shuffle_these(player_t *p, const int64_t *ids, int n, int albums);

void player_toggle_pause(player_t *p);
void player_pause(player_t *p, int on);     /* on = 0 also starts a cued track */
int  player_next(player_t *p);              /* 0: the queue's end (nothing after it), nothing done */
void player_prev(player_t *p);              /* >3 s in: restart; else previous (the first: the last with Repeat all, else restart) */
void player_seek_by(player_t *p, int delta_ms);
void player_set_shuffle(player_t *p, int on);
/* Shuffle's preferences (Settings > Playback), from the next order built:
 * favouring long-unheard songs, leaving out short interludes and audiobooks
 * or podcasts, keeping a work's parts together. (Songs or whole albums is the
 * shuffle's own: player_shuffle_all, player_shuffle_these; the Shuffle
 * setting turned on shuffles songs.) */
typedef struct { int freshness, skip_interludes, exclude_spoken, keep_works; } player_shuffle_prefs_t;
void player_set_shuffle_prefs(player_t *p, const player_shuffle_prefs_t *prefs);
int  player_shuffle(const player_t *p);
void player_set_repeat(player_t *p, repeat_t r);
repeat_t player_repeat(const player_t *p);
void player_set_stop_after(player_t *p, int on);
int  player_stop_after(const player_t *p);
/* Sleep timer: pause after `minutes` (fading out over the last 10 s); 0 = off;
 * PLAYER_SLEEP_END_ALBUM: stop when the album playing now ends. */
#define PLAYER_SLEEP_END_ALBUM (-1)
void player_set_sleep(player_t *p, int minutes);
int  player_sleep_minutes(const player_t *p);   /* the setting, 0 = off */
uint32_t player_sleep_left_ms(const player_t *p);   /* a timer's time left (0: off, or the end of the album) */

/* Volume levelling: from the next track on (the one playing keeps its level). */
void    player_set_levelling(player_t *p, levelling_t mode);
levelling_t player_levelling(const player_t *p);

/* The queue: the tracks after the current one, in play order. */
void    player_play_next(player_t *p, const int64_t *ids, int n);    /* right after the current track */
void    player_add_to_queue(player_t *p, const int64_t *ids, int n); /* after the ones already added */
/* 1 while a Shuffle all's order is still being made (a big library: a few seconds;
 * player_queue_len says 0 until then) */
int     player_queue_pending(const player_t *p);
int     player_queue_len(const player_t *p);
int64_t player_queue_at(const player_t *p, int i);
void    player_queue_move(player_t *p, int i, int dir);   /* swap with the next (+1) or previous (-1) */
void    player_queue_remove(player_t *p, int i);
void    player_queue_clear(player_t *p);                  /* everything after the current track */
void    player_queue_jump(player_t *p, int i);            /* play upcoming track i now */

/* For tests: called for each file the player asks the kernel to read ahead
 * (the next track's: its path and how many bytes from its start), whether or
 * not the system can (macOS has no posix_fadvise: there it is all that
 * happens). NULL: none. */
void player_set_warm_hook(void (*hook)(const char *file, long bytes));

/* The queue, modes and position, kept across restarts. Restoring cues the
 * track paused at its position: Play continues from there. */
int  player_save(player_t *p, const char *path);
/* player_save, written by a writer on a thread of its own (every 10 s while playing:
 * the card's write and sync not on the caller's thread). */
int player_save_place(player_t *p, const char *path);
/* What the writer was handed (player_save_place: the place, and a new queue up to
 * 20,000 songs, on a thread of its own) on the card: waited for. player_save and
 * player_free wait for it themselves. player_save_failed: a queue the writer couldn't
 * write (the next save writes it again: save before the usual 10 s). */
void player_save_flush(void);
int player_save_failed(void);
void player_test_writer_hold(int on);   /* tests: the writer waits before writing while on */
/* A big Shuffle all's order still being made: waited for (player_save saves
 * the queue of one meanwhile). Before the last save at a stop or restart. */
void player_settle(player_t *p);
int  player_restore(player_t *p, const char *path);
/* A restored queue saved by 0.25 with Settings > Playback > Shuffle by on Albums (its file
 * had no "albums" line: the setting said it): shuffled, its next cycle whole albums too. */
void player_restore_albums(player_t *p);

/* Internet radio: play station i of `st` (a copy is kept). The queue is kept
 * as it was, cued where it was left; playing anything from the library leaves
 * the radio. On the radio, Play/pause stops (the stream is live) and Play
 * connects again; Next and Previous change station. */
void player_radio_play(player_t *p, const radio_station_t *st, int n, int i);
/* Another list under the station that's on, which must be st[i] (else nothing):
 * Next and Previous go through it from there. The sound isn't interrupted. */
void player_radio_relist(player_t *p, const radio_station_t *st, int n, int i);
int  player_radio(const player_t *p);
const radio_station_t *player_radio_station(const player_t *p);   /* NULL off the radio */
const radio_station_t *player_radio_at(const player_t *p, int i);  /* station i of those playing (NULL: none) */
/* The network is there (up) or gone, told by whoever can see it (the player
 * can't); taken as there until told. Gone: a station that's wanted waits for
 * it, shown as connecting, with no tries used up (given up after ten minutes,
 * so the player can count as idle). Back: it connects at once with its tries
 * afresh, and so does one that was given up for want of the network; one
 * stopped by hand, or given up with the network there, stays as it is. */
void player_radio_net(player_t *p, int up);
void player_radio_test_pace(int times);   /* tests: the radio's waits so many times shorter */
void player_radio_test_new_ms(int ms);    /* tests: how long a station not heard yet may go on failing (0: as built) */
/* What's playing, from somewhere other than the stream (radio_station_t.info):
 * used over what the stream says until the station changes; NULL = clear.
 * art_url: its cover ("" or NULL = none). */
void player_radio_set_info(player_t *p, const char *artist, const char *title, const char *art_url);

/* Podcasts: play an episode, a file on the card or (path http(s)://) streamed,
 * from start_ms in (a stream whose server can't jump: from its start). As with the radio, the queue is
 * kept, cued where it was left; playing anything from the library, or the
 * radio, leaves the episode. Next and Previous skip forward 30 s and back
 * 15 s; at its end it stops (player_episode_ended says so, once). */
typedef struct {
    char show[128];
    char title[160];
    char path[640];
    char id[13], key[13];     /* the show's and the episode's (net/podcast.h) */
    uint32_t start_ms;
    uint32_t len_ms;          /* if known: shown until the file says */
} player_episode_t;
#define PLAYER_SKIP_FWD_MS 30000
#define PLAYER_SKIP_BACK_MS 15000
void player_episode_play(player_t *p, const player_episode_t *e);
/* The episode playing was to start where it was left and couldn't (a stream
 * whose server can't jump): where it was to start (ms), as it plays from its
 * start. 0: it started where it was to (or isn't streamed). Each start of it
 * (picked, or Play while stopped) asks again. */
uint32_t player_episode_start_missed(player_t *p);
/* The episode playing or paused (NULL: none): where it is (*pos_ms, *len_ms; may be NULL). */
const player_episode_t *player_episode(player_t *p, uint32_t *pos_ms, uint32_t *len_ms);
/* 1 once after the episode played to its end. */
int player_episode_ended(player_t *p);
/* Episodes' speed, in percent (100: as recorded): faster without the pitch
 * going up. Episodes only; music always plays as it is. */
void player_set_speed(player_t *p, int pct);
int  player_speed(const player_t *p);

void player_tick(player_t *p);
/* Nothing for player_tick() to follow until a command (a key) starts
 * something: not playing or starting, no sleep timer, no stream to reconnect. */
int player_idle(player_t *p);
void player_now(player_t *p, player_now_t *now);
/* The spectrum meter (audio/meter.h): on while a screen shows one; the bands
 * of what is heard now (METER_BANDS of them, 0..255), 1, or 0: nothing to show. */
void player_meter_on(player_t *p, int on);
int player_meter(player_t *p, uint8_t *bands);
/* on: METER_WANT_* (the bands 1, the level 2); the level of what is heard now (engine_level) */
int player_level(player_t *p, uint8_t out[3]);
uint32_t player_seq(const player_t *p);     /* changes when the track changes */

#endif
