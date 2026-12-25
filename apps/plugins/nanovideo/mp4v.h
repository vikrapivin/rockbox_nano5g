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

#ifndef NANOVIDEO_MP4V_H
#define NANOVIDEO_MP4V_H
#include <stdint.h>
#include "hardware.h"
/* MPEG-4 Part 2 / H.263 half of the hardware adapter; hardware.c forwards
 * its public calls here for those codecs. */
int nv_mp4v_codec(const struct AVCodecContext *);
void nv_mp4v_attach(struct AVCodecContext *, unsigned tolerance);
int nv_mp4v_image(struct AVCodecContext *, struct AVFrame *, const uint8_t *planes[3], int strides[3]);
void nv_mp4v_materialize(struct AVCodecContext *, struct AVFrame *);
void nv_mp4v_reset(struct AVCodecContext *);
void nv_mp4v_close(struct AVCodecContext *);
const char *nv_mp4v_name(struct AVCodecContext *);
void nv_mp4v_report(struct AVCodecContext *, char *, unsigned);
#endif
