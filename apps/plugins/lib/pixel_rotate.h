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

#ifndef PIXEL_ROTATE_H
#define PIXEL_ROTATE_H
#include <stdint.h>
/* Separate buffers. Tiled quarter turns keep both sides of the transpose
 * local to the ARM data cache instead of walking entire columns at once. */
static inline void pixel_rotate16(uint16_t *dst, const uint16_t *src,
                                  int w, int h, int angle)
{
    if (angle == 180) {
        for (int i=0;i<w*h;i++) dst[w*h-1-i]=src[i];
        return;
    }
    for (int by=0;by<h;by+=16) for (int bx=0;bx<w;bx+=16) {
        int ey=by+16<h?by+16:h, ex=bx+16<w?bx+16:w;
        for (int y=by;y<ey;y++) {
            const uint16_t *s=src+y*w+bx;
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
#endif
