/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Additional terms under GPLv3 section 7: see LICENSE. */
/* The network drive's reserve on the card (device/share_room.h): uploads
 * refused under 64 MB free, taken again over 80 MB. */
#include "share_room.h"
#include "test_util.h"

#define MB (1024 * 1024LL)

int main(void)
{
    /* plenty of room: taken */
    CHECK(!share_uploads_refused(30000 * MB, 0));
    CHECK(!share_uploads_refused(SHARE_RESERVE_MB * MB, 0));        /* (exactly the reserve left) */
    /* under the reserve: refused */
    CHECK(share_uploads_refused(SHARE_RESERVE_MB * MB - 1, 0));
    CHECK(share_uploads_refused(0, 0));
    /* refused, a little room made (a song deleted, an upload's piece
     * removed): still refused, until there's the reserve and 16 MB */
    CHECK(share_uploads_refused(70 * MB, 1));
    CHECK(share_uploads_refused(SHARE_RESUME_MB * MB - 1, 1));
    CHECK(!share_uploads_refused(SHARE_RESUME_MB * MB, 1));
    CHECK(!share_uploads_refused(500 * MB, 1));
    /* taken, and between the two: still taken (no restart for a few MB) */
    CHECK(!share_uploads_refused(70 * MB, 0));
    /* the free space not known: as it is */
    CHECK(!share_uploads_refused(-1, 0));
    CHECK(share_uploads_refused(-1, 1));
    CHECK(SHARE_RESERVE_MB == 64 && SHARE_RESUME_MB > SHARE_RESERVE_MB);
    return t_result();
}
