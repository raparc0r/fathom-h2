/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
#include "audio/meter.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* A snapshot every SNAP_HZ-th of a second of sound, from the last FFT_N
 * samples (mono, brought down to 44.1 or 48 kHz); SNAPS of them kept (4 s).
 * All in integers: the H2's build is soft-float (its FPU unused), and floats
 * on every sample and in the FFT took a third of its processor. */
#define FFT_N    1024
#define FFT_LOG  10
#define SNAP_HZ  30
#define SNAPS    128
#define LO_HZ    40.0
#define HI_HZ    16000.0
#define FLOOR_DB (-60.0)

typedef struct { uint64_t at; uint8_t lv[METER_BANDS]; uint8_t level[3]; } snap_t;

struct meter {
    pthread_mutex_t mu;          /* the snapshots: written by the engine's thread, read by the screen's */
    snap_t snap[SNAPS];
    int n_snap, head;            /* how many, and where the next goes */
    /* the engine's thread alone */
    int16_t win[FFT_N];          /* the window (Hann), Q15 */
    int16_t cosq[FFT_N / 2], sinq[FFT_N / 2];   /* the twiddles, Q15 */
    int16_t hist[FFT_N];         /* the last FFT_N mono samples (16 bits), oldest first from `pos` */
    int pos;
    uint32_t rate;               /* the rate fed, and the step down to ~44-48 kHz */
    int decim, dacc;
    int dshift;                  /* decim as a shift when it is a power of two (1: 0), else -1 */
    int64_t sum;
    long since;                  /* samples (after the step down) since the last snapshot */
    int32_t re[FFT_N], im[FFT_N];
    uint16_t edge[METER_BANDS + 1];   /* each band's first bin */
    uint32_t lv_at[256];         /* the power a band needs for each level, 1 to 255 (meter_level) */
    /* the level: each channel's samples squared (16 bits of them) and added since the last snapshot,
     * over `frames` frames; the mean square each step of the level needs, 1 to 100 */
    int want;                    /* METER_WANT_* (0: both) */
    uint64_t sq[2];
    long frames;
    uint32_t ms_at[101];
};

/* A band's level, 0 to 255, from its power p as the FFT gives it: in dB from
 * FLOOR_DB to 0 (a full-scale sine, windowed (Hann): its bin's amplitude is
 * 32767 * N / 4, here (the transform / N) 32767 / 4). In floats, for making
 * the table alone: a log and five sums each, 32 bands 30 times a second on
 * the playback thread, were half the meter's work on the H2's soft float. */
static int level_float(uint64_t p)
{
    const double full = 32767.0 / 4.0 * 32767.0 / 4.0;
    double db = p ? 10.0 * log10((double)p / full) : FLOOR_DB;
    double v = (db - FLOOR_DB) / -FLOOR_DB * 255.0;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* Each level's least power, the levels' formula asked on either side of where
 * it says the level starts, so the table gives exactly what it does */
static void levels_table(meter_t *m)
{
    const double full = 32767.0 / 4.0 * 32767.0 / 4.0;
    m->lv_at[0] = 0;
    for (int k = 1; k < 256; k++) {
        double guess = ceil(full * pow(10.0, (k * -FLOOR_DB / 255.0 + FLOOR_DB) / 10.0));
        uint64_t p = guess < 1 ? 1 : (uint64_t)guess;
        while (p > 1 && level_float(p - 1) >= k) p--;
        while (level_float(p) < k) p++;
        m->lv_at[k] = (uint32_t)p;            /* (255's: a full-scale sine's, 67 million: it fits) */
    }
}

int meter_level(const meter_t *m, uint64_t p)
{
    int lo = 0, hi = 255;                     /* how many levels' powers p reaches */
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (p >= m->lv_at[mid]) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

meter_t *meter_new(void)
{
    meter_t *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    pthread_mutex_init(&m->mu, NULL);
    for (int i = 0; i < FFT_N; i++) m->win[i] = (int16_t)lround(32767.0 * (0.5 - 0.5 * cos(2.0 * M_PI * i / FFT_N)));
    for (int i = 0; i < FFT_N / 2; i++) {
        m->cosq[i] = (int16_t)lround(32767.0 * cos(2.0 * M_PI * i / FFT_N));
        m->sinq[i] = (int16_t)lround(-32767.0 * sin(2.0 * M_PI * i / FFT_N));
    }
    levels_table(m);
    /* the level's steps, even in dB from -METER_LEVEL_DB to 0 against a full-scale sine (its mean square: 32767 squared, halved) */
    for (int k = 1; k <= 100; k++)
        m->ms_at[k] = (uint32_t)ceil(32767.0 * 32767.0 / 2.0 * pow(10.0, ((double)k * METER_LEVEL_DB / 100.0 - METER_LEVEL_DB) / 10.0));
    return m;
}

void meter_free(meter_t *m)
{
    if (!m) return;
    pthread_mutex_destroy(&m->mu);
    free(m);
}

void meter_reset(meter_t *m)
{
    if (!m) return;
    pthread_mutex_lock(&m->mu);
    m->n_snap = m->head = 0;
    pthread_mutex_unlock(&m->mu);
    memset(m->hist, 0, sizeof m->hist);
    m->pos = 0;
    m->since = 0;
    m->dacc = 0;
    m->sum = 0;
    m->sq[0] = m->sq[1] = 0;
    m->frames = 0;
}

void meter_want(meter_t *m, int want) { if (m) m->want = want; }

/* A mean square's step of the level, 0 to 100 */
static uint8_t level_of(const meter_t *m, uint64_t ms)
{
    int lo = 0, hi = 100;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (ms >= m->ms_at[mid]) lo = mid;
        else hi = mid - 1;
    }
    return (uint8_t)lo;
}

/* The bands' edges, as bins of an FFT at `rate` (after the step down): spaced
 * evenly in pitch; a band narrower than a bin still has one */
static void edges(meter_t *m, uint32_t rate)
{
    double hi = HI_HZ < rate * 0.45 ? HI_HZ : rate * 0.45;
    int last = 0;
    for (int b = 0; b <= METER_BANDS; b++) {
        double f = LO_HZ * pow(hi / LO_HZ, (double)b / METER_BANDS);
        int k = (int)lround(f * FFT_N / rate);
        if (k <= last && b) k = last + 1;
        if (k > FFT_N / 2) k = FFT_N / 2;
        m->edge[b] = (uint16_t)k;
        last = k;
    }
}

/* In place, radix 2, fixed point: halved at each of its FFT_LOG stages (the
 * result is the transform / FFT_N), so nothing overflows 32 bits. The
 * products too: a point's magnitude starts at most 32,767 (16-bit samples by a
 * Q15 window) and a halved butterfly doesn't raise it (but for the floors, +2 a
 * stage), so a rotation by a Q15 twiddle stays under 32,790 * 32,768 < 2^31:
 * 32-bit products, the same results as 64-bit ones (which took three
 * multiplies each on the X1000) */
static void fft(meter_t *m)
{
    int32_t *re = m->re, *im = m->im;
    for (int i = 1, j = 0; i < FFT_N; i++) {
        int bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            int32_t t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2, step = FFT_N / 2; len <= FFT_N; len <<= 1, step >>= 1) {
        for (int i = 0; i < FFT_N; i += len) {
            for (int k = 0; k < len / 2; k++) {
                int p = i + k, q = p + len / 2;
                int32_t c = m->cosq[k * step], s = m->sinq[k * step];
                int32_t tr = (re[q] * c - im[q] * s) >> 15;
                int32_t ti = (re[q] * s + im[q] * c) >> 15;
                int32_t pr = re[p], pi = im[p];
                re[q] = (pr - tr) >> 1; im[q] = (pi - ti) >> 1;
                re[p] = (pr + tr) >> 1; im[p] = (pi + ti) >> 1;
            }
        }
    }
}

static void snapshot(meter_t *m, uint64_t at)
{
    snap_t s;
    s.at = at;
    if (m->want != METER_WANT_LEVEL) {           /* (the bands: not with the level alone) */
        for (int i = 0; i < FFT_N; i++) {
            m->re[i] = ((int32_t)m->hist[(m->pos + i) & (FFT_N - 1)] * m->win[i]) >> 15;
            m->im[i] = 0;
        }
        fft(m);
        for (int b = 0; b < METER_BANDS; b++) {
            uint64_t p = 0;
            for (int k = m->edge[b]; k < m->edge[b + 1] || k == m->edge[b]; k++)
                p += (uint64_t)((int64_t)m->re[k] * m->re[k]) + (uint64_t)((int64_t)m->im[k] * m->im[k]);
            s.lv[b] = (uint8_t)meter_level(m, p);
        }
    } else memset(s.lv, 0, sizeof s.lv);
    /* the level: each channel's mean square over the frames since the last (a division of 64 bits
     * each, 30 a second), and both's together */
    long f = m->frames > 0 ? m->frames : 1;
    uint64_t l = m->sq[0] / (uint64_t)f, r = m->sq[1] / (uint64_t)f;
    s.level[0] = level_of(m, (l + r) / 2);
    s.level[1] = level_of(m, l);
    s.level[2] = level_of(m, r);
    m->sq[0] = m->sq[1] = 0;
    m->frames = 0;
    pthread_mutex_lock(&m->mu);
    m->snap[m->head] = s;
    m->head = (m->head + 1) % SNAPS;
    if (m->n_snap < SNAPS) m->n_snap++;
    pthread_mutex_unlock(&m->mu);
}

void meter_feed(meter_t *m, const int32_t *frames, long n, int ch, uint32_t rate, uint64_t end)
{
    if (!m || n <= 0 || ch <= 0 || !rate) return;
    if (rate != m->rate) {
        meter_reset(m);
        m->rate = rate;
        m->decim = rate > 50000 ? (int)((rate + 24000) / 48000) : 1;   /* 88.2/96: 2, 176.4/192: 4 ... */
        m->dshift = -1;
        for (int s = 0; s < 31; s++)
            if (m->decim == 1 << s) m->dshift = s;
        edges(m, rate / (uint32_t)m->decim);
    }
    const long hop = (long)(rate / (uint32_t)m->decim) / SNAP_HZ;
    for (long i = 0; i < n; i++) {
        const int32_t *f = frames + i * ch;
        m->sum += ch >= 2 ? (f[0] >> 1) + (f[1] >> 1) : f[0];
        int32_t a = f[0] >> 16, b = ch >= 2 ? f[1] >> 16 : a;   /* (the level: 16 bits of each, squared: 2^30 at most) */
        m->sq[0] += (uint32_t)(a * a);
        m->sq[1] += (uint32_t)(b * b);
        m->frames++;
        if (++m->dacc < m->decim) continue;
        /* The mean of the step's samples, as sum / decim makes it (towards 0):
         * a shift where decim is 1, 2, 4..., which is every rate but 352.8 and
         * 705.6 kHz. A 64-bit division is a library call on the H2, at every
         * sample the meter keeps. */
        int64_t mean = m->dshift == 0 ? m->sum
                     : m->dshift > 0 ? (m->sum + ((m->sum >> 63) & (m->decim - 1))) >> m->dshift
                                     : m->sum / m->decim;
        m->hist[m->pos] = (int16_t)(mean >> 16);
        m->pos = (m->pos + 1) & (FFT_N - 1);
        m->sum = 0;
        m->dacc = 0;
        if (++m->since >= hop) {
            m->since = 0;
            snapshot(m, end - (uint64_t)(n - 1 - i));       /* (the frame it ends at, on the output's count) */
        }
    }
}

/* The snapshot heard at `heard` copied into *out: 1, or 0 if none near it */
static int heard_snap(meter_t *m, uint64_t heard, snap_t *out)
{
    if (!m) return 0;
    int found = 0;
    pthread_mutex_lock(&m->mu);
    for (int i = 0; i < m->n_snap; i++) {
        const snap_t *s = &m->snap[(m->head - 1 - i + SNAPS) % SNAPS];
        if (s->at <= heard) {                    /* the newest that's been heard */
            *out = *s;
            found = 1;
            break;
        }
    }
    /* (one long before: nothing played since: a pause, a gap) */
    if (found && m->rate && heard - out->at > m->rate / 4) found = 0;
    pthread_mutex_unlock(&m->mu);
    return found;
}

int meter_bands(meter_t *m, uint64_t heard, uint8_t out[METER_BANDS])
{
    snap_t s;
    if (!heard_snap(m, heard, &s)) return 0;
    memcpy(out, s.lv, METER_BANDS);
    return 1;
}

int meter_levels(meter_t *m, uint64_t heard, uint8_t out[3])
{
    snap_t s;
    if (!heard_snap(m, heard, &s)) return 0;
    memcpy(out, s.level, 3);
    return 1;
}
