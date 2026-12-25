/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 by The Rockbox contributors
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

#ifndef NANOVIDEO_YUV_RGB565_H
#define NANOVIDEO_YUV_RGB565_H
#include <stdint.h>

static inline uint16_t nv_pack565(int r, int g, int b)
{
    /* Saturate directly to the LCD component widths. This is exactly the
     * same as clipping the 18-bit fixed-point values to 8 bits and then
     * discarding their low bits, including negative and over-range input. */
#if defined(__arm__) && !defined(__thumb__) && __ARM_ARCH >= 6
    __asm__ volatile ("usat %0, #5, %0, asr #21\n\t"
                      "usat %1, #6, %1, asr #20\n\t"
                      "usat %2, #5, %2, asr #21"
                      : "+r" (r), "+r" (g), "+r" (b) : : "cc");
#else
    r >>= 21; g >>= 20; b >>= 21;
    r = r < 0 ? 0 : r > 31 ? 31 : r;
    g = g < 0 ? 0 : g > 63 ? 63 : g;
    b = b < 0 ? 0 : b > 31 ? 31 : b;
#endif
    return (r << 11) | (g << 5) | b;
}

/* Coefficients use the swscale matrix's 16-bit fraction. Products retain
 * two extra bits so both native luma and the VGA 2x2 box sum share rounding. */
struct nv_yuv_rgb565 {
    int yscale, offset;
    struct { int color, green; } ut[256], vt[256];
};
static inline void nv_yuv_rgb565_init(struct nv_yuv_rgb565 *c,
                                     const int coeff[4], int full_range)
{
    c->yscale = full_range ? 65536 : 65536*255/219;
    c->offset = full_range ? 0 : 64;
    int rv=coeff[0], bu=coeff[1], gu=coeff[2], gv=coeff[3];
    if (full_range) {
        rv=rv*224/255; bu=bu*224/255;
        gu=gu*224/255; gv=gv*224/255;
    }
    rv*=4; bu*=4; gu*=4; gv*=4;
    for (int i=0;i<256;i++) {
        c->vt[i].color=rv*(i-128); c->ut[i].color=bu*(i-128);
        c->ut[i].green=gu*(i-128); c->vt[i].green=gv*(i-128);
    }
}
#endif
