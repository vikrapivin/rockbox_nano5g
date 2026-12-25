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

#ifndef NANOVIDEO_HARDWARE_H
#define NANOVIDEO_HARDWARE_H
#include <stdint.h>
struct AVCodecContext;
struct AVFrame;
struct AVPacket;
/* Whole-picture backends can replace the codec send/receive pair. Slice
 * backends and software forward these calls to libavcodec unchanged. */
int nv_hardware_send(struct AVCodecContext *, const struct AVPacket *);
int nv_hardware_receive(struct AVCodecContext *, struct AVFrame *);
/* Borrowed until the next decoder operation. NV12 chroma has byte step 2. */
int nv_hardware_image(struct AVCodecContext *, struct AVFrame *,
                      const uint8_t *planes[3], int strides[3]);
void nv_hardware_materialize(struct AVCodecContext *, struct AVFrame *);
void nv_hardware_enable(int enabled);
void nv_hardware_report(struct AVCodecContext *, char *, unsigned);
void nv_hardware_attach(struct AVCodecContext *);
void nv_hardware_reset(struct AVCodecContext *);
void nv_hardware_close(struct AVCodecContext *);
const char *nv_hardware_name(struct AVCodecContext *);
/* Optional H.264 tools the hardware path may accept, beyond progressive
 * single-slice Baseline I/P. Applies when opening the next video. */
enum {
    NVHW_CABAC = 1, NVHW_SLICES = 2, NVHW_B = 4, NVHW_WEIGHTED = 8,
    NVHW_8X8 = 16, NVHW_SCALING = 32, NVHW_LARGE = 64, NVHW_ALL = 127,
    NVHW_WIDE = 128,       /* beyond N5AVC_MAX_* up to the engine limit (device: 1280x720 exact) */
    /* MPEG-4 Part 2 / H.263 engine: reported in features_seen, never gated */
    NVHW_QPEL = 512, NVHW_RESYNC = 1024, NVHW_SHORT_HEADER = 2048
};
/* Software also decodes each picture class until it has matched once. */
struct nv_hw_stats {
    unsigned submitted, hardware_pictures, compared, mismatches, features_seen;
    unsigned resyncs; /* late fallbacks that skipped to the next IDR */
    unsigned weight128; /* hardware P slices with an explicit weight of +128 */
    int first_mismatch; /* picture index in decode order, -1 if none */
    unsigned picture_redos, picture_redos_ok; /* H.264: pictures decoded again after a later slice's error */
    char redo_pictures[48];  /* their indices in decode order, the first few */
    unsigned inexact;   /* MPEG-4/H.263: pictures that differed by <= the tolerance */
    unsigned max_diff;  /* MPEG-4/H.263: largest pixel difference seen in a comparison */
    char mismatch[96], fallback[48];
};
/* Zero-copy display (the iPod OS shows the decoder's own picture and
 * keeps it referenced until the next one is shown). A hold keeps the slot of
 * a finished hardware picture out of the decoder's reuse, also across a
 * fallback or seek, until it is released; close frees every slot, so the
 * display must have finished with them by then. Pictures being compared
 * with software, or with a cropped top/left edge, are not offered.
 * Returns 1 (held; with hold=0 only looked up), 0 if this picture is not a
 * hardware picture to show in place, -1 if the hold budget (pictures held
 * for presentation, sized at open) is used up: show or drop one first. */
struct nv_hw_picture { const uint8_t *luma, *chroma; unsigned pitch; int handle; };
int nv_hardware_hold(struct AVCodecContext *, struct AVFrame *, struct nv_hw_picture *, int hold);
void nv_hardware_retain(struct AVCodecContext *, int handle); /* one more hold, no budget */
/* Size the pool for holds (default on); applies when the next stream opens. */
void nv_hardware_zero_copy(int enabled);
void nv_hardware_release(struct AVCodecContext *, int handle);
/* Pool: slots allocated at open for DPB + presentation, bytes per slot. */
struct nv_hw_pool { unsigned slots, slot_bytes, decode_slots, hold_limit, holds_peak, hold_refusals; };
#endif
