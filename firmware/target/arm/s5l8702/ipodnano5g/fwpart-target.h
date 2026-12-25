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

/* The hidden firmware partition and the private partition of the nano 5G */
#ifndef __IPOD_NANO5G_FWPART_TARGET_H__
#define __IPOD_NANO5G_FWPART_TARGET_H__

#define FWPART_OK          0
#define FWPART_IO         -1   /* NAND read, write or flush failed */
#define FWPART_LAYOUT     -2   /* MBR, header or directory not as expected */
#define FWPART_VERIFY     -4   /* read-back differs from what was written */

#include <stdint.h>
#include <stdbool.h>

/* The private header as fwpart_read_prvd() finds it */
struct fwpart_prvd
{
    int version;        /* 1: the older header {1, 0, 4}, 2: "PRVD" */
    uint32_t status;    /* FirmwareStatus; 0 in a version 1 header */
    bool tag_valid;     /* version 2: the tag matches the header */
};

/* Apple's boot loader skips the resource check for this FirmwareStatus */
#define FWPART_SKIPS_RSRC(status)   (((status) & 3) == 2)

/* Reads the private header without writing anything. Returns FWPART_OK,
 * FWPART_IO or FWPART_LAYOUT; a version 2 header with a wrong tag is
 * returned with tag_valid false. */
int fwpart_read_prvd(struct fwpart_prvd *prvd);

/* Called at boot once the FTL is mounted and can be written, before the
 * file system is. If the osos entry is directory entry 0 and the disk entry
 * is directory entry 8, the two names are exchanged (returns 1); in every
 * other state nothing is done (returns 0). An error of the exchange is
 * returned as is. */
int fwpart_swap_default_layout(void);

#ifndef BOOTLOADER
/* The page of the debug menu's hardware info that shows the private header
 * from line 'line' on; fwpart_debug_swap() exchanges the two names and the
 * next page draw shows the result. */
void fwpart_debug_page(int line);
void fwpart_debug_swap(void);
#endif

/* The entry numbers of the osos and disk images in the firmware directory,
 * -1 for one that is absent (then FWPART_LAYOUT). Writes nothing. */
int fwpart_find_osos_disk(int *osos, int *disk);

/* Exchanges the names of the osos and disk entries, so that the boot loader
 * starts the other image. With two osos entries and no disk the first one
 * is named disk. Returns FWPART_OK or an error. */
int fwpart_swap_osos_disk(void);

#endif
