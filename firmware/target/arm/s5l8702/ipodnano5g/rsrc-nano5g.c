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

#include "config.h"
#include "system.h"
#include "cpucache-arm.h"
#include "file.h"
#include "nand.h"
#include "nand-target.h"
#include "ftl-target.h"
#include "crypto-s5l8702.h"
#include "clocking-s5l8702.h"
#include "nano5g_rsrc.h"
#include <string.h>
#include <errno.h>

struct files { int source, backup; uint32_t backup_size; };

static int source_read(void *context, uint64_t offset, void *data, uint32_t bytes)
{
    int fd = ((struct files *)context)->source;
    if (offset > INT32_MAX || lseek(fd, offset, SEEK_SET) != (off_t)offset)
        return -1;
    return read(fd, data, bytes) == (ssize_t)bytes ? 0 : -1;
}

static int raw_read(void *context, uint32_t lba, void *data)
{
    (void)context;
    return nand_read_flash_sectors(lba, 1, data);
}

static int raw_write(void *context, uint32_t lba, const void *data)
{
    (void)context;
    return nand_write_flash_sectors(lba, 1, data);
}

static int raw_flush(void *context)
{
    (void)context;
    return nand_flush();
}

static int backup_open(void *context, uint32_t size)
{
    struct files *f = context;
    f->backup_size = size;
    f->backup = open(N5R_BACKUP_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    return f->backup < 0 ? -1 : 0;
}

static int backup_write(void *context, const void *data, uint32_t size)
{
    return write(((struct files *)context)->backup, data, size) == (ssize_t)size ? 0 : -1;
}

static int backup_sync(void *context)
{
    struct files *f = context;
    int rc = fsync(f->backup);
    if (close(f->backup)) rc = -1;
    f->backup = -1;
    if (rc || nand_flush()) return -1;
    f->backup = open(N5R_BACKUP_PATH, O_RDONLY);
    return f->backup >= 0 && ffilesize(f->backup) == (off_t)f->backup_size ? 0 : -1;
}

static int backup_read(void *context, uint32_t offset, void *data, uint32_t size)
{
    int fd = ((struct files *)context)->backup;
    if (offset > INT32_MAX || lseek(fd, offset, SEEK_SET) != (off_t)offset) return -1;
    return read(fd, data, size) == (ssize_t)size ? 0 : -1;
}

static int private_tag(void *context, const void *prefix, void *tag)
{
    (void)context;
    /* Dedicated cache line: DMA must not discard neighboring stack data.
     * selector 2 = the device unique key; no Apple firmware calls or blobs. */
    uint8_t digest[32] CACHEALIGN_ATTR;
    sha1((void *)prefix, 0x80, digest);
    /* Use the recovered S5L8730 engine sequence with a bounded wait and a
     * cleared completion status for EACH tag. The boot-time void hwkeyaes
     * helper cannot report a timeout and does not clear stale completion. */
    int rc = -1;
    clockgate_enable(CLOCKGATE_AES, true);
    uint32_t started = USEC_TIMER;
    AESUNKREG0 = 1;
    while (AESUNKREG0) {
        if ((uint32_t)(USEC_TIMER - started) > 200000) goto out;
    }
    AESUNKREG3 = 1;
    AESTYPE = HWKEYAES_UKEY;
    AESTYPE2 = ~AESTYPE;
    AESCONTROL = 1;
    AESKEYLEN = 0xf; /* encrypt, 128-bit CBC */
    AESOUTSIZE = AESINSIZE = AESAUXSIZE = AESSIZE3 = 16;
    AESINADDR = AESOUTADDR = AESAUXADDR = digest;
    for (int i = 0; i < 4; ++i) AESIV[i] = 0;
    AESSTATUS = 7;
    commit_dcache_range(digest, sizeof(digest));
    discard_dcache_range(digest, sizeof(digest));
    AESGO = 1;
    started = USEC_TIMER;
    while (!(AESSTATUS & 1)) {
        if ((uint32_t)(USEC_TIMER - started) > 200000) goto out;
    }
    rc = 0;
out:
    AESCONTROL = 0;
    discard_dcache_range(digest, sizeof(digest));
    clockgate_enable(CLOCKGATE_AES, false);
    if (!rc) memcpy(tag, digest, 16);
    return rc;
}

int nano5g_rsrc_install(struct n5r_work *work, n5r_progress progress, bool restore)
{
    if (!work || ((uintptr_t)work & 31)) return N5R_IO;
    struct files f = {.source = -1, .backup = -1};
    enum n5r_source source = restore ? N5R_RESTORE : N5R_MSE;
    f.source = open(restore ? N5R_BACKUP_PATH : N5R_PATH, O_RDONLY);
    /* An unreadable/invalid MSE must not silently select a different image. */
    if (!restore && f.source < 0 && errno == ENOENT) {
        source = N5R_RAW;
        f.source = open(N5R_RAW_PATH, O_RDONLY);
    }
    if (f.source < 0) return N5R_IO;
    off_t size = ffilesize(f.source);
    int rc = N5R_IO;
    if (size > 0 && nand_init() == 0) {
        const struct n5r_ops ops = {
            &f, size, ftl_num_sectors(), source_read,
            raw_read, raw_write, raw_flush, private_tag, progress,
            source, backup_open, backup_write, backup_sync, backup_read
        };
        rc = n5r_update(&ops, work);
    }
    if (f.backup >= 0) close(f.backup);
    close(f.source);
    return rc;
}
