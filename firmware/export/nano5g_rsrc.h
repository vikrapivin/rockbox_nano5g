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

#ifndef NANO5G_RSRC_H
#define NANO5G_RSRC_H

#include <stdint.h>
#include <stdbool.h>

#define N5R_SECTOR 4096u
#define N5R_PATH "/install/Firmware.MSE"
#define N5R_RAW_PATH "/install/rsrc.bin"
#define N5R_BACKUP_PATH "/install/rsrc.bin.old"

enum n5r_result {
    N5R_OK = 0, N5R_IO = -1, N5R_LAYOUT = -2, N5R_SIZE = -3,
    N5R_PRIVATE = -4, N5R_CRYPTO = -5, N5R_VERIFY = -6,
    N5R_CHANGED = -7, N5R_BACKUP = -8
};
enum n5r_phase { N5R_CHECK, N5R_COPY, N5R_VERIFY_COPY, N5R_STATUS,
                 N5R_SAVE_BACKUP, N5R_VERIFY_BACKUP };
enum n5r_source { N5R_MSE, N5R_RAW, N5R_RESTORE };
typedef void (*n5r_progress)(enum n5r_phase, uint32_t done, uint32_t total);

/* A fresh release is required after menu selection. Only an uninterrupted
 * hold of the confirmation key counts. Unsigned elapsed time handles wrap. */
struct n5r_hold { uint32_t start; bool released, active; };
static inline int n5r_hold_poll(struct n5r_hold *h, uint32_t now,
                               uint32_t duration, bool idle,
                               bool confirm_only, bool cancel)
{
    if (cancel) return -1;
    if (!h->released) {
        if (idle) h->released = true;
        return 0;
    }
    if (!confirm_only) { h->active = false; return 0; }
    if (!h->active) { h->start = now; h->active = true; }
    return (uint32_t)(now - h->start) >= duration;
}

/* All I/O callbacks return zero only on complete success. Device addresses
 * are outer-MBR logical 4096-byte sectors, never physical NAND pages or FAT
 * relative sectors. tag = AES-128-CBC(selector 2, zero IV, SHA1(prefix)[:16]). */
struct n5r_ops {
    void *context;
    uint64_t source_size;
    uint32_t sectors;
    int (*source_read)(void *, uint64_t offset, void *, uint32_t bytes);
    int (*read)(void *, uint32_t lba, void *);
    int (*write)(void *, uint32_t lba, const void *);
    int (*flush)(void *);
    int (*tag)(void *, const void *prefix, void *tag);
    n5r_progress progress;
    enum n5r_source source;
    /* Required for installs; restore reads the backup as its source instead.
     * sync must persist and reopen/check the exact backup length before read. */
    int (*backup_open)(void *, uint32_t bytes);
    int (*backup_write)(void *, const void *, uint32_t bytes);
    int (*backup_sync)(void *);
    int (*backup_read)(void *, uint32_t offset, void *, uint32_t bytes);
};

/* Caller supplies scratch memory; align to 32 bytes for target DMA. */
struct n5r_work {
    uint8_t mbr[N5R_SECTOR], old_private[N5R_SECTOR];
    uint8_t new_private[N5R_SECTOR], a[N5R_SECTOR], b[N5R_SECTOR];
};

int n5r_update(const struct n5r_ops *, struct n5r_work *);

#ifdef IPOD_NANO5G
int nano5g_rsrc_install(struct n5r_work *, n5r_progress, bool restore);
#endif
#endif
