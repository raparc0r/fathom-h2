/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The parametric EQ: AutoEQ files, an exact pass-through when flat, the
 * integer filters against the double-precision design, low-frequency noise at
 * high rates, saturation. */
#include "audio/eq.h"
#include "core/clock.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "test_util.h"

static const char *AUTOEQ =
    "Preamp: -6.4 dB\r\n"
    "Filter 1: ON LSC Fc 105 Hz Gain 6.0 dB Q 0.70\r\n"
    "Filter 2: ON PK Fc 2400 Hz Gain -3.1 dB Q 1.41\r\n"
    "Filter 3: OFF PK Fc 3000 Hz Gain 9.0 dB Q 2.00\r\n"
    "Filter 4: ON PK Fc 6000 Hz Gain 4.5 dB Q 3.00\r\n"
    "Filter 5: ON HSC Fc 10000 Hz Gain -2.0 dB Q 0.70\r\n";

/* Level (dB, relative to amplitude amp) of frequency f in channel 0 of s. */
static double level_db(const int32_t *s, int ch, long n, double f, double fs, double amp)
{
    double w = 2 * M_PI * f / fs, re = 0, im = 0, norm = 0;
    for (long i = 0; i < n; i++) {
        double win = 0.5 - 0.5 * cos(2 * M_PI * i / (n - 1));
        re += s[i * ch] / 2147483648.0 * win * cos(w * i);
        im -= s[i * ch] / 2147483648.0 * win * sin(w * i);
        norm += win;
    }
    return 20 * log10(2 * sqrt(re * re + im * im) / norm / amp + 1e-30);
}

/* A sine of amplitude amp at f through the profile at rate; its level after. */
static double through(const eq_profile_t *p, unsigned rate, double f, double amp)
{
    long n = rate, skip = rate / 4;          /* a second; the filters settle first */
    int32_t *s = malloc(n * 2 * sizeof *s);
    for (long i = 0; i < n; i++) s[2 * i] = s[2 * i + 1] = (int32_t)lround(amp * 2147483647.0 * sin(2 * M_PI * f * i / rate));
    eq_t *e = eq_create(p, rate, 2);
    eq_run(e, s, n);
    double db = level_db(s + 2 * skip, 2, n - skip, f, rate, amp);
    eq_destroy(e);
    free(s);
    return db;
}

/* Big boosts and cuts (eq_parse takes up to 30 dB) at every rate: the
 * filters do what the curve says. A high shelf's coefficients pass 8 from
 * about +15 dB, past what Q4.28 holds: saturated, a +16 dB shelf at 192 kHz
 * gave +8.3 dB instead of +12.7 at 15 kHz. */
static void big_gains(void)
{
    static const unsigned rates[] = {8000, 44100, 48000, 96000, 192000, 384000};
    static const struct { eq_type_t type; double fc, q; } kinds[] = {
        {EQ_HIGH_SHELF, 10000, 0.7071}, {EQ_HIGH_SHELF, 3000, 0.7071}, {EQ_LOW_SHELF, 100, 0.7071}, {EQ_PEAK, 1000, 0.3}};
    static const double gains[] = {30, 20, 16, -30};
    double worst = 0;
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++)
        for (size_t k = 0; k < sizeof kinds / sizeof kinds[0]; k++)
            for (size_t g = 0; g < sizeof gains / sizeof gains[0]; g++) {
                eq_profile_t p = {.n = 1};
                p.band[0] = (eq_band_t){kinds[k].type, kinds[k].fc, gains[g], kinds[k].q};
                double fs[] = {kinds[k].fc * 1.5, kinds[k].fc / 2};
                for (int i = 0; i < 2; i++) {
                    double f = fs[i] < 0.4 * rates[r] ? fs[i] : 0.4 * rates[r];
                    double want = eq_response_db(&p, rates[r], f), got = through(&p, rates[r], f, 0.01);
                    if (fabs(got - want) > worst) worst = fabs(got - want);
                    CHECKF(fabs(got - want) < 0.05, "%s %.0f Hz %+.0f dB at %u Hz: %.0f Hz %+.2f dB, designed %+.2f",
                           kinds[k].type == EQ_PEAK ? "PK" : kinds[k].type == EQ_LOW_SHELF ? "LSC" : "HSC", kinds[k].fc,
                           gains[g], rates[r], f, got, want);
                }
            }
    printf("big gains: worst %.3f dB from the design\n", worst);
}

int main(void)
{
    big_gains();
    eq_profile_t p;
    char err[128];
    CHECKF(eq_parse(AUTOEQ, &p, err, sizeof err) == 0, "parse: %s", err);
    CHECKF(p.n == 4 && fabs(p.preamp_db + 6.4) < 1e-9, "parse: %d bands, preamp %.2f", p.n, p.preamp_db);
    CHECKF(p.band[0].type == EQ_LOW_SHELF && p.band[0].fc == 105 && p.band[0].q == 0.70, "parse: band 1");
    CHECKF(p.band[3].type == EQ_HIGH_SHELF && p.band[3].gain_db == -2.0, "parse: band 5");
    CHECKF(eq_parse("Filter 1: ON LP Fc 100 Hz\n", &p, err, sizeof err) < 0, "an unsupported type is refused");
    CHECKF(eq_parse("hello\n", &p, err, sizeof err) < 0, "not a profile");
    CHECKF(eq_parse("Preamp: 0.0 dB\n", &p, err, sizeof err) == 0 && p.n == 0, "a flat profile (all bands removed)");
    /* numbers that aren't: refused, not made into a gain */
    CHECKF(eq_parse("Preamp: nan dB\n", &p, err, sizeof err) < 0, "a preamp of nan is refused");
    CHECKF(eq_parse("Preamp: -NaN dB\nFilter 1: ON PK Fc 100 Hz Gain 2 dB Q 1\n", &p, err, sizeof err) < 0, "-NaN too");
    CHECKF(eq_parse("Preamp: inf dB\n", &p, err, sizeof err) < 0, "an infinite preamp is refused");
    CHECKF(eq_parse("Preamp: 10 dB\n", &p, err, sizeof err) == 0 && p.preamp_db == 6,
           "a preamp over +6 dB is taken as +6, the most the EQ holds (the curve then says so too)");
    CHECKF(eq_parse("Filter 1: ON PK Fc nan Hz Gain 2 dB Q 1\n", &p, err, sizeof err) < 0, "a band at nan Hz is refused");
    CHECKF(eq_parse("Filter 1: ON PK Fc 100 Hz Gain nan dB Q 1\n", &p, err, sizeof err) < 0, "a gain of nan is refused");
    /* what the H2's editor writes reads back the same */
    CHECKF(eq_parse("Preamp: -3.5 dB\nFilter 1: ON LSC Fc 105 Hz Gain 2.5 dB Q 0.70\n"
                   "Filter 2: ON PK Fc 1000 Hz Gain -1.0 dB Q 1.41\nFilter 3: ON HSC Fc 10000 Hz Gain 1.5 dB Q 0.70\n",
                   &p, err, sizeof err) == 0 && p.n == 3 && p.band[1].q == 1.41 && p.band[2].type == EQ_HIGH_SHELF,
          "the editor's own format: %s", err);

    /* flat: every sample through unchanged */
    eq_profile_t flat = {0};
    eq_t *e = eq_create(&flat, 44100, 2);
    int32_t s[4096], c[4096];
    srand(1);
    for (int i = 0; i < 4096; i++) s[i] = c[i] = (int32_t)((unsigned)rand() << 1 ^ (unsigned)rand());
    eq_run(e, s, 2048);
    CHECKF(!memcmp(s, c, sizeof s), "a flat profile isn't bit for bit");
    eq_destroy(e);

    /* the UI's curve: the same as eq_response_db() without the preamp */
    {
        eq_parse(AUTOEQ, &p, err, sizeof err);
        double fq[64];
        float db[64];
        for (int i = 0; i < 64; i++) fq[i] = 20 * pow(1000, i / 63.0);
        eq_curve_db(&p, 48000, fq, 64, db);
        double worst = 0;
        for (int i = 0; i < 64; i++) {
            double d = fabs(db[i] - (eq_response_db(&p, 48000, fq[i]) - p.preamp_db));
            if (d > worst) worst = d;
        }
        CHECKF(worst < 1e-3, "the curve differs from the response by %.4f dB", worst);
        eq_curve_db(&flat, 48000, fq, 64, db);
        CHECKF(db[0] == 0 && db[63] == 0, "a flat profile's curve is flat");
        /* how long the editor's curve takes, the most bands at its 100 points (on
         * the H2 it's worked out again at each turn of the wheel) */
        eq_profile_t big = {.preamp_db = -6, .n = EQ_MAX_BANDS};
        for (int i = 0; i < EQ_MAX_BANDS; i++) big.band[i] = (eq_band_t){EQ_PEAK, 30.0 * pow(2, i * 0.6), 3, 1.4};
        double f100[100];
        float d100[100];
        for (int i = 0; i < 100; i++) f100[i] = 20 * pow(1000, i / 99.0);
        double t0 = clock_fsec();
        for (int r = 0; r < 10; r++) eq_curve_db(&big, 48000, f100, 100, d100);
        printf("the editor's curve, %d bands at 100 points: %.2f ms\n", EQ_MAX_BANDS, (clock_fsec() - t0) * 1e3 / 10);
    }

    /* the integer filters follow the design, at 44.1 and 192 kHz */
    eq_parse(AUTOEQ, &p, err, sizeof err);
    unsigned rates[] = {44100, 96000, 192000};
    double fs[] = {30, 105, 1000, 2400, 6000, 10000, 16000};
    for (int r = 0; r < 3; r++)
        for (int i = 0; i < 7; i++) {
            double want = eq_response_db(&p, rates[r], fs[i]), got = through(&p, rates[r], fs[i], 0.25);
            CHECKF(fabs(got - want) < 0.02, "%u Hz, %.0f Hz: %.3f dB, designed %.3f", rates[r], fs[i], got, want);
        }
    printf("response: within 0.02 dB of the design at 44.1, 96 and 192 kHz\n");

    /* low-frequency filters at a high rate: what's left of the output once the
     * two test tones are fitted out is the filters' noise and distortion (the
     * tones' exact level and phase may differ from the ideal design by a hair:
     * Q28 coefficients; the response check above bounds that) */
    eq_profile_t low = {.preamp_db = -6, .n = 2,
                        .band = {{EQ_LOW_SHELF, 20, 6, 0.7}, {EQ_PEAK, 40, 5, 2}}};
    unsigned rate = 192000;
    long n = rate;
    int32_t *x = malloc(n * sizeof *x);
    const double tf[2] = {31, 997};
    for (long i = 0; i < n; i++)
        x[i] = (int32_t)lround((0.3 * sin(2 * M_PI * tf[0] * i / rate) + 0.1 * sin(2 * M_PI * tf[1] * i / rate)) * 2147483647.0);
    eq_t *el = eq_create(&low, rate, 1);
    eq_run(el, x, n);
    /* least squares over [n/4, n): x ~ sum a_k sin + b_k cos (+ dc) */
    long i0 = n / 4, m = n - i0;
    double basis[5], ata[5][5] = {{0}}, atb[5] = {0};
    for (long i = i0; i < n; i++) {
        double t = (double)i / rate;
        basis[0] = sin(2 * M_PI * tf[0] * t); basis[1] = cos(2 * M_PI * tf[0] * t);
        basis[2] = sin(2 * M_PI * tf[1] * t); basis[3] = cos(2 * M_PI * tf[1] * t); basis[4] = 1;
        for (int r = 0; r < 5; r++) {
            atb[r] += basis[r] * x[i];
            for (int c2 = 0; c2 < 5; c2++) ata[r][c2] += basis[r] * basis[c2];
        }
    }
    for (int k = 0; k < 5; k++)                       /* Gauss-Jordan, 5x5 */
        for (int r = 0; r < 5; r++) {
            if (r == k) continue;
            double f = ata[r][k] / ata[k][k];
            for (int c2 = 0; c2 < 5; c2++) ata[r][c2] -= f * ata[k][c2];
            atb[r] -= f * atb[k];
        }
    double coef[5], res2 = 0;
    for (int k = 0; k < 5; k++) coef[k] = atb[k] / ata[k][k];
    for (long i = i0; i < n; i++) {
        double t = (double)i / rate;
        double fit = coef[0] * sin(2 * M_PI * tf[0] * t) + coef[1] * cos(2 * M_PI * tf[0] * t) +
                     coef[2] * sin(2 * M_PI * tf[1] * t) + coef[3] * cos(2 * M_PI * tf[1] * t) + coef[4];
        res2 += (x[i] - fit) * (x[i] - fit);
    }
    double noise = 10 * log10(res2 / m) - 20 * log10(2147483648.0);
    CHECKF(noise < -130, "low filters at 192 kHz: noise and distortion at %.1f dBFS", noise);
    printf("20 Hz shelf + 40 Hz peak at 192 kHz: noise and distortion %.1f dBFS (rms)\n", noise);
    eq_destroy(el);
    free(x);

    /* saturation: a boost past full scale clips, it doesn't wrap */
    eq_profile_t loud = {.preamp_db = 0, .n = 1, .band = {{EQ_PEAK, 1000, 12, 1}}};
    int32_t y[2 * 4410];
    for (int i = 0; i < 4410; i++) y[2 * i] = y[2 * i + 1] = (int32_t)lround(0.9 * 2147483647.0 * sin(2 * M_PI * 1000 * i / 44100.0));
    eq_t *eh = eq_create(&loud, 44100, 2);
    eq_run(eh, y, 4410);
    int wrapped = 0;
    for (int i = 4410 / 2; i < 4410; i++) {
        double want = sin(2 * M_PI * 1000 * i / 44100.0);   /* clipped, the sign stays */
        if ((want > 0.5 && y[2 * i] < 0) || (want < -0.5 && y[2 * i] > 0)) wrapped++;
    }
    CHECKF(!wrapped, "%d samples wrapped round", wrapped);
    eq_destroy(eh);

    return t_result();
}
