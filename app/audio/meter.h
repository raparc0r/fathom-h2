/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* A spectrum meter: what the output is given, in METER_BANDS bands from the
 * bass to the treble, kept a few seconds so the screen can show the part
 * that is being heard, not the part just decoded (the H2's DAC is given about
 * a second ahead). Fed by the engine's thread, read by the screen's. */
#ifndef FATHOM_METER_H
#define FATHOM_METER_H

#include <stdint.h>

#define METER_BANDS 32          /* 40 Hz to 16 kHz, spaced evenly in pitch */

typedef struct meter meter_t;

meter_t *meter_new(void);
void meter_free(meter_t *m);
/* Forget what it has (a new format, the output flushed). */
void meter_reset(meter_t *m);
/* n frames of `ch` channels at `rate` (left-justified int32, as written to the
 * output); `end` is the output's count of frames written after them. */
void meter_feed(meter_t *m, const int32_t *frames, long n, int ch, uint32_t rate, uint64_t end);
/* The bands as they were at the output's frame `heard`: 0 (silence, -60 dB or
 * less) to 255 (0 dB, a full-scale sine). 1 if there is a snapshot near it;
 * 0 (and nothing written) if not: nothing played lately. */
int meter_bands(meter_t *m, uint64_t heard, uint8_t out[METER_BANDS]);
/* A band's level (0..255) from its power in the meter's FFT, as a snapshot
 * has it: from a table made with the meter, no float (test_meter compares it
 * with the formula it comes from). */
int meter_level(const meter_t *m, uint64_t power);

/* The music's level too: each channel's loudness over each snapshot's span (its RMS), 0 (-40 dB or
 * less, against a full-scale sine's) to 100 (0 dB), even in dB. What is measured: the bands, the
 * level or both (METER_WANT_*; both until said): with the level alone, no FFT is made. Set by the
 * thread that turns it on; the feeding thread reads it as it goes. */
enum { METER_WANT_BANDS = 1, METER_WANT_LEVEL = 2 };
#define METER_LEVEL_DB 40
void meter_want(meter_t *m, int want);
/* The level as it was at the output's frame `heard`: out[0] both channels' together, out[1] the
 * left's, out[2] the right's (a mono song's: all three the same). 1, or 0 (nothing written) as
 * meter_bands. */
int meter_levels(meter_t *m, uint64_t heard, uint8_t out[3]);

#endif
