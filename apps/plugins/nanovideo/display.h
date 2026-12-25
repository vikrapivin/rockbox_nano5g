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

#ifndef NANOVIDEO_DISPLAY_H
#define NANOVIDEO_DISPLAY_H
/* Target adapters: the player queues owned NV12 copies, or (zero-copy, where
 * present_nv12_planes exists) holds a hardware picture until the display
 * has drained it. Presenters return without waiting for the
 * transfer; finish fences the last presented slot. */
#ifdef IPOD_NANO5G
#define NV_DISPLAY_RGB565 1
#define NV_DISPLAY_RGB565_ALWAYS 0
#define NV_DISPLAY_BUSY N5VIDEO_BUSY
#define NV_DISPLAY_ASLEEP N5VIDEO_ASLEEP
#define nv_display_finish rb->nano5g_video->finish
#define nv_display_supported rb->nano5g_video->supported
#define nv_display_present_rgb565 rb->nano5g_video->present_rgb565
#define nv_display_present_nv12 rb->nano5g_video->present_nv12
/* a picture in place (separate planes, line pitch): zero-copy display */
#define nv_display_present_nv12_planes rb->nano5g_video->present_nv12_planes
#define nv_display_present_nv12_planes_available (rb->nano5g_video->present_nv12_planes != NULL)
#else
#define NV_DISPLAY_RGB565 0
#define NV_DISPLAY_RGB565_ALWAYS 0
#define NV_DISPLAY_BUSY 1
#define NV_DISPLAY_ASLEEP 2
static inline int nv_display_finish(void) { return 0; }
static inline bool nv_display_supported(unsigned w, unsigned h, unsigned n, unsigned d)
{ (void)w; (void)h; (void)n; (void)d; return false; }
static inline int nv_display_present_rgb565(const uint16_t *p)
{ (void)p; return -1; }
static inline int nv_display_present_nv12(const uint8_t *p, unsigned w, unsigned h,
                                         unsigned n, unsigned d)
{ (void)p; (void)w; (void)h; (void)n; (void)d; return -1; }
static inline int nv_display_present_nv12_planes(const uint8_t *y, const uint8_t *c, unsigned pitch,
                                                unsigned w, unsigned h, unsigned n, unsigned d)
{ (void)y; (void)c; (void)pitch; (void)w; (void)h; (void)n; (void)d; return -1; }
#define nv_display_present_nv12_planes_available 0
#endif
static inline void nv_display_reset(void) {}
static inline void nv_display_report(char *out, unsigned size) { (void)out; (void)size; }
#endif
