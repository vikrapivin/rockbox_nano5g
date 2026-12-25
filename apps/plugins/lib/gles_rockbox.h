/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 Viktor Krapivin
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
/* Rockbox side of the OpenGL ES library (lib/gles): fills struct gles_platform from the plugin
 * API: the nano 5G GPU driver (rb->nano5g_gpu), the LCD frame buffer and rectangle update, the
 * microsecond timer and a thread with a 24 KiB stack for the GLSL compiler. */
#ifndef GLES_ROCKBOX_H
#define GLES_ROCKBOX_H
#include "plugin.h"
#include "gles.h"

/* Fills p; false when the unit has no GPU driver. */
bool gles_rockbox_platform(struct gles_platform *p);
/* The RAM block for gles_open() (the plugin's audio buffer). */
void *gles_rockbox_memory(size_t *size);

/* gles_platform + gles_rockbox_memory + gles_open: 0 or a negative GLES_GPU_E_* */
static inline int gles_rockbox_open(void)
{
    struct gles_platform p;
    size_t size = 0;
    void *mem = gles_rockbox_memory(&size);
    if (!gles_rockbox_platform(&p))
        return GLES_GPU_E_NODEV;
    return gles_open(&p, mem, size);
}
#endif
