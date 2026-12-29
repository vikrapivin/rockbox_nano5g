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
#include <stdbool.h>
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
/* A rectangle of the portrait panel (x across its 240 columns, y down its
 * 376 rows; even width and height) that a placed picture is scaled into
 * exactly, and the side the picture's rotation turns it to. */
struct n5video_placement {
    unsigned x, y, w, h;
    bool mirrored;
    /* RGB window above the picture (NULL: none): the landscape screen as
     * 32-bit ARGB words, LCD_HEIGHT per row, LCD_WIDTH rows, 1 KiB aligned
     * SDRAM, read until the transfer ends. surface_only: the picture is
     * already in the surface and the video layer stays off (plane pointers
     * and sizes are then not read). */
    const uint32_t *surface;
    bool surface_only;
};
/* Settings of the hardware video display, read when a picture is presented.
 * scaler_gate_clear holds the bits to clear in the five clock gate words
 * (+48 +4c +58 +68 +6c of 0x3c500000) that enable the 2-D scaler block; all
 * zero while that is unknown, and the scaler is then not used. */
struct n5video_options {
    bool overlay_window;   /* overlay strips through the RGB window, else by CPU */
    bool scaler_path;      /* pictures beyond the compositor's limits via the 2-D scaler */
    uint32_t scaler_gate_clear[5];
};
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
    /* Like present_nv12_planes, but the picture is scaled into the given
     * panel rectangle instead of being fitted to the panel; the rest of the
     * panel keeps the compositor's border colour. Same return values and
     * source lifetime. placed_supported() tells whether a size and rectangle work. */
    int (*present_nv12_placed)(const uint8_t *luma, const uint8_t *chroma, unsigned pitch,
                               unsigned width, unsigned height,
                               const struct n5video_placement *placement);
    int (*placed_supported)(unsigned width, unsigned height,
                            const struct n5video_placement *placement);
    struct n5video_options *options; /* NULL without the hardware video display */
};
extern const struct n5video_api nano5g_video_api;
/* hardware video display: the options and whether the 2-D scaler can run */
extern struct n5video_options n5video_display_options;
bool n5scaler_available(void);
#endif
