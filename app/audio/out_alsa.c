/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/*
 * ALSA output straight on the kernel's PCM ioctls (no alsa-lib/tinyalsa): the
 * player stays one static binary, and every step is under our control.
 *
 * Bit-perfect: the device runs at the source's rate. 16-bit sources go out as
 * S16_LE; anything deeper as the first 24/32-bit format the device takes:
 * S24_LE (the X1000 AIC), S32_LE or S24_3LE (USB DACs). Volume is the DAC's
 * own (mixer_alsa.c), never a gain on the samples.
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <sound/asound.h>

#include "audio/alsa_hw.h"
#include "audio/output.h"
#include "audio/pcm.h"
#include "audio/pcmring.h"
#include "core/lat.h"

typedef struct {
    char     dev[64];
    int      fd;
    audio_format_t fmt;
    int      format;            /* SNDRV_PCM_FORMAT_* on the wire */
    int      sample_bytes;      /* 2, 3 or 4 */
    unsigned period, buffer;    /* frames */
    void    *conv;
    size_t   conv_cap;
    int      paused;
    volatile int flushes;       /* a_flush()es: a retry must not write what one dropped */
    char     desc[96];
    FILE *tap;                  /* out_alsa_set_tap(): a copy of every byte written */
    unsigned long lat_thr, lat_queued;   /* the start threshold, and frames written since the prepare (up
                                         * to it): below it the PCM hasn't started, nothing's been heard */
    pcmring_t hist;             /* what was last written, for a_flush_soft (up to the buffer, 256 KB at most) */
    unsigned hist_cap, hist_fb; /* ...its size for this open (0: none, DoP), to make it again after a_idle */
    int soft_tail;              /* a soft flush left a tail playing: an underrun after it is its end */
    uint32_t rng;               /* the dither's, for a deeper source on a 16-bit-only device */
    int no_history;             /* out_alsa_set_history(0): no copy kept (nothing calls flush_soft) */
} alsa_out_t;

#define HIST_MAX_BYTES (256 * 1024)

/* ---- hw_params helpers (what alsa-lib's snd_pcm_hw_params_any/set_* do) ---- */

/* ---- the output ---- */

static int format_bytes(int f)
{
    return f == SNDRV_PCM_FORMAT_S16_LE ? 2 : f == SNDRV_PCM_FORMAT_S24_3LE ? 3 : 4;
}

/* Files: ~25 ms periods, 8 of them, about 200 ms at every rate (a gapless
 * change of track reaches the screen that much before it's heard, so not
 * more). Internet streams have no gapless, and the network, a busy card or a
 * page fault re-read from it can hold playback up for longer than 200 ms: up
 * to 1 s for them, in 8 periods. The H2's own DAC has 512 KiB of DMA memory set
 * aside at boot (the kernel's dmaengine PCM), so that costs it nothing up to
 * there; a USB DAC's buffer is allocated as it opens, so less there. */
#define STREAM_BUFFER_MS 1000
/* Files on the H2's own DAC queue about a second too, in the same 25 ms
 * periods (so a start, a skip and a seek are as quick as with 8 of them):
 * with 200 ms, music dropped out while anything wrote to the card steadily
 * (a copy over the network or SSH: 6 of 21 bursts of 15 MB, measured
 * 2026-11-23), the decoder's reads and the player's own pages waiting behind
 * the writes for longer than that. The engine lets the queue play down to the
 * 8 periods where a second would be noticed (join_depth, output.h). Not on a
 * USB DAC: its volume may be the engine's gain, heard a queue later.
 * FATHOM_FILE_QUEUE_MS in the environment: another length (tests on the H2). */
#define FILE_BUFFER_MS 1000
#define FILE_PERIODS 8                  /* what a file needs queued, in periods */
#define OWN_DAC "/dev/snd/pcmC0D0p"
#define OWN_DAC_BYTES (448 * 1024)
#define OTHER_BYTES (192 * 1024)

static unsigned period_frames(const alsa_out_t *a, const audio_format_t *fmt, int format, int deep)
{
    unsigned small = ((fmt->rate / 40) + 31) & ~31u;
    if (!deep) return small;
    unsigned frame = (unsigned)fmt->channels * (unsigned)format_bytes(format);
    unsigned cap = (strcmp(a->dev, OWN_DAC) ? OTHER_BYTES : OWN_DAC_BYTES) / frame;
    unsigned want = fmt->rate * STREAM_BUFFER_MS / 1000;
    unsigned p = (want < cap ? want : cap) / 8 & ~31u;
    return p > small ? p : small;
}

/* How many of a file's periods the H2's own DAC queues (elsewhere, and where
 * the DMA memory holds no more: FILE_PERIODS). */
static unsigned file_periods(const alsa_out_t *a, const audio_format_t *fmt, int format, unsigned period)
{
    if (strcmp(a->dev, OWN_DAC) || !period) return FILE_PERIODS;
    const char *env = getenv("FATHOM_FILE_QUEUE_MS");
    unsigned ms = env && atoi(env) > 0 ? (unsigned)atoi(env) : FILE_BUFFER_MS;
    unsigned frame = (unsigned)fmt->channels * (unsigned)format_bytes(format);
    unsigned cap = OWN_DAC_BYTES / frame;
    unsigned long long want = (unsigned long long)fmt->rate * ms / 1000;
    unsigned n = (unsigned)(want < cap ? want : cap) / period;
    return n > FILE_PERIODS ? n : FILE_PERIODS;
}

static void a_close(void *ctx)
{
    alsa_out_t *a = ctx;
    if (a->fd >= 0) {
        ioctl(a->fd, SNDRV_PCM_IOCTL_DROP);
        close(a->fd);
    }
    a->fd = -1;
    pcmring_free(&a->hist);
}

static int a_open(void *ctx, const audio_format_t *fmt)
{
    alsa_out_t *a = ctx;
    a_close(a);
    a->fd = open(a->dev, O_RDWR | O_CLOEXEC);
    if (a->fd < 0) { perror(a->dev); return -2; }   /* (gone: unplugged) */

    a->fmt = *fmt;
    unsigned rate = fmt->rate;

    /* Lossy sources decode deeper than 16 bits, so only a known 16-bit source
     * goes out as S16_LE first; 16 bits is also the last resort. */
    static const int deep[] = {SNDRV_PCM_FORMAT_S24_LE, SNDRV_PCM_FORMAT_S32_LE, SNDRV_PCM_FORMAT_S24_3LE,
                               SNDRV_PCM_FORMAT_S16_LE};
    static const int shallow[] = {SNDRV_PCM_FORMAT_S16_LE, SNDRV_PCM_FORMAT_S24_LE, SNDRV_PCM_FORMAT_S32_LE,
                                  SNDRV_PCM_FORMAT_S24_3LE};
    /* 32-bit sources: S32_LE first, or the low 8 bits would be lost */
    static const int full[] = {SNDRV_PCM_FORMAT_S32_LE, SNDRV_PCM_FORMAT_S24_LE, SNDRV_PCM_FORMAT_S24_3LE,
                               SNDRV_PCM_FORMAT_S16_LE};
    const int *try = fmt->bits && fmt->bits <= 16 ? shallow : fmt->bits > 24 ? full : deep;
    struct snd_pcm_hw_params hp;
    int ok = 0, err = 0;
    /* a stream: the deep buffer; a file on the H2's DAC: more of its periods;
     * else (and for a device that won't) the usual 8 short ones */
    int longer = !fmt->stream && !strcmp(a->dev, OWN_DAC);
    for (int k = 0; k < 8 && !ok; k++) {
        /* (a file's format comes first: each with more periods, then with 8) */
        int i = longer ? k / 2 : k % 4, deep = fmt->stream && k < 4, more = longer && k % 2 == 0;
        if (k >= 4 && !fmt->stream && !longer) break;
        if (fmt->dop && try[i] == SNDRV_PCM_FORMAT_S16_LE) continue;   /* DoP needs 24 bits */
        unsigned period = period_frames(a, fmt, try[i], deep);
        unsigned periods = more ? file_periods(a, fmt, try[i], period) : FILE_PERIODS;
        if (more && periods == FILE_PERIODS) continue;                 /* (no more than 8 fit: the next try) */
        hp_any(&hp);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_FORMAT, (unsigned)try[i]);
        hp_mask_set(&hp, SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_CHANNELS, fmt->channels);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_RATE, rate);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE, period);
        hp_int_set(&hp, SNDRV_PCM_HW_PARAM_PERIODS, periods);
        if (ioctl(a->fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hp) == 0) {
            ok = 1;
            a->format = try[i];
        } else {
            err = errno;
        }
    }
    if (!ok) {
        fprintf(stderr, "alsa: hw_params %u Hz %u-bit %u ch: %s\n", rate, fmt->bits, fmt->channels, strerror(err));
        a_close(a);
        return err == ENODEV ? -2 : -1;              /* unplugged meanwhile, or not a format it takes */
    }
    a->sample_bytes = format_bytes(a->format);
    a->period = hp_int(&hp, SNDRV_PCM_HW_PARAM_PERIOD_SIZE)->min;
    a->buffer = hp_int(&hp, SNDRV_PCM_HW_PARAM_BUFFER_SIZE)->min;
    {   /* a copy of what's queued, for a flush that fades instead of clicking */
        unsigned fb = (unsigned)fmt->channels * (unsigned)format_bytes(a->format);
        /* (a file's: all of it, so a skip takes back the whole queue; a stream's
         * is capped, and a station left is heard for a moment more) */
        unsigned max = (fmt->stream ? HIST_MAX_BYTES : OWN_DAC_BYTES) / fb;
        unsigned cap = a->buffer < max ? a->buffer : max;
        pcmring_free(&a->hist);
        /* (DoP: never faded, its markers would go) */
        a->hist_cap = fmt->dop || a->no_history ? 0 : cap;
        a->hist_fb = fb;
        if (a->hist_cap) pcmring_init(&a->hist, cap, fb);
        a->soft_tail = 0;
    }

    struct snd_pcm_sw_params sp;
    memset(&sp, 0, sizeof sp);
    sp.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sp.period_step = 1;
    sp.avail_min = a->period;
    /* Files start once 50 ms are queued. A stream comes in at about its own
     * pace after the first burst, so what's queued at the start is all the
     * slack it has: half the buffer (a station takes seconds to connect anyway). */
    sp.start_threshold = fmt->stream && a->buffer >= rate / 2 ? a->buffer / 2 : a->period * 2;
    sp.stop_threshold = a->buffer;            /* underrun = stop (recovered in write) */
    a->lat_thr = sp.start_threshold;
    a->lat_queued = 0;
    sp.xfer_align = 1;
    unsigned long boundary = alsa_boundary(a->buffer);
    sp.boundary = boundary;
    /* Zero each part of the ring as soon as it has played. Stopping (drain,
     * underrun) is only noticed at the next period interrupt, and until then
     * the DMA keeps going round the ring: without this it replays stale audio
     * from a buffer ago, which you hear as a crackle at the end of a stream. */
    sp.silence_threshold = 0;
    sp.silence_size = boundary;
    if (ioctl(a->fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sp) || ioctl(a->fd, SNDRV_PCM_IOCTL_PREPARE)) {
        err = errno;
        fprintf(stderr, "alsa: sw_params/prepare: %s\n", strerror(err));
        a_close(a);
        return err == ENODEV ? -2 : -1;
    }
    a->paused = 0;
    const char *fname = a->format == SNDRV_PCM_FORMAT_S16_LE ? "S16_LE"
                      : a->format == SNDRV_PCM_FORMAT_S24_LE ? "S24_LE"
                      : a->format == SNDRV_PCM_FORMAT_S32_LE ? "S32_LE" : "S24_3LE";
    snprintf(a->desc, sizeof a->desc, "%s %s %u Hz", a->dev, fname, rate);
    fprintf(stderr, "alsa: %s for a %u-bit source, period %u, buffer %u\n", a->desc, fmt->bits, a->period, a->buffer);
    return 0;
}

/* Left-justified int32 -> the wire format. */
static const void *convert(alsa_out_t *a, const int32_t *in, long frames)
{
    size_t n = (size_t)frames * a->fmt.channels;
    size_t need = n * (size_t)a->sample_bytes;
    if (need > a->conv_cap) {
        void *p = realloc(a->conv, need);
        if (!p) return NULL;
        a->conv = p;
        a->conv_cap = need;
    }
    if (a->format == SNDRV_PCM_FORMAT_S16_LE) {
        /* A 16-bit source untouched: bit for bit (pcm_to16_dither passes a sample
         * with nothing below its 16 bits as it is). Deeper (a 24-bit or lossy file,
         * or one the gain or the EQ changed) on 16 bits: dithered, not cut off --
         * a 16-bit file too, when its samples were changed after the output opened
         * for 16 bits (the sleep timer's fade, out_format doesn't count; a gain
         * changed mid-song): cut off, its quiet end was distortion. */
        int16_t *o = a->conv;
        uint32_t rng = a->rng;                             /* (in a register, not stored a sample) */
        for (size_t i = 0; i < n; i++) o[i] = pcm_to16_dither(in[i], &rng);
        a->rng = rng;
    } else if (a->format == SNDRV_PCM_FORMAT_S24_LE) {
        int32_t *o = a->conv;
        for (size_t i = 0; i < n; i++) o[i] = in[i] >> 8;   /* low 24 bits, sign-extended */
    } else if (a->format == SNDRV_PCM_FORMAT_S32_LE) {
        memcpy(a->conv, in, need);                          /* already left-justified */
    } else {
        uint8_t *o = a->conv;                               /* S24_3LE: 3 bytes, little-endian */
        for (size_t i = 0; i < n; i++) {
            uint32_t v = (uint32_t)in[i] >> 8;
            o[3 * i] = (uint8_t)v;
            o[3 * i + 1] = (uint8_t)(v >> 8);
            o[3 * i + 2] = (uint8_t)(v >> 16);
        }
    }
    return a->conv;
}

static long a_write(void *ctx, const int32_t *frames, long n)
{
    alsa_out_t *a = ctx;
    if (a->fd < 0) return -1;
    const char *buf = convert(a, frames, n);
    if (!buf) return -1;
    size_t frame_bytes = (size_t)a->fmt.channels * (size_t)a->sample_bytes;
    if (a->tap) fwrite(buf, frame_bytes, (size_t)n, a->tap);   /* exactly what the card gets */
    long left = n;
    int tries = 0, flushes = a->flushes;
    while (left > 0) {
        struct snd_xferi x = {.buf = (void *)buf, .frames = (snd_pcm_uframes_t)left};
        if (ioctl(a->fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) == 0) {
            pcmring_put(&a->hist, buf, (unsigned)x.result);
            a->soft_tail = 0;
            buf += (size_t)x.result * frame_bytes;
            left -= x.result;
            if (a->lat_queued < a->lat_thr && (a->lat_queued += x.result) >= a->lat_thr && lat_on())
                LAT("alsa: started (%lu frames queued)", a->lat_thr);
            continue;
        }
        if (errno == EINTR) continue;
        if (errno == EPIPE || errno == ESTRPIPE) {      /* underrun: start again */
            static unsigned underruns;               /* (a gap you hear: logged, to find them) */
            if (!a->soft_tail) fprintf(stderr, "alsa: underrun %u\n", ++underruns);
            a->soft_tail = 0;                        /* (a soft flush's tail ran out first: not a gap) */
            pcmring_reset(&a->hist);
            a->lat_queued = 0;
            if (ioctl(a->fd, SNDRV_PCM_IOCTL_PREPARE) == 0) continue;
        }
        /* The start failing (EIO; the kernel's -ENOMEM when its DMA can't
         * get memory at that moment, seen in the first seconds after boot)
         * isn't the device gone: prepared again and retried a few times
         * before the engine is told (an unplugged DAC fails the prepare) */
        int e = errno;
        if ((e == EIO || e == ENOMEM) && tries < 3 && a->flushes == flushes &&
            ioctl(a->fd, SNDRV_PCM_IOCTL_PREPARE) == 0) {
            fprintf(stderr, "alsa: write: %s, again\n", strerror(e));
            a->lat_queued = 0;                       /* (prepared: what was queued is gone) */
            tries++;
            usleep(20000);
            if (a->flushes == flushes) continue;
            return n;                                /* (dropped meanwhile: as written) */
        }
        if (a->flushes == flushes) fprintf(stderr, "alsa: write: %s\n", strerror(e));
        return -1;                                   /* (cut short by a flush, a skip or a stop: not logged) */
    }
    return n;
}

static long a_delay(void *ctx)
{
    alsa_out_t *a = ctx;
    snd_pcm_sframes_t d = 0;
    if (a->fd < 0 || ioctl(a->fd, SNDRV_PCM_IOCTL_DELAY, &d)) return 0;
    return d > 0 ? (long)d : 0;
}

static void a_drain(void *ctx)
{
    alsa_out_t *a = ctx;
    if (a->fd < 0) return;
    ioctl(a->fd, SNDRV_PCM_IOCTL_DRAIN);
    ioctl(a->fd, SNDRV_PCM_IOCTL_PREPARE);
    a->lat_queued = 0;
}

static void a_flush(void *ctx)
{
    alsa_out_t *a = ctx;
    if (a->fd < 0) return;
    a->flushes++;
    ioctl(a->fd, SNDRV_PCM_IOCTL_DROP);
    ioctl(a->fd, SNDRV_PCM_IOCTL_PREPARE);
    a->paused = 0;
    a->lat_queued = 0;
    a->soft_tail = 0;
    pcmring_reset(&a->hist);
}

static int ring_format(int format)
{
    return format == SNDRV_PCM_FORMAT_S16_LE ? PCMRING_S16 : format == SNDRV_PCM_FORMAT_S24_LE ? PCMRING_S24_4
         : format == SNDRV_PCM_FORMAT_S32_LE ? PCMRING_S32 : PCMRING_S24_3;
}

/* As a_flush, without the click of sound stopped mid-waveform: all but a
 * period of what's queued is taken back (the DMA may read up to that far
 * ahead), and the 8 ms after it written again from the copy, faded to
 * silence. The PCM keeps running; what comes next follows the fade. Only
 * from the writing thread, between writes (output.h: flush_soft). Paused,
 * not started, DoP, or a rewind the driver refuses: a_flush. (Not started:
 * DELAY counts what's queued and REWIND takes it, so a fade of audio never
 * heard would go out once it starts: a station left while it was still
 * filling its buffer, heard for a moment before the next one.) */
static void a_flush_soft(void *ctx)
{
    alsa_out_t *a = ctx;
    if (a->fd < 0) return;
    snd_pcm_sframes_t d = 0;
    if (a->paused || !a->hist.buf || a->lat_queued < a->lat_thr || ioctl(a->fd, SNDRV_PCM_IOCTL_DELAY, &d) || d <= 0) {
        a_flush(a);
        return;
    }
    unsigned fade = a->fmt.rate / 125 > 16 ? a->fmt.rate / 125 : 16;
    if ((unsigned long)d <= a->period + fade) return;     /* (as little as that left: it plays out) */
    unsigned long want = (unsigned long)d - a->period;
    if (want > a->hist.cap) want = a->hist.cap;           /* (no further back than the copy goes) */
    size_t fb = a->hist.frame_bytes;
    uint8_t *tail = malloc((size_t)fade * fb);
    if (!tail || pcmring_get(&a->hist, (unsigned)want, fade, tail)) { free(tail); a_flush(a); return; }
    snd_pcm_uframes_t rw = want;
    if (ioctl(a->fd, SNDRV_PCM_IOCTL_REWIND, &rw) || rw != want) {   /* (refused, or only part: the copy's out of step) */
        free(tail);
        a_flush(a);
        return;
    }
    pcmring_unput(&a->hist, (unsigned)want);
    pcm_fade_out(tail, fade, a->fmt.channels, ring_format(a->format));
    const uint8_t *p = tail;
    unsigned left = fade;
    while (left) {
        struct snd_xferi x = {.buf = (void *)p, .frames = left};
        if (ioctl(a->fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x)) {
            if (errno == EINTR) continue;
            free(tail);
            a_flush(a);
            return;
        }
        pcmring_put(&a->hist, p, (unsigned)x.result);
        p += (size_t)x.result * fb;
        left -= (unsigned)x.result;
    }
    free(tail);
    a->flushes++;
    a->soft_tail = 1;
    LAT("alsa: soft flush: %lu frames taken back, %u faded", (unsigned long)want, fade);
}

static void a_pause(void *ctx, int on)
{
    alsa_out_t *a = ctx;
    if (a->fd < 0 || a->paused == !!on) return;
    if (ioctl(a->fd, SNDRV_PCM_IOCTL_PAUSE, on ? 1 : 0) == 0) {
        a->paused = !!on;
        return;
    }
    /* No hardware pause (or not running yet): drop what's queued instead. */
    if (on) a_flush(a);
    a->paused = 0;
}

/* (output.h: pause_fades) Not DoP, whose silence is a pattern the engine
 * doesn't fade to (engine_pause checks). */
static int a_pause_fades(void *ctx)
{
    alsa_out_t *a = ctx;
    return a->fd >= 0;
}

/* A long pause (output.h: idle): the copy of what was queued and the
 * conversion buffer given back, the queue having been dropped; made again
 * before the next write. A skip right after the resume fades over what has
 * been written since (the copy fills again as the queue does). */
static int a_idle(void *ctx, int what)
{
    alsa_out_t *a = ctx;
    if (what == OUT_IDLE_ASK) return a->fd >= 0 && (a->hist.buf || a->conv);
    if (what == OUT_IDLE_FREE) {
        pcmring_free(&a->hist);
        free(a->conv);
        a->conv = NULL;
        a->conv_cap = 0;
        a->soft_tail = 0;
        return 1;
    }
    /* OUT_IDLE_BACK: (without memory for it: a skip drops the queue as a flush does) */
    if (a->fd >= 0 && a->hist_cap && !a->hist.buf) pcmring_init(&a->hist, a->hist_cap, a->hist_fb);
    return 1;
}

static void a_describe(void *ctx, char *out, int cap)
{
    alsa_out_t *a = ctx;
    snprintf(out, (size_t)cap, "%s", a->fd >= 0 ? a->desc : "ALSA (closed)");
}

void out_alsa_set_device(void *ctx, void *device)
{
    alsa_out_t *a = ctx;
    a_close(a);
    snprintf(a->dev, sizeof a->dev, "%s", (const char *)device);
}


static unsigned a_wire_bits(void *ctx)
{
    alsa_out_t *a = ctx;
    return a->fd < 0 ? 0 : a->format == SNDRV_PCM_FORMAT_S16_LE ? 16 : a->format == SNDRV_PCM_FORMAT_S32_LE ? 32 : 24;
}

static long a_join_depth(void *ctx)
{
    alsa_out_t *a = ctx;
    if (a->fd < 0 || a->fmt.stream || a->buffer <= a->period * FILE_PERIODS) return 0;
    return (long)(a->period * FILE_PERIODS);
}

int out_alsa_create(audio_output_t *out, const char *device)
{
    alsa_out_t *a = calloc(1, sizeof *a);
    if (!a) return -1;
    snprintf(a->dev, sizeof a->dev, "%s", device ? device : "/dev/snd/pcmC0D0p");
    a->fd = -1;
    a->rng = 0x9e3779b9u;
    if (access(a->dev, W_OK)) { free(a); return -1; }
    *out = (audio_output_t){.open = a_open, .write = a_write, .delay = a_delay, .drain = a_drain, .flush = a_flush,
                            .pause = a_pause, .close = a_close, .describe = a_describe, .ctx = a,
                            .flush_soft = a_flush_soft, .join_depth = a_join_depth,
                            .wire_bits = a_wire_bits, .idle = a_idle, .pause_fades = a_pause_fades};
    return 0;
}

void out_alsa_destroy(void *ctx)
{
    alsa_out_t *a = ctx;
    if (!a) return;
    a_close(a);
    free(a->conv);
    free(a);
}

void out_alsa_set_history(void *ctx, int on)
{
    ((alsa_out_t *)ctx)->no_history = !on;
}

void out_alsa_set_tap(void *ctx, FILE *f)
{
    ((alsa_out_t *)ctx)->tap = f;
}
