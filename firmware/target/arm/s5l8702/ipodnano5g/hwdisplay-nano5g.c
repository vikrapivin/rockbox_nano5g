/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 Viktor Krapivin
 * Copyright (C) the authors of the nano 4G hardware video display this is
 * ported from
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF
 * ANY KIND, either express or implied.
 *
 ****************************************************************************/

/* Hardware video display for the nano 5G, after the nano 4G's.
 *
 * As on the 4G, two planes are composed: the video window, which scales the
 * whole picture into the requested rectangle of the screen, and RGB window
 * 0, a full-screen ARGB8888 surface above it. That surface is transparent
 * over the picture, opaque black over the bars around it and carries the
 * optional overlay strip. Pictures too large for the video window are
 * scaled and converted by the 2-D scaler into the picture rectangle of the
 * surface, which is then shown opaque with the video window off.
 *
 * The 5G differs in how the panel transfer is run: the LCD driver owns the
 * interface and the transfer (nano5g_video_api), so there is no begin and
 * end here; its busy result stands in for the 4G's pending test. The
 * surface is therefore double buffered: the one a running transfer reads is
 * not drawn into. The video window also shows pictures of any size up to
 * the steps of its filters, reading their planes in place from the visible
 * corner, and skips every second line for vertical steps beyond 4:1.
 *
 * With the RGB window disabled in the options, the overlay strip is written
 * by the CPU through the ordinary LCD update after the transfer instead.
 */

#include "config.h"
#include "system.h"
#include "lcd.h"
#include "hw_video_display.h"
#include "hw_scaler2d.h"
#include "nano5g-video.h"

#define SCREEN_W LCD_HEIGHT     /* landscape screen */
#define SCREEN_H LCD_WIDTH

/* Pictures the video window takes in place on every size tested on the
 * device; larger ones go through the scaler once it is available. */
#define PLANE_MAX_W         1280
#define PLANE_MAX_H         720
#define ARGB_BLACK          0xff000000u
/* rows of the CPU overlay written per LCD update */
#define CPU_OVERLAY_ROWS    32

/* The window is the default; the hardware display test sets these. */
struct n5video_options n5video_display_options =
{
    .overlay_window = true,
    .scaler_path = true,
};

struct surface_layout
{
    int x, y, w, h;                 /* picture rectangle */
    int osd_y, osd_h;               /* strip rows */
    bool scaled, valid;
};

static struct
{
    bool flip;
    const uint16_t *overlay;        /* NULL: none */
    int overlay_y, overlay_h;
    int inflight;                   /* surface the last transfer reads */
} clcd = { .inflight = 1 };

static uint32_t clcd_surface[2][SCREEN_H * SCREEN_W]
    __attribute__((aligned(1024)));
static struct surface_layout surface[2];
static fb_data cpu_saved[CPU_OVERLAY_ROWS * LCD_HEIGHT];

/* SDRAM through its cached or uncached alias only, the plane's lines from
 * the aligned start. */
static bool physical_plane(const uint8_t *ptr, unsigned stride,
                           unsigned rows, unsigned width, unsigned align)
{
    uintptr_t p = (uintptr_t)ptr;
    if (p >= 0x48000000u && p < 0x4c000000u)
        p -= 0x40000000u;
    p -= p & align;
    if (p < 0x08000000u || p >= 0x0c000000u)
        return false;
    uint32_t size = (rows - 1) * stride + width;
    return size <= 0x0c000000u - p;
}

/* Bars and the picture rectangle, redrawn only when they, the strip's
 * rows or the path of the picture change; then, for every frame, the
 * picture if it is scaled and the strip over it, converted from RGB565. */
static int draw_surface(int idx, const struct hw_video_frame *f, bool scaled,
                        int x, int y, int w, int h)
{
    uint32_t *surf = clcd_surface[idx];
    struct surface_layout *l = &surface[idx];
    int osd_y = clcd.overlay ? clcd.overlay_y : 0;
    int osd_h = clcd.overlay ? clcd.overlay_h : 0;
    bool redraw = !l->valid || l->x != x || l->y != y || l->w != w ||
                  l->h != h || l->osd_y != osd_y || l->osd_h != osd_h ||
                  l->scaled != scaled;
    if (redraw)
    {
        for (int r = 0; r < SCREEN_H; r++)
        {
            uint32_t *line = surf + r * SCREEN_W;
            bool bar = r < y || r >= y + h;
            for (int col = 0; col < SCREEN_W; col++)
                line[col] = bar || col < x || col >= x + w ? ARGB_BLACK : 0;
        }
        l->x = x, l->y = y, l->w = w, l->h = h;
        l->osd_y = osd_y, l->osd_h = osd_h;
        l->scaled = scaled, l->valid = true;
        commit_dcache_range(surf, sizeof(clcd_surface[0]));
    }
    if (scaled)
    {
        /* The visible picture into the rectangle, BT.601 video range as
         * the video window converts it, one 0x00RRGGBB word per pixel. */
        struct scaler2d_surface src =
        {
            .addr = (void *)f->plane[0], .addr_c = (void *)f->plane[1],
            .stride = f->stride[0], .stride_c = f->stride[1],
            .format = SCALER2D_YUV420, .w = f->width, .h = f->height,
        };
        struct scaler2d_surface dst =
        {
            .addr = surf, .stride = SCREEN_W * 4,
            .format = SCALER2D_RGB888, .x = x, .y = y, .w = w, .h = h,
        };
        if (scaler2d_scale(&src, &dst, SCALER2D_VIDEO_RANGE, NULL) < 0)
            return HW_VIDEO_DISPLAY_TIMEOUT;
    }
    for (int r = 0; r < osd_h; r++)
    {
        const uint16_t *in = clcd.overlay + r * SCREEN_W;
        uint32_t *out = surf + (osd_y + r) * SCREEN_W;
        for (int col = 0; col < SCREEN_W; col++)
        {
            unsigned p = in[col];
            unsigned r5 = p >> 11, g6 = (p >> 5) & 63, b5 = p & 31;
            out[col] = ARGB_BLACK | (r5 << 3 | r5 >> 2) << 16 |
                       (g6 << 2 | g6 >> 4) << 8 | (b5 << 3 | b5 >> 2);
        }
    }
    if (osd_h)
        commit_dcache_range(surf + osd_y * SCREEN_W,
                            osd_h * SCREEN_W * sizeof(uint32_t));
    return HW_VIDEO_DISPLAY_OK;
}

/* Fallback without the RGB window: the strip through the framebuffer,
 * transposed as lcd_blit_yuv() turns the landscape screen, in bands of
 * rows. The update waits for the picture's transfer; the framebuffer is
 * restored afterwards. */
static void draw_overlay_cpu(void)
{
    fb_data *fb = FBADDR(0, 0);

    for (int r0 = 0; r0 < clcd.overlay_h; r0 += CPU_OVERLAY_ROWS)
    {
        int rows = MIN(CPU_OVERLAY_ROWS, clcd.overlay_h - r0);
        int y0 = clcd.overlay_y + r0;
        int col0 = clcd.flip ? y0 : SCREEN_H - y0 - rows;

        for (int c = 0; c < SCREEN_W; c++)
        {
            int row = clcd.flip ? SCREEN_W - 1 - c : c;
            fb_data *line = fb + row * LCD_WIDTH + col0;
            fb_data *saved = cpu_saved + row * rows;
            for (int r = 0; r < rows; r++)
            {
                int k = clcd.flip ? r : rows - 1 - r;
                saved[k] = line[k];
                line[k] = clcd.overlay[(r0 + r) * SCREEN_W + c];
            }
        }
        lcd_update_rect(col0, 0, rows, LCD_HEIGHT);
        for (int row = 0; row < LCD_HEIGHT; row++)
            for (int k = 0; k < rows; k++)
                fb[row * LCD_WIDTH + col0 + k] = cpu_saved[row * rows + k];
    }
}

static int clcd_finish(void)
{
    return nano5g_video_api.finish() < 0 ? HW_VIDEO_DISPLAY_TIMEOUT
                                         : HW_VIDEO_DISPLAY_OK;
}

static int clcd_present(const struct hw_video_frame *f,
                        int x, int y, int w, int h)
{
    const struct n5video_options *o = &n5video_display_options;
    struct n5video_placement pl;

    if (!f || f->format != HW_VIDEO_NV12 ||
        f->width < 2 || f->height < 2 ||
        f->width > 8191 || f->height > 8191 ||
        x < 0 || y < 0 || w < 2 || h < 2 || w > SCREEN_W || h > SCREEN_H ||
        x > SCREEN_W - w || y > SCREEN_H - h ||
        ((x | y | w | h) & 1) ||
        f->stride[0] < f->width || f->stride[0] > 8191 ||
        (f->stride[0] & 7) || f->stride[1] != f->stride[0] ||
        f->width > w * 8 || f->height > h * 8)
        return HW_VIDEO_DISPLAY_UNSUPPORTED;

    /* Too large for the video window: the scaler, which shrinks by 4 at
     * most; without it the video window takes the picture all the same. */
    bool scaled = o->overlay_window && o->scaler_path && n5scaler_available() &&
                  (f->width > PLANE_MAX_W || f->height > PLANE_MAX_H);
    if (scaled && (f->width > w * 4 || f->height > h * 4))
        scaled = false;

    /* the video window starts its lines at the aligned address below the
     * visible corner; the decoder's planes may start anywhere in a line */
    unsigned shift = (uintptr_t)f->plane[0] & 15;
    if (!scaled &&
        ((shift & 1) || ((uintptr_t)f->plane[1] - shift) & 7 ||
         !physical_plane(f->plane[0], f->stride[0], f->height, shift + f->width, 15) ||
         !physical_plane(f->plane[1], f->stride[1], f->height / 2, shift + f->width, 7)))
        return HW_VIDEO_DISPLAY_UNSUPPORTED;

    /* every second line is read for vertical steps beyond 4:1: twice the
     * pitch has to fit the layer's line pitch */
    if (!scaled && ((uint32_t)f->height << 16) / h > 0x40000 && f->stride[0] > 4095)
        return HW_VIDEO_DISPLAY_UNSUPPORTED;

    /* the landscape rectangle in the panel's portrait coordinates */
    pl.w = h;
    pl.h = w;
    pl.mirrored = clcd.flip;
    pl.x = clcd.flip ? y : SCREEN_H - h - y;
    pl.y = clcd.flip ? SCREEN_W - w - x : x;
    pl.surface = NULL;
    pl.surface_only = scaled;
    if (!scaled && !nano5g_video_api.placed_supported(f->width, f->height, &pl))
        return HW_VIDEO_DISPLAY_UNSUPPORTED;

    int idx = clcd.inflight ^ 1;
    if (o->overlay_window)
    {
        int result = draw_surface(idx, f, scaled, x, y, w, h);
        if (result < 0)
            return result;
        pl.surface = clcd_surface[idx];
    }
    int r = nano5g_video_api.present_nv12_placed(f->plane[0], f->plane[1],
                f->stride[0], f->width, f->height, &pl);
    if (r == N5VIDEO_BUSY)
        return HW_VIDEO_DISPLAY_BUSY;
    if (r == 0)
        clcd.inflight = idx;
    else if (r != N5VIDEO_ASLEEP)   /* a sleeping panel shows nothing */
        return HW_VIDEO_DISPLAY_LCD_ERROR;
    if (r == 0 && clcd.overlay && !o->overlay_window)
        draw_overlay_cpu();
    return HW_VIDEO_DISPLAY_OK;
}

static int clcd_set_overlay(const uint16_t *strip, int y, int h)
{
    if (strip && (y < 0 || h < 2 || y > SCREEN_H - h || ((y | h) & 1)))
        return HW_VIDEO_DISPLAY_UNSUPPORTED;
    /* Copied into the RGB surface by each following present(). */
    clcd.overlay = strip;
    clcd.overlay_y = y;
    clcd.overlay_h = h;
    return HW_VIDEO_DISPLAY_OK;
}

static void clcd_set_flip(bool flip)
{
    clcd.flip = flip;
}

const struct hw_video_display_api target_hw_video_display_api =
{
    .present = clcd_present,
    .finish = clcd_finish,
    .set_overlay = clcd_set_overlay,
    .set_flip = clcd_set_flip,
};
