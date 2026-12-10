/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "engine.h"
#include "core/thread.h"
#include "gain.h"
#include "tempo.h"
#include "crossfeed.h"
#include "width.h"
#include "meter.h"
#include "core/lat.h"
#include "core/clock.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef __linux__
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#define CHUNK_FRAMES 2048
#define STALL_MS 1500   /* a stream read waiting this long: "connecting" (it reconnects or buffers) */

#define MAX_CH 8
#define OPEN_AGAIN 1    /* open_rc: the device was gone; try again at the resume */

typedef struct {
    char    path[1024];
    int64_t id;
    float   gain;      /* the track's own (volume levelling); 1.0 = none */
    uint32_t tag;      /* the caller's, for eng_status_t.tag */
    uint32_t start_ms; /* engine_play_at: from here in */
    int     valid;
} pending_t;

struct engine {
    audio_output_t out;
    pthread_t thread;
    pthread_mutex_t mu;
    pthread_cond_t cv;

    /* commands (under mu) */
    pending_t cmd_play;
    pending_t next[ENGINE_AHEAD];   /* lined up to follow, in order */
    int n_next;
    /* The one that was to follow and couldn't be opened, taken off next[]:
     * the track that's on plays out first, then it is reported as failed.
     * Kept here, not on the stack, as the end comes round again while the
     * queue plays down (an output that fades: the H2's DAC). */
    pending_t bad;
    /* The one to follow, opened ahead while the output plays out what the
     * track that's on left queued (preopen): its decoder (NULL: it didn't
     * open, or wasn't tried), for which file and how, and its format. */
    decoder_t *pre;
    char pre_path[1024];
    unsigned pre_flags;
    audio_format_t pre_fmt;
    int cmd_seek, quit;
    uint32_t seek_ms;

    /* state */
    eng_state_t state;
    decoder_t *dec;
    audio_format_t fmt;        /* current track */
    audio_format_t out_fmt;    /* what the output is open for */
    unsigned wire_bits;        /* ...and the bits per sample the device took (output.h: wire_bits) */
    int out_open;
    int open_rc;               /* the output's last open(): 0, -1 (not this format), -2 (device gone) */
    int64_t track_id;
    uint32_t tag;              /* the current track's, as lined up (engine_queue_ahead) */
    uint32_t seq;
    uint64_t pos_frames;       /* frames of the current track written */
    int ended, error, error_output, error_why;   /* (error_why: decoder_open_why()'s, for a track not opened) */
    unsigned stop_seq;         /* +1 each time playback stops by itself (ended, or a track failed) */
    int rewind;                /* paused, and the output dropped what it had: at the resume, */
    uint64_t rewind_to;        /* ...the decoder goes back here (what was heard) */
    /* a long pause (engine_tick): the output's memory for its queue given back */
    uint32_t paused_since;     /* (monotonic ms, 0 = not paused or not seen paused yet) */
    uint32_t spare_ms;         /* ...after this long paused (ENGINE_PAUSE_SPARE_MS) */
    int spared;                /* SPARE_*: its queue dropped, the memory to give back; given back */
    float gain;                /* volume (a USB DAC without its own control) */
    float fade;                /* the sleep timer's fade-out; applied on top of gain */
    float track_gain;          /* the playing track's levelling; changes exactly at its first sample */
    float bal[2];              /* the balance: left, right (1 = untouched) */
    int writing;               /* the thread is in out.write/drain (or a seek, or a file's open) without mu */
    /* The spectrum meter (engine_meter_on): fed what is written while it's on;
     * out_written counts the frames written to the output, the meter's clock */
    meter_t *meter;
    int meter_on;              /* what is measured: METER_WANT_* (1: the bands, as before) */
    int meter_reset_due;       /* turned on again: the playback thread empties it before its next feed */
    uint8_t meter_last[METER_BANDS];   /* the bands last given out, again while the lock is busy */
    int meter_last_ok;
    uint8_t level_last[3];     /* ...and the level */
    int level_last_ok;
    uint64_t out_written;
    int opening;               /* a play command taken up, its file being opened without mu: still
                                * "starting" (the status, a pause); a stop clears it (the open is dropped) */
    uint32_t open_start_ms;    /* ...and where it starts from, for the status meanwhile */
    int seeking;               /* a seek under way: where to (seek_to), for the status meanwhile */
    int start_missed;          /* the track's start part-way in failed (eng_status_t) */
    int end_lost;              /* the stream stopped because its connection was lost (eng_status_t) */
    int draining;              /* the output plays out its queue (the end of the last track) */
    int pause_fade;            /* paused on an output that fades: the engine's thread fades it, then pauses it */
    uint32_t seek_to;
    int hold;                  /* engine_switch_output() in progress: no new writes */
    int out_lost;              /* a write failed (device gone): paused */
    unsigned cut;              /* +1 when another thread drops the output's queue: a write
                                * failing meanwhile is that, not a device gone */
    int start_paused;          /* the pending play command starts paused (asked with it, or by a pause since) */
    eq_profile_t eq_prof;      /* the EQ wanted (engine_set_eq) */
    int eq_on;
    unsigned eq_gen, eq_built; /* changes asked for, and the one built */
    eq_t *eq;                  /* the filters for the current track (engine thread only) */
    int eq_in_out;             /* the output runs the EQ itself (set_eq) */
    int xf_level;              /* crossfeed wanted (engine_set_crossfeed): XF_OFF.. */
    int width;                 /* stereo width wanted (engine_set_width), percent: 100 = as recorded */
    int depth_dirty;           /* (under mu) the width, the gain or the balance changed: the output may have to open deeper */
    crossfeed_t *xf;           /* ...its filter for the current track (engine thread only) */
    int dop;                   /* DSD goes out as DoP (engine_set_dop) */
    char path[1024];           /* the current track's */
    /* internet streams */
    volatile int net_abort;    /* set (under mu) to make a stream's open or read give up */
    int connecting;            /* a stream is being opened, without mu */
    int decoded;               /* something of the track that's on has been decoded (or it was jumped in, or carries on a CUE file) */
    int dec_net;               /* the current track is a stream */
    uint32_t net_read_ms;    /* a stream read under way since (monotonic ms, 0 = none) */
    unsigned meta_seq, dec_meta;  /* ours (for eng_status_t), and the decoder's last seen */
    char meta[256], meta_url[512];

    /* faster (engine_set_speed): the stretch, made for the track's format */
    int speed;                 /* percent; 100 = off */
    int tempo_dirty;           /* (under mu) start it afresh: a new track, a seek, a new speed */
    tempo_t *tempo;
    unsigned tempo_rate;
    int tempo_ch;
    int32_t *tbuf;

    /* an output that queues more than it has to (output.h: join_depth) */
    uint32_t shallow_until;    /* (monotonic ms, 0 = not) kept down to that till then: a sound setting changed */
    uint32_t nap_since;        /* waiting for the queue to play down since (0 = not) */

    int32_t buf[CHUNK_FRAMES * MAX_CH];
};

#define TBUF_FRAMES (CHUNK_FRAMES * 2 + 4 * TEMPO_MAX_SEQ)

/* ---- An output that queues more than it has to (the H2's DAC: about a
 * second of a file, against a card busy with something else) ----
 * What's queued is heard that much later, so the queue is let play down to
 * what's enough (join_depth) where a second would be noticed:
 *  - before a gapless successor becomes the track that's on (run(): the
 *    screen would show it, and count the one before as played, a second
 *    before it's heard);
 *  - while a fade is under way (the sleep timer's: it would end a second
 *    short, and the pause after it would leave a faded second queued);
 *  - for a few seconds after a sound setting changes (the EQ, crossfeed,
 *    balance, speed): the first change is heard up to a second later, the
 *    ones after it at once.
 * Then the 8 periods are all there is between a stall and a gap, as they
 * always were before. */
#define SHALLOW_AFTER_MS 8000
#define NAP_MS 10
#define NAP_MAX_MS 3000        /* (a queue that doesn't play down: not waited for) */

/* Called with mu held. */
static void sound_changed(engine_t *e)
{
    e->shallow_until = clock_ms32_set() + SHALLOW_AFTER_MS;
    if (!e->shallow_until) e->shallow_until = 1;
}

static int shallow_now(const engine_t *e)
{
    return e->fade != 1.0f || (e->shallow_until && (int32_t)(e->shallow_until - clock_ms32_set()) > 0);
}

/* Called with mu held: the output has more queued than is enough. */
static int queue_over(engine_t *e)
{
    if (!e->out_open || !e->out.join_depth) return 0;
    long enough = e->out.join_depth(e->out.ctx);
    return enough > 0 && e->out.delay(e->out.ctx) > enough;
}

/* Called with mu held, which it lets go of for a moment: 1 after a short
 * wait for the queue to play down, 0 when that has gone on too long. */
static int nap(engine_t *e)
{
    uint32_t now = clock_ms32_set();
    if (!e->nap_since) e->nap_since = now ? now : 1;
    if (now - e->nap_since > NAP_MAX_MS) return 0;
    pthread_mutex_unlock(&e->mu);
    usleep(NAP_MS * 1000);
    pthread_mutex_lock(&e->mu);
    return 1;
}

/* What the output still has to play, in the track's frames (sped up: more of
 * the track than of the output), and what the stretch holds */
static int64_t ahead_frames(const engine_t *e, long out_delay)
{
    if (e->speed == 100 || !e->tempo) return out_delay;
    return (int64_t)out_delay * e->speed / 100 + tempo_latency(e->tempo);
}

/* Called with mu held: the output dropped `dropped` frames of what it had
 * queued, out of `queued` (a pause that ends the stream, a reopen, a stall):
 * at the resume the decoder goes back to what was heard, rather than carrying
 * on that much further along. Less than 50 ms isn't worth a seek; nor is a
 * stream's, nor a second rewind over one not yet made. */
static void rewind_dropped(engine_t *e, long dropped, long queued)
{
    if (dropped <= (long)e->fmt.rate / 20 || !e->dec || e->dec_net || e->rewind) return;
    int64_t back = ahead_frames(e, queued);
    e->rewind = 1;
    e->rewind_to = (int64_t)e->pos_frames > back ? e->pos_frames - (uint64_t)back : 0;
}

enum { SPARE_NONE, SPARE_DUE, SPARE_DONE };

/* How deep a sample format the output was opened for: 0 = up to 16 bits
 * (S16_LE first), 1 = up to 24 (lossy sources too), 2 = more. */
static int depth_class(const audio_format_t *f)
{
    return f->bits && f->bits <= 16 ? 0 : f->bits > 24 ? 2 : 1;
}

/* Can the open output (opened for `a`) carry `b` bit for bit? Same rate and
 * channels, and not deeper than it was opened for: a 24-bit track after a
 * 16-bit one at the same rate would otherwise go out cut to 16 bits. (A
 * shallower track on a deeper output is exact, and stays gapless.) */
static int same_out_format(const audio_format_t *a, const audio_format_t *b)
{
    return a->rate == b->rate && a->channels == b->channels && depth_class(b) <= depth_class(a) &&
           a->stream == b->stream;    /* (a stream's output buffers more) */
}

/* What the output opens for, for a track of format f: when the samples are
 * changed (the EQ, a gain: levelling, a software volume), at least 24 bits, or
 * the result would lose its low bits on a 16-bit output. Untouched, the track's
 * own depth (bit-perfect). */
static audio_format_t out_format(const engine_t *e, const audio_format_t *f)
{
    audio_format_t o = *f;
    o.stream = (uint8_t)e->dec_net;
    if (f->dop) return o;                      /* DoP: never changed, 24 bits already */
    int changed = (e->eq_on && !e->eq_in_out) || e->gain * e->track_gain != 1.0f ||
                  (f->channels == 2 && (e->bal[0] != 1.0f || e->bal[1] != 1.0f || e->xf_level != XF_OFF ||
                                        e->width != WIDTH_NORMAL));
    if (changed && o.bits && o.bits < 24) o.bits = 24;
    return o;
}

/* Called with mu held: opens the output for `of` (paused if the engine is).
 * open_rc keeps why it couldn't: -2 the device isn't there, else the format. */
static void out_open_for(engine_t *e, const audio_format_t *of)
{
    e->open_rc = e->out.open(e->out.ctx, of);
    e->out_open = e->open_rc == 0;
    e->out_fmt = *of;
    e->wire_bits = e->out_open && e->out.wire_bits ? e->out.wire_bits(e->out.ctx) : 0;
    if (e->out_open && e->state == ENG_PAUSED) e->out.pause(e->out.ctx, 1);
}

/* Called with mu held, on the engine thread, between writes: what's queued
 * dropped, faded out where the output can (output.h: flush_soft), else as
 * flush() drops it. */
static void out_flush_soft(engine_t *e)
{
    if (e->out.flush_soft) e->out.flush_soft(e->out.ctx);
    else e->out.flush(e->out.ctx);
}

/* Called with mu held, on the engine thread: the EQ or crossfeed was turned on
 * during a track the output was opened for at 16 bits, so it opens again at
 * 24. What it had queued goes with the old one: with keep_place (mid-track),
 * the decoder goes back to what was heard, as after a pause that dropped it,
 * rather than carrying on that much further along. An output that can't take
 * 24 bits opens as it was (the low bits cut, but playing). */
static void out_deepen(engine_t *e, const audio_format_t *o, int keep_place)
{
    audio_format_t was = e->out_fmt;
    long queued = e->out.delay(e->out.ctx);
    e->out.flush(e->out.ctx);
    e->out.close(e->out.ctx);
    out_open_for(e, o);
    if (!e->out_open && e->open_rc == -1) out_open_for(e, &was);
    if (keep_place) rewind_dropped(e, queued, queued);
}

/* Called with mu held, on the engine thread: the EQ's filters follow the
 * profile and the track's format; the output gets deep enough for them
 * (keep_place: mid-track, see out_deepen). */
static void eq_sync(engine_t *e, int keep_place)
{
    /* crossfeed: stereo PCM only (not DoP), built for this rate */
    int xf_want = e->xf_level != XF_OFF && !e->fmt.dop && e->fmt.rate && e->fmt.channels == 2;
    if (!xf_want) {
        crossfeed_free(e->xf);
        e->xf = NULL;
    } else if (!e->xf || crossfeed_level(e->xf) != e->xf_level || crossfeed_rate(e->xf) != e->fmt.rate) {
        crossfeed_free(e->xf);
        e->xf = crossfeed_new(e->xf_level, e->fmt.rate);
        audio_format_t o = out_format(e, &e->fmt);
        if (e->out_open && !same_out_format(&e->out_fmt, &o)) out_deepen(e, &o, keep_place);   /* on, a 16-bit output */
    }
    if (e->eq_built != e->eq_gen) {             /* a new profile, or another output: ask it first */
        e->eq_built = e->eq_gen;
        e->eq_in_out = e->out.set_eq && e->out.set_eq(e->out.ctx, e->eq_on ? &e->eq_prof : NULL);
        eq_destroy(e->eq);
        e->eq = NULL;
    }
    int want = e->eq_on && !e->eq_in_out && !e->fmt.dop && e->fmt.rate && e->fmt.channels <= EQ_MAX_CH;
    if (!want) {
        if (e->eq) { eq_destroy(e->eq); e->eq = NULL; }
        return;
    }
    if (e->eq && eq_rate(e->eq) == e->fmt.rate && eq_channels(e->eq) == e->fmt.channels) return;
    eq_destroy(e->eq);
    e->eq = eq_create(&e->eq_prof, e->fmt.rate, e->fmt.channels);
    audio_format_t o = out_format(e, &e->fmt);
    if (e->out_open && !same_out_format(&e->out_fmt, &o)) out_deepen(e, &o, keep_place);   /* EQ on, a 16-bit output */
}

/* Called with mu held: the track that's on can't be played. Stopped, with an
 * error, so the player moves on past it. */
static void failed(engine_t *e, int output)
{
    e->pos_frames = 0;
    e->rewind = 0;
    e->state = ENG_STOPPED;
    e->error = 1;
    e->error_output = output;
    e->error_why = 0;
    e->ended = 1;
    e->stop_seq++;
}

/* Called with mu held: `p` couldn't be opened (gone, damaged, not a format the
 * H2 decodes). It's reported as the track that's on, failed. */
static void track_failed(engine_t *e, const pending_t *p)
{
    fprintf(stderr, "engine: can't open %s\n", p->path);
    e->track_id = p->id;
    e->tag = p->tag;
    e->seq++;
    failed(e, 0);
    e->error_why = decoder_open_why();   /* (the last open on this thread: this track's) */
}

/* Called with mu held. How a file is opened now: DSD as DoP only while nothing
 * would change the samples (a USB DAC with its own volume; engine_set_dop): a
 * gain on DoP would be noise at full scale. */
static unsigned dop_flags(const engine_t *e)
{
    return e->dop && e->gain == 1.0f ? DECODER_DOP : 0;
}

/* Called with mu held. Opens `p` (or takes `d`, already opened, with its format
 * in *df); returns 0 and makes it current (the output may not have opened for
 * it: see run()), or -1. flushed: what the output had queued was dropped
 * already (a play command, before its file was opened): not again here. */
static int start_track(engine_t *e, const pending_t *p, int gapless, decoder_t *d, const audio_format_t *df,
                       int flushed)
{
    audio_format_t f;
    int given = d != NULL;
    if (d) f = *df;
    else d = decoder_open_flags(p->path, &f, dop_flags(e));
    if (lat_on()) {
        /* The join's margin: what the output still had to play when the next
         * file was open (gapless: under a chunk's worth left means a gap). */
        long queued = e->out_open ? e->out.delay(e->out.ctx) : 0;
        LAT("engine: decoder %s (%s), %s, %ld frames queued (%ld ms)", !d ? "failed" : given ? "ready" : "opened",
            d ? f.codec : "-", gapless ? "gapless" : "not gapless", queued,
            e->out_open && e->out_fmt.rate ? queued * 1000 / (long)e->out_fmt.rate : 0);
    }
    if (!d || f.channels == 0 || f.channels > MAX_CH) {
        e->error_why = d ? 0 : decoder_open_why();
        if (d && d != e->dec) decoder_close(d);
        e->error = 1;
        return -1;
    }
    e->decoded = e->dec == d;                        /* (a CUE track carrying on: its file has played) */
    if (e->dec && e->dec != d) {                     /* (the same: a CUE track carrying on) */
        if (gapless) decoder_join(d, e->dec);       /* DSD: the filter carries on across the join */
        decoder_close(e->dec);
    }
    e->dec = d;
    snprintf(e->path, sizeof e->path, "%s", p->path);
    e->dec_net = decoder_is_stream(p->path);
    e->meta[0] = e->meta_url[0] = '\0';
    e->meta_seq++;
    e->dec_meta = 0;
    e->fmt = f;
    e->track_id = p->id;
    e->tag = p->tag;
    e->track_gain = p->gain;
    e->pos_frames = 0;
    e->rewind = 0;
    e->tempo_dirty = 1;
    e->seq++;
    e->error = e->error_why = 0;
    e->ended = 0;

    audio_format_t of = out_format(e, &f);
    int reopened = !e->out_open || !same_out_format(&e->out_fmt, &of);
    if (reopened) {
        /* (an output whose open keeps its queue playing: nothing to play out
         * first, and a skip drops what's queued as for the same format) */
        int keeps = e->out_open && e->out.open_keeps && e->out.open_keeps(e->out.ctx);
        if (keeps) {
            if (!gapless && !flushed) out_flush_soft(e);
        } else if (e->out_open) {
            if (gapless) e->out.drain(e->out.ctx);   /* let the previous track finish */
            else if (e->out.flush_soft) {            /* another rate: faded, and that played out, */
                if (!flushed) e->out.flush_soft(e->out.ctx);   /* before the close (dropped mid-waveform, */
                e->out.drain(e->out.ctx);            /* it clicked: about 30 ms, the fade's tail) */
            } else if (!flushed) {
                e->out.flush(e->out.ctx);
            }
        }
        out_open_for(e, &of);
    } else if (!gapless && !flushed) {
        out_flush_soft(e);                           /* same format: drop queued audio (fading it) */
    }
    LAT("engine: output %s for %u Hz, %u bits, %u ch (%s)", !reopened ? "kept" : e->out_open ? "opened" : "not opened",
        of.rate, of.bits, of.channels, gapless ? "gapless" : "not gapless");
    if (!gapless) { eq_reset(e->eq); crossfeed_reset(e->xf); }   /* (gapless: the filters carry on) */
    eq_sync(e, 0);
    return 0;
}


/* Playback first in line for the CPU: decoding and writing a chunk takes a
 * few ms, but on a busy H2 (the UI scrolling, the network drive serving a
 * download) a thread among the others can wait longer than the output's
 * buffer lasts, and that's a gap. SCHED_FIFO at a modest priority (below the
 * kernel's interrupt threads, 50); the kernel's real-time throttling leaves the
 * rest of the system 5 % of every second whatever happens. Without the right
 * to it, nice -10; without that either, as it was. Per thread: never the UI's,
 * and not for what it starts (bluealsa-cli, fathom-avrcp: SCHED_RESET_ON_FORK).
 * FATHOM_NO_RT in the environment: as it was (tools/h2-tests.sh: a test's
 * playback thread mustn't compete with the player's, nor starve the test's). */
void audio_thread_priority(int on)
{
#ifdef __linux__
    static int said;
    if (on && getenv("FATHOM_NO_RT")) return;
    struct sched_param sp = {.sched_priority = on ? 10 : 0};
#ifndef SCHED_RESET_ON_FORK
#define SCHED_RESET_ON_FORK 0x40000000
#endif
    int err = pthread_setschedparam(pthread_self(), on ? SCHED_FIFO | SCHED_RESET_ON_FORK : SCHED_OTHER, &sp);
    if (!err) {
        if (on && !said++) fprintf(stderr, "engine: playback thread at SCHED_FIFO %d\n", sp.sched_priority);
        if (on) return;
    }
    if (setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), on ? -10 : 0) == 0) {
        if (on && !said++) fprintf(stderr, "engine: playback thread at nice -10 (no SCHED_FIFO: %s)\n", strerror(err));
    } else if (on && !said++) {
        fprintf(stderr, "engine: playback thread at normal priority (%s)\n", strerror(errno));
    }
#else
    (void)on;
#endif
}

/* Called with mu held: the decoder has just gone to `frame` (a seek, the
 * resume's rewind): the filters forget what came before, and that is the
 * place now. */
static void restart_at(engine_t *e, uint64_t frame)
{
    eq_reset(e->eq);
    crossfeed_reset(e->xf);
    e->pos_frames = frame;
    e->rewind = 0;
    e->tempo_dirty = 1;
}

/* Called with mu held. A write on a paused output can wait for ever (a paused
 * ALSA PCM takes no more): before a command the thread must take up (a new
 * track, a seek), drop what's queued and unpause the output, so it returns. */
static void unblock(engine_t *e)
{
    if (!e->writing || e->state == ENG_PLAYING || !e->out_open) return;
    e->cut++;
    e->out.flush(e->out.ctx);
    e->out.pause(e->out.ctx, 0);
}

/* Called with mu held. The last track's end is playing out (the drain, without
 * mu): a new track or a seek, whose audio replaces it anyway, ends that at once
 * (a flush wakes a drain, as for a stop), rather than after up to a second.
 * Not on an output that fades (flush_soft): there the engine's thread waits
 * for most of the end itself and takes the command with a fade (run(): the
 * end of the last track); only its last fifth of a second is drained. */
static void cut_drain(engine_t *e)
{
    if (e->draining && e->out_open && !e->out.flush_soft) e->out.flush(e->out.ctx);
}

/* Called with mu held, on the engine thread, around something long done
 * without mu (a write, a drain, a seek, a file's open): `writing` keeps
 * engine_switch_output() from changing the output meanwhile (it waits for
 * writing to be 0, and is woken here). */
static void unlocked_begin(engine_t *e)
{
    e->writing = 1;
    pthread_mutex_unlock(&e->mu);
}

static void unlocked_end(engine_t *e)
{
    pthread_mutex_lock(&e->mu);
    e->writing = 0;
    if (e->hold) pthread_cond_broadcast(&e->cv);
}

/* Called with mu held, on the engine thread: the decoder to `frame`, without
 * mu and at an ordinary priority. An MP3 with no index is read from the
 * start up to there (seconds, an hour in): holding mu meanwhile held up
 * everyone asking the engine's status (the UI), and at the playback
 * thread's priority it took the CPU from them too. `writing` keeps
 * engine_switch_output() from changing things meanwhile, as during a write. */
static int seek_unlocked(engine_t *e, uint64_t frame, uint32_t ms)
{
    decoder_t *dec = e->dec;
    e->seeking = 1;
    e->seek_to = ms;
    unlocked_begin(e);
    audio_thread_priority(0);
    uint32_t t0 = clock_ms32_set();
    int rc = decoder_seek(dec, frame);
    uint32_t took = clock_ms32_set() - t0;
    if (took > 300) fprintf(stderr, "engine: a seek to %u:%02u took %u ms\n", ms / 60000, ms / 1000 % 60, took);
    audio_thread_priority(1);
    unlocked_end(e);
    e->seeking = 0;
    e->decoded = 1;                    /* (a jump to its very end isn't a file with nothing in it) */
    return rc;
}

/* Called with mu held, on the engine thread: a play command's file opened
 * without mu, as seek_unlocked() seeks. A file not read lately costs the
 * card's time to open (its folder, the FAT, its header: tens of ms, more for
 * a big tag): holding mu meanwhile held up everyone asking the engine's
 * status (the UI, at every key and tick). `writing` keeps
 * engine_switch_output() from changing things meanwhile; `opening` keeps the
 * command "starting" for the status and for a pause, now that cmd_play is
 * free for a newer one. The caller looks, on return, at whether it was
 * stopped (opening cleared) or replaced (cmd_play) meanwhile. */
/* Called with mu held. What was opened ahead is let go (the queue changed,
 * playback stopped): its file closed, and the next change of song opens
 * its own as before. */
static void pre_drop(engine_t *e)
{
    if (e->pre) decoder_close(e->pre);
    e->pre = NULL;
    e->pre_path[0] = '\0';
}

/* Called with mu held, which it lets go of while the file is opened: the
 * track to follow, opened as soon as the one that's on has been decoded to
 * its end. The output still has what's queued to play (a second, for a file
 * on the H2's DAC) and this thread has nothing to feed it meanwhile, so the
 * open costs nothing; it used to be left until the queue was down to what a
 * join needs (a fifth of a second), and a file that took longer than that to
 * open (a big picture to pass over, a card busy with something else) left a
 * gap. Once per file: the result waits in e->pre for the change of song. */
static void preopen(engine_t *e)
{
    const pending_t *p = &e->next[0];
    unsigned flags = dop_flags(e);
    if (!strcmp(e->pre_path, p->path) && e->pre_flags == flags) return;   /* opened, or tried */
    pre_drop(e);
    /* (the next CUE track of the same file, from where this one ends: the
     * decoder that's on carries on into it, decoder_continue. Another part of
     * it (a CUE album shuffled) is opened as any other file: left to the
     * change, it was opened there with mu held, at the thread's priority.) */
    if (decoder_is_stream(p->path) || decoder_continues(e->dec, p->path)) return;
    char path[sizeof e->pre_path];
    snprintf(path, sizeof path, "%s", p->path);
    snprintf(e->pre_path, sizeof e->pre_path, "%s", path);
    e->pre_flags = flags;
    audio_format_t f;
    pthread_mutex_unlock(&e->mu);
    decoder_t *d = decoder_open_flags(path, &f, flags);
    pthread_mutex_lock(&e->mu);
    /* (asked for again meanwhile, by another file's turn: this one isn't it) */
    if (strcmp(e->pre_path, path) || e->pre_flags != flags || e->pre) {
        if (d) decoder_close(d);
        return;
    }
    e->pre = d;
    if (d) e->pre_fmt = f;
}

static decoder_t *open_unlocked(engine_t *e, const pending_t *p, audio_format_t *f)
{
    unsigned flags = dop_flags(e);
    e->opening = 1;
    e->open_start_ms = p->start_ms;
    unlocked_begin(e);
    decoder_t *d = decoder_open_flags(p->path, f, flags);
    unlocked_end(e);
    /* DoP turned off while it opened (another output, a volume): never DoP
     * to a DAC that may not know it. Opened again as PCM (rare: here, with mu). */
    if (d && f->dop && !dop_flags(e)) {
        decoder_close(d);
        d = decoder_open_flags(p->path, f, 0);
    }
    return d;
}

static void *run(void *arg)
{
    engine_t *e = arg;
    audio_thread_priority(1);
    pthread_mutex_lock(&e->mu);
    while (!e->quit) {
        /* what was opened ahead is for the track lined up next, while this one plays to its end */
        if (e->pre_path[0] && (e->cmd_play.valid || e->state != ENG_PLAYING || !e->n_next ||
                               strcmp(e->pre_path, e->next[0].path)))
            pre_drop(e);
        if (e->cmd_play.valid) {
            pending_t p = e->cmd_play;
            e->cmd_play.valid = 0;
            e->start_missed = 0;               /* (the last track's: not this one's, while it connects or opens) */
            e->end_lost = 0;
            LAT("engine: play %s", p.path);
            decoder_t *nd = NULL;
            audio_format_t nf;
            int flushed = 0, opened = 1;
            if (decoder_is_stream(p.path)) {
                /* Connecting takes seconds: not with mu held. Whatever is playing
                 * stops meanwhile (a stream's connection is dropped), faded as
                 * for a skip to a file (dropped mid-waveform, it clicked). */
                if (e->dec) {
                    if (e->out_open) out_flush_soft(e);
                    decoder_close(e->dec);
                    e->dec = NULL;
                    e->dec_net = 0;
                }
                e->state = ENG_STOPPED;
                flag_set(&e->net_abort, 0);
                e->connecting = 1;
                e->meta[0] = e->meta_url[0] = '\0';
                e->meta_seq++;
                pthread_mutex_unlock(&e->mu);
                /* Connecting (TLS, probing the stream) is seconds of CPU with
                 * nothing to play yet: not ahead of the UI. */
                audio_thread_priority(0);
                nd = decoder_open_ex(p.path, &nf, &e->net_abort);
                LAT("engine: stream %s", nd ? "open" : "failed");
                audio_thread_priority(1);
                pthread_mutex_lock(&e->mu);
                e->connecting = 0;
                if (e->cmd_play.valid || flag_get(&e->net_abort) || e->quit) {   /* replaced or stopped meanwhile */
                    if (nd) decoder_close(nd);
                    if (!e->cmd_play.valid) e->start_paused = 0;      /* (else it is the new command's) */
                    continue;
                }
                if (!nd) {
                    e->error = 1;
                    e->error_why = decoder_open_why();   /* (no internet, the server's answer: decoder_open_ex was on this thread) */
                    e->state = ENG_STOPPED;
                    e->start_paused = 0;
                    continue;
                }
            } else {
                /* A file. What was playing stops sounding now, at the key
                 * press: its queue is dropped (faded) before the new file is
                 * opened, not after (a file not read lately takes a while to
                 * open, and the old track played on through it). This thread
                 * writes nothing meanwhile. */
                if (e->out_open) {
                    out_flush_soft(e);
                    flushed = 1;
                }
                nd = open_unlocked(e, &p, &nf);
                if (!e->opening || e->cmd_play.valid || e->quit) {
                    /* stopped, or another asked for, while it opened: this one
                     * is dropped unheard (start_paused is the new command's) */
                    e->opening = 0;
                    if (nd) decoder_close(nd);
                    continue;
                }
                e->opening = 0;
                opened = nd != NULL;
            }
            if (opened && start_track(e, &p, 0, nd, &nf, flushed) == 0) {
                e->state = e->start_paused ? ENG_PAUSED : ENG_PLAYING;
                if (e->out_open) e->out.pause(e->out.ctx, e->start_paused);
                e->start_paused = 0;
                /* From where it was left, before a sample is written (this thread
                 * writes nothing until it's done). A pause or a stop meanwhile
                 * acts on the state just set, as for any track. A streamed
                 * episode too: FFmpeg asks its server for the file from there
                 * (a server that can't: from its start, which the status shows) */
                e->start_missed = 0;
                if (p.start_ms && e->fmt.rate) {
                    decoder_t *dec = e->dec;
                    uint64_t frame = (uint64_t)p.start_ms * e->fmt.rate / 1000;
                    int rc = seek_unlocked(e, frame, p.start_ms);
                    if (dec != e->dec || e->cmd_play.valid || e->quit) continue;   /* (replaced meanwhile) */
                    e->start_missed = rc != 0;
                    if (e->cmd_seek) rc = -1;                 /* (a seek asked meanwhile: that one next) */
                    if (rc == 0) e->pos_frames = frame;
                    e->tempo_dirty = 1;
                }
            } else {
                if (e->out_open) e->out.flush(e->out.ctx);   /* (what played before stops too) */
                track_failed(e, &p);
            }
            e->start_paused = 0;
            continue;
        }
        if (e->cmd_seek && e->dec) {
            e->cmd_seek = 0;
            decoder_t *dec = e->dec;
            uint64_t frame = (uint64_t)e->seek_ms * e->fmt.rate / 1000;
            int rc = seek_unlocked(e, frame, e->seek_ms);
            if (dec != e->dec || e->cmd_play.valid || e->quit) continue;   /* (replaced meanwhile) */
            if (e->cmd_seek) rc = -1;                    /* (another seek asked meanwhile: that one next) */
            if (rc == 0) {
                out_flush_soft(e);
                restart_at(e, frame);
            }
            if (e->state == ENG_PAUSED && e->out_open) e->out.pause(e->out.ctx, 1);   /* (unblock() unpaused it) */
            continue;
        }
        if (e->rewind && e->state == ENG_PLAYING && e->dec) {
            /* resumed on an output that dropped its queue at the pause: from
             * where it was heard to stop, not from where the decoder got to
             * (a seek, without mu, as any other: every resume on Bluetooth) */
            e->rewind = 0;
            decoder_t *dec = e->dec;
            uint64_t to = e->rewind_to;
            int rc = seek_unlocked(e, to, e->fmt.rate ? (uint32_t)(to * 1000 / e->fmt.rate) : 0);
            if (dec != e->dec || e->cmd_play.valid || e->quit || e->cmd_seek) continue;   /* (replaced meanwhile) */
            if (rc == 0) {
                if (e->out_open) e->out.flush(e->out.ctx);
                restart_at(e, to);                   /* (and no rewind: a pause meanwhile dropped nothing new) */
            }
            continue;
        }
        if (e->state == ENG_STOPPED && e->dec && e->dec_net && !e->writing) {
            decoder_close(e->dec);              /* a stopped stream: hang up */
            e->dec = NULL;
            e->dec_net = 0;
            continue;
        }
        if (e->state == ENG_PLAYING && e->dec && !e->out_open && !e->hold) {
            /* The output didn't open for this track (as it started, after a
             * change of output or of EQ). Gone (a USB DAC unplugged, the
             * Bluetooth link down): paused, as when a write fails, and tried
             * again at the resume. Not a format it takes (a 22 kHz MP3 over
             * Bluetooth, 5.1): the track fails, and the player moves on.
             * Only while playing: paused, nothing starts by itself. */
            if (e->open_rc == OPEN_AGAIN) {
                audio_format_t of = out_format(e, &e->fmt);
                out_open_for(e, &of);
            } else if (e->open_rc == -2) {
                e->state = ENG_PAUSED;
                e->out_lost = 1;
                e->open_rc = OPEN_AGAIN;
            } else {
                fprintf(stderr, "engine: no output for %s\n", e->path);
                decoder_close(e->dec);
                e->dec = NULL;
                e->dec_net = 0;
                failed(e, 1);
            }
            continue;
        }
        if (e->pause_fade) {
            /* Paused on an output that fades (engine_pause): what's queued
             * taken back but a period, and the 8 ms after it faded out
             * (flush_soft); that played, then the output paused, holding
             * silence. A resume meanwhile: it plays on from what was heard
             * (the rewind), the fade's few ms again. */
            e->pause_fade = 0;
            if (e->state != ENG_PAUSED || !e->out_open) continue;
            long before = e->out.delay(e->out.ctx);
            out_flush_soft(e);
            long left = e->out.delay(e->out.ctx);
            if (left < 0) left = 0;
            rewind_dropped(e, before - left, before);
            uint32_t rate = e->out_fmt.rate ? e->out_fmt.rate : 44100;
            long ms = left * 1000 / (long)rate + 10;   /* (and a little more: the DMA reads ahead) */
            while (ms > 0 && e->state == ENG_PAUSED && !e->cmd_play.valid && !e->cmd_seek && !e->quit) {
                pthread_mutex_unlock(&e->mu);
                usleep((ms > 10 ? 10 : ms) * 1000);
                pthread_mutex_lock(&e->mu);
                ms -= 10;
            }
            if (e->state == ENG_PAUSED && e->out_open && !e->cmd_play.valid && !e->quit) e->out.pause(e->out.ctx, 1);
            continue;
        }
        if (e->spared == SPARE_DUE && e->state == ENG_PAUSED && !e->hold) {
            /* a long pause (engine_tick dropped the queue): the output's memory for it given back,
             * here, where no write is under way */
            e->spared = SPARE_DONE;
            if (e->out_open && e->out.idle) e->out.idle(e->out.ctx, OUT_IDLE_FREE);
            continue;
        }
        if (e->hold || e->state != ENG_PLAYING || !e->dec || !e->out_open) {
            /* (a wait for the queue to play down starts again after this: a
             * pause in one, kept for longer than NAP_MAX_MS, gave up on it at
             * the resume, and the next track was "on" a second early) */
            e->nap_since = 0;
            pthread_cond_wait(&e->cv, &e->mu);
            continue;
        }

        eq_sync(e, 1);                               /* the EQ changed meanwhile */
        if (e->depth_dirty) {                        /* ...or the width, gain or balance: a 16-bit output opens at 24 */
            e->depth_dirty = 0;
            audio_format_t wo = out_format(e, &e->fmt);
            if (e->out_open && !same_out_format(&e->out_fmt, &wo)) out_deepen(e, &wo, 1);
        }
        if (!e->out_open || e->rewind) continue;     /* (reopened: back to what was heard, or it didn't open) */
        if (shallow_now(e) && queue_over(e) && nap(e)) continue;   /* (a fade, a setting just changed) */
        decoder_t *dec = e->dec;
        eq_t *eq = e->eq;
        crossfeed_t *xf = e->xf;
        int ch = e->fmt.channels;
        float gain = e->fmt.dop ? 1.0f : e->gain * e->fade * e->track_gain;
        float bl = ch == 2 && !e->fmt.dop ? e->bal[0] : 1.0f, br = ch == 2 && !e->fmt.dop ? e->bal[1] : 1.0f;
        int width = ch == 2 && !e->fmt.dop ? e->width : WIDTH_NORMAL;
        long w = 0;
        unsigned cut = e->cut;
        meter_t *mt = e->meter_on && !e->fmt.dop ? e->meter : NULL;   /* (DSD over PCM isn't sound to measure) */
        /* emptied here, on the thread that feeds it: on the UI's, it could
         * clear the history under a meter_feed under way (no lock between
         * them: feeding runs without mu) */
        if (mt && e->meter_reset_due) {
            meter_reset(mt);
            e->meter_reset_due = 0;
        }
        uint64_t written = e->out_written;
        uint32_t rate = e->fmt.rate;
        /* faster: through the stretch (made for this format, afresh when asked) */
        tempo_t *tp = NULL;
        if (e->speed != 100 && ch <= 2 && !e->fmt.dop && e->fmt.rate) {
            if (!e->tbuf) e->tbuf = malloc((size_t)TBUF_FRAMES * 2 * sizeof *e->tbuf);
            if (e->tempo && (e->tempo_rate != e->fmt.rate || e->tempo_ch != ch)) {
                tempo_free(e->tempo);
                e->tempo = NULL;
            }
            if (!e->tempo && e->tbuf) {
                e->tempo = tempo_new(e->fmt.rate, ch, e->speed);
                e->tempo_rate = e->fmt.rate;
                e->tempo_ch = ch;
            }
            if (e->tempo && e->tempo_dirty) {
                tempo_set_speed(e->tempo, e->speed);
                tempo_reset(e->tempo);
            }
            tp = e->tempo;
        }
        else if (e->speed == 100 && e->tempo) {          /* back to normal: its memory back */
            tempo_free(e->tempo);
            e->tempo = NULL;
            free(e->tbuf);
            e->tbuf = NULL;
        }
        e->tempo_dirty = 0;
        if (e->spared) {                             /* (after a long pause: before anything is written) */
            if (e->spared == SPARE_DONE && e->out.idle) e->out.idle(e->out.ctx, OUT_IDLE_BACK);
            e->spared = SPARE_NONE;
        }
        int net = e->dec_net;
        decoder_set_next(dec, e->n_next && !decoder_is_stream(e->next[0].path) ? e->next[0].path : NULL);
        unlocked_begin(e);
        if (net) __atomic_store_n(&e->net_read_ms, clock_ms32_set(), __ATOMIC_RELAXED);
        long n = decoder_read(dec, e->buf, CHUNK_FRAMES);
        __atomic_store_n(&e->net_read_ms, 0, __ATOMIC_RELAXED);   /* (read by engine_status without the lock) */
        if (n > 0) {
            if (width != WIDTH_NORMAL) {             /* the width first: the balance is of what comes out of it */
                int32_t ka, kb;
                width_coeffs(width, &ka, &kb);
                width_run(e->buf, n, ka, kb);
            }
            if (bl != 1.0f || br != 1.0f) gain_run2(e->buf, n, gain_q28(gain * bl), gain_q28(gain * br));
            else if (gain != 1.0f) gain_run(e->buf, n * ch, gain_q28(gain));
            if (eq) eq_run(eq, e->buf, n);
            if (xf) crossfeed_run(xf, e->buf, n);
            /* a stop, a skip or a seek while it decoded: the old track's, not written */
            pthread_mutex_lock(&e->mu);
            int old = e->cut != cut;
            pthread_mutex_unlock(&e->mu);
            if (!old && tp) {
                long tn = tempo_run(tp, e->buf, n, e->tbuf, TBUF_FRAMES);
                w = tn > 0 ? e->out.write(e->out.ctx, e->tbuf, tn) : 0;
            } else if (!old) {
                w = e->out.write(e->out.ctx, e->buf, n);
            }
            if (w > 0 && mt) meter_feed(mt, tp ? e->tbuf : e->buf, w, ch, rate, written + (uint64_t)w);
        }
        unlocked_end(e);
        if (w > 0) e->out_written += (uint64_t)w;
        /* A cut while it wrote: the other thread's flush dropped what was
         * queued, but a write it woke can still put the rest of its chunk in
         * after (ALSA's, woken once the PCM is prepared again: it starts and
         * plays it; after a stop nothing would drop it). Dropped here, where
         * no write is under way. */
        if (e->cut != cut && e->out_open && !e->hold) e->out.flush(e->out.ctx);
        if (dec != e->dec) continue;   /* a play command replaced the track meanwhile */
        if (e->dec_net) {
            char m[sizeof e->meta], u[sizeof e->meta_url];
            unsigned ms = decoder_meta(dec, m, sizeof m, u, sizeof u);
            if (ms != e->dec_meta) {
                e->dec_meta = ms;
                snprintf(e->meta, sizeof e->meta, "%s", m);
                snprintf(e->meta_url, sizeof e->meta_url, "%s", u);
                e->meta_seq++;
            }
        }
        if (w < 0 && !e->hold && e->cut == cut) {   /* the device went away (USB DAC unplugged) */
            e->state = ENG_PAUSED;
            e->out_lost = 1;
            /* What the output had queued went with it (a Bluetooth link that
             * stalled: about a second, which it still reports as its delay):
             * at the resume, from what was heard, as after a pause. */
            long lost = e->out_open ? e->out.delay(e->out.ctx) : 0;
            rewind_dropped(e, lost, lost);
            continue;
        }
        if (n > 0) {
            e->pos_frames += (uint64_t)n;
            e->decoded = 1;
            e->nap_since = 0;
            continue;
        }
        /* A file that opened and had nothing in it to play (a header and no
         * more): a track that can't be played, as one that didn't open, once
         * what's queued before it has played out. Taken as played to its end,
         * with repeat one it was lined up and "played" some 300 times a
         * second, for ever (and with one to follow, passed over unsaid). */
        int empty = !e->decoded && !e->dec_net;
        /* A seek asked for while the end was read, or while the next file
         * was opened ahead (below, without mu: tens of ms, more on a busy
         * card): it is the track that's on's, taken at the top. Left to
         * after the change of track, it moved the next one instead (where
         * the queue isn't let play down first: a USB DAC, Bluetooth). */
        if (e->cmd_seek) continue;
        /* The end of the track, with one to follow: that one's file is
         * opened now (preopen), and the change itself not yet, while the
         * output has more queued than it needs (the end comes round again:
         * commands are taken meanwhile, and the decoder says 0 again). */
        if (e->n_next && !e->cmd_play.valid && !empty && !e->bad.valid) {
            preopen(e);
            if (dec != e->dec || e->quit || e->cmd_play.valid || e->cmd_seek || e->state != ENG_PLAYING)
                continue;                            /* (changed while it opened) */
        }
        if (e->n_next && !e->cmd_play.valid && !empty && !e->bad.valid && queue_over(e) && nap(e)) continue;
        e->nap_since = 0;
        /* end of track: gapless successor, or stop (a play asked for meanwhile comes first) */
        if (e->n_next && !e->cmd_play.valid && !empty && !e->bad.valid) {
            pending_t p = e->next[0];
            audio_format_t cf;
            memmove(&e->next[0], &e->next[1], (size_t)--e->n_next * sizeof e->next[0]);
            /* the next CUE track of the same file: the decoder just carries on */
            if (decoder_continue(dec, p.path, &cf) == 0 && start_track(e, &p, 1, dec, &cf, 0) == 0) continue;
            if (!decoder_is_stream(p.path)) {
                /* the one opened ahead, if it is this file's and still fits (DoP or not) */
                decoder_t *pd = NULL;
                audio_format_t pf;
                if (e->pre && !strcmp(e->pre_path, p.path) && e->pre_flags == dop_flags(e)) {
                    pd = e->pre;
                    pf = e->pre_fmt;
                    e->pre = NULL;
                }
                pre_drop(e);
                if (start_track(e, &p, 1, pd, pd ? &pf : NULL, 0) == 0) continue;
            }
            e->bad = p;                              /* it can't be played: this one plays out first */
        }
        /* (another asked for meanwhile, as when a station is left: that one
         * now, at the top, not after what's queued has played out) */
        if (e->cmd_play.valid) continue;
        /* On an output that fades (the H2's DAC: up to a second queued), the
         * queue plays down here, commands taken as they come (the end comes
         * round again), so a seek or a new track then fades what's left on
         * this thread; the drain is left the last fifth of a second. (Drained
         * from the start, a seek meanwhile was lost and a new track waited.) */
        if (e->out.flush_soft && e->out.delay(e->out.ctx) > (long)e->out_fmt.rate / 5 && nap(e)) continue;
        e->nap_since = 0;
        e->draining = 1;
        unlocked_begin(e);
        e->out.drain(e->out.ctx);
        unlocked_end(e);
        e->draining = 0;
        /* Paused while the last of it played out, on an output that drops its
         * queue at a pause (ALSA can't pause a PCM that is draining, and
         * out_alsa drops instead; Bluetooth ends its stream): not the end.
         * The rest is played at the resume, from what was heard (the rewind
         * engine_pause set), and the end comes round again. It ended there,
         * paused: the last second of a queue's last song lost, and Play
         * started the song over. Nor is a seek asked meanwhile (scrubbing
         * back, Prev in an episode): it was lost, and playback stopped. */
        if (dec == e->dec && !e->cmd_play.valid && e->state != ENG_STOPPED && (e->rewind || e->cmd_seek) &&
            !empty)
            continue;
        if (dec == e->dec && !e->cmd_play.valid && e->state != ENG_STOPPED) {
            /* A next track queued while it drained: on to it (the end comes
             * round again). A track shorter than the output's buffer ends
             * before the player has queued its successor: on the H2's one
             * core this thread (real-time) gets there first, and it stopped. */
            if (!e->bad.valid && !empty && e->n_next) continue;
            if (e->bad.valid) {
                e->bad.valid = 0;
                track_failed(e, &e->bad);
            } else if (empty) {
                fprintf(stderr, "engine: nothing to play in %s\n", e->path);
                e->n_next = 0;
                failed(e, 0);
            } else {
                e->state = ENG_STOPPED;
                e->ended = 1;
                e->end_lost = e->dec_net && decoder_net_lost(dec);
                e->stop_seq++;
            }
        }
    }
    pthread_mutex_unlock(&e->mu);
    return NULL;
}

engine_t *engine_new(const audio_output_t *out)
{
    engine_t *e = calloc(1, sizeof *e);
    if (!e) return NULL;
    e->out = *out;
    e->gain = 1.0f;
    e->fade = 1.0f;
    e->track_gain = 1.0f;
    e->bal[0] = e->bal[1] = 1.0f;
    e->speed = 100;
    e->width = WIDTH_NORMAL;
    /* Priority inheritance: the UI thread holding the lock (engine_status)
     * runs at the playback thread's priority until it lets go, so a busy H2
     * can't hold playback up behind it. */
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
#if defined(__linux__) && defined(PTHREAD_PRIO_INHERIT)
    pthread_mutexattr_setprotocol(&ma, PTHREAD_PRIO_INHERIT);
#endif
    if (pthread_mutex_init(&e->mu, &ma)) pthread_mutex_init(&e->mu, NULL);
    pthread_mutexattr_destroy(&ma);
    pthread_cond_init(&e->cv, NULL);
    e->spare_ms = ENGINE_PAUSE_SPARE_MS;
    if (pthread_create(&e->thread, NULL, run, e)) { free(e); return NULL; }
    return e;
}

void engine_free(engine_t *e)
{
    if (!e) return;
    pthread_mutex_lock(&e->mu);
    e->quit = 1;
    flag_set(&e->net_abort, 1);
    pthread_cond_signal(&e->cv);
    pthread_mutex_unlock(&e->mu);
    /* The thread may be blocked in out.write() waiting for paused audio to
     * drain: unpause and drop the queue so the write returns. */
    if (e->out_open) {
        e->out.pause(e->out.ctx, 0);
        e->out.flush(e->out.ctx);
    }
    pthread_join(e->thread, NULL);
    if (e->dec) decoder_close(e->dec);
    if (e->pre) decoder_close(e->pre);
    if (e->out_open) e->out.close(e->out.ctx);
    eq_destroy(e->eq);
    crossfeed_free(e->xf);
    tempo_free(e->tempo);
    free(e->tbuf);
    meter_free(e->meter);
    pthread_mutex_destroy(&e->mu);
    pthread_cond_destroy(&e->cv);
    free(e);
}

static void set_pending(pending_t *p, const char *path, int64_t id, float gain, uint32_t tag)
{
    snprintf(p->path, sizeof p->path, "%s", path);
    p->id = id;
    p->gain = gain;
    p->tag = tag;
    p->start_ms = 0;
    p->valid = 1;
}

void engine_play(engine_t *e, const char *path, int64_t id) { engine_play_gain(e, path, id, 1.0f); }
void engine_queue_next(engine_t *e, const char *path, int64_t id) { engine_queue_next_gain(e, path, id, 1.0f); }

void engine_play_gain(engine_t *e, const char *path, int64_t id, float gain)
{
    engine_play_at(e, path, id, gain, 0, 0);
}

void engine_play_at(engine_t *e, const char *path, int64_t id, float gain, uint32_t start_ms, int paused)
{
    pthread_mutex_lock(&e->mu);
    set_pending(&e->cmd_play, path, id, gain, 0);
    e->cmd_play.start_ms = start_ms;
    unblock(e);        /* (paused: the thread may be waiting in a write; playing, it
                        * ends within a chunk, and the new track's fade follows) */
    cut_drain(e);      /* (or the end of the last track playing out) */
    e->ended = e->error = e->error_why = 0;   /* (they were the last track's) */
    e->start_paused = !!paused;   /* (with the command, under the one lock: the thread can't start it playing first) */
    e->n_next = 0;
    e->bad.valid = 0;
    e->cmd_seek = 0;   /* (a seek still pending was for the old track; a resume seeks after this) */
    if (e->connecting || e->dec_net) flag_set(&e->net_abort, 1);   /* stop waiting on the network */
    pthread_cond_signal(&e->cv);
    pthread_mutex_unlock(&e->mu);
}

void engine_queue_next_gain(engine_t *e, const char *path, int64_t id, float gain)
{
    engine_track_t t = {path, id, gain, 0};
    engine_queue_ahead(e, &t, path ? 1 : 0);
}

void engine_queue_ahead(engine_t *e, const engine_track_t *t, int n)
{
    if (n > ENGINE_AHEAD) n = ENGINE_AHEAD;
    pthread_mutex_lock(&e->mu);
    for (int i = 0; i < n; i++) set_pending(&e->next[i], t[i].path, t[i].id, t[i].gain, t[i].tag);
    e->n_next = n;
    e->bad.valid = 0;                   /* (what failed is tried again if it is still lined up) */
    pthread_mutex_unlock(&e->mu);
}

void engine_pause(engine_t *e, int on)
{
    pthread_mutex_lock(&e->mu);
    /* (asked for, its file being opened, or its stream being connected: the
     * state is STOPPED all through a connection, and a pause then did
     * nothing: an episode sounded once it had connected) */
    int starting = e->cmd_play.valid || e->opening || e->connecting;
    if (on && starting) {
        e->start_paused = 1;            /* the track about to start starts paused */
    } else if (!on && starting) {
        e->start_paused = 0;
    } else if (on && e->state == ENG_PLAYING && e->out_open && e->out.flush_soft && e->out.pause_fades &&
               e->out.pause_fades(e->out.ctx) && !e->fmt.dop && !e->draining && e->dec && !e->dec_net &&
               ahead_frames(e, e->out.delay(e->out.ctx)) <= (int64_t)e->pos_frames) {
        /* An output that fades (the H2's DAC): faded to silence before it
         * pauses, on the engine's thread, between writes (the loop: the
         * pause_fade branch). The H2's I2S repeats its last sample to a DAC
         * that stays unmuted while paused: stopped mid-waveform, a level was
         * held that each volume step (the DAC's own) moved, with a click.
         * What's taken back is played again at the resume: so not a stream
         * (its place can't be gone back to), nor just after a gapless change
         * (the queue still holds the last track's end, which would be lost). */
        e->state = ENG_PAUSED;
        e->paused_since = 0;
        e->pause_fade = 1;
        pthread_cond_signal(&e->cv);
    } else if (on && e->state == ENG_PLAYING) {
        e->state = ENG_PAUSED;
        e->paused_since = 0;            /* (counted from the next engine_tick) */
        long before = e->out_open ? e->out.delay(e->out.ctx) : 0;
        e->out.pause(e->out.ctx, 1);
        long after = e->out_open ? e->out.delay(e->out.ctx) : 0;
        /* An output that drops what's queued as it pauses (Bluetooth ends the
         * stream: up to a second) would resume past what was heard: go back
         * to it at the resume. */
        rewind_dropped(e, before - after, before);
    } else if (!on && e->state == ENG_PAUSED) {
        e->state = ENG_PLAYING;
        e->pause_fade = 0;              /* (resumed before the fade: nothing was taken back, it plays on) */
        e->out_lost = 0;                /* (tried again: lost again, it says so again) */
        e->out.pause(e->out.ctx, 0);
        pthread_cond_signal(&e->cv);
    }
    pthread_mutex_unlock(&e->mu);
}

void engine_set_pause_spare_ms(engine_t *e, uint32_t ms)
{
    pthread_mutex_lock(&e->mu);
    e->spare_ms = ms;
    pthread_mutex_unlock(&e->mu);
}

void engine_tick(engine_t *e)
{
    if (pthread_mutex_trylock(&e->mu) != 0) return;
    uint32_t now = clock_ms32_set();
    if (e->state != ENG_PAUSED) e->paused_since = 0;
    else if (!e->paused_since) e->paused_since = now ? now : 1;
    /* Paused this long, on a file (a stream's place can't be gone back to), with
     * nothing else under way (a command, a seek, the end being played out, the
     * output being changed or lost), on an output with memory to give back
     * (not Bluetooth): what's queued is dropped as such an output does at the
     * pause, and the resume goes back to what was heard. (A pause that faded
     * dropped it already, the way back set then: only the memory goes.)
     * Not when the queue reaches into the track before (just after a gapless
     * change: its last moments would be lost). */
    if (e->paused_since && !e->spared && now - e->paused_since >= e->spare_ms && e->out_open && e->dec &&
        !e->dec_net && !e->out_lost && !e->hold && !e->seeking && !e->draining && !e->cmd_play.valid &&
        !e->cmd_seek && !e->opening && !e->connecting && e->out.idle && e->out.idle(e->out.ctx, OUT_IDLE_ASK)) {
        long queued = e->out.delay(e->out.ctx);
        if (ahead_frames(e, queued) <= (int64_t)e->pos_frames) {
            e->cut++;                       /* (a write it wakes is cut short, not a device gone) */
            e->out.flush(e->out.ctx);
            rewind_dropped(e, queued, queued);
            e->spared = SPARE_DUE;          /* (the engine's thread gives the memory back) */
            pthread_cond_signal(&e->cv);
        }
    }
    pthread_mutex_unlock(&e->mu);
}

void engine_stop(engine_t *e)
{
    pthread_mutex_lock(&e->mu);
    e->n_next = 0;
    e->bad.valid = 0;
    e->cmd_play.valid = 0;
    e->opening = 0;                     /* (a file being opened for a play command: dropped, as the command) */
    if (e->connecting || e->dec_net) flag_set(&e->net_abort, 1);
    if (e->out_open) {
        e->cut++;                       /* a write this cuts short isn't an unplugged device */
        e->out.flush(e->out.ctx);
        if (e->state == ENG_PAUSED) e->out.pause(e->out.ctx, 0);   /* (a write waiting on it returns) */
    }
    e->state = ENG_STOPPED;
    pthread_cond_signal(&e->cv);
    pthread_mutex_unlock(&e->mu);
}

void engine_seek_ms(engine_t *e, uint32_t ms)
{
    pthread_mutex_lock(&e->mu);
    e->seek_ms = ms;
    e->cmd_seek = 1;
    unblock(e);        /* (paused: the thread may be waiting in a write) */
    cut_drain(e);
    pthread_cond_signal(&e->cv);
    pthread_mutex_unlock(&e->mu);
}

/* (A USB DAC's software volume: turned down during a 16-bit track that went out
 * as 16 bits, the output opens again at 24, as for the EQ; it was cut to 16
 * until the next track. The sleep timer's fade doesn't: on the H2's own DAC
 * it would reopen the output as the fade starts, a gap.) */
void engine_set_gain(engine_t *e, float gain)
{
    pthread_mutex_lock(&e->mu);
    float g = gain < 0 ? 0 : gain;
    if (g != e->gain) {
        e->gain = g;
        e->depth_dirty = 1;
        pthread_cond_signal(&e->cv);
    }
    pthread_mutex_unlock(&e->mu);
}

void engine_describe_output(engine_t *e, char *out, int cap)
{
    pthread_mutex_lock(&e->mu);
    if (e->out_open && e->out.describe) e->out.describe(e->out.ctx, out, cap);
    else if (cap > 0) out[0] = '\0';
    pthread_mutex_unlock(&e->mu);
}

void engine_set_balance(engine_t *e, float left, float right)
{
    pthread_mutex_lock(&e->mu);
    float l = left < 0 ? 0 : left > 1 ? 1 : left, r = right < 0 ? 0 : right > 1 ? 1 : right;
    if (l != e->bal[0] || r != e->bal[1]) {
        sound_changed(e);
        e->depth_dirty = 1;             /* (a gain on one side: a 16-bit output opens at 24, as for the volume) */
        pthread_cond_signal(&e->cv);
    }
    e->bal[0] = l;
    e->bal[1] = r;
    pthread_mutex_unlock(&e->mu);
}

void engine_set_eq(engine_t *e, const eq_profile_t *p)
{
    pthread_mutex_lock(&e->mu);
    if (e->eq_on != (p != NULL) || (p && memcmp(&e->eq_prof, p, sizeof *p))) sound_changed(e);
    e->eq_on = p != NULL;
    if (p) e->eq_prof = *p;
    e->eq_gen++;
    pthread_cond_signal(&e->cv);
    pthread_mutex_unlock(&e->mu);
}

void engine_set_crossfeed(engine_t *e, int level)
{
    pthread_mutex_lock(&e->mu);
    int xl = level < XF_OFF || level >= XF_LEVELS ? XF_OFF : level;
    if (xl != e->xf_level) sound_changed(e);
    e->xf_level = xl;
    pthread_cond_signal(&e->cv);
    pthread_mutex_unlock(&e->mu);
}

void engine_set_width(engine_t *e, int pct)
{
    pthread_mutex_lock(&e->mu);
    int w = pct < WIDTH_MONO ? WIDTH_MONO : pct > WIDTH_MAX ? WIDTH_MAX : pct;
    if (w != e->width) {
        e->width = w;
        e->depth_dirty = 1;
        sound_changed(e);
        pthread_cond_signal(&e->cv);
    }
    pthread_mutex_unlock(&e->mu);
}

void engine_set_dop(engine_t *e, int on)
{
    pthread_mutex_lock(&e->mu);
    e->dop = !!on;
    int now = !on && e->dec && e->fmt.dop;
    pthread_mutex_unlock(&e->mu);
    if (now) engine_switch_output(e, NULL, NULL);   /* a DoP track carries on as PCM */
}

/* Called with mu held, the thread out of the way, the output closed: the DoP
 * track carries on as PCM from where it was, or stops. DoP reaching a DAC that
 * doesn't know it is noise at full scale. */
static void dop_to_pcm(engine_t *e)
{
    audio_format_t f;
    decoder_t *d = decoder_open_flags(e->path, &f, 0);
    uint64_t at = d ? e->pos_frames * f.rate / e->fmt.rate : 0;
    if (d && decoder_seek(d, at) == 0) {
        decoder_close(e->dec);
        e->dec = d;
        e->rewind_to = e->rewind_to * f.rate / e->fmt.rate;
        e->fmt = f;
        e->pos_frames = at;
        return;
    }
    if (d) decoder_close(d);
    decoder_close(e->dec);
    e->dec = NULL;
    failed(e, 0);       /* (stop_seq: the player told, as for any track that fails, and on to the next) */
}

void engine_set_speed(engine_t *e, int speed_pct)
{
    pthread_mutex_lock(&e->mu);
    int s = speed_pct < 50 ? 50 : speed_pct > 300 ? 300 : speed_pct;
    if (s != e->speed) {
        e->speed = s;
        e->tempo_dirty = 1;
        sound_changed(e);
    }
    pthread_mutex_unlock(&e->mu);
}

void engine_set_fade(engine_t *e, float fade)
{
    pthread_mutex_lock(&e->mu);
    e->fade = fade < 0 ? 0 : fade > 1 ? 1 : fade;
    pthread_mutex_unlock(&e->mu);
}

void engine_switch_output(engine_t *e, void (*change)(void *out_ctx, void *arg), void *arg)
{
    pthread_mutex_lock(&e->mu);
    e->hold = 1;
    /* What the old output had queued (about a second on the H2's DAC) goes
     * with it: the new one carries on from what was heard, as after a pause
     * that drops the queue, not that much further along. */
    if (e->out_open) {
        long queued = e->out.delay(e->out.ctx);
        rewind_dropped(e, queued, queued);
    }
    if (e->writing && e->out_open) {
        /* A write may be blocked on a paused stream: drop the queue so it
         * returns (the audio is being moved to another device anyway). */
        e->out.pause(e->out.ctx, 0);
        e->out.flush(e->out.ctx);
    }
    while (e->writing) pthread_cond_wait(&e->cv, &e->mu);
    if (e->out_open) e->out.close(e->out.ctx);
    e->out_open = 0;
    if (change) change(e->out.ctx, arg);
    e->dop = 0;                                 /* until the new output's owner says it takes DoP */
    if (e->dec && e->fmt.dop) dop_to_pcm(e);
    e->eq_in_out = 0;                           /* the new output is asked at the next chunk */
    e->eq_gen++;
    if (e->dec) {
        audio_format_t of = out_format(e, &e->fmt);
        out_open_for(e, &of);                   /* (if it can't: see run()) */
    }
    e->out_lost = 0;
    e->hold = 0;
    pthread_cond_broadcast(&e->cv);
    pthread_mutex_unlock(&e->mu);
}

/* Called with mu held */
static void status_locked(engine_t *e, eng_status_t *st)
{
    memset(st, 0, sizeof *st);
    st->state = e->state;
    st->seq = e->seq;
    st->track_id = e->track_id;
    st->fmt = e->fmt;
    st->next_queued = e->n_next;
    st->tag = e->tag;
    st->ended = e->ended;
    st->error = e->error;
    st->error_output = e->error && e->error_output;
    st->error_memory = e->error && e->error_why == DECODER_WHY_MEMORY;
    st->error_why = e->error ? e->error_why : 0;
    st->error_cover = e->error && e->error_why == DECODER_WHY_COVER;
    st->stop_seq = e->stop_seq;
    st->output_lost = e->out_lost;
    st->starting = e->cmd_play.valid || e->opening;
    st->start_paused = e->start_paused;
    st->eq = e->eq_on && !e->fmt.dop;
    st->crossfeed = e->xf_level != XF_OFF && !e->fmt.dop && e->fmt.channels == 2 ? e->xf_level : XF_OFF;
    st->width = !e->fmt.dop && e->fmt.channels == 2 ? e->width : WIDTH_NORMAL;
    st->stream = e->connecting || e->dec_net;
    uint32_t since = __atomic_load_n(&e->net_read_ms, __ATOMIC_RELAXED);
    st->connecting = e->connecting || (e->dec_net && since && clock_ms32_set() - since > STALL_MS);
    st->starting |= e->connecting;
    st->meta_seq = e->meta_seq;
    snprintf(st->meta, sizeof st->meta, "%s", e->meta);
    snprintf(st->meta_url, sizeof st->meta_url, "%s", e->meta_url);
    st->out_fmt = e->out_fmt;
    st->wire_bits = e->out_open ? e->wire_bits : 0;
    st->gain = e->gain;
    st->track_gain = e->track_gain;
    int stereo = e->fmt.channels == 2;
    st->balance[0] = stereo ? e->bal[0] : 1.0f;
    st->balance[1] = stereo ? e->bal[1] : 1.0f;
    st->untouched = e->fmt.dop || (!e->eq_on && e->gain * e->track_gain == 1.0f && e->fade == 1.0f &&
                                   st->balance[0] == 1.0f && st->balance[1] == 1.0f && st->crossfeed == XF_OFF &&
                                   st->width == WIDTH_NORMAL && e->speed == 100);   /* (faster: stretched) */
    if (e->fmt.rate) {
        long delay = e->out_open ? e->out.delay(e->out.ctx) : 0;
        int64_t heard = e->rewind ? (int64_t)e->rewind_to : (int64_t)e->pos_frames - ahead_frames(e, delay);
        if (heard < 0) heard = 0;
        st->pos_ms = (uint32_t)(heard * 1000 / e->fmt.rate);
        st->len_ms = (uint32_t)(e->fmt.total_frames * 1000 / e->fmt.rate);
    }
    /* a jump under way (or asked): where it's going, at once (not where it was) */
    if (e->cmd_seek && e->dec) st->pos_ms = e->seek_ms;
    else if (e->seeking) st->pos_ms = e->seek_to;
    st->start_missed = e->start_missed && !e->cmd_play.valid && !e->opening && !e->connecting;
    st->net_lost = e->end_lost && e->state == ENG_STOPPED;
    if (e->cmd_play.valid) st->start_ms = e->cmd_play.start_ms;
    else if (e->opening) st->start_ms = e->open_start_ms;
}

void engine_status(engine_t *e, eng_status_t *st)
{
    pthread_mutex_lock(&e->mu);
    status_locked(e, st);
    pthread_mutex_unlock(&e->mu);
}

int engine_status_try(engine_t *e, eng_status_t *st)
{
    if (pthread_mutex_trylock(&e->mu) != 0) return -1;
    status_locked(e, st);
    pthread_mutex_unlock(&e->mu);
    return 0;
}

void engine_meter_on(engine_t *e, int on)
{
    /* (made before the lock is taken: its tables are a few ms of soft float on
     * the H2, which the playback thread needn't wait for. Only this, the UI's
     * thread, sets e->meter.) */
    meter_t *made = on && !e->meter ? meter_new() : NULL;
    pthread_mutex_lock(&e->mu);
    if (made) e->meter = made;                       /* (kept once made: 21 KB) */
    if (on && !e->meter_on && e->meter) e->meter_reset_due = 1;   /* (the playback thread does it: see run) */
    e->meter_on = e->meter ? on : 0;
    if (e->meter && on) meter_want(e->meter, on);    /* (the level alone: no FFT) */
    e->meter_last_ok = e->level_last_ok = 0;
    pthread_mutex_unlock(&e->mu);
}

/* The output's frame being heard now, and the meter if it measures (NULL: none); with the lock
 * busy, -1 */
static int heard_now(engine_t *e, meter_t **m, uint64_t *heard)
{
    if (pthread_mutex_trylock(&e->mu) != 0) return -1;
    *m = e->meter_on && e->state == ENG_PLAYING ? e->meter : NULL;
    long delay = *m && e->out_open ? e->out.delay(e->out.ctx) : 0;
    uint64_t queued = delay > 0 ? (uint64_t)delay : 0;
    *heard = e->out_written > queued ? e->out_written - queued : 0;
    pthread_mutex_unlock(&e->mu);
    return 0;
}

int engine_level(engine_t *e, uint8_t out[3])
{
    meter_t *m;
    uint64_t heard;
    if (heard_now(e, &m, &heard)) {                  /* (the lock busy: the last again, as engine_meter) */
        if (!e->level_last_ok) return 0;
        memcpy(out, e->level_last, 3);
        return 1;
    }
    int ok = m && (e->meter_on & METER_WANT_LEVEL) ? meter_levels(m, heard, out) : 0;
    if (ok) memcpy(e->level_last, out, 3);
    e->level_last_ok = ok;
    return ok;
}

/* The UI asks 25 times a second while Now Playing shows a meter. With the
 * engine's lock busy (starting a track in another format: 0.3 to 0.5 s over
 * Bluetooth) it doesn't wait: the bands it was last given, again (the same
 * stall as the tick's, which engine_status_try took away; the overnight
 * review of 2026-11-30). */
int engine_meter(engine_t *e, uint8_t *out)
{
    meter_t *m;
    uint64_t heard;
    if (heard_now(e, &m, &heard)) {
        if (!e->meter_last_ok) return 0;             /* (a racy read of a flag only the UI's thread sets) */
        memcpy(out, e->meter_last, METER_BANDS);
        return 1;
    }
    int ok = m && (e->meter_on & METER_WANT_BANDS) ? meter_bands(m, heard, out) : 0;
    if (ok) memcpy(e->meter_last, out, METER_BANDS);
    e->meter_last_ok = ok;
    return ok;
}
