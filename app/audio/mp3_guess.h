/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* Whether mpg123's length for an open MP3 is a guess (decoder.c and the scan's
 * tags.c must agree: a CUE sheet's tracks are placed by it). */
#ifndef FATHOM_MP3_GUESS_H
#define FATHOM_MP3_GUESS_H

#include <mpg123.h>

/* mpg123_length() is exact when the file says how many frames it has: a
 * LAME/Info frame (the encoder's delay comes with it), or a Xing header
 * without LAME's part (iTunes, Helix and older encoders write those, for VBR:
 * mpg123 then calls the file VBR or ABR). With neither it is the file's size
 * over the first frame's bitrate: right for a constant bitrate, far off for a
 * VBR file with no header at all (parts joined by hand, some old encoders),
 * and nothing in the file tells the two apart: a guess.
 * (Only "no encoder delay" was asked: a Xing file's exact length was taken for
 * a guess, and a CUE sheet's last track got an estimate in its place.) */
static inline int mp3_length_guessed(mpg123_handle *mh)
{
    long delay = -1;
    if (mpg123_getstate(mh, MPG123_ENC_DELAY, &delay, NULL) == MPG123_OK && delay >= 0) return 0;
    struct mpg123_frameinfo2 mi;
    if (mpg123_info2(mh, &mi) == MPG123_OK && mi.vbr != MPG123_CBR) return 0;
    return 1;
}

#endif
