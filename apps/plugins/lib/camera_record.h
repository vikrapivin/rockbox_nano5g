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

#ifndef CAMERA_RECORD_H
#define CAMERA_RECORD_H
#include "plugin.h"

/* Hardware H.264 VGA/30 or raw NV12 QVGA/10 AVI, optional PCM; audio-only WAV.
 * Buffers belong to the caller until close, including throughout DMA capture. */
#define CAMERA_RECORD_WIDTH 320
#define CAMERA_RECORD_HEIGHT 240
#define CAMERA_RECORD_FPS 10
#define CAMERA_RECORD_RATE 22050
/* Keep encoder failures distinct from storage and audio queue errors. */
#define CAMERA_RECORD_ENCODER_ERROR_BASE (-100)
size_t camera_record_buffer_size(void);
void camera_record_set_hardware(bool enabled);
int camera_record_open(void *memory, size_t bytes, bool video, bool audio, bool builtin_mic,
                       char *path, size_t path_bytes);
/* Poll even when camera frames time out, to drain the microphone ring. */
int camera_record_poll(void);
int camera_record_frame(const struct camera_frame *frame);
int camera_record_close(void);
bool camera_record_active(void);
unsigned camera_record_seconds(void);
#endif
