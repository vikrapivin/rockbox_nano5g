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

#ifndef CAMERA_PHOTO_H
#define CAMERA_PHOTO_H
#include "plugin.h"
enum camera_photo_format { CAMERA_PHOTO_BMP, CAMERA_PHOTO_PNG, CAMERA_PHOTO_JPEG };
size_t camera_photo_buffer_size(void);
/* Caller owns the open file and removes it on failure. Sensor orientation. */
int camera_photo_save(int fd, const struct camera_frame *frame, int format,
                      int quality, void *memory, size_t bytes);
#endif
