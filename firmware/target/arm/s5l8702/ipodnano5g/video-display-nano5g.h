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

#ifndef VIDEO_DISPLAY_NANO5G_H
#define VIDEO_DISPLAY_NANO5G_H
#include <stdbool.h>
#include <stdint.h>
#include "nano5g-video.h"
/* Internal, serialized by the LCD mutex. prepare changes compositor state;
 * every successful prepare must be paired with finish, including timeouts. */
bool n5video_supported(unsigned width, unsigned height, unsigned sar_num, unsigned sar_den);
/* luma and chroma planes with a common line pitch (bytes) */
bool n5video_prepare_planes(const uint8_t *luma, const uint8_t *chroma, unsigned pitch,
                            unsigned width, unsigned height,
                            unsigned sar_num, unsigned sar_den, unsigned panel_id);
/* The same into a caller-chosen panel rectangle */
bool n5video_placed_supported(unsigned width, unsigned height,
                              const struct n5video_placement *placement);
bool n5video_prepare_placed(const uint8_t *luma, const uint8_t *chroma, unsigned pitch,
                            unsigned width, unsigned height,
                            const struct n5video_placement *placement, unsigned panel_id);
void n5video_finish(bool complete);
void n5video_invalidate(void);
#endif
