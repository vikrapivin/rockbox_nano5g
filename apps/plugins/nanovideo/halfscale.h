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

#ifndef NANOVIDEO_HALFSCALE_H
#define NANOVIDEO_HALFSCALE_H
#include "yuv_rgb565.h"
#include <string.h>

static inline int nv_luma_sum(const uint8_t *a, const uint8_t *b)
{
#if defined(__arm__) && !defined(__thumb__) && __ARM_ARCH >= 6
    unsigned packed, bottom;
    __asm__("ldrh %0, [%2]\n\tldrh %1, [%3]\n\t"
            "orr %0, %0, %1, lsl #16\n\tusad8 %0, %0, %4"
            : "=&r"(packed), "=&r"(bottom)
            : "r"(a), "r"(b), "r"(0),
              "m"(*(const uint16_t *)a), "m"(*(const uint16_t *)b));
    return packed;
#else
    return a[0]+a[1]+b[0]+b[1];
#endif
}

/* Exact 2:1 luma box filter, one chroma sample per output pixel. The camera's
 * VGA picture fits the landscape LCD at 320x240. Fuse colour conversion and
 * rotation instead of filtering into swscale scratch planes, converting and
 * then transposing a second RGB image. Coefficients come from the same colour
 * matrix as the general renderer. Strides may include padding or be negative.
 * ARM input luma rows must be halfword aligned. chroma_step is 1 for
 * planar YUV420 or 2 for the decoder's interleaved NV12 planes.
 * out_width is the unrotated canvas width; its height is always 240. */
static inline __attribute__((always_inline))
void nv_halfscale(uint16_t *dst, const uint8_t *const planes[3],
                         const int strides[3], int out_width, int rotation,
                         const int coeff[4], int full_range, int chroma_step)
{
    const int left=(out_width-320)/2, right=out_width-320-left;
    const int yscale=full_range ? 65536 : 65536*255/219;
    const int offset=full_range ? 0 : 64;
    int rv=coeff[0], bu=coeff[1], gu=coeff[2], gv=coeff[3];
    if (full_range) {
        rv=rv*224/255; bu=bu*224/255;
        gu=gu*224/255; gv=gv*224/255;
    }
    rv*=4; bu*=4; gu*=4; gv*=4;
    /* Four KiB of chroma products fit in the data cache and avoid repeated
     * coefficient spills/multiplies in the pixel loop. */
    struct { int color,green; } ut[256],vt[256];
    for(int i=0;i<256;i++) {vt[i].color=rv*(i-128);ut[i].color=bu*(i-128);ut[i].green=gu*(i-128);vt[i].green=gv*(i-128);}
    if (rotation==90 || rotation==270) {
        int top=rotation==90 ? left : right;
        int bottom=rotation==90 ? right : left;
        memset(dst,0,top*240*sizeof(*dst));
        memset(dst+(top+320)*240,0,bottom*240*sizeof(*dst));
    } else {
        int pad=rotation==0 ? left : right;
        for (int y=0;y<240;y++) {
            memset(dst+y*out_width,0,pad*sizeof(*dst));
            memset(dst+y*out_width+pad+320,0,(out_width-320-pad)*sizeof(*dst));
        }
    }
    /* Tiles keep both input rows and rotated destination lines in cache. */
    for (int by=0;by<240;by+=16) for (int bx=0;bx<320;bx+=16) {
        for (int y=by;y<by+16;y++) {
            const uint8_t *a=planes[0]+y*2*strides[0]+bx*2;
            const uint8_t *b=a+strides[0];
            const uint8_t *u=planes[1]+y*strides[1]+bx*chroma_step;
            const uint8_t *v=planes[2]+y*strides[2]+bx*chroma_step;
            uint16_t *out;
            int step;
            if (rotation==90) { out=dst+(bx+left)*240+239-y;step=240; }
            else if (rotation==270) { out=dst+(out_width-1-bx-left)*240+y;step=-240; }
            else if (rotation==180) { out=dst+(239-y)*out_width+out_width-1-bx-left;step=-1; }
            else { out=dst+y*out_width+bx+left;step=1; }
            for (int x=0;x<16;x++) {
                int yy=yscale*(nv_luma_sum(a,b)-offset)+(1<<17);
                int cb=*u, cr=*v;
                u+=chroma_step;v+=chroma_step;
                out[x*step]=nv_pack565(yy+vt[cr].color,yy-ut[cb].green-vt[cr].green,yy+ut[cb].color);
                a+=2;b+=2;
            }
        }
    }
}
#endif
