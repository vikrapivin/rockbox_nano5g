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

#ifndef NANOVIDEO_RPZA_H
#define NANOVIDEO_RPZA_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Some MOV encoders label every RPZA packet as a key picture despite skip
 * blocks which retain earlier pixels. Admit only complete independent block
 * streams for seeking/catch-up. Ordinary decoding still uses FFmpeg. */
static bool nv_rpza_keyframe(const uint8_t *data, size_t size,
                             unsigned width, unsigned height)
{
    if (size < 4 || data[0] != 0xe1 || !width || !height ||
        width > 4096 || height > 4096)
        return false;
    unsigned blocks = ((width + 3) / 4) * ((height + 3) / 4);
    size_t pos = 4;
    while (pos < size && blocks) {
        unsigned op = data[pos++], count = (op & 31) + 1;
        size_t bytes;
        if (!(op & 0x80)) {
            /* First raw color, then either fifteen colors or a second color
             * with four rows of two-bit selectors. */
            if (size - pos < 2) return false;
            pos++;
            bytes = data[pos] & 0x80 ? 6 : 30;
            count = 1;
        } else if ((op & 0xe0) == 0xa0) {
            bytes = 2;
        } else if ((op & 0xe0) == 0xc0) {
            bytes = 4 + 4 * count;
        } else {
            /* Includes skip blocks, which require a reference picture. */
            return false;
        }
        if (count > blocks || bytes > size - pos) return false;
        blocks -= count;
        pos += bytes;
    }
    return !blocks && pos == size;
}
#endif
