/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot (Fathom): a card that isn't FAT, said so (cardfs.c). */
#ifndef FATHOM_CARDFS_H
#define FATHOM_CARDFS_H

/* What the card holds, from its first sectors: FAT or not known (0), or one
 * the bootloader can't read, which wants formatting as FAT32. */
enum {
    CARDFS_FAT_OR_UNKNOWN = 0,
    CARDFS_EXFAT,
    CARDFS_NTFS,
    CARDFS_TYPE_07,          /* an MBR partition of type 0x07 (exFAT or NTFS) whose start can't be read, and no other */
};

/* Reads the card's 512-byte sector `lba` into `sec`: 0, or -1 if it can't. */
typedef int (*cardfs_read_fn)(unsigned long lba, unsigned char *sec, void *ctx);

/* The card's file system, from sector 0 (a partition table, MBR or GPT, or
 * a file system with none) and the first sector of each partition Rockbox
 * would try: one it can't read only if none of them can be FAT. `sec`: 512
 * bytes to read into. */
int fathom_cardfs_kind(cardfs_read_fn read, void *ctx, unsigned char *sec);

#ifndef CARDFS_HOST
/* A card is in, /uImage can't be opened on it, and it's exFAT or NTFS: the
 * boot can say "SD card needs to be FAT32" rather than fail to find /uImage. */
int fathom_card_not_fat(void);
#endif

#endif
