/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The network drive's reserve on the card (share.c): uploads are refused
 * while the card has less than SHARE_RESERVE_MB free, so the settings, the
 * queue and the library can still be saved. A header only, with nothing of
 * the H2's: tests/test_share_room.c reads it on the Mac. */
#ifndef FATHOM_SHARE_ROOM_H
#define FATHOM_SHARE_ROOM_H

#include <stdint.h>

#define SHARE_RESERVE_MB 64
/* Uploads taken again only once there's this much: each change restarts the
 * drive, and the player's own saves (or an upload cut at the line, its piece
 * removed) move the free space a little either side of the reserve. */
#define SHARE_RESUME_MB  80

/* Whether uploads are refused, from the card's free bytes (negative: not
 * known, so as they are) and whether they are now. */
static inline int share_uploads_refused(int64_t free_bytes, int refused_now)
{
    const int64_t mb = 1024 * 1024;
    if (free_bytes < 0) return refused_now;
    return free_bytes < (refused_now ? SHARE_RESUME_MB : SHARE_RESERVE_MB) * mb;
}

#endif
