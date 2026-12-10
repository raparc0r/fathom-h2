/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * h2boot (Fathom): a card that isn't FAT, said so.
 *
 * Rockbox reads FAT only. A card formatted exFAT (as cards over 32 GB come)
 * mounted nothing, and the boot failed to load /uImage, with no word of why.
 * When /uImage can't be opened, the card's first sectors are read here: a file
 * system's boot sector names it ("EXFAT   ", "NTFS    " at byte 3), found at
 * sector 0 (no partition table) or at the start of each partition Rockbox
 * would try (MBR, or GPT as a Mac's Disk Utility writes by default, after its
 * EFI partition; the MBR's entries, GPT's basic data ones). It's said only
 * when none of them can be FAT; an MBR partition of type 0x07 whose start
 * can't be read counts as exFAT or NTFS.
 *
 * The reading of sectors is plain C, so tests/test_cardfs.c runs it on the
 * host (CARDFS_HOST); h2boot's part reads the card.
 */
#include "cardfs.h"

static unsigned long le32(const unsigned char *p)
{
    return (unsigned long)p[0] | (unsigned long)p[1] << 8 | (unsigned long)p[2] << 16 |
           (unsigned long)p[3] << 24;
}

static int same(const unsigned char *p, const char *s, int n)
{
    for(int i = 0; i < n; i++)
        if(p[i] != (unsigned char)s[i])
            return 0;
    return 1;
}

/* a boot sector's name for its file system */
static int named(const unsigned char *sec)
{
    if(same(sec + 3, "EXFAT   ", 8))
        return CARDFS_EXFAT;
    if(same(sec + 3, "NTFS    ", 8))
        return CARDFS_NTFS;
    return CARDFS_FAT_OR_UNKNOWN;
}

/* GPT's "basic data" type, as stored (EBD0A0A2-B9E5-4433-87C0-68B6B72699C7):
 * FAT, exFAT and NTFS alike, and the only type Rockbox mounts */
static const unsigned char basic_data[16] = {
    0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44, 0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7,
};

#define MAX_PARTS 8

int fathom_cardfs_kind(cardfs_read_fn read, void *ctx, unsigned char *sec)
{
    if(read(0, sec, ctx))
        return CARDFS_FAT_OR_UNKNOWN;
    int kind = named(sec);
    if(kind || sec[510] != 0x55 || sec[511] != 0xaa)
        return kind;                                  /* no partition table (or none to read) */

    /* the partitions Rockbox would try (their start and MBR type), copied out
     * of `sec` before it's read into again */
    unsigned long start[MAX_PARTS];
    int type[MAX_PARTS], n = 0, gpt = 0;
    for(int i = 0; i < 4; i++) {
        const unsigned char *e = sec + 446 + 16 * i;
        if(e[4] == 0xee)
            gpt = 1;
        else if(e[4] && e[4] != 0x05 && e[4] != 0x0f)  /* (in use, not an extended one) */
            type[n] = e[4], start[n++] = le32(e + 8);
    }
    if(gpt) {                                         /* GPT: its basic data entries, as Rockbox */
        n = 0;
        if(read(1, sec, ctx) || !same(sec, "EFI PART", 8) || le32(sec + 76))
            return CARDFS_FAT_OR_UNKNOWN;             /* (entries past 2 TB: not an SD card's) */
        unsigned long at = le32(sec + 72), count = le32(sec + 80), size = le32(sec + 84);
        if(size < 128 || size > 512 || 512 % size)
            return CARDFS_FAT_OR_UNKNOWN;
        unsigned long per = 512 / size;
        for(unsigned long i = 0; i < count && i < MAX_PARTS && n < MAX_PARTS; i++) {
            if(i % per == 0 && read(at + i / per, sec, ctx))
                return CARDFS_FAT_OR_UNKNOWN;
            const unsigned char *e = sec + (i % per) * size;
            int flags = 0;
            for(int j = 48; j < 56; j++)
                flags |= e[j];
            if(!same(e, (const char *)basic_data, 16) || flags || le32(e + 36))
                continue;                             /* (the EFI system partition, Microsoft's reserved one...) */
            type[n] = 0, start[n++] = le32(e + 32);
        }
    }

    /* said only if none of them could be FAT: one Rockbox could mount (a
     * FAT32 made over a card that came exFAT keeps type 0x07) means /uImage
     * is missing for another reason, and the boot goes on as before */
    int said = CARDFS_FAT_OR_UNKNOWN;
    for(int i = 0; i < n; i++) {
        if(!start[i] || read(start[i], sec, ctx)) {
            if(type[i] != 0x07)
                return CARDFS_FAT_OR_UNKNOWN;
            if(!said)
                said = CARDFS_TYPE_07;                /* (exFAT or NTFS, its start out of reach) */
            continue;
        }
        kind = named(sec);
        if(!kind)
            return CARDFS_FAT_OR_UNKNOWN;
        if(!said || said == CARDFS_TYPE_07)
            said = kind;
    }
    return said;
}

#ifndef CARDFS_HOST
#include "x1000bootloader.h"
#include "storage.h"
#include "file.h"
#include "system.h"

static unsigned char card_sec[512] STORAGE_ALIGN_ATTR;

static int read_card(unsigned long lba, unsigned char *sec, void *ctx)
{
    (void)ctx;
    return storage_read_sectors(IF_MD(0,) lba, 1, sec) ? -1 : 0;
}

int fathom_card_not_fat(void)
{
    if(check_disk(false) != DISK_PRESENT)
        return 0;
    int fd = open("/uImage", O_RDONLY);               /* (a card it reads: nothing more to know) */
    if(fd >= 0) {
        close(fd);
        return 0;
    }
    return fathom_cardfs_kind(read_card, 0, card_sec) != CARDFS_FAT_OR_UNKNOWN;
}
#endif
