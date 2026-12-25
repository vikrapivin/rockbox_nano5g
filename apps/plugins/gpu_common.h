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
/* Shared by the nano 5G GPU games and demos: the fps/label overlay, the wheel/button input and the benchmark
 * report /Benchmarks/gpu-<game>.txt. Included by exactly one plugin each. */
#ifndef GPU_COMMON_H
#define GPU_COMMON_H
#include "plugin.h"
#include "lib/configfile.h"
#include "nano5g-gpu.h"

#define BENCH_DIR      "/Benchmarks"
#define FRAME_US       16667u        /* 60 frames per second */

/* what the player did since the last frame */
struct gg_input {
    int wheel;                       /* wheel clicks, forward positive */
    bool select, play, menu, left, right;
};

struct gg {
    const struct n5gpu_api *gpu;
    bool use_gpu;                    /* the GPU renders; false = CPU renderer ("CPU" label) */
    int init_rc;                     /* gpu->init result, 0 when it worked */
    /* statistics of the session */
    uint32_t frames, start_us, last_us;
    uint32_t sum_frame, sum_build, sum_wait, sum_render, sum_geom, sum_present, sum_convert;
    uint32_t gpu_errors;             /* GPU calls that failed (frame lost) */
    uint32_t fps_frames, fps_t0;
    unsigned fps_x10;
    /* benchmark */
    bool bench;
    char name[16];
    uint32_t t_build0;
    void (*overlay_hook)(struct gg *g);  /* optional: more overlay lines below the label */
};

/* settings file: /.rockbox/rocks/apps/<game>.cfg */
struct gg_cfg {
    int autobench;                   /* 1: run the benchmark at start and exit */
    int frames;                      /* benchmark length in frames */
    int force_cpu;                   /* 1: do not start the GPU */
};

#define UL(x) ((unsigned long)(x))
static inline uint32_t gg_us(void) { return USEC_TIMER; }

/* ---- sine table: 1024 steps per turn, Q14 (Bhaskara approximation of the first half-turn) ---- */
static int16_t gg_sin_tab[1024];

static void gg_sin_init(void)
{
    for (int a = 0; a < 512; a++) {
        uint32_t p = (uint32_t)a * (uint32_t)(512 - a);                 /* 0 .. 65536, p / 2^18 = u (1-u) */
        uint32_t den = (5u << 16) - p;
        int v = (int)((((uint64_t)p) << 16) / den);                    /* Q14 */
        gg_sin_tab[a] = (int16_t)v;
        gg_sin_tab[a + 512] = (int16_t)-v;
    }
}
static inline int gg_sin(int a) { return gg_sin_tab[a & 1023]; }
static inline int gg_cos(int a) { return gg_sin_tab[(a + 256) & 1023]; }

/* ---- random numbers ---- */
static uint32_t gg_rng = 0x2545f491u;
static inline uint32_t gg_rand(void)
{
    gg_rng ^= gg_rng << 13;
    gg_rng ^= gg_rng >> 17;
    gg_rng ^= gg_rng << 5;
    return gg_rng;
}

static inline void gg_frame_start(struct gg *g)
{
    g->t_build0 = gg_us();
    if (!g->start_us)
        g->start_us = g->t_build0;
}

/* ---- overlay: fps and the renderer label ---- */
static void gg_overlay(struct gg *g, const char *extra)
{
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_putsxyf(2, 2, "%s %u.%u fps", g->use_gpu ? "GPU" : "CPU", g->fps_x10 / 10, g->fps_x10 % 10);
    if (extra)
        rb->lcd_putsxy(2, 14, extra);
    if (g->overlay_hook)
        g->overlay_hook(g);
}

static void gg_fps_tick(struct gg *g)
{
    uint32_t t = gg_us();
    g->fps_frames++;
    if (t - g->fps_t0 >= 500000u) {
        g->fps_x10 = (unsigned)((uint64_t)g->fps_frames * 10000000u / (t - g->fps_t0));
        g->fps_frames = 0;
        g->fps_t0 = t;
    }
}

/* hold the frame rate at 60 per second (not in a benchmark) */
static void gg_pace(struct gg *g)
{
    if (g->bench)
        return;
    uint32_t t = gg_us();
    while (t - g->last_us < FRAME_US) {
        rb->yield();
        t = gg_us();
    }
    g->last_us = t;
}

/* ---- input: the click wheel is two scroll buttons; everything pending is read ---- */
static bool gg_quit;                    /* Menu was pressed; a running benchmark stops */

static void gg_read_input(struct gg_input *in)
{
    memset(in, 0, sizeof(*in));
    long b;
    while ((b = rb->button_get(false)) != BUTTON_NONE) {
        long k = b & ~BUTTON_REPEAT;
        if (k == BUTTON_SCROLL_FWD) in->wheel++;
        else if (k == BUTTON_SCROLL_BACK) in->wheel--;
        else if (k == BUTTON_SELECT) in->select = true;
        else if (k == BUTTON_PLAY) in->play = true;
        else if (k == BUTTON_MENU) in->menu = gg_quit = true;
        else if (k == BUTTON_LEFT) in->left = true;
        else if (k == BUTTON_RIGHT) in->right = true;
        else rb->default_event_handler(b);
    }
}

/* benchmarks: true once Menu has been pressed since the benchmark started (gg_quit = false) */
static inline bool gg_bench_quit(void)
{
    struct gg_input in;
    if (!gg_quit)
        gg_read_input(&in);
    return gg_quit;
}

/* ---- benchmark report ---- */
static inline bool gg_write_report(struct gg *g, const char *game, const char *extra)
{
    static char buf[1400];
    char path[64];
    rb->mkdir(BENCH_DIR);
    rb->snprintf(path, sizeof(path), BENCH_DIR "/gpu-%s.txt", game);
    int fd = rb->open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return false;
    struct n5gpu_stats st;
    struct n5gpu_caps cp;
    memset(&st, 0, sizeof(st));
    memset(&cp, 0, sizeof(cp));
    if (g->gpu) {
        g->gpu->get_stats(&st);             /* also after a failed init: the expired wait */
        if (g->init_rc == 0)
            cp = *g->gpu->caps();
    }
    uint32_t n = g->frames ? g->frames : 1;
    uint32_t us = g->last_us - g->start_us;
    uint32_t fps100 = us ? (uint32_t)((uint64_t)g->frames * 100000000u / us) : 0;
    int len = rb->snprintf(buf, sizeof(buf),
        "game=%s\nbuild=%s\nframes=%lu\ntotal_us=%lu\nfps_x100=%lu\n"
        "frame_us_avg=%lu\ncpu_build_us_avg=%lu\n"
        "gpu_render_us_avg=%lu\ngpu_wait_us_avg=%lu\ngpu_geometry_us_avg=%lu\n"
        "present_us_avg=%lu\nconvert_us_avg=%lu\n"
        "cpu_fallback=%s\ngpu_init_rc=%d\ntimeouts=%lu\nresets=%lu\ngpu_errors=%lu\nfifo_stalls=%lu\n"
        "last_frame_words=%lu\nlast_frame_prims=%lu\n"
        "caps: core_type=%lu xf2d=%lu d3=%lu lit=%lu batch3d=%lu vp_gain_x=%d vp_gain_y=%d selftest_us=%lu\n"
        "irq53: entries=%lu timeout want=%08lx seen=%08lx status=%08lx enable=%08lx "
        "vic1 raw=%08lx irq=%08lx en=%08lx edge0=%08lx\n%s",
        game, rb->rbversion, UL(g->frames), UL(us), UL(fps100),
        UL(g->sum_frame / n), UL(g->sum_build / n),
        UL(g->sum_render / n), UL(g->sum_wait / n), UL(g->sum_geom / n),
        UL(g->sum_present / n), UL(g->sum_convert / n),
        g->use_gpu ? "no" : "yes", g->init_rc, UL(st.timeouts), UL(st.resets), UL(g->gpu_errors), UL(st.fifo_stalls),
        UL(st.words), UL(st.prims),
        UL(cp.core_type), UL(cp.xf2d), UL(cp.d3), UL(cp.lit), UL(cp.batch3d), (int)cp.vp_gain_x, (int)cp.vp_gain_y, UL(st.selftest_us),
        UL(st.irqs), UL(st.to_want), UL(st.to_seen), UL(st.to_status), UL(st.to_enable),
        UL(st.to_vic_raw), UL(st.to_vic_irq), UL(st.to_vic_en), UL(st.to_vic_edge0),
        extra ? extra : "");
    if (len > (int)sizeof(buf) - 1)
        len = sizeof(buf) - 1;
    bool ok = rb->write(fd, buf, len) == len;
    rb->close(fd);
    return ok;
}

static inline void gg_load_cfg(const char *game, struct gg_cfg *c)
{
    static struct configdata items[3];
    char file[32];
    c->autobench = 0;
    c->frames = 600;
    c->force_cpu = 0;
    items[0] = (struct configdata){ TYPE_INT, 0, 1, { .int_p = &c->autobench }, "autobench", NULL };
    items[1] = (struct configdata){ TYPE_INT, 1, 100000, { .int_p = &c->frames }, "frames", NULL };
    items[2] = (struct configdata){ TYPE_INT, 0, 1, { .int_p = &c->force_cpu }, "force cpu", NULL };
    rb->snprintf(file, sizeof(file), "%s.cfg", game);
    configfile_load(file, items, 3, 1);
}

#endif
