/* SPDX-License-Identifier: GPL-2.0-or-later */
/* h2boot's "SD card needs to be FAT32" (bootloader/fathom/cardfs.c): cards
 * made as the computers make them, MBR, GPT or no table, FAT32 or not. */
#include <stdio.h>
#include <string.h>

#include "cardfs.h"
#include "test_util.h"

#define SECTORS 4096
static unsigned char g_card[SECTORS][512];
static int g_reads;

static int read_sec(unsigned long lba, unsigned char *sec, void *ctx)
{
    (void)ctx;
    g_reads++;
    if(lba >= SECTORS)
        return -1;
    memcpy(sec, g_card[lba], 512);
    return 0;
}

static int kind(void)
{
    unsigned char sec[512];
    g_reads = 0;
    return fathom_cardfs_kind(read_sec, NULL, sec);
}

static void put32(unsigned char *p, unsigned long v)
{
    p[0] = (unsigned char)v, p[1] = (unsigned char)(v >> 8), p[2] = (unsigned char)(v >> 16), p[3] = (unsigned char)(v >> 24);
}

static void boot_sector(unsigned long lba, const char *oem)
{
    unsigned char *s = g_card[lba];
    s[0] = 0xeb, s[1] = 0x76, s[2] = 0x90;
    memcpy(s + 3, oem, 8);
    s[510] = 0x55, s[511] = 0xaa;
}

static void mbr(int entry, int type, unsigned long start)
{
    unsigned char *s = g_card[0];
    unsigned char *e = s + 446 + 16 * entry;
    e[4] = (unsigned char)type;
    put32(e + 8, start);
    put32(e + 12, 1000);
    s[510] = 0x55, s[511] = 0xaa;
}

/* GPT's types, as stored: basic data (FAT, exFAT, NTFS) and the EFI system
 * partition (FAT32, 200 MB, first on a card a Mac's Disk Utility makes) */
static const unsigned char BASIC[16] = {0xa2, 0xa0, 0xd0, 0xeb, 0xe5, 0xb9, 0x33, 0x44,
                                        0x87, 0xc0, 0x68, 0xb6, 0xb7, 0x26, 0x99, 0xc7};
static const unsigned char ESP[16] = {0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11,
                                      0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b};

/* entry i (128 bytes, 4 a sector from sector 2) of `type` at `start` */
static void gpt_entry(int i, const unsigned char *type, unsigned long start)
{
    unsigned char *e = g_card[2 + i / 4] + 128 * (i % 4);
    memcpy(e, type, 16);
    put32(e + 32, start);
    put32(e + 40, start + 999);
}

/* a protective MBR, the header at 1 (128 entries of 128 bytes at 2), and the
 * first entry a basic data partition at `start` */
static void gpt(unsigned long start)
{
    mbr(0, 0xee, 1);
    unsigned char *h = g_card[1];
    memcpy(h, "EFI PART", 8);
    put32(h + 72, 2);
    put32(h + 80, 128);
    put32(h + 84, 128);
    gpt_entry(0, BASIC, start);
}

int main(void)
{
    /* FAT32 as each computer makes it: nothing said */
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x0c, 2048);
    boot_sector(2048, "MSDOS5.0");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "MBR FAT32 (Windows)");
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x0b, 2048);
    boot_sector(2048, "BSD  4.4");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "MBR FAT32 (a Mac)");
    memset(g_card, 0, sizeof g_card);
    gpt(40);
    boot_sector(40, "BSD  4.4");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "GPT FAT32");
    memset(g_card, 0, sizeof g_card);
    boot_sector(0, "mkfs.fat");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "FAT32, no partition table");

    /* exFAT and NTFS: said */
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x07, 2048);
    boot_sector(2048, "EXFAT   ");
    CHECKF(kind() == CARDFS_EXFAT, "MBR exFAT (as cards come)");
    memset(g_card, 0, sizeof g_card);
    gpt(40);
    boot_sector(40, "EXFAT   ");
    CHECKF(kind() == CARDFS_EXFAT, "GPT exFAT (a Mac's default)");
    memset(g_card, 0, sizeof g_card);
    boot_sector(0, "EXFAT   ");
    CHECKF(kind() == CARDFS_EXFAT, "exFAT, no partition table");
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x07, 2048);
    boot_sector(2048, "NTFS    ");
    CHECKF(kind() == CARDFS_NTFS, "MBR NTFS");
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x07, SECTORS + 10);                       /* (its start can't be read) */
    CHECKF(kind() == CARDFS_TYPE_07, "type 0x07, start unreadable");
    memset(g_card, 0, sizeof g_card);
    mbr(1, 0x07, 2048);                               /* (the first entry empty) */
    boot_sector(2048, "EXFAT   ");
    CHECKF(kind() == CARDFS_EXFAT, "exFAT in the second entry");

    /* as a Mac's Disk Utility makes it: the EFI partition (FAT32) first */
    memset(g_card, 0, sizeof g_card);
    gpt(40);
    gpt_entry(0, ESP, 40);
    boot_sector(40, "BSD  4.4");
    gpt_entry(1, BASIC, 1000);
    boot_sector(1000, "EXFAT   ");
    CHECKF(kind() == CARDFS_EXFAT, "GPT: EFI, then exFAT");
    boot_sector(1000, "BSD  4.4");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "GPT: EFI, then FAT32");
    memset(g_card[2] + 48, 1, 1);                     /* (a flag set: Rockbox skips it) */
    gpt_entry(0, BASIC, 40);
    boot_sector(1000, "EXFAT   ");
    CHECKF(kind() == CARDFS_EXFAT, "GPT: a flagged entry skipped");
    memset(g_card, 0, sizeof g_card);
    gpt(40);
    gpt_entry(5, BASIC, 1000);                        /* (in the entries' second sector) */
    boot_sector(40, "EXFAT   ");
    boot_sector(1000, "mkfs.fat");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "GPT: a FAT32 partition after an exFAT one");

    /* FAT32 Rockbox can mount, whatever else is there: not said (/uImage is
     * missing for another reason, and the boot goes on to /uImage.prev) */
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x07, 2048);                               /* (formatted FAT32 over a card that came exFAT) */
    boot_sector(2048, "mkfs.fat");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "type 0x07 holding FAT32");
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x07, 2048);
    boot_sector(2048, "EXFAT   ");
    mbr(1, 0x0c, 3000);
    boot_sector(3000, "MSDOS5.0");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "exFAT, then FAT32");
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x07, SECTORS + 10);
    mbr(1, 0x83, 2048);                               /* (unreadable 0x07, then Linux) */
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "type 0x07 unreadable, then Linux");
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0x07, SECTORS + 10);
    mbr(1, 0x07, 2048);
    boot_sector(2048, "NTFS    ");
    CHECKF(kind() == CARDFS_NTFS, "type 0x07 unreadable, then NTFS");

    /* nothing to go on: not said (the boot goes on as before) */
    memset(g_card, 0, sizeof g_card);
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "a blank card");
    mbr(0, 0x83, 2048);
    boot_sector(2048, "\0\0\0\0\0\0\0\0");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "a Linux partition");
    memset(g_card, 0, sizeof g_card);
    mbr(0, 0xee, 1);                                  /* (no GPT header behind it) */
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN && g_reads == 2, "a protective MBR alone (%d reads)", g_reads);
    memset(g_card, 0, sizeof g_card);
    gpt(40);
    memset(g_card[2], 0, 16);                         /* (no first entry) */
    boot_sector(40, "EXFAT   ");
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "GPT with no first entry");
    memset(g_card, 0, sizeof g_card);
    gpt(40);
    put32(g_card[1] + 76, 1);                         /* (entries past 2 TB) */
    CHECKF(kind() == CARDFS_FAT_OR_UNKNOWN, "GPT entries out of reach");

    printf("cardfs: ok\n");
    return t_result();
}
