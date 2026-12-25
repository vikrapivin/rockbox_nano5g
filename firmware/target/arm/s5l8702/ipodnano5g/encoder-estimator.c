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

#include "encoder-rate.h"
#include "encoder-math.h"
/* Nonzero depth is a caller precondition. */
uint32_t n5g_rate_lookahead_index(const CameraLookahead *l, uint32_t frame)
{
    return frame % l->depth;
}

/* Convert the per-macroblock statistic to complexity;
 * store the partition fraction separately for scene-change detection. */
void n5g_rate_lookahead_observe(void *object, uint32_t metric,
                                  double fraction, uint32_t frame)
{
    CameraLookahead *l = object;
    double complexity = n5g_math_pow((double)metric, 0.8);
    if (complexity <= 10.0) complexity = 10.0;
    CameraLookaheadSample *s = &l->samples[n5g_rate_lookahead_index(l, frame)];
    s->complexity = complexity;
    s->partition_fraction = fraction;
    if (l->newest_sample < (int32_t)frame) l->newest_sample = (int32_t)frame;
}

/* Detect a high-to-low partition transition, or a change
 * in the optional secondary stream. The inspected recording path initializes
 * newest_secondary to -1; this function preserves that optional branch. */
void n5g_rate_lookahead_advance(void *object, uint32_t frame)
{
    CameraLookahead *l = object;
    double fraction = 0.0;
    l->scene_change = 0;
    if (l->newest_sample >= (int32_t)frame)
        fraction = l->samples[n5g_rate_lookahead_index(l, frame)].partition_fraction;
    if (fraction > 0.8 && l->newest_sample != (int32_t)frame &&
        l->samples[n5g_rate_lookahead_index(l, frame + 1)].partition_fraction <= 0.7) {
        l->scene_change = 1;
        return;
    }
    if (l->newest_secondary < (int32_t)frame || !frame) return;
    double current = l->secondary[n5g_rate_lookahead_index(l, frame)].value;
    double previous = l->secondary[n5g_rate_lookahead_index(l, frame - 1)].value;
    if (current == previous) return;
    l->scene_change = l->newest_sample < (int32_t)frame || fraction > 0.65;
}

/* Cache by frame number. Immediate mode smooths the latest
 * observed sample. Delayed mode combines up to ten future samples and five to
 * ten past samples; each complexity is truncated BEFORE applying its weight.
 * count and newest_sample must describe available samples in the circular
 * store. The original uses unsigned arithmetic for its look-ahead horizon. */
double n5g_rate_lookahead_estimate(void *object, uint32_t frame,
                                     uint32_t count, unsigned intra)
{
    /* The iPod OS double table. */
    static const double weights[10] = {0.5,0.35,0.25,0.15,0.1,0.08,0.05,0.035,0.025,0.015};
    CameraLookahead *l = object;
    if ((uint32_t)l->cached_frame == frame) return l->estimate;
    l->cached_frame = (int32_t)frame;
    if (l->immediate) {
        uint32_t latest = frame;
        if ((uint32_t)l->newest_sample > latest) latest = (uint32_t)l->newest_sample;
        l->current = l->samples[n5g_rate_lookahead_index(l, latest)].complexity;
        double value = l->current;
        if (l->previous > 0.0) {
            if (l->previous != l->current &&
                l->previous / n5g_math_abs(l->previous - l->current) < 7.0)
                value = (l->previous + l->current) * 0.5;
            else
                value = (l->previous * 7.0 + l->current) * 0.125;
        }
        l->previous = l->estimate = value;
        return value;
    }

    uint32_t horizon = count - 1;
    uint32_t available = (uint32_t)l->newest_sample - frame;
    if (available < horizon) horizon = available;
    uint32_t past_count = horizon < 5 ? 5 : horizon;
    if (past_count > 10) past_count = 10;
    uint32_t future_count = horizon < 10 ? horizon : 10;
    double past_sum = 0.0, future_sum = 0.0;
    double past_weight = 0.0, future_weight = 0.0;
    if (frame) {
        for (uint32_t i = 0; i < past_count; ++i) {
            uint32_t number = frame - i - 1;
            if ((int32_t)number < 0) continue;
            uint32_t sample = (uint32_t)l->samples[n5g_rate_lookahead_index(l, number)].complexity;
            past_sum += (double)sample * weights[i];
            past_weight += weights[i];
        }
    }
    for (uint32_t i = 0; i < future_count; ++i) {
        uint32_t number = frame + i + 1;
        uint32_t sample = (uint32_t)l->samples[n5g_rate_lookahead_index(l, number)].complexity;
        future_sum += (double)sample * weights[i];
        future_weight += weights[i];
    }
    double past = past_weight > 0.0 ? past_sum / past_weight : 0.0;
    double future = future_weight > 0.0 ? future_sum / future_weight : 0.0;
    uint32_t current = (uint32_t)l->samples[n5g_rate_lookahead_index(l, frame)].complexity;
    double mean = current;
    if (past_weight > 0.0 || future_weight > 0.0)
        mean = ((past_sum + future_sum) + (double)current) / ((past_weight + future_weight) + 1.0);
    if ((intra || l->scene_change) && future > 0.0)
        l->estimate = future;
    else if (future > 0.0 && n5g_math_abs(future - past) / mean > 0.15) {
        double closest = n5g_math_abs(future - mean) < n5g_math_abs(past - mean) ? future : past;
        l->estimate = ((double)current + closest) * 0.5;
    } else
        l->estimate = mean;
    return l->estimate;
}
