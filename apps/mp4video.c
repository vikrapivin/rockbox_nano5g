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

#include <stdint.h>
#include <string.h>
#include <file.h>
#include "mp4video.h"

static uint32_t be32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}
static bool scan(int fd, uint32_t start, uint32_t end, unsigned depth,
                 unsigned *budget)
{
    static const char containers[3][4] = {"moov", "trak", "mdia"};
    unsigned char h[16];
    while (end - start >= 8 && *budget) {
        --*budget;
        if (lseek(fd, start, SEEK_SET) != (off_t)start || read(fd, h, 8) != 8)
            return false;
        uint32_t size = be32(h), header = 8;
        bool container = depth < 3 && !memcmp(h + 4, containers[depth], 4);
        bool handler = depth == 3 && !memcmp(h + 4, "hdlr", 4);
        if (size == 1) {
            if (end - start < 16 || read(fd, h, 8) != 8 || be32(h) != 0)
                return false;
            size = be32(h + 4);
            header = 16;
        } else if (!size) size = end - start;
        if (size < header || size > end - start) return false;
        if (container && scan(fd, start + header, start + size, depth + 1, budget))
            return true;
        if (handler && size - header >= 12 &&
            read(fd, h, 12) == 12 && !memcmp(h + 8, "vide", 4))
            return true;
        start += size;
    }
    return false;
}
bool mp4_has_video_track(int fd)
{
    off_t saved = lseek(fd, 0, SEEK_CUR);
    off_t end = ffilesize(fd);
    if (saved < 0 || end < 8 || (uint64_t)end > INT32_MAX) return false;
    unsigned budget = 4096;
    bool video = scan(fd, 0, end, 0, &budget);
    lseek(fd, saved, SEEK_SET);
    return video;
}
