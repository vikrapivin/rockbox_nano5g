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

/* The display compositor converts NV12 with the limited-range BT.601 matrix.
 * For BT.709 or full-range pictures the copy into the display slot rewrites
 * the samples so that the compositor shows the source colours:
 *     YCbCr' = inv(M601 limited) * M_source * YCbCr
 * The chroma rows of that product have no luma term, so chroma is mapped once
 * per 2x2 block and luma becomes table(Y) plus a per-block offset from the
 * block's chroma. Coefficients in 1/16384, derived from Kr/Kb. */
#ifndef NV12_MATRIX_H
#define NV12_MATRIX_H

#include <stdint.h>

struct nv12_matrix {
    int key;                      /* 1 + bt709 + 2*full; 0 before init */
    int identity;                 /* luma table is Y itself (BT.709 limited) */
    int yb, yr, bb, br, rb, rr;   /* Y' += yb*Cb + yr*Cr; Cb' = bb*Cb + br*Cr; ... */
    uint8_t luma[256];            /* ty*(Y - y0) + 16 */
    uint8_t clip[768];            /* clip[256 + v] = v clamped to 0..255 */
};

/* Returns 0 when the source is limited-range BT.601 (copy unchanged). */
static inline int nv12_matrix_init(struct nv12_matrix *m, int bt709, int full)
{
    static const int16_t coef[3][7] = {
        /* ty     yb    yr     bb     br     rb     rr */
        { 16384, 1627, 3141, 16218, -1813, -1187, 16112 },  /* BT.709 limited */
        { 14071,    0,    0, 14392,     0,     0, 14392 },  /* BT.601 full */
        { 14071, 1429, 2759, 14246, -1593, -1043, 14153 },  /* BT.709 full */
    };
    int key = 1 + (bt709 ? 1 : 0) + (full ? 2 : 0);
    if (m->key == key) return key != 1;
    m->key = key;
    if (key == 1) return 0;
    const int16_t *c = coef[key - 2];
    int ty = c[0], y0 = full ? 0 : 16;
    m->yb = c[1]; m->yr = c[2]; m->bb = c[3]; m->br = c[4]; m->rb = c[5]; m->rr = c[6];
    for (int v = 0; v < 768; v++)
        m->clip[v] = v < 256 ? 0 : v > 511 ? 255 : (uint8_t)(v - 256);
    m->identity = 1;
    for (int y = 0; y < 256; y++) {
        m->luma[y] = m->clip[256 + 16 + ((ty * (y - y0) + 8192) >> 14)];
        if (m->luma[y] != y) m->identity = 0;
    }
    return 1;
}

/* Two horizontally adjacent 2x2 blocks per step when everything is word
 * aligned (interleaved chroma, w a multiple of 4): one 32-bit load and store
 * per luma row pair and for the chroma pairs. */
#define NV12M_OFF(cb, cr)  ((m->yb * (cb) + m->yr * (cr) + 8192) >> 14)
#define NV12M_CB(cb, cr)   clip[128 + ((m->bb * (cb) + m->br * (cr) + 8192) >> 14)]
#define NV12M_CR(cb, cr)   clip[128 + ((m->rb * (cb) + m->rr * (cr) + 8192) >> 14)]

static inline void nv12_matrix_rows4(const struct nv12_matrix *m, uint32_t *d0, uint32_t *d1,
                                     uint32_t *c, const uint32_t *y0, const uint32_t *y1,
                                     const uint32_t *uv, int words)
{
    const uint8_t *luma = m->luma, *clip = m->clip + 256;
    for (int i = 0; i < words; i++) {
        uint32_t ch = uv[i], a = y0[i], b = y1[i];
        int cb0 = (int)(ch & 0xff) - 128, cr0 = (int)((ch >> 8) & 0xff) - 128;
        int cb1 = (int)((ch >> 16) & 0xff) - 128, cr1 = (int)(ch >> 24) - 128;
        const uint8_t *l0 = clip + NV12M_OFF(cb0, cr0), *l1 = clip + NV12M_OFF(cb1, cr1);
        if (m->identity) {
            d0[i] = l0[a & 0xff] | (uint32_t)l0[(a >> 8) & 0xff] << 8 |
                    (uint32_t)l1[(a >> 16) & 0xff] << 16 | (uint32_t)l1[a >> 24] << 24;
            d1[i] = l0[b & 0xff] | (uint32_t)l0[(b >> 8) & 0xff] << 8 |
                    (uint32_t)l1[(b >> 16) & 0xff] << 16 | (uint32_t)l1[b >> 24] << 24;
        } else {
            d0[i] = l0[luma[a & 0xff]] | (uint32_t)l0[luma[(a >> 8) & 0xff]] << 8 |
                    (uint32_t)l1[luma[(a >> 16) & 0xff]] << 16 | (uint32_t)l1[luma[a >> 24]] << 24;
            d1[i] = l0[luma[b & 0xff]] | (uint32_t)l0[luma[(b >> 8) & 0xff]] << 8 |
                    (uint32_t)l1[luma[(b >> 16) & 0xff]] << 16 | (uint32_t)l1[luma[b >> 24]] << 24;
        }
        c[i] = NV12M_CB(cb0, cr0) | (uint32_t)NV12M_CR(cb0, cr0) << 8 |
               (uint32_t)NV12M_CB(cb1, cr1) << 16 | (uint32_t)NV12M_CR(cb1, cr1) << 24;
    }
}

/* dst: NV12, w*h luma then w*h/2 interleaved CbCr. u/v: chroma samples
 * cstep bytes apart (2 interleaved, 1 planar). w and h even. */
static inline void nv12_matrix_convert(const struct nv12_matrix *m, uint8_t *dst,
                                       const uint8_t *y, int ystride,
                                       const uint8_t *u, const uint8_t *v,
                                       int cstride, int cstep, int w, int h)
{
    const uint8_t *luma = m->luma, *clip = m->clip + 256;
    uint8_t *dc = dst + w * h;
    int words = cstep == 2 && v == u + 1 && !(w & 3) && !(ystride & 3) && !(cstride & 3) &&
                !(((uintptr_t)y | (uintptr_t)u | (uintptr_t)dst) & 3) ? w / 4 : 0;
    for (int j = 0; j < h / 2; j++) {
        const uint8_t *y0 = y + 2 * j * ystride, *y1 = y0 + ystride;
        const uint8_t *cu = u + j * cstride, *cv = v + j * cstride;
        uint8_t *d0 = dst + 2 * j * w, *d1 = d0 + w, *c = dc + j * w;
        if (words) {
            nv12_matrix_rows4(m, (uint32_t *)(void *)d0, (uint32_t *)(void *)d1, (uint32_t *)(void *)c,
                              (const uint32_t *)(const void *)y0, (const uint32_t *)(const void *)y1,
                              (const uint32_t *)(const void *)cu, words);
            continue;
        }
        for (int i = 0; i < w / 2; i++) {
            int cb = cu[i * cstep] - 128, cr = cv[i * cstep] - 128;
            const uint8_t *l = clip + NV12M_OFF(cb, cr);
            d0[2 * i] = l[luma[y0[2 * i]]];
            d0[2 * i + 1] = l[luma[y0[2 * i + 1]]];
            d1[2 * i] = l[luma[y1[2 * i]]];
            d1[2 * i + 1] = l[luma[y1[2 * i + 1]]];
            c[2 * i] = NV12M_CB(cb, cr);
            c[2 * i + 1] = NV12M_CR(cb, cr);
        }
    }
}

#endif
