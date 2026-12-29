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

#ifndef NANO5G_AVC_H
#define NANO5G_AVC_H
#include <stdint.h>
#include <stddef.h>
#define N5AVC_SLOTS 20
#define N5AVC_MAX_REFS 32
#define N5AVC_SCRATCH_BYTES 0xc000
#define N5AVC_MAX_NAL (1024*1024)
/* zero bytes the caller keeps after each NAL unit; the driver publishes
 * them with the unit, since the engine may read past the slice's end */
#define N5AVC_NAL_PADDING 128
/* The player sends the hardware frames up to N5AVC_MAX_*; the driver accepts
 * frames up to N5AVC_ENGINE_MAX_*, the engine's own
 * size limit (the iPod OS's parsers do not limit the picture size). */
#define N5AVC_MAX_WIDTH 720
#define N5AVC_MAX_HEIGHT 576
#define N5AVC_ENGINE_MAX_WIDTH 1920
#define N5AVC_ENGINE_MAX_HEIGHT 1088
/* DMA planes are 1 KiB aligned. Y and interleaved chroma are separate;
 * the third plane stores motion data, not a second chroma component. */
struct n5avc_plane { void *data; size_t bytes; };
struct n5avc_frame { struct n5avc_plane y, uv, motion; };
enum { N5AVC_P = 0, N5AVC_B = 1, N5AVC_I = 2 };
/* Explicit prediction weight of one reference: weight and offset for
 * luma, Cb and Cr. Defaults are 1<<denominator and 0. */
struct n5avc_weight { int16_t luma[2], cb[2], cr[2]; };
/* One progressive 8-bit 4:2:0 slice. Every slice of a picture uses the same
 * output slot; each slice is decoded by its own decode() call. */
struct n5avc_slice {
    const void *nal;
    unsigned nal_bytes, header_bits;
    unsigned width, height, first_mb, slot;
    unsigned first_slice;         /* first slice of its picture */
    unsigned type, qp, reference; /* N5AVC_P/B/I; nal_ref_idc != 0 */
    unsigned l0_count, l1_count;  /* active list sizes (0 for unused lists) */
    unsigned ref_slot[2][N5AVC_MAX_REFS]; /* final lists, duplicates allowed */
    int chroma_qp[2], deblock, alpha, beta;  /* deblock: raw idc 0..2 */
    unsigned cabac, cabac_init_idc, constrained_intra, direct_spatial;
    unsigned high_profile, chroma_format, transform_8x8;
    unsigned weighted_pred, weighted_bipred, luma_denom, chroma_denom;
    unsigned colocated;           /* B: low six bits of 1048 */
    int16_t dist_scale[N5AVC_MAX_REFS];      /* B: per list-0 entry, 0x400 = none */
    struct n5avc_weight weight[2][N5AVC_MAX_REFS]; /* explicit weights */
    unsigned p_weight_flags;      /* explicit P: +128 flag words (0: cleared) */
    int16_t implicit_w0[N5AVC_MAX_REFS][N5AVC_MAX_REFS]; /* B implicit: [l1][l0] */
    unsigned scaling;             /* upload the lists below (High profile) */
    uint8_t scaling4[6][16], scaling8[2][64]; /* raster order, fall-back resolved */
    struct n5avc_frame frame[N5AVC_SLOTS];
    /* Both default to 0. more_slices: slices of the picture follow, so the
     * output planes are not invalidated until the last one. planes_clean:
     * the caller never writes the frame planes (no dirty cache line to
     * clean) so they are not cleaned before the picture's first slice. */
    unsigned more_slices, planes_clean;
};
enum n5avc_result {
    N5AVC_OK, N5AVC_INVALID = -1, N5AVC_RESET = -2,
    N5AVC_HEADER = -3, N5AVC_TIMEOUT = -4, N5AVC_STATUS = -5,
    /* a later slice of the picture ended with a slice error: the core was
     * reset, which loses what the picture's earlier slices left in it.
     * The decoder stays open; decode the picture again from its first
     * slice. */
    N5AVC_REDO = -6
};
/* Snapshot before reset/clock shutdown; get_status never accesses MMIO. */
struct n5avc_status {
    int result;
    unsigned attempts, irqs, nal_bytes, header_bits;
    uint32_t reset, header, completion, irq_pending, irq_enabled;
    unsigned slice_errors;        /* slices ending with status bits 1..6 */
    unsigned retried_ok;          /* of those, first slices decoded on the one retry */
    uint32_t last_error;          /* status of the last such slice */
};
struct n5avc_api {
    int (*open)(void *scratch, size_t bytes);
    int (*decode)(const struct n5avc_slice *slice);
    void (*close)(void);
    void (*get_status)(struct n5avc_status *status);
    /* decode() in two steps: start programs the engine and returns once it
     * runs; the slice and its NAL unit stay unchanged until wait returns
     * decode()'s result. At most one slice is in flight. */
    int (*decode_start)(const struct n5avc_slice *slice);
    int (*decode_wait)(void);
};
extern const struct n5avc_api nano5g_avc_api;
#endif
