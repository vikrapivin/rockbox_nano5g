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
/* Register and rate-control behavior independently reconstructed from the iPod OS. */

#ifndef N5G_CAMERA_RATE_CONTROL_H
#define N5G_CAMERA_RATE_CONTROL_H
#include <stdint.h>
#include <stddef.h>


typedef struct {
    double complexity, partition_fraction;
} CameraLookaheadSample;
typedef struct {
    double value, reserved1, reserved2;
} CameraLookaheadSecondary;
typedef struct {
    CameraLookaheadSample *samples;
    CameraLookaheadSecondary *secondary;
    uint32_t depth;
    int32_t newest_sample, cached_frame, newest_secondary;
    double current, estimate, previous;
    uint8_t scene_change, immediate, padding[6];
} CameraLookahead;


uint32_t n5g_rate_lookahead_index(const CameraLookahead *, uint32_t frame);
void n5g_rate_lookahead_advance(void *, uint32_t frame);
double n5g_rate_lookahead_estimate(void *, uint32_t frame, uint32_t count, unsigned intra);
void n5g_rate_lookahead_observe(void *, uint32_t metric, double fraction, uint32_t frame);


typedef struct {
    uint32_t bytes, ring_offset, reserved08, slices, reserved10, reserved14;
    uint32_t slice_bytes, slice_cost, slice_aux, status, reserved28;
    uint32_t partition0, partition1, other_macroblocks;
} CameraRateObservation;

typedef struct {
    uint8_t mode, pad01[3];
    uint32_t key_interval, width, height;
    double bitrate, fps;
    uint32_t frame_limit, effect;
} CameraRateConfig;
_Static_assert(sizeof(CameraRateConfig)==0x28,"rate config ABI");

extern uint32_t n5g_rate_qp(void *, uint32_t stream, uint32_t frame,
                               uint32_t *maximum, uint32_t *minimum);
extern uint32_t n5g_rate_picture_type(void *);
extern void n5g_rate_observe(void *, uint32_t stream,
                                 CameraRateObservation *, uint32_t frame);

/* Model embedded at rate-control +60. Tail padding is deliberately preserved. */
typedef struct {
    double total_cost, window_cost, mean_cost, window_mean, target_bits;
    int32_t frames, rejected, window_frames, window_rejected, scene_changes;
    uint32_t pad3c;
    double scene_change_ratio;
    uint32_t frame_limit, field4c, field50, pad54;
} CameraRateModel;
_Static_assert(sizeof(CameraRateModel)==0x58,"rate model ABI");
typedef struct {
    uint8_t mode, pad01[3];
    uint32_t key_interval, width, height, encoded, analyzed;
    uint32_t previous_type, picture_type;
    double bitrate, fps;
    uint32_t frame_limit, delay_frames;
    double complexity, average_qp;
    uint8_t qp, previous_qp, initial_qp, pad4b;
    int32_t buffer_error, last_error;
    uint8_t force_intra, previous_intra, current_intra, pad57;
    uint32_t effect, pad5c;
    CameraRateModel model;
    CameraLookahead lookahead;
} CameraRateControl;
_Static_assert(offsetof(CameraRateControl,model)==0x60,"rate model offset");
_Static_assert(offsetof(CameraRateControl,lookahead)==0xb8,"lookahead offset");
_Static_assert(sizeof(CameraRateControl)==0xf0,"rate control ABI");

CameraRateControl *n5g_rate_initialize(CameraRateControl *);
void n5g_rate_model_initialize(CameraRateModel *, unsigned mode,
                                  double bitrate, double fps, uint32_t frame_limit);
void n5g_rate_configure(CameraRateControl *, const CameraRateConfig *);
void n5g_rate_account_bits(CameraRateControl *, uint32_t bits);
void n5g_rate_model_update(CameraRateModel *, double scale, double complexity,
                              double bits, int update);
double n5g_rate_model_estimate(CameraRateModel *, double complexity, double error_ratio);
void n5g_rate_model_new_window(CameraRateModel *);
double n5g_rate_limit_scale(double proposed, double previous, double error_ratio);
double n5g_rate_qp_to_scale(uint8_t qp);
double n5g_rate_scale_to_qp(double scale);
#endif
