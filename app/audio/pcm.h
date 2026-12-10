/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* What every stage of the sound path does to a sample at its end: a 64-bit
 * result brought back into 32 bits, clipped, never wrapped. One copy, where
 * the gain, the stereo width, the crossfeed, the equalizer and the
 * Bluetooth converter each had their own. */
#ifndef FATHOM_PCM_H
#define FATHOM_PCM_H

#include <stdint.h>

static inline int32_t pcm_sat32(int64_t v)
{
    return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v;
}

/* A left-justified 32-bit sample to 16 bits, rounded, with TPDF dither (two
 * uniform values, +-1 step peak): the error is noise, not distortion that
 * follows the music (cut off, a quiet passage turned down kept only its top
 * few bits). A sample with nothing below its top 16 bits goes out as it is:
 * 16-bit audio nothing has changed stays bit for bit. rng: a xorshift state
 * of the caller's, not 0. */
static inline int16_t pcm_to16_dither(int32_t x, uint32_t *rng)
{
    if (!(x & 0xffff)) return (int16_t)(x >> 16);
    uint32_t r = *rng;
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    *rng = r;
    int32_t d = (int32_t)(r & 0xffff) - (int32_t)(r >> 16);    /* (-65536, 65536): +-1 step of 16 bits */
    /* (x + d + 0x8000) >> 16 in 32 bits: x's top half, plus its bottom half
     * with the dither and the rounding (-32767..163838: no overflow) brought
     * down. The same as the 64-bit sum (floor both ways), a third of the work. */
    int32_t v = (x >> 16) + (((x & 0xffff) + d + 0x8000) >> 16);
    return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

#endif
