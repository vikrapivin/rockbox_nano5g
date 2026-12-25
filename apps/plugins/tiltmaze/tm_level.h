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
/* Level model and the loader for Tiled JSON maps (.tmj, version 1.10). */

#ifndef TM_LEVEL_H
#define TM_LEVEL_H

#include <stdint.h>

#define TM_MAX_W      32
#define TM_MAX_H      32
#define TM_MAX_TILES  (TM_MAX_W * TM_MAX_H)
#define TM_HOLE_CAPTURE_DEFAULT 6   /* px, ball centre to hole centre */
#define TM_HOLE_CAPTURE_MAX     12  /* px, and at most one tile */

/* tile ids of the tileset (tiltmaze.tsj); the map stores id + firstgid */
enum tm_tile
{
    TM_FLOOR = 0,
    TM_WALL = 1,
    TM_HOLE = 2,
    TM_SLOPE_R = 4,     /* one-way slopes: constant push along the arrow */
    TM_SLOPE_D = 5,
    TM_SLOPE_L = 6,
    TM_SLOPE_U = 7,
    TM_TILE_COUNT = 8
};

struct tm_level
{
    int w, h;                       /* tiles */
    int tile;                       /* tile size in pixels */
    uint8_t cell[TM_MAX_TILES];     /* enum tm_tile */
    int32_t start_x, start_y;       /* pixels, 16.16 */
    int32_t goal_x, goal_y;
    int32_t friction;               /* velocity kept per 1/120 s step, 16.16 */
    int gravity;                    /* px/s^2 at 1 g of tilt */
    int time_limit;                 /* seconds, 0 = none */
    int32_t hole_r;                 /* hole capture radius, 16.16 px */
    char title[24];
};

/* Parse a map from text. Returns 0, or a negative value with a message in err. */
int tm_level_parse(struct tm_level *lv, const char *buf, int len,
                   char *err, int errsz);

#endif
