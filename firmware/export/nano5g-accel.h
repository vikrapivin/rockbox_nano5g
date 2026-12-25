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
/* nano 5G 3-axis accelerometer as seen by plugins. */
#ifndef NANO5G_ACCEL_H
#define NANO5G_ACCEL_H

#include <stdbool.h>

/* init: 0 when the sensor identified itself and is running, negative when
 * there is none (the caller falls back to other controls). read: signed
 * milli-g in the frame described in accel-nano5g.h (the iPod OS frame); returns 0 for
 * valid values, negative when the sensor stopped answering (the last good
 * values are still stored). The calls never wait on the sensor's sample
 * clock and are rate limited internally. */
struct n5accel_api {
    int  (*init)(void);
    int  (*read)(int *x, int *y, int *z);
    void (*shutdown)(void);
};

extern const struct n5accel_api nano5g_accel_api;

#endif
