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
/* Mapping from the accelerometer frame to screen tilt, as a table of the 24
 * ordered axis pairs with signs, and the derivation used by the calibration
 * screen. */

#ifndef TM_CALIB_H
#define TM_CALIB_H

struct tm_axmap
{
    signed char ax;     /* source axis (0..2) for screen x (right +) */
    signed char sx;     /* +1 or -1 */
    signed char ay;     /* source axis for screen y (down +) */
    signed char sy;
};

#define TM_AXMAP_COUNT 24
/* default: the iPod OS frame is gravity direction with x to the right, y to
 * the top: tilt right gives +x, tilting the top edge down gives +y (the ball
 * must roll up the screen, so screen y is -y) */
#define TM_AXMAP_DEFAULT 1   /* entry (0,+1, 1,-1) */

const struct tm_axmap *tm_axmap_get(int index);
/* from the rest reading and the readings with the right edge held down and
 * the top edge held down (milli-g); returns the table index or -1 when the
 * tilts were too small or ambiguous */
int tm_calib_derive(const int rest[3], const int right[3], const int fwd[3]);
/* screen tilt from a reading, relative to the rest reading */
void tm_calib_apply(int index, const int rest[3], const int v[3],
                    int *tilt_x, int *tilt_y);

#endif
