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
/* Constructor intentionally leaves dimensions and model
 * storage untouched; the original configures those before first encoding. */
CameraRateControl *n5g_rate_initialize(CameraRateControl *r)
{
    r->mode=0;
    r->encoded=r->analyzed=0;
    r->key_interval=30;
    r->previous_type=r->picture_type=2;
    r->bitrate=1500000.0;
    r->fps=30.0;
    r->frame_limit=r->delay_frames=0;
    r->complexity=0.0;
    r->qp=r->previous_qp=r->initial_qp=23;
    r->average_qp=23.0;
    r->buffer_error=r->last_error=0;
    r->force_intra=r->previous_intra=r->current_intra=0;
    r->effect=0;
    return r;
}

/* mode is passed but is not used by the original. */
void n5g_rate_model_initialize(CameraRateModel *m, unsigned mode,
                                  double bitrate, double fps, uint32_t limit)
{
    (void)mode;
    m->total_cost=m->window_cost=m->mean_cost=m->window_mean=0.0;
    m->target_bits=bitrate/fps;
    m->frames=m->rejected=m->window_rejected=m->scene_changes=0;
    m->window_frames=-1;
    m->scene_change_ratio=0.0;
    m->frame_limit=limit;
    m->field4c=m->field50=0;
}

/* Rate mode 2 uses look-ahead, with a 17-entry estimator;
 * other modes use a 20-entry estimator. The camera delay queue itself is six. */
void n5g_rate_configure(CameraRateControl *r, const CameraRateConfig *c)
{
    r->mode=c->mode;
    r->key_interval=c->key_interval;
    r->width=c->width; r->height=c->height;
    r->bitrate=c->bitrate; r->fps=c->fps;
    r->frame_limit=c->frame_limit;
    r->delay_frames=6;
    r->effect=c->effect;
    n5g_rate_model_initialize(&r->model,r->mode,r->bitrate,r->fps,r->frame_limit);
    r->lookahead.current=r->lookahead.estimate=r->lookahead.previous=0;
    r->lookahead.scene_change=0;
    r->lookahead.newest_sample=r->lookahead.cached_frame=r->lookahead.newest_secondary=-1;
    r->lookahead.immediate=1;
    r->lookahead.depth=20;
}

uint32_t n5g_rate_picture_type(void *object)
{ return ((CameraRateControl *)object)->picture_type; }

/* Truncate bitrate BEFORE dividing by fps, then truncate
 * again; replacing these two conversions with one changes the integer budget.
 * Counts are advanced by the caller after updating the running QP average. */
void n5g_rate_account_bits(CameraRateControl *r, uint32_t bits)
{
    int32_t budget=(int32_t)((double)(int32_t)r->bitrate/r->fps);
    r->last_error=(int32_t)(bits-(uint32_t)budget);
    r->buffer_error=(int32_t)((uint32_t)r->buffer_error+(uint32_t)r->last_error);
    r->previous_type=r->picture_type;
    r->previous_intra=r->current_intra;
    r->previous_qp=r->qp;
    r->average_qp=((double)r->encoded*r->average_qp+(double)r->qp)/(double)(r->encoded+1);
    r->force_intra=0;
}

/* Accumulate a bits*scale/complexity model only when the
 * complexity exceeds ten. Rejected samples do not enter either mean. */
void n5g_rate_model_update(CameraRateModel *m, double scale, double complexity,
                              double bits, int update)
{
    m->frames++; m->window_frames++;
    if (complexity>10.0 && update) {
        double sample=(bits*scale)/complexity;
        m->total_cost+=sample;
        if (m->frames>m->rejected) m->mean_cost=m->total_cost/(double)(m->frames-m->rejected);
        if (m->window_frames>0) {
            m->window_cost+=sample;
            if (m->window_frames>m->window_rejected)
                m->window_mean=m->window_cost/(double)(m->window_frames-m->window_rejected);
        }
    } else if (complexity>=0.0) {
        m->rejected++; m->window_rejected++;
    }
}

/* Original callers initialize the model before estimating;
 * keep the original division behavior rather than inventing a zero-frame fallback. */
double n5g_rate_model_estimate(CameraRateModel *m, double complexity, double error_ratio)
{
    double target=((double)(m->frames+1)*m->target_bits)/(double)m->frames;
    double scale=m->mean_cost/target;
    if (error_ratio>0.01 && m->mean_cost*1.5<m->window_mean) m->scene_changes++;
    return complexity*scale;
}

void n5g_rate_model_new_window(CameraRateModel *m)
{
    m->window_mean=m->window_cost=0.0;
    if (m->window_frames>0) m->scene_change_ratio=(double)m->scene_changes/(double)m->window_frames;
    m->scene_changes=0;
    m->window_frames=-1;
    m->window_rejected=0;
}

/* Quantizer-scale change limit, constant bits
 * 3ff83b81b64e0547. Wider bounds allow recovery outside the .95..1.05 band. */
double n5g_rate_limit_scale(double proposed, double previous, double error_ratio)
{
    const double factor=0x1.83b81b64e0547p+0;
    double lower=previous/factor,upper=previous*factor;
    if (error_ratio>1.05) upper*=factor;
    else if (error_ratio<0.95) lower/=factor;
    if (proposed<lower) return lower;
    if (proposed>upper) return upper;
    return proposed;
}

/* The caller supplies an eight-bit H.264 QP. */
double n5g_rate_qp_to_scale(uint8_t qp)
{
    return n5g_math_pow(2.0, ((double)qp - 12.0) / 6.0) * 0.85;
}

/* Preserve the original natural-log conversion order. */
double n5g_rate_scale_to_qp(double scale)
{
    return (n5g_math_log(scale / 0.85) * 6.0) / n5g_math_log(2.0) + 12.0;
}

/* Stream 1 gathers analysis statistics at fixed QP 25;
 * stream 0 applies the complexity model, accumulated bit-budget error and
 * running-average QP ceiling. Frame zero has its own initial-QP path.
 * Preconditions inherited from the iPod OS: key_interval/fps/bitrate are positive,
 * average_qp is in 0..51, and look-ahead/model state has been initialized. */
uint32_t n5g_rate_qp(void *object, uint32_t stream, uint32_t frame,
                          uint32_t *maximum, uint32_t *minimum)
{
    /* Byte table at indexed by truncated average QP. */
    static const uint8_t headroom[52] = {
        22,21,20,19,18,17,16,15,14,13,12,11,10,9,8,8,
        8,8,8,8,7,6,5,4,4,4,4,4,4,4,3,3,
        3,2,2,2,2,2,2,2,2,2,2,2,7,6,5,4,3,2,1,0
    };
    CameraRateControl *r = object;
    uint32_t count = 0;
    if (r->mode == 2) {
        count = r->analyzed - r->encoded;
        if (count > r->delay_frames) count = r->delay_frames;
    }
    if (!frame) {
        r->picture_type = 2;
        r->qp = r->initial_qp;
        r->current_intra = 1;
        if (r->mode == 2 && stream == 0)
            r->complexity = n5g_rate_lookahead_estimate(&r->lookahead, 0, count, 1);
        *maximum = 51;
        *minimum = 1;
        return r->initial_qp;
    }
    r->picture_type = frame % r->key_interval == 0 ? 2 : 1;
    if (stream == 1) {
        r->picture_type = 1;
        *maximum = *minimum = 25;
        return 25;
    }

    double target = ((double)(r->encoded + 1) * r->bitrate) / r->fps;
    double error_ratio = (double)r->buffer_error / target;
    n5g_rate_lookahead_advance(&r->lookahead, frame);
    if (r->mode == 2)
        r->complexity = n5g_rate_lookahead_estimate(&r->lookahead, frame, count,
                                                     r->picture_type == 2);
    r->current_intra = r->picture_type == 2;
    if (r->lookahead.scene_change && r->picture_type == 1) {
        r->current_intra = r->force_intra = 1;
        if ((frame + 1) % r->key_interval != 0) r->picture_type = 2;
    }

    double scale;
    int limit_change = 0;
    if (r->picture_type == 2 || r->current_intra) {
        scale = n5g_rate_model_estimate(&r->model, r->complexity, error_ratio) / 1.4;
        n5g_rate_model_new_window(&r->model);
    } else {
        if (r->previous_intra)
            scale = n5g_rate_qp_to_scale((uint8_t)(r->previous_qp + 2));
        else {
            scale = n5g_rate_model_estimate(&r->model, r->complexity, error_ratio);
            limit_change = 1;
        }
        if (r->force_intra) n5g_rate_model_new_window(&r->model);
    }
    if (scale < 0.85) scale = 0.85;

    double denominator = r->bitrate * 2.0;
    double age = n5g_math_sqrt((double)(r->encoded / 25)); /* Integer division first. */
    if (age > 1.0) denominator *= age;
    double factor = 1.0 + (double)r->buffer_error / denominator;
    if (factor < 0.5) factor = 0.5;
    if (factor > 2.0) factor = 2.0;
    if (r->effect == 0 && factor > 1.2) factor = 1.2;
    scale *= factor;
    if (limit_change) {
        double previous = r->previous_qp;
        if (r->previous_intra) previous += 0x1.74cecc814d728p+1;
        scale = n5g_rate_limit_scale(scale,
            n5g_rate_qp_to_scale((uint8_t)(uint32_t)previous), factor);
    }

    double qp = n5g_rate_scale_to_qp(scale);
    double ceiling = r->average_qp + headroom[(uint32_t)r->average_qp];
    if (ceiling < 48.0 && qp > ceiling) {
        if (factor < 1.3) qp = ceiling;
        else if (factor < 2.0)
            qp = (((factor + 1.0) - 1.3) * qp + ((4.0 - factor) + 1.3) * ceiling) / 5.0;
    }
    uint32_t chosen = (uint32_t)(qp + 0.5);
    uint32_t floor = r->average_qp > 21.0 ? 12 : 2;
    if (chosen < floor) chosen = floor;
    if (chosen > 51) chosen = 51;
    r->qp = (uint8_t)chosen;
    *maximum = 51;
    *minimum = 0;
    return chosen;
}

/* Consume encoder statistics after a frame. The original
 * sums words beginning at +20 for `slices` entries; the current hardware caller
 * supplies one slice. The sum is NOT the slice_cost field at +1c. */
void n5g_rate_observe(void *object, uint32_t stream,
                           CameraRateObservation *observation, uint32_t frame)
{
    CameraRateControl *r = object;
    uint32_t columns = r->width / 16 + (r->width % 16 != 0);
    uint32_t rows = r->height / 16 + (r->height % 16 != 0);
    double blocks = (double)(columns * rows);
    uint32_t sum = 0;
    const uint32_t *words = (const uint32_t *)observation;
    for (uint32_t i = 0; i < observation->slices; ++i) sum += words[8 + i];
    uint32_t metric = (uint32_t)((double)sum / blocks);
    double fraction = (double)observation->partition0 / blocks;
    uint32_t bits = observation->bytes << 3;

    if (stream == 0) {
        if (r->mode != 2)
            n5g_rate_lookahead_observe(&r->lookahead, metric, fraction, frame);
        n5g_rate_account_bits(r, bits);
        if (r->mode == 1)
            r->complexity = n5g_rate_lookahead_estimate(&r->lookahead, frame, 0,
                                                         r->picture_type == 2);
        n5g_rate_model_update(&r->model, n5g_rate_qp_to_scale(r->qp),
                                  r->complexity, (double)bits, 1);
        r->encoded++;
    } else if (stream == 1) {
        n5g_rate_lookahead_observe(&r->lookahead, metric, fraction, frame);
        r->analyzed++;
    }
}
