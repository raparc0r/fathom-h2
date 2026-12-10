/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Audio output backends: ALSA hw: on the H2, SDL on the desktop, null for tests. */
#ifndef FATHOM_OUTPUT_H
#define FATHOM_OUTPUT_H

#include "audio/decoder.h"
#include "audio/eq.h"

typedef struct {
    /* Prepare for a stream format. Backends that can play it exactly must.
     * 0; -1: not this format (the track can't be played here); -2: the
     * device isn't there (unplugged, the link down: playback pauses). */
    int  (*open)(void *ctx, const audio_format_t *fmt);
    /* Left-justified int32 frames. Blocks until accepted. Returns frames or -1. */
    long (*write)(void *ctx, const int32_t *frames, long n);
    long (*delay)(void *ctx);           /* frames written but not yet heard */
    void (*drain)(void *ctx);           /* play out everything written */
    void (*flush)(void *ctx);           /* drop everything written (seek, stop) */
    void (*pause)(void *ctx, int on);
    void (*close)(void *ctx);
    /* What the hardware actually runs at, for the signal-path screen. */
    void (*describe)(void *ctx, char *out, int cap);
    void *ctx;
    /* Optional: an output that runs the EQ itself, where it's cheaper (Bluetooth:
     * at the link's rate), takes the profile (NULL = off) and returns 1; the
     * engine then doesn't. NULL or 0: the engine runs it. */
    int  (*set_eq)(void *ctx, const eq_profile_t *p);
    /* Optional: as flush(), but without the click of sound stopped
     * mid-waveform: what's playing fades out over a few ms (a little may stay
     * queued, about 30 ms). Only from the thread that writes, with no write
     * under way. The engine uses it for a new track and a seek; given it, a
     * skip waits for the write under way (at most a chunk) rather than cut it
     * with flush() from another thread. NULL: flush(). */
    void (*flush_soft)(void *ctx);
    /* Optional: an output that queues more than it has to (the H2's DAC:
     * about a second of a file, so that a card busy with something else, or
     * a page of the player read back from it, doesn't run the output dry)
     * says how many frames are enough. The engine lets the queue play down
     * to that where more would be noticed: before a track that follows
     * gaplessly becomes the one that's on (that is told from what's decoded,
     * and would run a second ahead of what's heard), during a fade, and for
     * a few seconds after a sound setting changes. NULL or 0: as it comes. */
    long (*join_depth)(void *ctx);
    /* Optional: 1 when open() for another format, on an output that is open,
     * keeps what it has queued playing (Bluetooth: the link's format never
     * changes, only the conversion before it). The engine then neither plays
     * the queue out nor drops it for a change of format: a gapless change
     * stays gapless, and the engine's lock isn't held meanwhile (bluez-alsa's
     * Drain: the whole queue, then 200 ms). NULL or 0: played out first
     * (gapless), or dropped. */
    int  (*open_keeps)(void *ctx);
    /* Optional: the bits per sample the device took at the last open (16, 24,
     * 32): fewer than asked where it has no deeper format (a 16-bit-only USB
     * DAC; Bluetooth's link). 0 or NULL: as asked. */
    unsigned (*wire_bits)(void *ctx);
    /* Optional: memory kept for what's queued (ALSA: its copy for flush_soft,
     * up to 448 KB, and the conversion buffer), given back during a long pause.
     * OUT_IDLE_ASK: 1 if it has such memory (any thread, with the engine's
     * lock). OUT_IDLE_FREE: give it back; the queue has been dropped (flush)
     * and nothing is written meanwhile. OUT_IDLE_BACK: made again, before the
     * next write. FREE and BACK only from the thread that writes, with no
     * write under way. NULL: none (Bluetooth, SDL...). */
    int  (*idle)(void *ctx, int what);
    /* Optional: 1 when a pause should fade to silence first (the H2's DAC:
     * its I2S repeats the last sample while paused, a level the DAC's own
     * volume moves, with a click at each step). The engine then fades what's
     * playing out (flush_soft, so it must have that too), pauses once that
     * has played, and resumes from what was heard. NULL or 0: paused at once
     * (Bluetooth: its pause ends the stream). */
    int  (*pause_fades)(void *ctx);
} audio_output_t;

enum { OUT_IDLE_ASK, OUT_IDLE_FREE, OUT_IDLE_BACK };

int  out_sdl_create(audio_output_t *out);

/* ALSA PCM device (Linux; e.g. "/dev/snd/pcmC0D0p"), bit-perfect, kernel ioctls only. */
int  out_alsa_create(audio_output_t *out, const char *device);
/* For engine_switch_output(): arg is the new device path (output closed). */
void out_alsa_set_device(void *ctx, void *device);
/* Closed, and everything it holds given back (ctx is gone): an output made for a while (USB DAC mode). */
void out_alsa_destroy(void *ctx);
/* For an output that never fades (flush_soft unused: USB DAC mode's relay):
 * 0, no copy of what's queued is kept for it (350-450 KB on the H2's DAC). */
void out_alsa_set_history(void *ctx, int on);
/* Bit-perfect checks (tools/bitperfect): append every byte written to the card,
 * in the card's own format, to f (NULL: stop). */
#include <stdio.h>
void out_alsa_set_tap(void *ctx, FILE *f);

/* Real-time pacing without sound (the H2 before its sound card worked). */
void out_clock_create(audio_output_t *out);

/* Accepts everything instantly and counts it (tests). */
typedef struct {             /* (counted on the engine's thread, read by the test's) */
    _Atomic unsigned long long frames;
    audio_format_t fmt;        /* (read once opens says it's there) */
    _Atomic int opens;
    _Atomic int bits;          /* fmt.bits, for a test that waits for a reopen */
} out_null_stats_t;
void out_null_create(audio_output_t *out, out_null_stats_t *stats);

#endif
