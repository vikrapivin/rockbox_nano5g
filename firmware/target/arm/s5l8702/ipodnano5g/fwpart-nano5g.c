/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 by Viktor Krapivin
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

/* The FTL disk begins with an MBR. Apple's restore OS creates in it a
 * private partition (type 0x3e, four sectors) and the hidden firmware
 * partition (type 0x3f).
 *
 * The first sector of the private partition starts with a header whose
 * FirmwareStatus word Apple's boot loader reads: with bit 0 clear and bit 1
 * set it starts the OS without checking the resource image. Apple's OS
 * writes status 2 after it has mounted its resources: a zeroed sector with
 * "PRVD", version 2, 0, 4, the status at +0x40 and at +0x80 a tag: the
 * first 16 bytes of the SHA-1 of bytes 0..0x7f, encrypted with the device
 * key and a zero IV.
 * The older header {1, 0, 4} has no status and reads as 0.
 *
 * The firmware partition starts with the "STOP" banner; the word at +0x104
 * plus one sector is the offset of the directory, up to 40 entries of 0x28
 * bytes ending at an entry whose first word is zero. The name of an entry
 * is the word at +4, its characters in reverse order in memory ("soso").
 * The boot loader finds the OS image by name.
 *
 * At boot, when the osos entry is directory entry 0 and the disk entry is
 * directory entry 8, their names are exchanged (names only; the order and
 * the offsets of the entries are unchanged). The condition no longer
 * holds afterwards. The private header is only read. */

#include "config.h"
#include "system.h"
#include "storage.h"
#include "nand.h"
#include "nand-target.h"
#include "crypto-s5l8702.h"
#include "fwpart-target.h"
#include <string.h>

#define SECTOR        4096
#define DIR_ENTRY     0x28
#define DIR_ENTRIES   40
#define PRIV_SECTORS  4
#define OSOS_ENTRY    0
#define DISK_ENTRY    8

static uint8_t buf[2 * SECTOR] STORAGE_ALIGN_ATTR;
static uint8_t check[2 * SECTOR] STORAGE_ALIGN_ATTR;
static uint32_t digest[8] CACHEALIGN_ATTR;

static uint32_t get32(const uint8_t *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

/* First sector of the only partition of the given MBR type */
static int find_partition(int type, uint32_t *start, uint32_t *size)
{
    int i, found = 0;

    if (nand_read_flash_sectors(0, 1, buf))
        return FWPART_IO;
    if (buf[510] != 0x55 || buf[511] != 0xaa)
        return FWPART_LAYOUT;
    for (i = 0; i < 4; i++) {
        const uint8_t *e = buf + 0x1be + 16 * i;
        if (e[4] == type) {
            *start = get32(e + 8);
            *size = get32(e + 12);
            found++;
        }
    }
    if (found != 1 || !*start || !*size)
        return FWPART_LAYOUT;
    return FWPART_OK;
}

/* Write count sectors, flush and read them back */
static int write_verified(uint32_t lba, int count, const void *data)
{
    if (nand_write_flash_sectors(lba, count, data) || nand_flush())
        return FWPART_IO;
    if (nand_read_flash_sectors(lba, count, check))
        return FWPART_IO;
    return memcmp(check, data, count * SECTOR) ? FWPART_VERIFY : FWPART_OK;
}

/* The tag of a private header: AES(device key, SHA-1(hdr[0..0x7f])[0..15]) */
static void private_tag(const uint8_t *hdr, uint8_t *tag)
{
    sha1((void *)hdr, 0x80, digest);
    hwkeyaes(HWKEYAES_ENCRYPT, HWKEYAES_UKEY, digest, 16);
    memcpy(tag, digest, 16);
}

/* Read the firmware directory into buf: lba and count are its sectors, off
 * its offset in buf; osos and disk are the entry numbers, -1 if absent */
static int read_dir(uint32_t *lba, int *count, uint32_t *off, int *osos,
                    int *disk, int *osos2)
{
    uint32_t start, size, pos;
    int i, rc = find_partition(0x3f, &start, &size);

    *osos = *disk = *osos2 = -1;
    if (rc)
        return rc;
    if (nand_read_flash_sectors(start, 1, buf))
        return FWPART_IO;
    if (memcmp(buf, "{{~~  /-----\\", 13))
        return FWPART_LAYOUT;
    pos = get32(buf + 0x104) + SECTOR;
    *lba = start + pos / SECTOR;
    *off = pos % SECTOR;
    *count = (*off + DIR_ENTRY * DIR_ENTRIES + SECTOR - 1) / SECTOR;
    if (pos / SECTOR + *count > size)
        return FWPART_LAYOUT;
    if (nand_read_flash_sectors(*lba, *count, buf))
        return FWPART_IO;

    for (i = 0; i < DIR_ENTRIES; i++) {
        uint8_t *e = buf + *off + DIR_ENTRY * i;
        if (!get32(e))
            break;
        if (!memcmp(e + 4, "soso", 4)) {
            if (*osos2 >= 0) {
                *osos2 = -1;            /* a third one: no known state */
                return FWPART_LAYOUT;
            }
            if (*osos >= 0)
                *osos2 = i;
            else
                *osos = i;
        }
        else if (!memcmp(e + 4, "ksid", 4)) {
            if (*disk >= 0)
                return FWPART_LAYOUT;
            *disk = i;
        }
    }
    return *osos < 0 || *disk < 0 || *osos2 >= 0 ? FWPART_LAYOUT : FWPART_OK;
}

int fwpart_find_osos_disk(int *osos, int *disk)
{
    uint32_t lba, off;
    int count, osos2;

    return read_dir(&lba, &count, &off, osos, disk, &osos2);
}

/* Write one name at byte "at" of the directory read into buf at lba, with
 * the one sector that holds it */
static int write_name(uint32_t lba, uint32_t at, const char *name)
{
    uint32_t s = at / SECTOR;

    memcpy(buf + at, name, 4);
    return write_verified(lba + s, 1, buf + s * SECTOR);
}

/* Exchange the names of the osos and disk directory entries */
int fwpart_swap_osos_disk(void)
{
    uint32_t lba, off;
    int count, i_osos, i_disk, i_osos2;
    int rc = read_dir(&lba, &count, &off, &i_osos, &i_disk, &i_osos2);

    /* In case the battery cut out at the moment of a swap and left two
     * osos and no disk: the first is named disk, the second kept */
    if (rc == FWPART_LAYOUT && i_osos2 >= 0 && i_disk < 0)
        return write_name(lba, off + DIR_ENTRY * i_osos + 4, "ksid");
    if (rc)
        return rc;
    rc = write_name(lba, off + DIR_ENTRY * i_osos + 4, "ksid");
    if (rc)
        return rc;
    return write_name(lba, off + DIR_ENTRY * i_disk + 4, "soso");
}

/* Read the private header into buf; start is its sector */
static int read_prvd(struct fwpart_prvd *prvd, uint32_t *start)
{
    uint32_t size;
    uint8_t tag[16];
    int rc = find_partition(0x3e, start, &size);

    if (rc)
        return rc;
    if (size != PRIV_SECTORS)
        return FWPART_LAYOUT;
    if (nand_read_flash_sectors(*start, 1, buf))
        return FWPART_IO;

    if (get32(buf) == 1 && get32(buf + 4) == 0 && get32(buf + 8) == 4) {
        prvd->version = 1;
        prvd->status = 0;
        prvd->tag_valid = false;
    }
    else if (!memcmp(buf, "PRVD", 4) && get32(buf + 4) == 2 &&
             get32(buf + 8) == 0 && get32(buf + 12) == 4) {
        prvd->version = 2;
        prvd->status = get32(buf + 0x40);
        private_tag(buf, tag);
        prvd->tag_valid = !memcmp(tag, buf + 0x80, 16);
    }
    else
        return FWPART_LAYOUT;
    return FWPART_OK;
}

int fwpart_read_prvd(struct fwpart_prvd *prvd)
{
    uint32_t start;

    return read_prvd(prvd, &start);
}

int fwpart_swap_default_layout(void)
{
    int osos, disk, rc = fwpart_find_osos_disk(&osos, &disk);

    if (rc || osos != OSOS_ENTRY || disk != DISK_ENTRY)
        return 0;
    rc = fwpart_swap_osos_disk();
    return rc ? rc : 1;
}
