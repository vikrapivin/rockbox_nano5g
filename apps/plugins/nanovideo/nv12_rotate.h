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

/* Clockwise quarter turns of a tightly packed NV12 picture, for the display
 * compositor (which does not rotate). Luma turns byte by byte; each Cb/Cr pair
 * turns as one 16-bit sample with the tiled RGB565 rotation, so both planes use
 * the same cache-local walk. A 90/270 turn of w x h gives h x w. */
#ifndef NV12_ROTATE_H
#define NV12_ROTATE_H

#include <stdint.h>
#include "../lib/pixel_rotate.h"

static inline void pixel_rotate8(uint8_t *dst, const uint8_t *src, int w, int h, int angle)
{
    if (angle == 180) {
        for (int i=0;i<w*h;i++) dst[w*h-1-i]=src[i];
        return;
    }
    for (int by=0;by<h;by+=16) for (int bx=0;bx<w;bx+=16) {
        int ey=by+16<h?by+16:h, ex=bx+16<w?bx+16:w;
        for (int y=by;y<ey;y++) {
            const uint8_t *s=src+y*w+bx;
            if (angle==90) {
                int at=bx*h+h-1-y;
                for (int x=bx;x<ex;x++,at+=h) dst[at]=*s++;
            } else {
                int at=(w-1-bx)*h+y;
                for (int x=bx;x<ex;x++,at-=h) dst[at]=*s++;
            }
        }
    }
}

/* src and dst: separate buffers, 2-byte aligned, w and h even. */
static inline void nv12_rotate(uint8_t *dst, const uint8_t *src, int w, int h, int angle)
{
    pixel_rotate8(dst, src, w, h, angle);
    pixel_rotate16((uint16_t *)(void *)(dst + w * h), (const uint16_t *)(const void *)(src + w * h),
                   w / 2, h / 2, angle);
}

#endif
