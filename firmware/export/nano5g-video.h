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

#ifndef NANO5G_VIDEO_H
#define NANO5G_VIDEO_H
#include <stdint.h>
/* present_nv12: limited-range BT.601 NV12 (tightly packed Y followed by UV,
 * 32-byte aligned SDRAM, owned by the caller until finish or a non-BUSY
 * present returns) at width x height (width a multiple of 8, height even,
 * pitch = width), fitted, centred and rotated into the 240x376 LCD; sizes whose sample step exceeds the compositor's are refused.
 * sar_num:sar_den is the sample aspect ratio (0 or equal: square pixels,
 * otherwise between 1:4 and 4:1); the picture is fitted at its display
 * aspect with separate horizontal and vertical steps. */
#define N5VIDEO_MAX_WIDTH 1280
#define N5VIDEO_MAX_HEIGHT 720
enum { N5VIDEO_ASLEEP=1, N5VIDEO_BUSY=2 };
struct n5video_api {
    /* BUSY submits nothing and retains the preceding source. Keep decoding
     * audio and retry with the newest due picture after the reader completes. */
    int (*finish)(void); /* wait before reusing/freeing a submitted source */
    /* Full-panel 240x376 RGB565 in LCD scan order, 32-byte aligned SDRAM.
     * Same source lifetime and return values as present_nv12; no framebuffer copy. */
    int (*present_rgb565)(const uint16_t *pixels);
    /* Any supported size; same return values and source lifetime as present_nv12.
     * supported() tells whether present_nv12 accepts a size. */
    int (*present_nv12)(const uint8_t *nv12, unsigned width, unsigned height,
                        unsigned sar_num, unsigned sar_den);
    int (*supported)(unsigned width, unsigned height, unsigned sar_num, unsigned sar_den);
    /* A picture in place, e.g. a decoder's output: luma and interleaved
     * chroma in separate planes (luma 32-byte, chroma 8-byte aligned SDRAM;
     * a decoder's planes are 1 KiB aligned) with one line pitch in bytes
     * (a multiple of 8, width <= pitch <= 8191). The size must be supported();
     * the layer reads width bytes of height luma and height/2 chroma lines. Same return values and
     * source lifetime as present_nv12 (both planes stay owned by the display
     * until the next submission or finish). */
    int (*present_nv12_planes)(const uint8_t *luma, const uint8_t *chroma, unsigned pitch,
                               unsigned width, unsigned height,
                               unsigned sar_num, unsigned sar_den);
};
extern const struct n5video_api nano5g_video_api;
#endif
