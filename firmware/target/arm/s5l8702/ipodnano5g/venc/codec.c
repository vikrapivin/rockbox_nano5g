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
/* Original control program for the core inside the nano 5G video encoder. */

/* H.264 control program for the encoder's embedded core: parameter sets, slice headers, the CAVLC
 * macroblock layer, the CABAC macroblock loop, slice statistics and rate control, driving the engines
 * with the encoder's engine protocol.
 * Bitstream syntax: ITU-T H.264 7.3 (SPS 7.3.2.1.1, PPS 7.3.2.2, slice header 7.3.3, macroblock layer 7.3.5). */
#include "hw.h"
#include "writer.h"
#include "codec.h"

#define PIC_I   0
#define PIC_P   1
#define PIC_IDR 2
#define STREAMS 9               /* the command word accepts stream indices 0..8 */

/* Stream parameters set by the header command and kept per stream between frames. */
struct stream {
    int32_t w, h, pw, ph, mbw, mbh, mbs;
    int32_t profile, level, cabac, cabac_idc, period, h810;
    int32_t ref_base, ref_en, max_refs_m1, init_qp;
    int32_t rc_a, rc_engine, force_engine;
    int32_t frame_count, frame_num;
};

/* Rate-control state, kept per stream. */
struct rate {
    int32_t level, banked, shortfall, ceiling, floor;
    uint32_t i_target, p_target, i_bpmb, p_bpmb, p_since_i, h910, size;
    uint32_t i_weight, p_weight, thr_a, thr_b, stat, stat2;
    int32_t margin, qp_max, qp_min;
};

/* One macroblock record (block 0x200000) as decoded. */
struct mbrec {
    uint32_t type, intra, cls, ipred, cpred, skip, cbp;
    int32_t qpd;
    uint32_t mv[8];             /* x/y pairs of up to four partitions */
};

static struct stream S;         /* current stream */
static struct stream slots[STREAMS];
static struct rate R;
static struct rate rate_slots[STREAMS];
static struct mbrec M;

static struct {                 /* per-frame values from the host, and shared state */
    int32_t slice_qp, refs_m1, ref_count, force_type_en, forced_type;
    uint32_t slice_mode, limit_mode, byte_thr, slice_limit, force_i, refresh_mask;
    int32_t bit_limit_en, bit_limit, pad_en, pad_bits;
    uint32_t dbk_idc, alpha, beta;          /* host 314 fields as written: 2, 5 and 5 bits */
    uint32_t stats_en, stats_addr, vec_en, vec_addr;
    int32_t crop, crop_x, crop_y;
    uint32_t run_val, run_prev, intra_cnt, inter_cnt;
} P;

static struct {
    uint32_t bypass, stream, tiled;
    int32_t frame_type, slice_type;
    uint32_t is_p, has_refs, refresh, over_limit, slice_end, last_mb;
    uint32_t skip_run, mb_addr, mb_col, mb_row, mb_in_slice, slice_count, vec_row;
    int32_t sps_bits, pps_bits, frame_bits, slice_bits, esc_slice, slice_start;
    uint32_t rate_flag, cur_bpmb, cur_weight, is_p_frame;
    int32_t cur_target;
} C;

/* Rate-control constants (picture engine +168..+184 fields). */
#define RC_STEP     8
#define RC_FLAG2    2
#define RC_C17C_HI  1
#define RC_C17C_MID 0x5a
#define RC_C17C_LO  0x30
#define RC_C170_HI  0x20
#define RC_C170_LO  0x3a
#define RC_C180_HI  0
#define RC_C180_LO  0x90
#define RC_C184_HI  100
#define RC_C184_LO  0x78
#define RC_C178_LO  0x30

/* ------------------------------------------------------------------ arithmetic (no divide instruction) */

static void copy_words(void *dst, const void *src, unsigned bytes)   /* word stores only */
{
    uint32_t *d = dst;
    const uint32_t *s = src;
    for (unsigned i = 0; i < bytes / 4; i++) d[i] = s[i];
}
#define COPY(dst, src) copy_words((dst), (src), sizeof(*(dst)))

static uint32_t udivmod(uint32_t n, uint32_t d, uint32_t *rem)
{
    uint32_t q = 0, r = 0;
    if (d) {
        for (int i = 31; i >= 0; i--) {
            r = (r << 1) | ((n >> i) & 1);
            if (r >= d) { r -= d; q |= 1u << i; }
        }
    }
    if (rem) *rem = r;
    return q;                   /* a zero divisor gives 0 */
}
static uint32_t udiv(uint32_t n, uint32_t d) { return udivmod(n, d, 0); }
static int32_t sdiv(int32_t n, int32_t d)   /* truncating, as C */
{
    uint32_t q = udiv(n < 0 ? 0u - (uint32_t)n : (uint32_t)n, d < 0 ? 0u - (uint32_t)d : (uint32_t)d);
    return (n < 0) != (d < 0) ? -(int32_t)q : (int32_t)q;
}
static int32_t smod(int32_t n, int32_t d) { return n - sdiv(n, d) * d; }

/* H.264 Qstep(qp) truncated to an integer: {0.625, 0.6875, 0.8125, 0.875, 1, 1.125} * 2^(qp/6). */
static int32_t qstep_int(int32_t qp)
{
    static const uint32_t m16[6] = { 10, 11, 13, 14, 16, 18 };   /* sixteenths; words, not bytes */
    uint32_t rem, quot = udivmod((uint32_t)qp, 6, &rem);
    return (int32_t)((m16[rem] << quot) >> 4);
}

/* ------------------------------------------------------------------ rate control */

static void rate_regs(void)
{
    PE(0x15c) = C.cur_bpmb | (R.i_weight << 16);
    PE(0x168) = (RC_STEP << 28) | (R.stat << 16) | R.stat2;
    PE(0x16c) = R.thr_b | (R.thr_a << 16);
    PE(0x170) = RC_C170_LO | (RC_C170_HI << 16);
    PE(0x178) = (RC_FLAG2 << 8) | (C.rate_flag << 7) | RC_C178_LO;
    PE(0x17c) = (RC_C17C_HI << 16) | (RC_C17C_MID << 8) | RC_C17C_LO;
    PE(0x180) = RC_C180_LO | (RC_C180_HI << 8);
    PE(0x184) = RC_C184_LO | (RC_C184_HI << 8);
    PE(0x150) = R.h910;
}

/* Header time: defaults and the QP window from host 90c. */
static void rate_defaults(void)
{
    C.rate_flag = 1;
    R.thr_a = 100; R.thr_b = 0x32;
    R.stat = 0x46; R.stat2 = 0x46;
    R.h910 = HOST(H_RATE_C);
    R.qp_max = (int32_t)((HOST(H_QPWIN) & 0x3fff) >> 8);
    R.qp_min = (int32_t)(HOST(H_QPWIN) & 0x3f);
    rate_regs();
}

/* Header time: frame targets from host 904 (frame rate) and 908 (bit rate), buffer size and level. */
static void rate_targets(void)
{
    uint32_t h904 = HOST(H_RATE_A), h908, h910;
    PE(0x144) = h904;
    h908 = HOST(H_RATE_B); PE(0x148) = h908;
    h910 = HOST(H_RATE_C); R.h910 = h910; PE(0x150) = h910;

    uint32_t period1 = (uint32_t)S.period + 1;
    uint32_t q1 = udiv(h908, 0x73);
    uint32_t q1_scaled = q1 * 0xa0u;
    if (!q1_scaled) q1_scaled = 1;
    uint32_t q2 = udiv(h908, h904);
    if (q2 < 1) q2 = 1;
    uint32_t q2_period = q2 * period1;
    uint32_t q3 = udiv(h908, h904 << 3);

    R.p_weight = 9; R.i_weight = 6;
    uint32_t a = udiv(0x3cu * q1 * (period1 - 1), q1_scaled);
    R.i_target = udiv(q2_period, a + 1);
    R.i_bpmb = R.i_target < q3 ? (uint32_t)sdiv((int32_t)q3, S.mbs) : udiv(R.i_target, (uint32_t)S.mbs);
    uint32_t num, den;
    if (period1 == 1) { den = 9; num = 6 * R.i_target; }
    else { num = q2_period - R.i_target; den = period1 - 1; }
    R.p_target = udiv(num, den);
    R.p_bpmb = R.p_target < q3 ? (uint32_t)sdiv((int32_t)q3, S.mbs) : udiv(R.p_target, (uint32_t)S.mbs);

    R.margin = (int32_t)q2 >= 0x87a24 ? 4 : 0x18 - sdiv((int32_t)(q2 * 0x24u), 1000000);

    int32_t n = sdiv((int32_t)q2, S.mbs) >> 2, i = 0;
    while (i < n) {              /* integer root of the triangular number */
        n -= i;
        if (n <= 0) break;
        i++;
    }
    if (i <= 1) i = 1;

    R.size = period1 * (uint32_t)((int32_t)q2 >> 1) + ((q2 * R.h910) >> 5);
    int32_t k = sdiv(0x78, i);
    if (k <= 1) k = 1;
    else if (k > 0x1f) k = 0x1f;
    R.level = (int32_t)(udiv((R.size * (uint32_t)k) << 3, 0x1d1) >> 1);
    R.floor = (int32_t)R.p_target;
    R.ceiling = (int32_t)(R.p_target * 3);
    R.shortfall = 0;
    PE(0x164) = R.size;
    PE(0x160) = (uint32_t)R.level;
    C.is_p_frame = 0;
    R.banked = 0;
}

static void rate_load(uint32_t stream)
{
    COPY(&R, &rate_slots[stream]);
    R.stat2 = R.stat;            /* the second threshold is restored from the first */
    PE(0x168) = (RC_STEP << 28) | (R.stat << 16) | R.stat2;
    PE(0x16c) = R.thr_b | (R.thr_a << 16);
    PE(0x170) = RC_C170_LO | (RC_C170_HI << 16);
    PE(0x17c) = (RC_C17C_HI << 16) | (RC_C17C_MID << 8) | RC_C17C_LO;
    PE(0x164) = R.size;
    PE(0x160) = (uint32_t)R.level;
}

/* Frame start: targets of the frame type, slice QP into the window, window and flag words. */
static void rate_frame(void)
{
    uint32_t qp_lo = HOST(H_QPWIN) & 0x3f;
    if (S.rc_a) {
        if (C.frame_type == PIC_I || C.frame_type == PIC_IDR) {
            C.cur_bpmb = R.i_bpmb; C.cur_target = (int32_t)R.i_target; C.cur_weight = R.i_weight;
            C.is_p_frame = 0; R.p_since_i = 0;
        } else if (C.frame_type == PIC_P) {
            C.cur_bpmb = R.p_bpmb; C.cur_target = (int32_t)R.p_target; C.cur_weight = R.p_weight;
            C.is_p_frame = 1; R.p_since_i++;
        }
        if (S.frame_count > 0) {             /* the engine's QP of the last frame, into the window */
            int32_t v = (int32_t)(PE(0x140) & 0x3f);
            if (R.qp_min >= v) v = R.qp_min;
            else if (R.qp_max < v) v = R.qp_max;
            P.slice_qp = v;
        }
        int32_t qp = P.slice_qp, v;
        if (qp <= 5) {
            v = R.qp_max;
            if ((uint32_t)v > 4) v = 4;
        } else {
            int32_t m = R.margin;
            if (qp - 1 < m) m = qp - 1;
            v = R.qp_max;
            if ((uint32_t)m < (uint32_t)v) v = m;
        }
        if ((uint32_t)v <= qp_lo) v = (int32_t)qp_lo;
        R.qp_min = v;
        if (C.cur_bpmb >= 0x10000) C.cur_bpmb = 0xffff;
        PE(0x15c) = C.cur_bpmb | (C.cur_weight << 16);
        PE(0x14c) = (uint32_t)R.qp_min | ((uint32_t)R.qp_max << 8);
    }
    C.rate_flag = S.rc_engine && !S.force_engine;
    PE(0x168) = (RC_STEP << 28) | (R.stat << 16) | R.stat2;
    PE(0x178) = (RC_FLAG2 << 8) | (C.rate_flag << 7) | RC_C178_LO;
}

/* Frame end, rate control A: virtual buffer level from the frame's bits. */
static void rate_buffer(void)
{
    int32_t diff = C.frame_bits - C.cur_target;
    if ((C.frame_type == PIC_I || C.frame_type == PIC_IDR) && diff > 0) {
        R.banked = diff >> 3;
    } else {
        int32_t level = R.level + diff;
        if (level < 0) level = 0;
        R.level = level;
        uint32_t q = (uint32_t)(S.period >> 2);
        if (R.p_since_i >= q && R.p_since_i < 8 + q && R.banked)
            R.level = level + R.banked;
    }
    int32_t level = R.level;
    if (level < R.floor) {
        R.shortfall += R.floor - level;
        R.level = R.floor;
    } else if (level > R.ceiling && R.shortfall > 0) {
        int32_t over = level - R.ceiling;
        if (over >= R.shortfall) { R.level = level - R.shortfall; R.shortfall = 0; }
        else { R.shortfall -= over; R.level = R.ceiling; }
    }
    PE(0x160) = (uint32_t)R.level;
}

/* Frame end: the average macroblock statistic and the Qstep threshold. */
static void rate_thresholds(void)
{
    int32_t avg = sdiv((int32_t)PE(0x174), S.mbs);
    if (avg <= 0x10) avg = 0x10;
    uint32_t stat = avg >= 0x400 ? 0x3ff : (uint32_t)avg;
    R.stat = R.stat2 = stat;
    if (avg == 0x10) {
        R.thr_a = R.thr_b = 0x19;
    } else {
        int32_t q = qstep_int(P.slice_qp);
        int32_t thr = q ? sdiv(0x3000, q << 1) : 0x1ff;   /* QP 0..3: Qstep below 1 */
        if (thr <= 0) thr = 0;
        else if (thr >= 0x200) thr = 0x1ff;
        R.thr_a = R.thr_b = (uint32_t)thr;
    }
    PE(0x168) = (RC_STEP << 28) | (R.stat << 16) | R.stat2;
    PE(0x16c) = R.thr_b | (R.thr_a << 16);
}

/* ------------------------------------------------------------------ command 1 */

static void nal_start(uint32_t nal_byte)
{
    BS(0x00) = 4;                    /* raw-bit mode */
    BS(0x44) = 0;
    BS(0x78) = 0;
    bs_bits(1, 32);                  /* 00 00 00 01 */
    bs_bits(nal_byte, 8);
}

static void write_sps(void)
{
    nal_start(0x67);
    if (S.profile == 0) bs_bits(0x4200, 16);      /* profile_idc 66/77/100, constraint flags 0 */
    else if (S.profile == 1) bs_bits(0x4d00, 16);
    else if (S.profile == 2) bs_bits(0x6400, 16);
    bs_bits((uint32_t)S.level, 8);
    bs_bits(1, 1);                                /* seq_parameter_set_id ue(0) */
    if (S.profile == 2) bs_bits(0x2c, 7);         /* chroma_format_idc 1, bit depths 0, two flags 0 */
    bs_bits(0x6b, 10);                            /* log2_max_frame_num_minus4 ue(12), pic_order_cnt_type ue(2) */
    bs_ue((uint32_t)S.max_refs_m1 + 1);           /* max_num_ref_frames */
    bs_bits(0, 1);                                /* gaps_in_frame_num_value_allowed_flag */
    bs_ue((uint32_t)S.mbw - 1);
    bs_ue((uint32_t)S.mbh - 1);
    bs_bits(3, 2);                                /* frame_mbs_only_flag, direct_8x8_inference_flag */
    if (P.crop) {
        bs_bits(1, 1);
        bs_bits(1, 1); bs_ue((uint32_t)P.crop_x);   /* left 0, right */
        bs_bits(1, 1); bs_ue((uint32_t)P.crop_y);   /* top 0, bottom */
    } else {
        bs_bits(0, 1);
    }
    bs_bits(0, 1);                                /* vui_parameters_present_flag */
    bs_trailing();
    C.sps_bits = (int32_t)(BS(0x44) + 8 * BS(0x78));
}

static void write_pps(void)
{
    nal_start(0x68);
    bs_bits(S.cabac ? 0x1d : 0x19, 5);           /* pps id, sps id, entropy_coding_mode, bottom_field_pic_order, slice groups */
    bs_ue((uint32_t)P.refs_m1);                   /* num_ref_idx_l0_default_active_minus1 */
    bs_bits(8, 4);                                /* l1 ue(0), weighted_pred_flag, weighted_bipred_idc */
    bs_se(S.init_qp - 26);                        /* pic_init_qp_minus26 */
    P.slice_qp = S.init_qp;
    bs_bits(0x1c, 5);                             /* pic_init_qs, chroma offset, deblocking control 1, two flags 0 */
    bs_trailing();
    C.pps_bits = (int32_t)(BS(0x44) + 8 * BS(0x78));
}

static void geometry(void)
{
    S.mbw = S.w >> 4;
    S.mbh = S.h >> 4;
    if (S.w & 0xf) { P.crop = 1; S.mbw++; P.crop_x = ((S.mbw << 4) - S.w) >> 1; }
    if (S.h & 0xf) { P.crop = 1; S.mbh++; P.crop_y = ((S.mbh << 4) - S.h) >> 1; }
    S.pw = S.mbw << 4;
    S.ph = S.mbh << 4;
    S.mbs = S.mbw * S.mbh;
}

static void select_stream(uint32_t stream) { C.stream = stream < STREAMS ? stream : 0; }

void cmd_headers(uint32_t stream)
{
    select_stream(stream);
    g_err = 0;
    P.crop = 0;
    S.frame_num = S.frame_count = 0;
    S.force_engine = 0;
    P.run_val = P.run_prev = 0;

    S.w = (int32_t)HOST(H_WIDTH);
    S.h = (int32_t)HOST(H_HEIGHT);
    S.profile = (int32_t)(HOST(H_PROFILE) & 3);
    S.level = (int32_t)(HOST(H_PROFILE) >> 2);
    S.cabac = (int32_t)(HOST(H_ENTROPY) & 1);
    S.cabac_idc = (int32_t)((HOST(H_ENTROPY) >> 2) & 3);
    S.period = (int32_t)HOST(H_PERIOD);
    S.h810 = (int32_t)HOST(0x810);
    P.force_type_en = (int32_t)(HOST(H_FORCE) & 1);
    S.ref_base = (int32_t)HOST(0x80c);
    S.ref_en = (int32_t)(HOST(H_REFS) >> 31);
    S.max_refs_m1 = P.refs_m1 = (int32_t)((HOST(H_REFS) >> 8) & 0xf);
    S.rc_a = (int32_t)((HOST(H_QP) >> 9) & 1);
    S.rc_engine = (int32_t)((HOST(H_QP) >> 8) & 1);
    S.init_qp = (int32_t)(HOST(H_QP) & 0x3f);

    PE(0x4c) = (uint32_t)S.h810;
    BS(0x30) = 0x32;                 /* writer control, emulation prevention on */
    BS(0x44) = 0; BS(0x78) = 0; BS(0xb4) = 0;
    C.sps_bits = C.pps_bits = 0;
    geometry();
    write_sps();
    write_pps();
    HOST(H_HDRLEN) = ((uint32_t)(C.sps_bits >> 3) << 16) | (uint32_t)(C.pps_bits >> 3);
    if (!C.bypass) {
        rate_defaults();
        if (S.rc_a || S.rc_engine) rate_targets();
    }
    COPY(&slots[C.stream], &S);
    if ((S.rc_a || S.rc_engine) && !C.bypass) COPY(&rate_slots[C.stream], &R);
    HOST(H_BYTES) = (uint32_t)((C.sps_bits + C.pps_bits) >> 3);
    bs_flush(1);
    if (g_err) HOST(H_STATUS) = g_err;
    HOST(H_DONE) = 1;
}

/* ------------------------------------------------------------------ command 2: frame set-up */

/* Per-frame host values. */
static void reload(void)
{
    uint32_t v = HOST(H_FORCE);
    P.force_type_en = (int32_t)(v & 1);
    P.forced_type = (int32_t)((v >> 1) & 3);
    v = HOST(H_REFS);
    S.ref_en = (int32_t)(v >> 31);
    P.ref_count = (int32_t)(v & 0xf);
    uint32_t lim = HOST(H_SLICELIM);
    P.slice_mode = HOST(H_SLICEMODE);
    P.limit_mode = HOST(H_SLICEMODE2);
    P.byte_thr = (int32_t)(lim - 0x780) < 0 ? 0 : lim - 0x780;
    P.slice_limit = lim;
    P.force_i = HOST(H_FORCE_I);
    P.refresh_mask = HOST(H_REFRESH);
    v = HOST(H_BITLIMIT);
    P.bit_limit_en = (int32_t)(v >> 31);
    P.bit_limit = (int32_t)(v & 0x7fffffff);
    v = HOST(H_MINFRAME);
    P.pad_en = (int32_t)(v >> 31);
    P.pad_bits = (int32_t)(v & 0x7fffffff);
    v = HOST(H_DEBLOCK);
    P.dbk_idc = v & 3;
    P.alpha = (v >> 7) & 0x1f;
    P.beta = (v >> 2) & 0x1f;
    v = HOST(H_STATS);
    P.stats_en = v >> 31;
    P.stats_addr = v & 0x7fffffff;
    P.vec_en = HOST(H_VECDUMP) >> 31;
    P.vec_addr = HOST(H_VECDUMP) & 0x7fffffff;
    v = HOST(H_QP);
    P.slice_qp = (int32_t)(v & 0x3f);
    S.rc_engine = (int32_t)((v >> 8) & 1);
    if (S.rc_a && !S.rc_engine) { S.force_engine = 1; S.rc_engine = 1; }
}

/* IDR at the first picture, every picture with period 0, and when frame_num passes the period; host 3d4 can force. */
static void frame_type(void)
{
    int32_t t;
    if (S.frame_count == 0 || S.period == 0) t = PIC_IDR;
    else if (S.period + 1 == S.frame_num) t = PIC_IDR;
    else t = PIC_P;
    C.frame_type = P.force_type_en ? P.forced_type : t;
    C.is_p = C.frame_type == PIC_P;
    if (C.frame_type == PIC_IDR) S.frame_num = 0;
}

static void ref_planes(void)
{
    uint32_t pw = (uint32_t)S.pw, ph = (uint32_t)S.ph, base = (uint32_t)S.ref_base, n = pw * ph;
    PE(0x88) = ((uint32_t)S.ref_en << 31) | ((uint32_t)S.max_refs_m1 << 8) | (uint32_t)P.ref_count;
    if (S.ref_en) {
        PE(0x8c) = HOST(H_REFW0); PE(0x90) = HOST(H_REFW1);
        PE(0x94) = HOST(H_REFR0); PE(0x98) = HOST(H_REFR1);
        return;
    }
    if (!C.tiled) {
        PE(0x3c) = base; PE(0x40) = base + n; PE(0x44) = base + 2 * n; PE(0x48) = base + ((n * 5) >> 1);
        return;
    }
    /* tiled layout: addresses in 8 KiB units, rows of 128 bytes */
    uint32_t addr = base >> 13, w1 = pw - 1, units = 1 + (w1 >> 7);
    for (int plane = 0; plane < 2; plane++) {
        uint32_t v = plane ? (ph >> 1) - 1 : ph - 1;
        uint32_t step = (v & 0x20) ? (1 + (v >> 6)) * units : units * ((v << 17) >> 23) + ((w1 << 17) >> 25) + 1;
        for (int j = 0; j < 2; j++) {
            PE((plane ? 0x44u : 0x3cu) + 4u * (uint32_t)j) = addr;
            addr += step;
        }
    }
}

static void frame_engines(void)
{
    C.refresh = C.over_limit = 0;
    C.mb_col = C.mb_row = C.mb_addr = C.mb_in_slice = C.slice_count = 0;
    C.vec_row = 0;
    C.esc_slice = C.frame_bits = C.slice_bits = 0;
    P.intra_cnt = P.inter_cnt = 0;

    if (S.frame_num <= 0) P.refs_m1 = 0;
    else P.refs_m1 = S.frame_num <= S.max_refs_m1 ? S.frame_num - 1 : S.max_refs_m1;
    if (P.ref_count > P.refs_m1) P.ref_count = P.refs_m1;
    C.has_refs = S.ref_en && P.ref_count > 0;
    C.last_mb = 0;

    PR(0x00) = (uint32_t)S.pw | ((uint32_t)S.ph << 11);
    PR(0x04) = C.is_p | ((uint32_t)S.profile << 4);
    PR(0x0c) = C.is_p;
    PR(0x08) = (S.frame_count & 1) ? 1u : 0x1000000u;
    PR(0x14) = 3;

    PE(0x84) = HOST(H_OPT32C);
    PE(0x140) = HOST(H_QP);
    PE(0x154) = HOST(H_OPT914);
    if (!S.rc_a) PE(0x14c) = HOST(H_QPWIN);
    PE(0x148) = HOST(H_RATE_B);
    PE(0x150) = HOST(H_RATE_C);
    PE(0x144) = HOST(H_RATE_A);
    if (C.bypass) {                  /* the host supplies the rate registers (91c..944) */
        uint32_t mask_a = ~0u, mask_b = ~0u;
        if (S.force_engine || C.frame_type == PIC_IDR) { mask_a = ~0x1000u; mask_b = ~0x80u; }
        else if (C.frame_type == PIC_I) { if (!(HOST(0x938) & 0x80) || !S.rc_engine) mask_a = ~0x1000u; }
        else if (!S.rc_engine) mask_a = ~0x1000u;
        PE(0x14c) = HOST(H_QPWIN);
        PE(0x15c) = HOST(0x91c); PE(0x160) = HOST(0x920); PE(0x164) = HOST(0x924);
        PE(0x168) = HOST(0x928) & mask_a;
        PE(0x16c) = HOST(0x92c); PE(0x170) = HOST(0x930); PE(0x174) = HOST(0x934);
        PE(0x178) = HOST(0x938) & mask_b;
        PE(0x17c) = HOST(0x93c); PE(0x180) = HOST(0x940); PE(0x184) = HOST(0x944);
    }
    if (S.force_engine) {            /* engine rate flag forced on: reported back to the host */
        PE(0x140) = PE(0x140) | 0x100;
        PE(0x154) = 0xf;
        HOST(H_QP) = PE(0x140);
        HOST(H_OPT914) = PE(0x154);
    }

    BS(0x14) = (uint32_t)S.pw | ((uint32_t)S.ph << 16);
    BS(0x58) = (uint32_t)S.mbs;
    BS(0x70) = (uint32_t)P.ref_count;
    PE(0x190) = HOST(H_SCRATCH);
    PE(0x30) = HOST(H_INPUT0);
    PE(0x34) = HOST(H_INPUT1);
    ref_planes();
    BS(0x10) = BS(0x10) & ~7u;
    BS(0x00) = 1;                    /* frame start */
    BS(0x08) = S.cabac ? 0x80 : 4;   /* entropy mode */
}

/* ------------------------------------------------------------------ slices */

/* With slice mode on: bit n of host 328 makes slice n an I slice (not in IDR pictures); over the host 3cc bit
 * limit a slice keeps the picture type and a P slice refreshes; bit n of host 344 refreshes P slice n.  Shifts
 * by 32 or more give 0, as a register shift does. */
static void slice_type(void)
{
    C.refresh = 0;
    C.slice_type = C.frame_type;
    if (P.slice_mode) {
        uint32_t n = C.slice_count & 0xff, bit = n >= 32 ? 0 : 1u << n;
        if ((P.force_i & bit) && C.frame_type != PIC_IDR) C.slice_type = PIC_I;
        if (P.bit_limit_en && C.over_limit && C.slice_type != PIC_IDR) {
            C.slice_type = C.frame_type;
            if (C.frame_type == PIC_P && !C.has_refs) C.refresh = 1;
        }
        if ((P.refresh_mask & bit) && !C.has_refs) {
            if (C.slice_type == PIC_P) C.refresh = 1;
            C.is_p = C.slice_type == PIC_P;
            return;
        }
    }
    C.is_p = C.slice_type == PIC_P;
}

static int32_t sext5(uint32_t v) { return v >= 0x10 ? (int32_t)v - 32 : (int32_t)v; }

static void slice_header(void)
{
    bs_bits(1, 32);                  /* start code */
    if (BS(0x78)) BS(0x78) = 1;      /* the start code counts as one escape at most */
    if (C.slice_type == PIC_IDR) {
        bs_bits(0x65, 8);
        bs_ue(C.mb_addr);
        bs_bits(7, 4);               /* slice_type ue(2), pic_parameter_set_id ue(0) */
        bs_bits((uint32_t)S.frame_num, 16);
        bs_ue((uint32_t)smod(S.frame_count, 2));   /* idr_pic_id */
        bs_bits(0, 2);               /* no_output_of_prior_pics_flag, long_term_reference_flag */
    } else {
        bs_bits(0x61, 8);
        bs_ue(C.mb_addr);
        if (C.slice_type == PIC_I) {
            bs_bits(7, 4);
            bs_bits((uint32_t)S.frame_num, 16);
        } else {
            bs_bits(3, 2);           /* slice_type ue(0), pic_parameter_set_id ue(0) */
            bs_bits((uint32_t)S.frame_num, 16);
            if (S.frame_num > S.max_refs_m1) bs_bits(0, 1);   /* num_ref_idx_active_override_flag */
            else { bs_bits(1, 1); bs_ue((uint32_t)P.refs_m1); }
            bs_bits(0, 1);           /* ref_pic_list_modification_flag_l0 */
        }
        bs_bits(0, 1);               /* adaptive_ref_pic_marking_mode_flag */
    }
    if (S.cabac && C.slice_type == PIC_P) bs_ue((uint32_t)S.cabac_idc);
    bs_se(P.slice_qp - S.init_qp);
    bs_ue(P.dbk_idc);
    if (P.dbk_idc == 1) return;
    bs_se(sext5(P.alpha));
    bs_se(sext5(P.beta));
}

/* Slice limit (picture engine +14): mode 0 host 324, mode 2 the host table at 34c, 0xfff from the 32nd slice
 * on, when the limit is 0 and with slice mode off; mode 1 writes nothing and lifts the byte threshold from the
 * 32nd slice on; other modes write nothing. */
static void slice_limit(void)
{
    if (P.slice_mode) {
        if (P.limit_mode == 0) {
            if (C.slice_count < 0x1f && P.slice_limit) { PE(0x14) = P.slice_limit; return; }
        } else if (P.limit_mode == 1) {
            if (C.slice_count >= 0x1f) P.byte_thr = 0x7fffffff;
            return;
        } else if (P.limit_mode == 2) {
            P.slice_limit = HOST(H_SLICETAB + 4 * C.slice_count);
            if (C.slice_count < 0x1f && P.slice_limit) { PE(0x14) = P.slice_limit; return; }
        } else {
            return;
        }
    }
    PE(0x14) = 0xfff;
}

static void slice_setup(void)
{
    C.slice_end = 0;
    C.skip_run = 0;
    C.mb_in_slice = 0;
    BS(0x00) = 2;
    BS(0x00) = 4;
    C.slice_start = (int32_t)BS(0x44);
    BS(0x78) = 0;
    slice_header();
    PE(0x80) = P.dbk_idc | ((P.alpha << 8) & 0xf80) | ((P.beta << 3) & 0x7c);
    if (S.cabac) {
        BS(0x48) = (1u << 5) | (1u << 3) | (C.mb_row << 15) | (C.mb_col << 8);
        BS(0x4c) = ((uint32_t)P.refs_m1 << 12) | ((uint32_t)C.slice_type << 8) | ((uint32_t)S.cabac_idc << 6) |
                   (uint32_t)P.slice_qp | 0x800000u;
        BS(0x00) = 0x10;
    }
    slice_limit();
    PR(0x0c) = PR(0x0c) & 0xf;
    if (C.refresh && C.slice_type == PIC_P && !C.has_refs) PR(0x0c) = PR(0x0c) | 0x10;
    PR(0x04) = C.is_p | ((uint32_t)S.profile << 4);
    if (P.slice_mode && C.mb_addr) PR(0x14) = 2;
}

/* ------------------------------------------------------------------ macroblocks */

static void decode_record(void)
{
    uint32_t r0 = MBREC(0x00), r4;
    M.type = r0 & 0x3f;
    M.intra = (r0 >> 6) & 1;
    M.cls = (r0 >> 7) & 7;
    M.ipred = (r0 >> 12) & 3;
    M.cpred = (r0 >> 14) & 3;
    M.skip = (r0 >> 10) & 1;
    r4 = MBREC(0x04);
    M.qpd = (int32_t)((r4 >> 14) & 0x3f);
    if (M.qpd >= 0x20) M.qpd -= 0x40;
    M.cbp = (r4 >> 20) & 0x3f;
    if (C.slice_type != PIC_P) return;
    if (M.skip) C.skip_run++;
    for (unsigned i = 2; i < 8; i++) M.mv[i] = 0;
    if (M.type > 4) return;
    M.mv[0] = MBREC(0x20); M.mv[1] = MBREC(0x30);           /* partition 0 */
    if (M.type == 1) { M.mv[4] = MBREC(0x28); M.mv[5] = MBREC(0x38); }
    if (M.type >= 2) { M.mv[2] = MBREC(0x24); M.mv[3] = MBREC(0x34); }
    if (M.type >= 3) { M.mv[4] = MBREC(0x28); M.mv[5] = MBREC(0x38); M.mv[6] = MBREC(0x2c); M.mv[7] = MBREC(0x3c); }
}

/* Motion vectors of one macroblock row (40 macroblocks) to host c08[30:0], when host c08 bit 31 is set. */
static void vector_dump(void)
{
    uint32_t rem;
    udivmod(C.mb_addr, 40, &rem);
    volatile uint32_t *w = (volatile uint32_t *)(0x6002a0u + 16 * rem);
    if (C.slice_type == PIC_P && !M.skip && !M.intra) {
        for (unsigned i = 0; i < 4; i++)
            w[i] = (i ? 0 : (M.type & 7) << 28) | ((M.mv[2 * i] & 0x3ff) << 16) | (M.mv[2 * i + 1] & 0x1ff);
    } else {
        w[0] = C.slice_type == PIC_P ? (M.intra << 31) | (M.skip << 15) : 0;
        w[1] = w[2] = w[3] = 0;
    }
    uint32_t bytes;
    if (rem == 39) bytes = 0x280;
    else if (C.mb_addr == (uint32_t)S.mbs - 1) bytes = (rem + 1) << 4;
    else return;
    uint32_t sys = P.vec_addr + C.vec_row * 0x280, i = 0;
    for (; i < (bytes >> 7); i++) dma_to_host(0x6002a0u + (i << 7), sys + (i << 7), 0x20);
    if ((bytes >> 2) & 31) dma_to_host(0x6002a0u + (i << 7), sys + (i << 7), (bytes >> 2) & 31);
    C.vec_row++;
}

static void ref_indices(uint32_t parts)
{
    if (P.refs_m1 <= 0) return;
    for (uint32_t j = 0; j < parts; j++) {
        if (P.refs_m1 == 1) {        /* te(v) with range 1: one inverted bit */
            if (P.ref_count == 0) bs_bits(1, 1);
            else if (P.ref_count == 1) bs_bits(0, 1);
        } else {
            bs_ue((uint32_t)P.ref_count);
        }
    }
}

/* mb_type and the syntax that follows it up to the motion data.  Inter macroblocks code the record's class
 * field (3 and 4 swapped to the reference set-up), intra macroblocks of I slices the class mapping (0
 * Intra16x16, 1 I_NxN, 2 type 1), intra macroblocks of P slices the record's type field. */
static uint32_t write_mb_type(void)
{
    int is_p = C.slice_type == PIC_P;
    uint32_t mt = 0;
    if (is_p) bs_ue(C.skip_run);
    if (!M.intra) {
        if (!S.ref_en) { mt = M.cls; if (mt == 3) mt = 4; }
        else { if (M.type == 4) M.type = 3; mt = M.cls; if (mt == 4) mt = 3; }
        P.inter_cnt++;
    } else {
        if (!is_p) {
            if (M.cls == 0) mt = ((M.cbp & 0xf) ? 13 : 1) + M.ipred + ((M.cbp & 0x30) >> 2);
            else if (M.cls == 2) mt = 1;
        }
        P.intra_cnt++;
    }
    if (is_p && M.intra) mt = M.type;
    if (P.ref_count == 0 && is_p && M.type == 3) { mt = 4; M.type = 4; }   /* P_8x8ref0 */
    bs_ue(mt);
    if (is_p) {
        if (mt == 3 || mt == 4) {
            bs_bits(0xf, 4);         /* four sub_mb_type 0 */
            if (mt == 3) ref_indices(4);
            return mt;
        }
        if (mt < 5) { ref_indices(mt == 0 ? 1 : 2); return mt; }
    } else if (C.slice_type != PIC_I && C.slice_type != PIC_IDR) {
        ref_indices(mt == 0 ? 1 : mt <= 2 ? 2 : 4);
        return mt;
    }
    if ((mt == 0 && !is_p) || (mt == 5 && is_p))
        kick(0x80, 0x50);            /* I_NxN: the engine writes the 16 prediction modes */
    bs_ue(M.cpred);                  /* intra_chroma_pred_mode */
    return mt;
}

static void mb_cavlc(void)
{
    if (M.skip) {
        BS(0x48) = 0x80 | (M.cbp << 1);
        kick(4, 0x20);
        return;
    }
    int is_p = C.slice_type == PIC_P;
    BS(0x4c) = M.type;
    (void)BS(0x44);
    uint32_t mt = write_mb_type();
    if (is_p) kick(0x800, 0x50);     /* motion data */
    if (is_p || mt == 0) {
        if (!M.intra) bs_golomb(M.cbp, 3);
        else if (is_p ? mt < 6 : (C.slice_type == PIC_I || C.slice_type == PIC_IDR)) bs_golomb(M.cbp, 2);
    }
    uint32_t i16 = is_p ? mt - 6 < 24 : mt - 1 < 24;
    if (M.cbp || (!is_p && mt != 0) || (is_p && i16)) {
        bs_se(M.qpd);
        (void)BS(0x44);
    }
    BS(0x48) = (M.skip << 7) | (M.cbp << 1) | i16;
    kick(4, 0x20);
}

static void mb_advance(void)
{
    if (P.slice_mode == 1 && P.limit_mode == 1) {
        uint32_t bits = BS(0x44);
        if (P.byte_thr < (bits >> 3) && (int32_t)C.mb_addr < S.mbs - 5)
            MBREC(0xa0) = 1;         /* ask the mode engine to end the slice */
    }
    C.mb_addr++;
    C.mb_in_slice++;
    if (++C.mb_col == (uint32_t)S.mbw) { C.mb_col = 0; C.mb_row++; }
    if (!(C.slice_type == PIC_P && M.skip)) C.skip_run = 0;
}

/* Fetch macroblocks until the end-of-slice record or the last macroblock; returns 0 at the marker. */
static int mb_next(void)
{
    mb_fetch(C.mb_addr);
    if (P.slice_mode && MBREC(0) == 0xffffffffu) {
        C.slice_end = 1;
        if (P.limit_mode == 1) MBREC(0xa0) = 0;
        return 0;
    }
    if ((uint32_t)S.mbs == C.mb_addr + 1) C.slice_end = C.last_mb = 1;
    P.run_val = MBREC(4) >> 26;
    decode_record();
    if (P.vec_en) vector_dump();
    return 1;
}

static void slice_cavlc(void)
{
    while (!C.slice_end) {
        if (!mb_next()) break;
        mb_cavlc();
        mb_advance();
    }
    if (C.slice_type == PIC_P && C.skip_run) bs_ue(C.skip_run);   /* trailing mb_skip_run */
}

static void slice_cabac(void)
{
    BS(0x54) = 0;
    while (!C.slice_end) {
        if (!mb_next()) break;
        kick(0x10000, 0x20);         /* the engine codes one macroblock */
        mb_advance();
    }
    BS(0x54) = 1;                    /* slice end request, then the final kick */
    kick(0x10000, 0x20);
    BS(0x54) = 0;
}

static void slice_close(void)
{
    if (C.last_mb) mb_handshake();   /* the statistics record follows the last macroblock */
    if (!S.cabac) {
        bs_trailing();
    } else {
        uint32_t n = BS(0x44) & 7;
        if (n) bs_bits(0, 8 - n);
    }
    int32_t esc = (int32_t)BS(0x78) << 3;
    C.esc_slice = esc;
    C.slice_bits = (int32_t)BS(0x44) - C.slice_start;
    C.frame_bits += C.slice_bits + esc;
    if (P.bit_limit_en) C.over_limit = C.frame_bits > P.bit_limit;
    if (P.stats_en) {
        uint32_t r4 = MBREC(4), r8 = MBREC(8);
        (void)BS(0x80);
        if (S.rc_engine) { r4 += P.run_val - P.run_prev; P.run_prev = P.run_val; }
        uint32_t t = 4 * C.slice_count;
        TBL(t + 1) = C.mb_in_slice;
        TBL(t + 2) = r4;             /* record word plus the slice's change of its bits 31:26 */
        TBL(t + 3) = (uint32_t)(C.slice_bits + C.esc_slice);
        TBL(t + 4) = r8;
    }
    C.slice_count++;
}

/* ------------------------------------------------------------------ frame end */

/* CABAC: units of 00 00 03 for +6c bytes still owed; returns the unit count. */
static int32_t cabac_zero_words(void)
{
    int32_t left = (int32_t)BS(0x6c), units = sdiv(left + 2, 3);
    if (left < 1) return units;
    uint32_t state = BS(0x68);
    if (state == 0x10) bs_bits(0, 16);
    else if (state == 0x18) bs_bits(0, 8);
    BS(0x30) &= 0x1f;
    if (state == 0x10) { bs_bits(3, 8); left -= 3; }
    else if (state == 0x18) { bs_bits(3, 16); left -= 3; }
    for (int32_t i = 0; i < left; i += 3) bs_bits(3, 24);
    return units;
}

/* The 32-entry slice table to host 348[30:0]: 40 two-word priming copies, unused entries zeroed, four
 * 32-word chunks and the final word. */
static void stats_dma(void)
{
    for (unsigned i = 0; i < 40; i++) dma_to_host(0x600000u, P.stats_addr, 2);
    for (uint32_t s = C.slice_count; (int32_t)s < 32; s++)
        for (unsigned k = 1; k <= 5; k++) TBL(4 * s + k) = 0;
    unsigned i = 0;
    for (; i < 4; i++) dma_to_host(0x600000u + (i << 7), P.stats_addr + (i << 7), 0x20);
    dma_to_host(0x600000u + (i << 7), P.stats_addr + (i << 7), 1);
}

static void frame_end(void)
{
    HOST(H_LASTQP) = PE(0x158) & 0x3f;
    if (!P.slice_mode) (void)MBREC(0);
    if (S.cabac) {
        int32_t n = cabac_zero_words();
        C.slice_bits += n * 24;
        C.frame_bits += n * 24;
        if (P.stats_en) TBL(4 * C.slice_count - 1) = (uint32_t)(C.slice_bits + C.esc_slice);
    }
    C.slice_start = (int32_t)BS(0x44);
    BS(0x78) = 0;
    int32_t pad = 0;
    if (P.pad_en) {
        BS(0x30) &= 0x1f;            /* no emulation prevention in the zero padding */
        pad = (P.pad_bits >> 3) - ((C.frame_bits + 7) >> 3);
        for (int32_t i = 0; i < pad; i++) bs_bits(0, 8);
    }
    int32_t d = (int32_t)BS(0x44) - C.slice_start;
    d += (int32_t)BS(0x78) << 3;
    C.slice_bits += d;
    C.frame_bits += d;
    HOST(H_BYTES) = (uint32_t)(C.frame_bits >> 3);
    HOST(H_BYTES_NP) = (uint32_t)((C.frame_bits >> 3) - pad);
    BS(0x78) = 0;
    bs_flush(0);
    if (!C.bypass) {
        if (S.rc_a) rate_buffer();
        rate_thresholds();
    }
    HOST(H_PARTS) = S.cabac ? 0 : P.intra_cnt | (P.inter_cnt << 16);
    if (P.stats_en) {
        TBL(0) = (uint32_t)(C.sps_bits + C.pps_bits);
        stats_dma();
    }
    BS(0x44) = 0;
    BS(0xb4) = 0;
}

void cmd_frame(uint32_t stream)
{
    select_stream(stream);
    g_err = 0;
    BS(0x5c) = 2;                    /* busy window: every copy to host memory lies inside it */
    BS(0x5c) = 1;
    COPY(&S, &slots[C.stream]);
    if ((S.rc_a || S.rc_engine) && !C.bypass) rate_load(C.stream);
    reload();
    frame_type();
    frame_engines();
    if (!C.bypass) rate_frame();

    while (!C.last_mb) {
        slice_type();
        slice_setup();
        if (S.cabac) slice_cabac(); else slice_cavlc();
        slice_close();
    }
    frame_end();

    BS(0x5c) = 0;
    BS(0x60) = BS(0x60);
    for (unsigned i = 0; i < 100000 && (HOST(H_IRQSTAT) & 2); i++) ;
    if (g_err) HOST(H_STATUS) = g_err;
    HOST(H_DONE) = 1;
    S.frame_num++;
    S.frame_count++;
    COPY(&slots[C.stream], &S);
    if ((S.rc_a || S.rc_engine) && !C.bypass) COPY(&rate_slots[C.stream], &R);
}

/* ------------------------------------------------------------------ start-up, command 5 */

void codec_init(void)
{
    HOST(H_PARTS) = 0x87301018u;     /* ready marker */
    C.tiled = HOST(0x600) >> 1;
    PE(0x00) = C.tiled;
    PE(0x18) = HOST(0x120);
    PE(0x1c) = 4;
    PE(0x20) = 1;
    PE(0x24) = HOST(0x124);
    PE(0x4c) = HOST(0x810);
}

/* Command 5: the stream byte becomes the rate-control bypass flag. */
void cmd_bypass(uint32_t stream)
{
    C.bypass = stream;
    HOST(H_DONE) = 1;
    HOST(H_PARTS) = 0xbad0cafeu;
}
