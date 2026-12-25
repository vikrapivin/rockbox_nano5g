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

#include "tm_calib.h"

#define PAIRS 6
static const signed char pair_ax[PAIRS][2] = {
    {0, 1}, {0, 2}, {1, 0}, {1, 2}, {2, 0}, {2, 1}
};

static struct tm_axmap table[TM_AXMAP_COUNT];
static int table_ready;

static void build(void)
{
    int p, s;
    for (p = 0; p < PAIRS; p++)
        for (s = 0; s < 4; s++)
        {
            struct tm_axmap *m = &table[p * 4 + s];
            m->ax = pair_ax[p][0];
            m->ay = pair_ax[p][1];
            m->sx = (s & 2) ? -1 : 1;
            m->sy = (s & 1) ? -1 : 1;
        }
    table_ready = 1;
}

const struct tm_axmap *tm_axmap_get(int index)
{
    if (!table_ready) build();
    if (index < 0 || index >= TM_AXMAP_COUNT) index = TM_AXMAP_DEFAULT;
    return &table[index];
}

static int iabs(int v) { return v < 0 ? -v : v; }

int tm_calib_derive(const int rest[3], const int right[3], const int fwd[3])
{
    int dr[3], df[3], i, ax = 0, ay = -1, sx, sy, p, s;
    for (i = 0; i < 3; i++) { dr[i] = right[i] - rest[i]; df[i] = fwd[i] - rest[i]; }
    for (i = 1; i < 3; i++) if (iabs(dr[i]) > iabs(dr[ax])) ax = i;
    for (i = 0; i < 3; i++)
        if (i != ax && (ay < 0 || iabs(df[i]) > iabs(df[ay]))) ay = i;
    if (iabs(dr[ax]) < 150 || iabs(df[ay]) < 150) return -1;
    /* the other tilt must not look like the same axis */
    if (iabs(df[ax]) * 2 > iabs(dr[ax])) return -1;
    sx = dr[ax] > 0 ? 1 : -1;
    sy = df[ay] > 0 ? 1 : -1;
    /* screen y is down: tilting the top edge down must give a negative tilt_y?
     * no: the ball rolls towards the top, i.e. screen y decreases, so the
     * signed reading maps with the opposite sign */
    sy = -sy;
    if (!table_ready) build();
    for (p = 0; p < TM_AXMAP_COUNT; p++)
    {
        s = p;
        if (table[s].ax == ax && table[s].ay == ay &&
            table[s].sx == sx && table[s].sy == sy)
            return s;
    }
    return -1;
}

void tm_calib_apply(int index, const int rest[3], const int v[3],
                    int *tilt_x, int *tilt_y)
{
    const struct tm_axmap *m = tm_axmap_get(index);
    *tilt_x = m->sx * (v[m->ax] - rest[m->ax]);
    *tilt_y = m->sy * (v[m->ay] - rest[m->ay]);
}
