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

#ifndef NANOVIDEO_NATIVE420_H
#define NANOVIDEO_NATIVE420_H
#include "yuv_rgb565.h"
#include <string.h>

/* Sixteen columns of two rows; row y's pixel in bits shift..shift+15. */
static inline __attribute__((always_inline))
void nv_native420_pairs(uint32_t *out, int step, int shift,
                        const uint8_t *a, const uint8_t *b,
                        const uint8_t *u, const uint8_t *v,
                        const struct nv_yuv_rgb565 *c, int chroma_step)
{
    for (int x=0;x<16;x+=2) {
        int cb=*u, cr=*v;
        int red=c->vt[cr].color, green=c->ut[cb].green+c->vt[cr].green;
        int blue=c->ut[cb].color;
        int y0=c->yscale*(4*a[x]-c->offset)+(1<<17);
        int y1=c->yscale*(4*a[x+1]-c->offset)+(1<<17);
        int y2=c->yscale*(4*b[x]-c->offset)+(1<<17);
        int y3=c->yscale*(4*b[x+1]-c->offset)+(1<<17);
        out[x*step]=(uint32_t)nv_pack565(y0+red,y0-green,y0+blue)<<shift |
                    (uint32_t)nv_pack565(y2+red,y2-green,y2+blue)<<(16-shift);
        out[(x+1)*step]=(uint32_t)nv_pack565(y1+red,y1-green,y1+blue)<<shift |
                        (uint32_t)nv_pack565(y3+red,y3-green,y3+blue)<<(16-shift);
        u+=chroma_step; v+=chroma_step;
    }
}

/* Native 320x240 4:2:0 conversion with fused rotation and letterboxing.
 * No resizing: each luma sample becomes one pixel; each chroma sample covers
 * its 2x2 luma block. Support padded/reversed planes, planar or NV12, without
 * materializing the decoder's borrowed image or transposing an RGB scratch
 * frame. The caller retains the decoded image for the duration of this call.
 * out_width >= 320; height is 240; rotation is 0/90/180/270. */
static inline __attribute__((always_inline))
void nv_native420(uint16_t *dst, const uint8_t *const planes[3],
                  const int strides[3], int out_width, int rotation,
                  const int coeff[4], int full_range, int chroma_step)
{
    const int left=(out_width-320)/2, right=out_width-320-left;
    struct nv_yuv_rgb565 c;
    nv_yuv_rgb565_init(&c,coeff,full_range);
    if (rotation==90 || rotation==270) {
        int top=rotation==90 ? left : right;
        memset(dst,0,top*240*sizeof(*dst));
        memset(dst+(top+320)*240,0,(out_width-320-top)*240*sizeof(*dst));
    } else {
        int pad=rotation==0 ? left : right;
        for (int y=0;y<240;y++) {
            memset(dst+y*out_width,0,pad*sizeof(*dst));
            memset(dst+y*out_width+pad+320,0,(out_width-320-pad)*sizeof(*dst));
        }
    }
    for (int by=0;by<240;by+=16) for (int bx=0;bx<320;bx+=16) {
        for (int y=by;y<by+16;y+=2) {
            const uint8_t *a=planes[0]+y*strides[0]+bx;
            const uint8_t *b=a+strides[0];
            const uint8_t *u=planes[1]+(y/2)*strides[1]+(bx/2)*chroma_step;
            const uint8_t *v=planes[2]+(y/2)*strides[2]+(bx/2)*chroma_step;
            if (rotation==90 || rotation==270) {
                /* Rows y and y+1 are adjacent in the portrait frame: write
                 * each vertical pair as one aligned word. y is even, so the
                 * lower pixel index (row y+1 at 90, row y at 270) is even. */
                if (rotation==90)
                    nv_native420_pairs((uint32_t *)(dst+(bx+left)*240+238-y),
                                       120,16,a,b,u,v,&c,chroma_step);
                else
                    nv_native420_pairs((uint32_t *)(dst+(out_width-1-bx-left)*240+y),
                                       -120,0,a,b,u,v,&c,chroma_step);
                continue;
            }
            uint16_t *out;
            int step, rowstep;
            if (rotation==180) {out=dst+(239-y)*out_width+out_width-1-bx-left;step=-1;rowstep=-out_width;}
            else {out=dst+y*out_width+bx+left;step=1;rowstep=out_width;}
            for (int x=0;x<16;x+=2) {
                int cb=*u, cr=*v;
                int red=c.vt[cr].color, green=c.ut[cb].green+c.vt[cr].green;
                int blue=c.ut[cb].color;
                int y0=c.yscale*(4*a[x]-c.offset)+(1<<17);
                int y1=c.yscale*(4*a[x+1]-c.offset)+(1<<17);
                int y2=c.yscale*(4*b[x]-c.offset)+(1<<17);
                int y3=c.yscale*(4*b[x+1]-c.offset)+(1<<17);
                out[rowstep+x*step]=nv_pack565(y2+red,y2-green,y2+blue);
                out[rowstep+(x+1)*step]=nv_pack565(y3+red,y3-green,y3+blue);
                out[x*step]=nv_pack565(y0+red,y0-green,y0+blue);
                out[(x+1)*step]=nv_pack565(y1+red,y1-green,y1+blue);
                u+=chroma_step; v+=chroma_step;
            }
        }
    }
}
#endif
