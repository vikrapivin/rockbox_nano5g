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
/* Resource installer. PRVD serialization is independently implemented from
 * the recovered iPod OS behavior; no Apple code is run. */

#include "nano5g_rsrc.h"
#include <string.h>

#define ENTRIES 16
struct extent { uint64_t start, size; };

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i) p[i] = n >> (8 * i);
}

static int overlap(struct extent a, struct extent b)
{
    return a.start < b.start + b.size && b.start < a.start + a.size;
}

static void progress(const struct n5r_ops *o, enum n5r_phase phase,
                     uint32_t done, uint32_t total)
{
    if (o->progress) o->progress(phase, done, total);
}

static int partitions(const struct n5r_ops *o, const uint8_t *mbr,
                      struct extent *fw, uint32_t *priv)
{
    struct extent parts[4];
    unsigned used = 0, nf = 0, np = 0;
    if (mbr[510] != 0x55 || mbr[511] != 0xaa) return N5R_LAYOUT;
    for (unsigned i = 0; i < 4; ++i) {
        const uint8_t *e = mbr + 0x1be + i * 16;
        struct extent p = {le32(e + 8), le32(e + 12)};
        if (!p.size && !p.start && !e[4]) continue;
        if (!p.size || !p.start || p.start + p.size > o->sectors)
            return N5R_LAYOUT;
        for (unsigned j = 0; j < used; ++j)
            if (overlap(p, parts[j])) return N5R_LAYOUT;
        parts[used++] = p;
        if (e[4] == 0x3f) { *fw = p; ++nf; }
        if (e[4] == 0x3e) {
            if (p.size != 4) return N5R_LAYOUT;
            *priv = p.start;
            ++np;
        }
    }
    return nf == 1 && np == 1 ? 0 : N5R_LAYOUT;
}

static int page(const struct n5r_ops *o, int source, uint32_t base,
                uint64_t offset, uint8_t *data)
{
    if (source) return o->source_read(o->context, offset, data, N5R_SECTOR);
    return o->read(o->context, base + offset / N5R_SECTOR, data);
}

static int resource(const struct n5r_ops *o, int source, uint32_t base,
                    uint64_t size, struct extent *rsrc, uint8_t *scratch)
{
    struct extent used[ENTRIES];
    uint32_t names[ENTRIES];
    unsigned count = 0, found = 0;
    if (size < N5R_SECTOR) return N5R_LAYOUT;
    if (page(o, source, base, 0, scratch)) return N5R_IO;
    if (memcmp(scratch, "{{~~  /-----\\", 13) ||
        memcmp(scratch + 0x100, "]ih[", 4)) return N5R_LAYOUT;
    uint64_t dir = (uint64_t)le32(scratch + 0x104) + N5R_SECTOR;
    if (dir % N5R_SECTOR || dir + N5R_SECTOR > size)
        return N5R_LAYOUT;
    if (page(o, source, base, dir, scratch)) return N5R_IO;
    for (unsigned i = 0; i < ENTRIES; ++i) {
        const uint8_t *e = scratch + 40 * i;
        if (!le32(e)) continue;
        if (memcmp(e, "DNAN", 4)) return N5R_LAYOUT;
        struct extent p = {(uint64_t)le32(e + 12) + N5R_SECTOR,
                           le32(e + 16)};
        if (!p.size || p.start % N5R_SECTOR ||
            p.start < dir + N5R_SECTOR || p.start + p.size > size)
            return N5R_LAYOUT;
        for (unsigned j = 0; j < count; ++j)
            if (names[j] == le32(e + 4) || overlap(p, used[j]))
                return N5R_LAYOUT;
        names[count] = le32(e + 4);
        used[count++] = p;
        if (!memcmp(e + 4, "crsr", 4)) {
            /* Nonzero directory checksums need a separate format-specific
             * update; do not silently leave a stale checksum behind. */
            if (le32(e + 28)) return N5R_LAYOUT;
            *rsrc = p;
            ++found;
        }
    }
    return found == 1 ? 0 : N5R_LAYOUT;
}

static int private_status(const struct n5r_ops *o, struct n5r_work *w,
                          uint32_t *status)
{
    const uint8_t *p = w->old_private;
    if (le32(p) == 1 && !le32(p + 4) && le32(p + 8) == 4) {
        *status = 0; /* Legacy reader ignores the word at +0x40. */
        return 0;
    }
    if (memcmp(p, "PRVD", 4) || le32(p + 4) != 2 ||
        le32(p + 8) || le32(p + 12) != 4) return N5R_PRIVATE;
    if (o->tag(o->context, p, w->a)) return N5R_CRYPTO;
    unsigned difference = 0;
    for (unsigned i = 0; i < 16; ++i) difference |= w->a[i] ^ p[0x80 + i];
    if (difference) return N5R_PRIVATE;
    *status = le32(p + 0x40);
    return 0;
}

int n5r_update(const struct n5r_ops *o, struct n5r_work *w)
{
    struct extent fw = {0, 0}, src = {0, 0}, dst = {0, 0};
    uint32_t priv = 0, status;
    int rc;
    progress(o, N5R_CHECK, 0, 0);
    if (o->read(o->context, 0, w->mbr)) return N5R_IO;
    if ((rc = partitions(o, w->mbr, &fw, &priv))) return rc;
    if (o->source == N5R_MSE) {
        if ((rc = resource(o, 1, 0, o->source_size, &src, w->a))) return rc;
    } else if (o->source == N5R_RAW || o->source == N5R_RESTORE) {
        src.size = o->source_size; /* Complete raw entry, including IMG1 header. */
    } else return N5R_LAYOUT;
    if ((rc = resource(o, 0, fw.start, fw.size * N5R_SECTOR, &dst, w->a)))
        return rc;
    if (src.size != dst.size) return N5R_SIZE;
    if (o->source != N5R_RESTORE && (!o->backup_open || !o->backup_write ||
        !o->backup_sync || !o->backup_read)) return N5R_BACKUP;
    if (o->read(o->context, priv, w->old_private)) return N5R_IO;
    if ((rc = private_status(o, w, &status))) return rc;

    /* The iPod OS zeros the entire slot, builds PRVD v2, hashes [0,0x80), then
     * encrypts the first 16 digest bytes with selector 2 and a zero IV.
     * Preserve all other status bits instead of the iPod OS's =2. */
    memset(w->new_private, 0, N5R_SECTOR);
    memcpy(w->new_private, "PRVD", 4);
    put32(w->new_private + 4, 2);
    put32(w->new_private + 12, 4);
    put32(w->new_private + 0x40, status | 2);
    if (o->tag(o->context, w->new_private, w->new_private + 0x80))
        return N5R_CRYPTO;

    /* Validate all source reads before the first mutation. No full-image
     * allocation is needed, even for the stock 121 MiB resource entry. */
    for (uint32_t done = 0; done < src.size;) {
        uint32_t n = src.size - done;
        if (n > N5R_SECTOR) n = N5R_SECTOR;
        if (o->source_read(o->context, src.start + done, w->a, n)) return N5R_IO;
        done += n;
        progress(o, N5R_CHECK, done, src.size);
    }
    if (o->read(o->context, 0, w->a) ||
        o->read(o->context, priv, w->b)) return N5R_IO;
    if (memcmp(w->mbr, w->a, N5R_SECTOR) ||
        memcmp(w->old_private, w->b, N5R_SECTOR)) return N5R_CHANGED;

    uint32_t start = fw.start + dst.start / N5R_SECTOR;
    if (o->source != N5R_RESTORE) {
        /* Finish and verify the complete backup before the first resource
         * write. A failed/short/full-filesystem backup leaves rsrc intact. */
        progress(o, N5R_SAVE_BACKUP, 0, src.size);
        if (o->backup_open(o->context, src.size)) return N5R_BACKUP;
        for (uint32_t done = 0; done < src.size;) {
            uint32_t n = src.size - done;
            if (n > N5R_SECTOR) n = N5R_SECTOR;
            if (o->read(o->context, start + done / N5R_SECTOR, w->a)) return N5R_IO;
            if (o->backup_write(o->context, w->a, n)) return N5R_BACKUP;
            done += n;
            progress(o, N5R_SAVE_BACKUP, done, src.size);
        }
        if (o->backup_sync(o->context)) return N5R_BACKUP;
        for (uint32_t done = 0; done < src.size;) {
            uint32_t n = src.size - done;
            if (n > N5R_SECTOR) n = N5R_SECTOR;
            if (o->read(o->context, start + done / N5R_SECTOR, w->a)) return N5R_IO;
            if (o->backup_read(o->context, done, w->b, n) || memcmp(w->a, w->b, n))
                return N5R_BACKUP;
            done += n;
            progress(o, N5R_VERIFY_BACKUP, done, src.size);
        }
    }
    for (uint32_t done = 0; done < src.size;) {
        uint32_t n = src.size - done, lba = start + done / N5R_SECTOR;
        if (n > N5R_SECTOR) n = N5R_SECTOR;
        /* Preserve trailing bytes in a partial final logical sector. */
        if (o->read(o->context, lba, w->b)) return N5R_IO;
        memcpy(w->a, w->b, N5R_SECTOR);
        if (o->source_read(o->context, src.start + done, w->a, n)) return N5R_IO;
        if (memcmp(w->a, w->b, N5R_SECTOR)) {
            if (o->write(o->context, lba, w->a)) return N5R_IO;
            if (o->read(o->context, lba, w->b)) return N5R_IO;
            if (memcmp(w->a, w->b, N5R_SECTOR)) return N5R_VERIFY;
        }
        done += n;
        progress(o, N5R_COPY, done, src.size);
    }
    if (o->flush(o->context)) return N5R_IO;
    /* Verify the complete resource again after the FTL checkpoint, before
     * publishing the status marker. Never publish success after a failure. */
    for (uint32_t done = 0; done < src.size;) {
        uint32_t n = src.size - done;
        if (n > N5R_SECTOR) n = N5R_SECTOR;
        if (o->source_read(o->context, src.start + done, w->a, n) ||
            o->read(o->context, start + done / N5R_SECTOR, w->b)) return N5R_IO;
        if (memcmp(w->a, w->b, n)) return N5R_VERIFY;
        done += n;
        progress(o, N5R_VERIFY_COPY, done, src.size);
    }
    progress(o, N5R_STATUS, 0, 1);
    if (o->read(o->context, priv, w->b)) return N5R_IO;
    if (memcmp(w->old_private, w->b, N5R_SECTOR)) return N5R_CHANGED;
    if (!(status & 2)) {
        if (o->write(o->context, priv, w->new_private) || o->flush(o->context))
            return N5R_IO;
        if (o->read(o->context, priv, w->b)) return N5R_IO;
        if (memcmp(w->new_private, w->b, N5R_SECTOR)) return N5R_VERIFY;
    }
    progress(o, N5R_STATUS, 1, 1);
    return N5R_OK;
}
