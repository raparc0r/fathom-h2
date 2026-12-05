/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The spectrum meter (app/audio/meter.c): a tone lights its own band and not
 * the far ones, at the CD's rate and at 96 kHz; what is shown is what is heard
 * (the output's count), not what was fed last; nothing fed lately, nothing. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio/meter.h"
#include "test_util.h"

/* the band a frequency is in (as meter.c spaces them: 40 Hz to 16 kHz, evenly in pitch) */
static int band_of(double hz) { return (int)floor(log(hz / 40.0) / log(16000.0 / 40.0) * METER_BANDS); }

/* one second of a tone (0: silence) at `amp` of full scale, stereo, fed in chunks of 1024 */
static uint64_t feed(meter_t *m, uint32_t rate, double hz, double amp, uint64_t at, double secs)
{
    static int32_t buf[1024 * 2];
    long total = (long)(rate * secs);
    for (long done = 0; done < total;) {
        long n = total - done < 1024 ? total - done : 1024;
        for (long i = 0; i < n; i++) {
            double t = (double)(at + (uint64_t)i) / rate;
            int32_t v = hz > 0 ? (int32_t)(sin(2 * M_PI * hz * t) * amp * 2147483647.0) : 0;
            buf[2 * i] = buf[2 * i + 1] = v;
        }
        at += (uint64_t)n;
        done += n;
        meter_feed(m, buf, n, 2, rate, at);
    }
    return at;
}

static void tone(uint32_t rate)
{
    meter_t *m = meter_new();
    CHECK(m != NULL);
    uint64_t end = feed(m, rate, 1000.0, 1.0, 0, 1.0);
    uint8_t lv[METER_BANDS];
    CHECKF(meter_bands(m, end, lv), "%u Hz: a snapshot at the end", rate);
    int b = band_of(1000.0);
    CHECKF(lv[b] > 230, "%u Hz: a full-scale 1 kHz tone lights its band: %d", rate, lv[b]);
    CHECKF(lv[band_of(80.0)] < 60 && lv[band_of(10000.0)] < 60, "%u Hz: and not 80 Hz (%d) nor 10 kHz (%d)", rate,
           lv[band_of(80.0)], lv[band_of(10000.0)]);
    /* 20 dB down: about a third of the scale (60 dB) lower */
    meter_reset(m);
    end = feed(m, rate, 1000.0, 0.1, 0, 1.0);
    CHECK(meter_bands(m, end, lv));
    CHECKF(abs(lv[b] - (255 - 255 / 3)) < 12, "%u Hz: -20 dB is a third lower: %d", rate, lv[b]);
    meter_free(m);
}

/* A band's level as the meter worked it out in floats (a log for each band): 0
 * at -60 dB or less, 255 at a full-scale sine's power (32767 / 4, squared) */
static int level_float(uint64_t p)
{
    const double full = 32767.0 / 4.0 * 32767.0 / 4.0;
    double db = p ? 10.0 * log10((double)p / full) : -60.0;
    double v = (db + 60.0) / 60.0 * 255.0;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* The meter's table gives the formula's level for every power: all of them up
 * to 2^26 (past full scale: every level's first is among them), then a spread
 * up to far past it */
static void levels(void)
{
    meter_t *m = meter_new();
    int bad = 0;
    uint64_t first = 0;
    for (uint64_t p = 0; p < (1u << 26); p++)
        if (meter_level(m, p) != level_float(p) && !bad++) first = p;
    uint64_t x = 88172645463325252ull;
    for (int i = 0; i < 2000000; i++) {
        x ^= x << 13; x ^= x >> 7; x ^= x << 17;
        uint64_t p = x >> (28 + i % 12);          /* (up to 2^36: 32 bins of a full-scale square) */
        if (meter_level(m, p) != level_float(p) && !bad++) first = p;
    }
    CHECKF(bad == 0, "the table's levels are the formula's: %d differ, the first at %llu", bad, (unsigned long long)first);
    CHECK(meter_level(m, 0) == 0 && meter_level(m, ~0ull) == 255);
    meter_free(m);
}

/* The music's level (meter_levels): a full-scale sine is 100, 20 dB down is half way (the scale is
 * 40 dB), silence 0; each channel its own, both together their mean power; with the level alone
 * asked, no bands (no FFT) and the same level */
static void level(void)
{
    static int32_t buf[1024 * 2];
    meter_t *m = meter_new();
    for (int want = 0; want <= METER_WANT_LEVEL; want += METER_WANT_LEVEL) {
        meter_reset(m);
        meter_want(m, want);
        uint64_t at = 0;
        for (int chunk = 0; chunk < 44; chunk++) {     /* (a second: the left at full scale, the right 20 dB down) */
            for (int i = 0; i < 1024; i++) {
                double s = sin(2 * M_PI * 1000.0 * (double)(at + (uint64_t)i) / 44100.0) * 2147483647.0;
                buf[2 * i] = (int32_t)s;
                buf[2 * i + 1] = (int32_t)(s * 0.1);
            }
            at += 1024;
            meter_feed(m, buf, 1024, 2, 44100, at);
        }
        uint8_t lv[3], bands[METER_BANDS];
        CHECK(meter_levels(m, at, lv));
        CHECKF(lv[1] >= 99 && abs(lv[2] - 50) <= 1, "want %d: the left %d (100), the right %d (50)", want, lv[1], lv[2]);
        /* both: the mean of their powers, 2.96 dB under the left's */
        CHECKF(abs(lv[0] - 93) <= 1, "want %d: both channels %d (93)", want, lv[0]);
        CHECK(meter_bands(m, at, bands));
        int lit = 0;
        for (int b = 0; b < METER_BANDS; b++) lit |= bands[b];
        CHECKF(want == METER_WANT_LEVEL ? !lit : lit > 200, "want %d: the bands %s", want, want ? "not measured" : "measured");
        at = feed(m, 44100, 0.0, 0.0, at, 0.5);       /* silence: 0 */
        CHECK(meter_levels(m, at, lv) && lv[0] == 0 && lv[1] == 0 && lv[2] == 0);
    }
    meter_free(m);
}

int main(void)
{
    levels();
    level();
    tone(44100);
    tone(96000);
    tone(352800);   /* (a step down that isn't a power of two: 7) */

    /* what is heard: a second of a tone, then a second of silence, both fed at once
     * (as the H2's DAC is given a second ahead): half way through each, as it was then */
    meter_t *m = meter_new();
    uint64_t mid = feed(m, 44100, 2000.0, 1.0, 0, 1.0);
    uint64_t end = feed(m, 44100, 0.0, 0.0, mid, 1.0);
    uint8_t lv[METER_BANDS];
    CHECK(meter_bands(m, mid / 2, lv));
    CHECKF(lv[band_of(2000.0)] > 230, "heard half way through the tone: lit (%d)", lv[band_of(2000.0)]);
    CHECK(meter_bands(m, mid + (end - mid) / 2, lv));
    CHECKF(lv[band_of(2000.0)] == 0, "half way through the silence: dark (%d)", lv[band_of(2000.0)]);
    /* nothing fed since (a pause): nothing to show */
    CHECK(!meter_bands(m, end + 44100, lv));
    /* before anything: nothing */
    meter_reset(m);
    CHECK(!meter_bands(m, 100, lv));
    meter_free(m);
    return t_result();
}
