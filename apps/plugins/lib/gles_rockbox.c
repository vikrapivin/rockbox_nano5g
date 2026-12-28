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
#include "gles_rockbox.h"
#include "nano5g-gpu.h"

/* the library's structures are the driver's, byte for byte */
#define SAME(a, b) _Static_assert(sizeof(struct a) == sizeof(struct b), #a)
SAME(gles_gpu_caps, n5gpu_caps);
SAME(gles_gpu_stats, n5gpu_stats);
SAME(gles_gpu_state, n5gpu_state);
SAME(gles_gpu_texmem, n5gpu_texmem);
_Static_assert(GLES_GPU_E_NODEV == N5GPU_E_NODEV && GLES_GPU_E_MEM == N5GPU_E_MEM &&
               GLES_GPU_E_TIMEOUT == N5GPU_E_TIMEOUT && GLES_GPU_E_STATE == N5GPU_E_STATE &&
               GLES_GPU_E_UNSUPPORTED == N5GPU_E_UNSUPPORTED && GLES_GPU_E_SELFTEST == N5GPU_E_SELFTEST,
               "error codes");
_Static_assert(GLES_GPU_HDR_STRIP == N5GPU_HDR_STRIP && GLES_GPU_HDR_FAN == N5GPU_HDR_FAN &&
               GLES_GPU_HDR_LINES == N5GPU_HDR_LINES && GLES_GPU_HDR_LIST == N5GPU_HDR_LIST &&
               GLES_GPU_HDR_POINTS == N5GPU_HDR_POINTS, "headers");
_Static_assert(GLES_GPU_SB_WORD0 == N5GPU_SB_WORD0 && GLES_GPU_SB_WORD1 == N5GPU_SB_WORD1 &&
               GLES_GPU_SB_TEX0 == N5GPU_SB_TEX0 && GLES_GPU_SB_TEX1 == N5GPU_SB_TEX1 &&
               GLES_GPU_SB_CLIP == N5GPU_SB_CLIP && GLES_GPU_SB_LAYOUT == N5GPU_SB_LAYOUT &&
               GLES_GPU_SB_VIEWPORT == N5GPU_SB_VIEWPORT && GLES_GPU_SB_ALL == N5GPU_SB_ALL, "state blocks");

#define GLES2_COMPILE_STACK_BYTES (24 * 1024)
static long compile_stack[GLES2_COMPILE_STACK_BYTES / sizeof(long)] CACHEALIGN_ATTR;
static struct {
    void (*fn)(void *);
    void *arg;
} stack_job;

static void stack_thread(void)
{
    stack_job.fn(stack_job.arg);
}

/* the GLSL compiler recurses once per expression level: it runs on a thread of its own */
static int run_on_stack(void (*fn)(void *), void *arg, size_t stack_bytes)
{
    if (stack_bytes > sizeof(compile_stack))
        return -1;
    stack_job.fn = fn;
    stack_job.arg = arg;
    unsigned t = rb->create_thread(stack_thread, compile_stack, sizeof(compile_stack), 0, "glsl"
                                   IF_PRIO(, PRIORITY_USER_INTERFACE) IF_COP(, CPU));
    if (!t)
        return -1;
    rb->thread_wait(t);
    return 0;
}

static uint32_t usec(void)
{
    return USEC_TIMER;
}

static void update_rect(int x, int y, int w, int h)
{
    rb->lcd_update_rect(x, y, w, h);
}

void *gles_rockbox_memory(size_t *size)
{
    return rb->plugin_get_audio_buffer(size);
}

bool gles_rockbox_platform(struct gles_platform *p)
{
    const struct n5gpu_api *g = rb->nano5g_gpu;
    if (!g)
        return false;
    rb->memset(p, 0, sizeof(*p));
    /* the same signatures up to the library's own struct names: pass the driver's functions through */
#define PASS(f) p->gpu.f = (__typeof__(p->gpu.f))(void (*)(void))g->f
    PASS(init); PASS(shutdown); PASS(alive); PASS(caps); PASS(arena_size);
    PASS(begin_frame); PASS(end_frame); PASS(wait); PASS(get_stats);
    PASS(vp_program); PASS(vp_ranges); PASS(vp_consts); PASS(state); PASS(prim);
    PASS(viewport); PASS(clip_word); PASS(texmem); PASS(set_depth_clear); PASS(vp_epoch); PASS(frame);
    PASS(set_fog_colour); PASS(vp_load_user);
#undef PASS
    struct viewport *vp = rb->lcd_set_viewport(NULL);
    p->fb = vp->buffer->fb_ptr;
    p->width = LCD_WIDTH;
    p->height = LCD_HEIGHT;
    p->stride = (int)vp->buffer->stride;
    p->update_rect = update_rect;
    p->usec = usec;
    p->run_on_stack = run_on_stack;
    return true;
}
