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
/* What the nano 5G GPU games share on top of gpu_common.h once they draw through the OpenGL ES
 * library (lib/gles) and present with gles_swap(): library start-up, the fps overlay the library
 * draws on every frame it shows, and the
 * title shown when there is no 3-D GPU path. Included by exactly one plugin each. */
#ifndef GLES_GAME_H
#define GLES_GAME_H
#include "gpu_common.h"
#include "lib/gles_rockbox.h"
#include "GLES/gl.h"

static int gl_rc = N5GPU_E_NODEV;       /* gles_rockbox_open() result */
static struct gg *gl_gg;
static const char *gl_label;

/* float with the bits n5gpu_f() makes of v / 2^frac: integer arithmetic only, the unit has no FPU */
static inline GLfloat gl_f(int32_t v, int frac)
{
    union { uint32_t u; GLfloat f; } x;
    x.u = n5gpu_f(v, frac);
    return x.f;
}

/* the fps counter and the label, drawn by the library on every frame it shows */
static void gl_overlay_draw(void *ctx)
{
    (void)ctx;
    int w, h;
    rb->lcd_getstringsize("Ag", &w, &h);
    gg_overlay(gl_gg, gl_label);
    gles_mark_rows(0, 14 + h + 2);
}

/* opens the library; use_gpu is false (init_rc set) when there is no 3-D GPU path. label: the line under the fps counter, read on every frame. */
static bool gl_game_open(struct gg *g, const char *name, const char *label)
{
    memset(g, 0, sizeof(*g));
    rb->strlcpy(g->name, name, sizeof(g->name));
    g->gpu = rb->nano5g_gpu;
    g->init_rc = N5GPU_E_NODEV;
    gl_gg = g;
    gl_label = label;
    gl_rc = gles_rockbox_open();
    g->init_rc = gl_rc;
    g->use_gpu = gl_rc == 0;
    if (g->use_gpu)
        gles_set_overlay(gl_overlay_draw, NULL);
    return g->use_gpu;
}

/* every frame: gles_swap() has returned */
static bool gl_frame_done(struct gg *g)
{
    gg_fps_tick(g);
    return gles_alive();
}

/* the screen of a game that found no 3-D GPU path */
static void gl_no_gpu_screen(const char *title, const struct gg *g)
{
    char l2[40];
    rb->snprintf(l2, sizeof(l2), "GPU rc %d, GL rc %d", g->init_rc, gl_rc);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_background(LCD_BLACK);
    rb->lcd_clear_display();
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_putsxy(20, 60, title);
    rb->lcd_putsxy(20, 90, "no 3-D GPU path");
    rb->lcd_putsxy(20, 106, l2);
    rb->lcd_putsxy(20, 140, "any key: quit");
    rb->lcd_update();
}
#endif
