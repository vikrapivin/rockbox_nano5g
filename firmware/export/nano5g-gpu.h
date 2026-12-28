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
/* nano 5G 3-D core (MBX Lite tile renderer + VGP Lite vertex processor).
 *
 * A frame is  gpu_begin_frame() -> draw calls -> gpu_end_frame() -> gpu_wait().
 * The draw calls only append words to a list in RAM. gpu_begin_frame() and
 * gpu_end_frame() are the only calls that write hardware state (gpu_wait()
 * only polls). gpu_end_frame() returns as soon as the render is started, so
 * the caller can convert and show the previous frame while the core works.
 *
 * Returns are 0 on success and a negative N5GPU_E_* on failure. After a
 * timeout the driver has reset the core and the frame is lost; the caller
 * draws the next one or falls back to the CPU (gpu_alive()).
 */
#ifndef NANO5G_GPU_H
#define NANO5G_GPU_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define N5GPU_E_NODEV   (-1)  /* no core, bad identity, or the driver has given up */
#define N5GPU_E_MEM     (-2)  /* arena too small or too many words in a frame */
#define N5GPU_E_TIMEOUT (-3)  /* a wait expired; the core was reset */
#define N5GPU_E_SELFTEST (-4) /* the 2-D self test failed */
#define N5GPU_E_STATE   (-5)  /* call in the wrong state, or a draw the frame cannot hold */
#define N5GPU_E_UNSUPPORTED (-6) /* 3-D / lit path failed its self test */

#define N5GPU_PROG_FLAT 0     /* position + packed colour per vertex */
#define N5GPU_PROG_LIT  1     /* adds a normal and one directional light */

/* constants of the 3-D programs, IEEE single bit patterns:
 * mvp[16]  rows 0..3 of the model-view-projection matrix, clip = M * (x, y, z, 1)
 * light[4] direction towards the light (model space), kd[4] = (kd, kd, kd, 0), ka[4] = (ka, ka, ka, 1) */
struct n5gpu_consts {
    uint32_t mvp[16];
    uint32_t light[4], kd[4], ka[4];
};

/* one vertex: position as float bits, normal as float bits (LIT only), colour 0xAARRGGBB */
struct n5gpu_vertex {
    uint32_t x, y, z;
    uint32_t nx, ny, nz;
    uint32_t argb;
};

struct n5gpu_caps {
    uint16_t width, height;     /* render target = frame buffer, pixels */
    uint8_t core_type;          /* identity */
    uint8_t xf2d;               /* the 2-D transform program passed its self test */
    uint8_t d3;                 /* 3-D program passed its self test (viewport calibrated) */
    uint8_t lit;                /* lit 3-D program passed */
    uint8_t batch3d;            /* several primitives in one batch passed (else one batch each) */
    uint8_t frames_in_flight;   /* 1 */
    int16_t vp_gain_x, vp_gain_y; /* measured viewport gain, 1/256 */
};

struct n5gpu_stats {
    uint32_t frames;            /* frames completed */
    uint32_t timeouts;          /* waits that expired */
    uint32_t resets;            /* core resets done by the driver */
    uint32_t fifo_stalls;       /* FIFO bursts written without room being seen */
    uint32_t words;             /* words streamed in the last frame */
    uint32_t prims;             /* primitives in the last frame */
    uint32_t geom_us;           /* last frame: begin..geometry done (stream + tile accelerator) */
    uint32_t render_us;         /* last frame: render started .. render done seen by gpu_wait() */
    uint32_t wait_us;           /* last frame: time gpu_wait() blocked (GPU time not overlapped) */
    uint32_t convert_us;        /* last gpu_present() */
    uint32_t selftest_us;
    /* interrupt 53: handler entries, and the registers when the last wait expired (to_want = 0:
     * no wait has expired since init) */
    uint32_t irqs;
    uint32_t to_want, to_seen;  /* events waited for / seen by then */
    uint32_t to_status;         /* +0x12c */
    uint32_t to_enable;         /* +0x130 */
    uint32_t to_vic_raw;        /* VIC1 raw inputs */
    uint32_t to_vic_irq;        /* VIC1 IRQ status */
    uint32_t to_vic_en;         /* VIC1 enables */
    uint32_t to_vic_edge0;      /* VIC1 edge word 0 */
};

/* primitive headers */
#define N5GPU_HDR_STRIP  0x4  /* triangle strip */
#define N5GPU_HDR_FAN    0x5  /* triangle fan */
#define N5GPU_HDR_LINES  0x6  /* connected line strip; size word = half width (float bits) */
#define N5GPU_HDR_LIST   0x7  /* triangle list */
#define N5GPU_HDR_POINTS 0xe  /* independent squares; size word = half extent (float bits) */

/* state packet blocks: mask bit -> words */
#define N5GPU_SB_WORD0    0x01u  /* state word 0 */
#define N5GPU_SB_WORD1    0x02u  /* state word 1 */
#define N5GPU_SB_TEX0     0x04u  /* texture unit 0, three words */
#define N5GPU_SB_TEX1     0x08u  /* texture unit 1, three words */
#define N5GPU_SB_CLIP     0x10u  /* clip rectangle word */
#define N5GPU_SB_LAYOUT   0x20u  /* attribute layout word */
#define N5GPU_SB_VIEWPORT 0x80u  /* viewport block, six words */
#define N5GPU_SB_ALL      0xbfu

struct n5gpu_state {
    uint32_t word0, word1;
    uint32_t tex0[3], tex1[3];
    uint32_t clip, layout;
    uint32_t vp[6];
};

struct n5gpu_texmem {
    void *cpu;                  /* uncached alias: CPU writes reach the core without a cache clean */
    uint32_t dev;               /* device address of cpu[0] */
    uint32_t size;              /* bytes (0: no texture memory in this arena) */
};

struct vgp_set;                                 /* lib/gles/include/vgp_set.h */

struct n5gpu_api {
    /* mem/size: page-aligned-able RAM from the plugin buffer; w/h: render size (the LCD size) */
    int (*init)(void *mem, size_t size, int w, int h);
    void (*shutdown)(void);
    bool (*alive)(void);
    const struct n5gpu_caps *(*caps)(void);
    size_t (*arena_size)(int w, int h);

    int (*begin_frame)(int fb);                 /* fb 0 or 1 */
    /* 2-D (pixel coordinates; the view transform is applied by the core) */
    int (*set_view2d)(int32_t sx16, int32_t sy16, int32_t ox, int32_t oy);   /* screen = v * s/65536 + o */
    int (*clear)(uint32_t argb);
    int (*fill_rect)(int x, int y, int w, int h, uint32_t argb);
    /* 3-D */
    int (*draw_tris)(const struct n5gpu_vertex *v, int ntris, int program, const struct n5gpu_consts *c);
    int (*draw_strip)(const struct n5gpu_vertex *v, int nverts, int program, const struct n5gpu_consts *c);
    int (*end_frame)(void);                     /* streams the list, starts the render, returns */
    int (*wait)(void);                          /* render done (timeout 100 ms) */

    /* frame buffer fb -> RGB565 dst (LCD_WIDTH pixels per row); call after wait() */
    void (*present)(int fb, uint16_t *dst);
    void (*get_stats)(struct n5gpu_stats *out);
    uint32_t (*usec)(void);

    /* ---- low-level 3-D interface (appended; used by the OpenGL ES library) ----
     * These calls append the words of the iPod OS scene grammar to the frame:
     * vertex-program packets, constant packets, state packets, primitive headers and vertex
     * words. They are valid between begin_frame() and end_frame(); the frame is still streamed
     * by end_frame(). The driver keeps the multi-primitive rule (two primitives need a state
     * packet between them): when no state packet was sent since the previous
     * primitive and caps()->batch3d is 0, prim() first repeats state word 0. */

    /* Vertex programs. Instruction memory holds a program set (vgp_set.h): the base set is the
     * set of the build's program list (vgp-set.h) unless vp_load_set() names another. The driver
     * loads the base set into slots 0.. in the first frame that needs it and again after a core
     * reset or a user program's set; its own draws use its kernels in the built-in set (they
     * return N5GPU_E_STATE while another base set is loaded). */

    /* instruction packet 0x9: count two-word instructions into slots first..first+count-1 (a
     * user program beside the base set: first >= the base set's slots) */
    int (*vp_program)(unsigned first, const uint32_t *ins, unsigned count);
    /* range-word packet 0x8: one range word per set bit of stage_mask, lowest stage first; the
     * base set is loaded first when the slots hold something else */
    int (*vp_ranges)(uint32_t stage_mask, const uint32_t *ranges);
    /* constant packet 0xa: count vec4 (4 words each) into c[first]..c[first+count-1] */
    int (*vp_consts)(unsigned first, const uint32_t *vec4, unsigned count);
    /* state packet: mask word, then the blocks of s the mask selects, in bit order (N5GPU_SB_*) */
    int (*state)(uint32_t mask, const struct n5gpu_state *s);
    /* primitive header (N5GPU_HDR_*) with its payload, output word (stage-enable mask) and, for
     * the line and point headers, the size word; returns where the caller writes exactly nwords
     * vertex words (before any other driver call), or NULL (frame not open / list full) */
    uint32_t *(*prim)(unsigned header, uint32_t payload, uint32_t outword, uint32_t size_word, unsigned nwords);
    /* viewport block for the GL box (x, y from the lower left, as glViewport) on the calibrated
     * 3-D mapping, with the two depth words (float bits) */
    void (*viewport)(int x, int y, int w, int h, uint32_t zoff, uint32_t zscale, uint32_t vp[6]);
    /* clip rectangle word (16-pixel units, rounded outward) for pixels x0..x1-1, y0..y1-1 from the top */
    uint32_t (*clip_word)(int x0, int y0, int x1, int y1);
    /* texture memory: an uncached CPU pointer, its device address (128-byte aligned) and size */
    int (*texmem)(struct n5gpu_texmem *out);
    /* render pair +0x6dc: depth clear value (float bits) | 1, from the next frame on (default 0) */
    void (*set_depth_clear)(uint32_t bits);
    /* changes whenever program memory, range words or constants may no longer hold what the
     * caller uploaded (core reset, a new base set, a user program's set, or the
     * draw_tris/draw_strip/fill_rect/clear programs) */
    uint32_t (*vp_epoch)(void);
    /* the frame buffer fb as the core wrote it (A:B:G:R words, width x height), after wait() */
    const uint32_t *(*frame)(int fb);
    /* render register +0x63c: fog colour 0xAARRGGBB from the next frame on (default 0); the
     * register takes it with R and B swapped, R in bits 7:0 as in the frame buffer */
    void (*set_fog_colour)(uint32_t rgba);
    /* the base set from the next frame on; NULL: the built-in set. Valid after init(). */
    int (*vp_load_set)(const struct vgp_set *set);
    /* run program handle of the base set: its stage's range word with passes (1..16) */
    int (*vp_use)(unsigned handle, unsigned passes);
    /* a user program as a set of its own: count instructions into slots 0.., and all 16 range
     * words (the stages of stage_mask from ranges, lowest stage first; the others empty). The
     * base set is loaded again by the next vp_ranges() / vp_use() / driver draw. */
    int (*vp_load_user)(const uint32_t *ins, unsigned count, uint32_t stage_mask, const uint32_t *ranges);
};

extern const struct n5gpu_api nano5g_gpu_api;

/* float bits of v / 2^frac for a signed integer (truncating) */
static inline uint32_t n5gpu_f(int32_t v, int frac)
{
    uint32_t s = 0, u = (uint32_t)v;
    if (!v)
        return 0;
    if (v < 0) {
        s = 0x80000000u;
        u = (uint32_t)(-v);
    }
    int n = __builtin_clz(u);
    return s | ((uint32_t)(158 - n - frac) << 23) | (((u << n) >> 8) & 0x7fffffu);
}
#endif
