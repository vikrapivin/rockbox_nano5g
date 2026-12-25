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
/* Fixed-point ball physics for the tilt maze. One step is 1/120 s.
 * Positions are 16.16 pixels, velocities 16.16 pixels per step. */

#ifndef TM_PHYS_H
#define TM_PHYS_H

#include <stdint.h>
#include "tm_level.h"

#define TM_STEP_HZ      120
#define TM_BALL_R       5          /* px */
#define TM_HOLE_CAPTURE TM_HOLE_CAPTURE_DEFAULT /* px unless the level sets hole_capture */
#define TM_GOAL_R       5
#define TM_FALL_STEPS   24
#define TM_WIN_STEPS    16

enum tm_state { TM_PLAY, TM_FALLING, TM_FELL, TM_WINNING, TM_WON };

struct tm_world
{
    const struct tm_level *lv;
    int32_t x, y, vx, vy;          /* ball */
    int state;
    int anim;                      /* steps spent in FALLING/WINNING */
    int32_t tx, ty;                /* target of the animation */
    int32_t gk;                    /* acceleration per mg of tilt, 16.16 px/step^2 /1000 */
    uint32_t steps;                /* steps spent in TM_PLAY */
    int contacts;                  /* wall contacts in the last step */
    int falls;
};

void tm_world_init(struct tm_world *w, const struct tm_level *lv);
void tm_world_restart(struct tm_world *w);
/* tilt in milli-g along screen x (right +) and y (down +) */
void tm_step(struct tm_world *w, int tilt_x_mg, int tilt_y_mg);
/* ball radius in 1/16 px for drawing (shrinks while falling or winning) */
int tm_ball_radius16(const struct tm_world *w);

uint32_t tm_isqrt64(uint64_t v);

#endif
