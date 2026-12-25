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

#include "tm_phys.h"

#define ONE            65536
#define RESTITUTION    16384       /* 0.25 */
#define VMAX           (3 * ONE)   /* px per step: below the ball radius */
#define SLOPE_ACC      1365        /* 300 px/s^2 */
#define REST_V         300         /* below this the ball stops when untilted */

uint32_t tm_isqrt64(uint64_t v)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;
    while (bit > v) bit >>= 2;
    while (bit)
    {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return (uint32_t)r;
}

static int tile_at(const struct tm_level *lv, int tx, int ty)
{
    if (tx < 0 || ty < 0 || tx >= lv->w || ty >= lv->h) return TM_WALL;
    return lv->cell[ty * lv->w + tx];
}

void tm_world_restart(struct tm_world *w)
{
    w->x = w->lv->start_x;
    w->y = w->lv->start_y;
    w->vx = w->vy = 0;
    w->state = TM_PLAY;
    w->anim = 0;
    w->contacts = 0;
}

void tm_world_init(struct tm_world *w, const struct tm_level *lv)
{
    w->lv = lv;
    /* gravity px/s^2 -> 16.16 px per step^2 per 1000 mg */
    w->gk = (int32_t)(((int64_t)lv->gravity * ONE) /
                      (TM_STEP_HZ * TM_STEP_HZ));
    w->steps = 0;
    w->falls = 0;
    tm_world_restart(w);
}

static int32_t clampv(int32_t v)
{
    return v > VMAX ? VMAX : v < -VMAX ? -VMAX : v;
}

/* push the ball out of the wall tiles it overlaps; reflect the velocity */
static int collide(struct tm_world *w)
{
    const struct tm_level *lv = w->lv;
    const int32_t r = TM_BALL_R * ONE;
    const int T = lv->tile;
    int hits = 0, pass;

    for (pass = 0; pass < 2; pass++)
    {
        int x0 = ((w->x - r) >> 16) / T, x1 = ((w->x + r) >> 16) / T;
        int y0 = ((w->y - r) >> 16) / T, y1 = ((w->y + r) >> 16) / T;
        int tx, ty;
        if (w->x - r < 0) x0 = -1;
        if (w->y - r < 0) y0 = -1;
        for (ty = y0; ty <= y1; ty++)
        {
            for (tx = x0; tx <= x1; tx++)
            {
                int32_t rx0, ry0, rx1, ry1, cx, cy, dx, dy;
                int64_t d2;
                if (tile_at(lv, tx, ty) != TM_WALL) continue;
                rx0 = tx * T * ONE; ry0 = ty * T * ONE;
                rx1 = rx0 + T * ONE; ry1 = ry0 + T * ONE;
                cx = w->x < rx0 ? rx0 : w->x > rx1 ? rx1 : w->x;
                cy = w->y < ry0 ? ry0 : w->y > ry1 ? ry1 : w->y;
                dx = w->x - cx; dy = w->y - cy;
                d2 = (int64_t)dx * dx + (int64_t)dy * dy;
                if (d2 >= (int64_t)r * r) continue;
                if (d2 == 0)
                {
                    /* centre inside the wall: leave through the nearest side */
                    int32_t l = w->x - rx0, rr = rx1 - w->x, t = w->y - ry0, b = ry1 - w->y;
                    int32_t m = l;
                    dx = -1; dy = 0;
                    if (rr < m) { m = rr; dx = 1; dy = 0; }
                    if (t < m) { m = t; dx = 0; dy = -1; }
                    if (b < m) { m = b; dx = 0; dy = 1; }
                    w->x += dx * (m + r);
                    w->y += dy * (m + r);
                    if (dx) w->vx = -w->vx / 2; else w->vy = -w->vy / 2;
                }
                else
                {
                    uint32_t d = tm_isqrt64((uint64_t)d2);
                    int32_t nx = (int32_t)(((int64_t)dx * ONE) / (int32_t)d);
                    int32_t ny = (int32_t)(((int64_t)dy * ONE) / (int32_t)d);
                    int32_t pen = r - (int32_t)d;
                    int32_t vn;
                    w->x += (int32_t)(((int64_t)nx * pen) >> 16);
                    w->y += (int32_t)(((int64_t)ny * pen) >> 16);
                    vn = (int32_t)(((int64_t)w->vx * nx + (int64_t)w->vy * ny) >> 16);
                    if (vn < 0)
                    {
                        int32_t j = (int32_t)(((int64_t)(ONE + RESTITUTION) * vn) >> 16);
                        w->vx -= (int32_t)(((int64_t)j * nx) >> 16);
                        w->vy -= (int32_t)(((int64_t)j * ny) >> 16);
                    }
                }
                hits++;
            }
        }
    }
    return hits;
}

/* strictly closer than radius (16.16 px) to the centre of tile (tx, ty) */
static int near_centre(const struct tm_world *w, int tx, int ty, int32_t radius)
{
    const int T = w->lv->tile;
    int64_t dx = w->x - (int64_t)(tx * T + T / 2) * ONE;
    int64_t dy = w->y - (int64_t)(ty * T + T / 2) * ONE;
    int64_t rr = radius;
    return dx * dx + dy * dy < rr * rr;
}

__attribute__((noinline)) void tm_step(struct tm_world *w, int tilt_x_mg, int tilt_y_mg)
{
    const struct tm_level *lv = w->lv;
    const int T = lv->tile;
    int tx, ty;

    if (w->state == TM_FALLING || w->state == TM_WINNING)
    {
        int total = w->state == TM_FALLING ? TM_FALL_STEPS : TM_WIN_STEPS;
        w->x += (w->tx - w->x) / 4;
        w->y += (w->ty - w->y) / 4;
        if (++w->anim >= total)
        {
            w->state = w->state == TM_FALLING ? TM_FELL : TM_WON;
            if (w->state == TM_FELL) w->falls++;
        }
        return;
    }
    if (w->state != TM_PLAY) return;

    if (tilt_x_mg > 1000) tilt_x_mg = 1000; else if (tilt_x_mg < -1000) tilt_x_mg = -1000;
    if (tilt_y_mg > 1000) tilt_y_mg = 1000; else if (tilt_y_mg < -1000) tilt_y_mg = -1000;

    w->vx += tilt_x_mg * w->gk / 1000;
    w->vy += tilt_y_mg * w->gk / 1000;

    tx = (w->x >> 16) / T; ty = (w->y >> 16) / T;
    switch (tile_at(lv, tx, ty))
    {
    case TM_SLOPE_R: w->vx += SLOPE_ACC; break;
    case TM_SLOPE_L: w->vx -= SLOPE_ACC; break;
    case TM_SLOPE_D: w->vy += SLOPE_ACC; break;
    case TM_SLOPE_U: w->vy -= SLOPE_ACC; break;
    default: break;
    }

    /* rolling friction */
    w->vx = (int32_t)(((int64_t)w->vx * lv->friction) >> 16);
    w->vy = (int32_t)(((int64_t)w->vy * lv->friction) >> 16);
    if (tilt_x_mg == 0 && tilt_y_mg == 0)
    {
        if (w->vx > -REST_V && w->vx < REST_V) w->vx = 0;
        if (w->vy > -REST_V && w->vy < REST_V) w->vy = 0;
    }
    w->vx = clampv(w->vx);
    w->vy = clampv(w->vy);

    w->x += w->vx;
    w->y += w->vy;
    w->contacts = collide(w);
    w->steps++;

    /* holes and goal: only tiles around the ball matter */
    tx = (w->x >> 16) / T; ty = (w->y >> 16) / T;
    {
        int ix, iy;
        for (iy = ty - 1; iy <= ty + 1; iy++)
            for (ix = tx - 1; ix <= tx + 1; ix++)
                if (tile_at(lv, ix, iy) == TM_HOLE &&
                    near_centre(w, ix, iy, lv->hole_r))
                {
                    w->state = TM_FALLING;
                    w->anim = 0;
                    w->tx = (ix * T + T / 2) * ONE;
                    w->ty = (iy * T + T / 2) * ONE;
                    w->vx = w->vy = 0;
                    return;
                }
    }
    {
        int64_t dx = w->x - lv->goal_x, dy = w->y - lv->goal_y;
        int64_t rr = (int64_t)TM_GOAL_R * ONE;
        if (dx * dx + dy * dy < rr * rr)
        {
            w->state = TM_WINNING;
            w->anim = 0;
            w->tx = lv->goal_x;
            w->ty = lv->goal_y;
            w->vx = w->vy = 0;
        }
    }
}

int tm_ball_radius16(const struct tm_world *w)
{
    int full = TM_BALL_R * 16;
    if (w->state == TM_FALLING)
        return full * (TM_FALL_STEPS - w->anim) / TM_FALL_STEPS;
    if (w->state == TM_WINNING)
        return full * (3 * TM_WIN_STEPS - w->anim * 2) / (3 * TM_WIN_STEPS);
    if (w->state == TM_FELL) return 0;
    return full;
}
