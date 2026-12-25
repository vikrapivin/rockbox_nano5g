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

#ifndef NANO5G_MP4V_H
#define NANO5G_MP4V_H
#include <stdint.h>
#include <stddef.h>
/* MPEG-4 Part 2 / H.263 (short header) picture decoder at 0x39600000.
 * The caller parses the VOL and the VOP (or H.263 picture) header; the
 * engine decodes the macroblock layer from header_bits on, predicting from
 * one reference frame store into the current one. I and P pictures only. */
#define N5MP4V_MAX_BYTES 0x40000      /* the iPod OS limit per access unit */
/* Readable bytes after the access unit: the input window ends 0x103 bytes
 * after it (iPod OS), so the engine may fetch that far. */
#define N5MP4V_PADDING 0x200
#define N5MP4V_MAX_WIDTH 1408         /* 16CIF, the largest short-header format */
#define N5MP4V_MAX_HEIGHT 1152
/* Frame store: luma (mb_width*16) x (mb_height*16) bytes, then one plane of
 * half that size for chroma (interleaved Cb/Cr: inferred, not proven). */
struct n5mp4v_plane { void *data; size_t bytes; };
struct n5mp4v_frame { struct n5mp4v_plane y, uv; };
enum { N5MP4V_I = 0, N5MP4V_P = 1 };
struct n5mp4v_picture {
    const void *data;             /* access unit; header_bits count from here */
    unsigned bytes;               /* bytes from data to the end of the unit */
    unsigned header_bits;         /* first bit after the picture header */
    unsigned width, height;       /* coded size (rounded up to macroblocks) */
    unsigned short_header;        /* H.263 picture */
    unsigned type;                /* N5MP4V_I / N5MP4V_P */
    unsigned quant;               /* vop_quant / PQUANT */
    unsigned fcode_forward;       /* 1 for I pictures */
    unsigned fcode_backward;      /* 0 unless B (not supported) */
    unsigned rounding;            /* vop_rounding_type */
    unsigned intra_dc_vlc_thr;    /* the coded 3-bit index */
    unsigned quarter_sample, quant_type;
    unsigned time_increment, time_increment_bits;
    unsigned gob_mbs, gobs;       /* short header: macroblocks per GOB, GOBs */
    struct n5mp4v_frame reference, current;
};
enum n5mp4v_result {
    N5MP4V_OK, N5MP4V_INVALID = -1, N5MP4V_BUSY = -2, N5MP4V_TIMEOUT = -4
};
/* Snapshot taken by the interrupt handler (sub-unit status words as seen
 * before they were cleared) and after each decode; never reads MMIO. */
struct n5mp4v_status {
    int result;
    unsigned attempts, irqs, bytes, header_bits, skip_bytes, skip_bits;
    uint32_t top, vld, block, dma, irq_pending, irq_enabled, select;
    uint32_t params, quant, time;  /* 10010, 10014, 1009c as written */
    unsigned lost_irqs;            /* timeouts whose picture had finished (DMA status bit 1) */
    /* the last timeout: top, DMA, VLD and block status read before the reset */
    uint32_t timeout_top, timeout_dma, timeout_vld, timeout_block;
};
struct n5mp4v_api {
    int (*open)(void);
    int (*decode)(const struct n5mp4v_picture *picture);
    void (*close)(void);
    void (*get_status)(struct n5mp4v_status *status);
};
extern const struct n5mp4v_api nano5g_mp4v_api;
/* Engine selection (0x3e000004 bit 0) is shared with the AVC driver:
 * each open refuses while the other driver is open. */
int nano5g_mp4v_is_open(void);
int nano5g_avc_is_open(void);
#endif
