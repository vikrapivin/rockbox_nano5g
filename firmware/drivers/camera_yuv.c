/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Software colour conversion for camera frames (NV12 -> RGB565 / BGR24).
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
#include "camera.h"

/* BT.601 limited range, 16.16 fixed point:
 *   R = 1.164 (Y-16) + 1.596 (Cr-128)
 *   G = 1.164 (Y-16) - 0.391 (Cb-128) - 0.813 (Cr-128)
 *   B = 1.164 (Y-16) + 2.018 (Cb-128) */
#define YSCALE  76284
#define CR_R   104595
#define CB_G   -25625
#define CR_G   -53281
#define CB_B   132251

static inline int clamp8(int v)
{
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static inline void yuv_to_rgb(int y, int cb, int cr, int *r, int *g, int *b)
{
    int yy = YSCALE * (y - 16) + (1 << 15);
    cb -= 128;
    cr -= 128;
    *r = clamp8((yy + CR_R * cr) >> 16);
    *g = clamp8((yy + CB_G * cb + CR_G * cr) >> 16);
    *b = clamp8((yy + CB_B * cb) >> 16);
}

void camera_frame_to_rgb565(const struct camera_frame *frame, fb_data *dst,
                            int dst_w, int dst_h, int dst_stride)
{
    if (dst_w <= 0 || dst_h <= 0)
        return;
    /* 16.16 source steps */
    uint32_t xstep = ((uint32_t)frame->width << 16) / dst_w;
    uint32_t ystep = ((uint32_t)frame->height << 16) / dst_h;
    uint32_t sy = ystep / 2;
    for (int dy = 0; dy < dst_h; dy++, sy += ystep) {
        int row = sy >> 16;
        const uint8_t *yrow = frame->y + row * frame->stride;
        const uint8_t *crow = frame->cbcr + (row >> 1) * frame->stride;
        fb_data *out = dst + dy * dst_stride;
        uint32_t sx = xstep / 2;
        for (int dx = 0; dx < dst_w; dx++, sx += xstep) {
            int col = sx >> 16;
            int r, g, b;
            yuv_to_rgb(yrow[col], crow[col & ~1], crow[col | 1], &r, &g, &b);
            out[dx] = LCD_RGBPACK(r, g, b);
        }
    }
}

void camera_frame_row_bgr24(const struct camera_frame *frame, int row,
                            uint8_t *dst)
{
    const uint8_t *yrow = frame->y + row * frame->stride;
    const uint8_t *crow = frame->cbcr + (row >> 1) * frame->stride;
    for (int col = 0; col < frame->width; col += 2) {
        int cb = crow[col] - 128, cr = crow[col + 1] - 128;
        int rr = CR_R * cr, gg = CB_G * cb + CR_G * cr, bb = CB_B * cb;
        int count = col + 1 < frame->width ? 2 : 1;
        for (int i = 0; i < count; i++) {
            int yy = YSCALE * (yrow[col + i] - 16) + (1 << 15);
            *dst++ = clamp8((yy + bb) >> 16);
            *dst++ = clamp8((yy + gg) >> 16);
            *dst++ = clamp8((yy + rr) >> 16);
        }
    }
}
