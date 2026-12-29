/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * H.264 hardware video decoder on the S5L8730 slice engine (iPod Nano 5G)
 *
 * Copyright (C) 2026 Viktor Krapivin
 *
 * Parameter set, slice header, picture order, reference marking, list and
 * weight derivation and output ordering follow the iPod Nano 4G decoder
 * front end, Copyright (C) 2026 Viktor Krapivin.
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

/*
 * How the decoder works
 *
 * The slice engine (nano5g-avc.h) decodes one slice at a time and expects
 * every decision of the slice header in a struct n5avc_slice: the final
 * reference lists as frame store numbers, active list sizes, weights,
 * temporal direct scale factors, scaling lists and the number of header
 * bits that precede the macroblock data. Software therefore parses the
 * parameter sets and slice headers from the unescaped NAL unit, keeps the
 * decoded picture buffer (short-term references with the sliding window and
 * memory management operations 1, 2, 4 and 5, picture order counts,
 * initialisation and modification of both lists, output reordering) and
 * hands each slice, with its NAL unit, to the engine.
 *
 * Baseline, Main, Extended-syntax and High profile streams of progressive
 * 8-bit 4:2:0 frames are accepted. Interlaced coding (fields, PAFF, MBAFF),
 * other chroma formats, higher bit depths, lossless coding, slice groups,
 * SP/SI slices, long-term references, gaps in frame numbers and sizes above
 * the engine's limit are refused with an error and never decoded.
 *
 * A frame store has a luma plane, an interleaved CbCr plane (NV12) and a
 * motion plane, each 1 KiB aligned; the picture pitch is the coded width.
 * get_native_frame() returns the planes as they are; get_frame() splits the
 * CbCr plane into separate Cb and Cr planes for callers that want planar
 * 4:2:0.
 *
 * The engine reports a slice error of a later slice of a picture with
 * N5AVC_REDO: the picture is then decoded again from its first slice, for
 * which the slices of the picture are kept.
 */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "string.h"
#include "hw_video_decoder.h"
#include "nano5g-avc.h"
#include "hwdec-nano5g.h"

#define PHYS(p)                 ((uintptr_t)(p) & 0x7fffffffu)

#define STAGING_SIZE            (512 * 1024)
#define SLICE_PAD               (N5AVC_NAL_PADDING + 64)
#define BUF_ALIGN               1024
#define HDR_MAX                 4096        /* unescaped bytes of a header */
#define KEPT_SLICES             64

#define MAX_WIDTH               N5AVC_ENGINE_MAX_WIDTH
#define MAX_HEIGHT              N5AVC_ENGINE_MAX_HEIGHT
#define MAX_FRAME_MBS           ((MAX_WIDTH / 16) * (MAX_HEIGHT / 16))
#define MAX_DPB_MBS             32768       /* level 4.0 MaxDpbMbs */
#define MAX_REF_FRAMES          16
#define MAX_STORES              (MAX_REF_FRAMES + 4)
#define MAX_POC_CYCLE           255
#define MAX_SPS                 32
#define MAX_PPS                 256
#define MAX_SLICE_REFS          32

#define NAL_SLICE               1
#define NAL_IDR                 5
#define NAL_SPS                 7
#define NAL_PPS                 8

#define SLICE_P                 0
#define SLICE_B                 1
#define SLICE_I                 2

#define PROFILE_BASELINE        66
#define PROFILE_MAIN            77
#define PROFILE_EXTENDED        88
#define PROFILE_HIGH            100

/* Scaling list sources in a parameter set */
#define SL_ABSENT               0
#define SL_LIST                 1
#define SL_DEFAULT              2

/* Packet storage is byte-addressed; may_alias permits aligned word reads
 * without changing its effective type. ARM1176 requires aligned loads. */
typedef uint32_t h264_scan_word __attribute__((may_alias));

struct scaling
{
    bool present;                           /* *_scaling_matrix_present */
    uint8_t src[8];                         /* SL_* of lists 0..7 */
    uint8_t list4[6][16];                   /* zigzag order */
    uint8_t list8[2][64];
};

struct h264_sps
{
    bool valid;
    int profile;
    int wmb, hmb;
    int log2_max_frame_num;
    int poc_type;
    int log2_max_poc_lsb;
    bool delta_pic_order_always_zero;
    int offset_for_non_ref_pic;
    int offset_for_top_to_bottom;
    int poc_cycle_len;
    int32_t offset_for_ref_frame[MAX_POC_CYCLE];
    int num_ref_frames;
    bool direct_8x8_inference;
    int reorder;                            /* -1: not signalled */
    int crop_left, crop_right, crop_top, crop_bottom;   /* pixels */
    struct scaling scaling;
};

struct h264_pps
{
    bool valid;
    uint8_t sps_id;
    bool cabac;
    bool bottom_field_pic_order;
    bool deblocking_control;
    bool constrained_intra;
    bool redundant_pic_cnt;
    bool weighted_pred;
    int weighted_bipred;
    bool transform_8x8;
    int num_ref_idx_default[2];
    int pic_init_qp;
    int chroma_qp_offset;
    int chroma_qp_offset2;
    struct scaling scaling;
};

struct h264_slice
{
    int nal_type;
    int nal_ref_idc;
    int first_mb;
    int slice_type;
    int pps_id;
    int frame_num;
    int poc_lsb;
    int delta_poc_bottom;
    int delta_poc[2];
    int num_ref_idx[2];
    bool list_modification;
    int list[2][MAX_SLICE_REFS];            /* frame store indices */
    int list_size[2];
    int cabac_init_idc;
    bool weights;                           /* pred_weight_table() */
    int luma_log2wd, chroma_log2wd;
    int16_t weight[2][MAX_SLICE_REFS][3];   /* Y, Cb, Cr */
    int16_t offset[2][MAX_SLICE_REFS][3];
    bool direct_spatial;
    bool long_term_reference;
    bool no_output_of_prior_pics;
    bool mmco5;
    bool adaptive_marking;
    int mmco_count;
    uint8_t mmco_op[MAX_STORES * 2];
    uint16_t mmco_arg[MAX_STORES * 2];
    int qp;
    int dbf_idc;
    int dbf_alpha;
    int dbf_beta;
    unsigned header_bits;                   /* NAL header and slice header */
};

struct frame_store
{
    uint8_t *y, *c, *mv;
    bool ref;
    bool waiting;                           /* not yet output */
    int frame_num;
    int poc;                                /* of the frame: top or bottom */
    int poc_top, poc_bottom;
    uint32_t epoch;                         /* output order before POC */
};

/* A slice of the picture being decoded, kept for a repeat decode */
struct kept_slice
{
    struct n5avc_slice job;
    unsigned offset;                        /* of its NAL unit in the buffer */
};

struct h264_dec
{
    int max_w, max_h;
    int num_stores;
    int y_size, c_size, mv_size;
    uint8_t *scratch, *nal, *cb, *cr;
    unsigned nal_used, nal_half;            /* staging: two halves in turn */
    int pend;                               /* slice in flight (index), -1 */
    struct frame_store store[MAX_STORES];
    struct h264_sps sps[MAX_SPS];
    struct h264_pps pps[MAX_PPS];

    const struct h264_sps *act_sps;         /* of the current picture */
    const struct h264_pps *act_pps;
    int pic_w, pic_h;
    int cur;                                /* store being decoded, -1 */
    int last_out;                           /* store of get_frame() */
    int prev_out;                           /* the output before it */
    int prev_ref_frame_num;
    /* picture order count state */
    int prev_poc_msb, prev_poc_lsb;
    int prev_frame_num_offset, prev_frame_num;
    int frame_num_offset;
    int poc_msb;
    int cur_poc, cur_poc_top, cur_poc_bottom;
    uint32_t epoch;
    bool have_output;                       /* a picture was output */
    uint32_t last_out_epoch;                /* order of the last output */
    int last_out_poc;
    int reorder;                            /* pictures held for output */
    int reorder_min;                        /* raised by late pictures */
    int pic_sps_id;
    bool need_idr;
    bool engine_open;
    unsigned engine_errors;                 /* slices the engine failed on */
    bool error;                             /* bit reader failure */
    /* the unescaped NAL unit being parsed (after its header byte) */
    uint8_t rbsp[HDR_MAX + 8];
    int rbsp_bits;                          /* valid bits */
    int rbsp_pos;                           /* next bit */
    int rbsp_last_one;                      /* position of the stop bit */
    struct h264_slice slice;                /* being decoded */
    struct h264_slice pic;                  /* first slice of the picture */
    int kept_count;                         /* slices of the picture so far */
    struct kept_slice kept[KEPT_SLICES];
};

/* ---- Bit reader ---- */

/* Unescapes the NAL unit after its header byte (at most HDR_MAX bytes) and
 * rewinds the reader. */
static bool load_rbsp(struct h264_dec *v, const uint8_t *nal, int len)
{
    int n = 0, zeros = 0;

    for (int i = 1; i < len && n < HDR_MAX; i++)
    {
        uint8_t b = nal[i];

        if (zeros >= 2 && b == 3)
        {
            zeros = 0;
            continue;
        }
        zeros = b == 0 ? zeros + 1 : 0;
        v->rbsp[n++] = b;
    }
    memset(v->rbsp + n, 0, 8);
    v->rbsp_bits = n * 8;
    v->rbsp_pos = 0;
    v->error = false;
    /* the stop bit of a parameter set sits in its last byte */
    v->rbsp_last_one = -1;
    for (int i = n - 1; i >= 0; i--)
        if (v->rbsp[i])
        {
            int b = 0;
            while (!((v->rbsp[i] >> b) & 1))
                b++;
            v->rbsp_last_one = i * 8 + 7 - b;
            break;
        }
    return n > 0;
}

/* The next 32 bits at the read position, without consuming them. The
 * buffer has zero bytes after its end. */
static inline uint32_t peek32(const struct h264_dec *v)
{
    const uint8_t *p = v->rbsp + (v->rbsp_pos >> 3);
    int sh = v->rbsp_pos & 7;
    uint32_t w = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
                 (uint32_t)p[2] << 8 | p[3];

    return sh ? (w << sh) | (p[4] >> (8 - sh)) : w;
}

/* n bits, 0..32 */
static uint32_t read_bits(struct h264_dec *v, int n)
{
    uint32_t r;

    if (n <= 0)
        return 0;
    if (v->rbsp_pos + n > v->rbsp_bits)
    {
        v->error = true;
        v->rbsp_pos = v->rbsp_bits;
        return 0;
    }
    r = peek32(v) >> (32 - n);
    v->rbsp_pos += n;
    return r;
}

static bool read_flag(struct h264_dec *v)
{
    return read_bits(v, 1);
}

/* Exp-Golomb code: codes up to 31 bits long take one peek */
static uint32_t read_ue(struct h264_dec *v)
{
    uint32_t w = peek32(v);
    int zeros, len;

    if (w >> 16)
    {
        zeros = __builtin_clz(w);
        len = 2 * zeros + 1;
        if (v->rbsp_pos + len > v->rbsp_bits)
        {
            v->error = true;
            v->rbsp_pos = v->rbsp_bits;
            return 0;
        }
        v->rbsp_pos += len;
        return (w >> (32 - len)) - 1;
    }
    /* sixteen or more leading zeros */
    for (zeros = 0; zeros < 32 && !read_flag(v) && !v->error; zeros++)
        ;
    if (v->error || zeros > 31)
    {
        v->error = true;
        return 0;
    }
    return ((1u << zeros) | read_bits(v, zeros)) - 1;
}

static int read_se(struct h264_dec *v)
{
    uint32_t k = read_ue(v);

    return (k & 1) ? (int)((k >> 1) + 1) : -(int)(k >> 1);
}

/* more_rbsp_data() */
static bool more_rbsp_data(const struct h264_dec *v)
{
    return v->rbsp_pos < v->rbsp_last_one;
}

static bool sps_fits(const struct h264_dec *v, const struct h264_sps *sps)
{
    return sps->wmb * 16 <= v->max_w && sps->hmb * 16 <= v->max_h &&
           sps->num_ref_frames <= v->num_stores - 3;
}

/* Iterate one complete Annex B access unit without copying it. Start codes
 * may have three or four bytes, with leading/trailing zero bytes. Emulation
 * prevention bytes stay in each NAL.
 * Return 1 for a nonempty NAL, 0 at end, -1 for malformed framing. */
static int h264_annexb_next(const uint8_t *data, int size, int *position,
                           int *start, int *bytes)
{
    int i = *position, zeros = 0;
    if (i < 0 || i > size) return -1;
    if (i == size) return 0;
    while (i < size && data[i] == 0) { zeros++; i++; }
    if (zeros < 2 || i == size || data[i] != 1) return -1;
    *start = ++i;
    zeros = 0;
    while (i < size)
    {
        int end = size;
        if (size - i >= 64)
        {
            if (!((uintptr_t)(data + i) & 3))
            {
                /* Whole zero words extend padding; words without zeros
                 * cannot contain a start code. Inspect boundaries bytewise.
                 * Only read complete, aligned words inside this packet. */
                while (size - i >= 4)
                {
                    uint32_t word = *(const h264_scan_word *)(const void *)(data + i);
                    if (!word) zeros += 4;
                    else if (zeros || ((word - 0x01010101u) & ~word & 0x80808080u)) break;
                    i += 4;
                }
                if (i == size) break;
            }
            /* Zero-heavy escaped payloads gain little from word tests. Scan
             * a byte window before retrying, retaining cross-window zeros.
             * Unaligned input first advances to the next word boundary. */
            int misaligned = (uintptr_t)(data + i) & 3;
            int window = misaligned ? 4 - misaligned : 32;
            if (size - i > window) end = i + window;
        }
        for (; i < end; i++)
        {
            if (data[i] == 1 && zeros >= 2)
            {
                *position = i - zeros;
                *bytes = *position - *start;
                return *bytes > 0 ? 1 : -1;
            }
            zeros = data[i] == 0 ? zeros + 1 : 0;
        }
    }
    *position = size;
    *bytes = size - zeros - *start;
    return *bytes > 0 ? 1 : -1;
}

/* ---- Parameter sets ---- */

static void skip_hrd(struct h264_dec *v)
{
    int n = read_ue(v) + 1;                 /* cpb_cnt_minus1 */

    read_bits(v, 8);                           /* bit_rate, cpb_size scale */
    for (int i = 0; i < n && i < 32 && !v->error; i++)
    {
        read_ue(v);
        read_ue(v);
        read_flag(v);
    }
    read_bits(v, 20);                          /* delays and lengths */
}

/* Read past the VUI parameters; only max_num_reorder_frames is used.
 * Returns it, or -1 when the stream does not signal it. */
static int skip_vui(struct h264_dec *v)
{
    bool hrd;
    int reorder = -1;

    if (read_flag(v) && read_bits(v, 8) == 255) /* aspect_ratio_idc */
        read_bits(v, 32);                      /* sar_width, sar_height */
    if (read_flag(v))
        read_flag(v);                        /* overscan_appropriate */
    if (read_flag(v))                        /* video_signal_type */
    {
        read_bits(v, 4);
        if (read_flag(v))
            read_bits(v, 24);                  /* colour description */
    }
    if (read_flag(v))                        /* chroma_loc_info */
    {
        read_ue(v);
        read_ue(v);
    }
    if (read_flag(v))                        /* timing_info */
    {
        read_bits(v, 32);
        read_bits(v, 32);
        read_flag(v);
    }
    hrd = read_flag(v);
    if (hrd)
        skip_hrd(v);
    if (read_flag(v))
    {
        skip_hrd(v);
        hrd = true;
    }
    if (hrd)
        read_flag(v);                        /* low_delay_hrd */
    read_flag(v);                            /* pic_struct_present */
    if (read_flag(v))                        /* bitstream_restriction */
    {
        read_flag(v);
        for (int i = 0; i < 4; i++)
            read_ue(v);
        reorder = read_ue(v);               /* max_num_reorder_frames */
        read_ue(v);                         /* max_dec_frame_buffering */
    }
    return reorder;
}

/* scaling_list(): delta coded, in zigzag order. Returns the source. */
static int read_scaling_list(struct h264_dec *v, uint8_t *list, int n)
{
    int last = 8, next = 8;

    for (int j = 0; j < n; j++)
    {
        if (next != 0)
        {
            next = (last + read_se(v) + 256) & 0xff;
            if (j == 0 && next == 0)
                return SL_DEFAULT;
        }
        list[j] = next == 0 ? last : next;
        last = list[j];
    }
    return SL_LIST;
}

/* The scaling list part of a parameter set: n lists (6 4x4, then 8x8) */
static void read_scaling(struct h264_dec *v, struct scaling *sc, int n)
{
    sc->present = true;
    for (int i = 0; i < n && !v->error; i++)
    {
        if (!read_flag(v))
            sc->src[i] = SL_ABSENT;
        else if (i < 6)
            sc->src[i] = read_scaling_list(v, sc->list4[i], 16);
        else
            sc->src[i] = read_scaling_list(v, sc->list8[i - 6], 64);
    }
}

static int parse_sps(struct h264_dec *v)
{
    struct h264_sps sps;
    int profile, id, i, n;

    memset(&sps, 0, sizeof(sps));
    profile = read_bits(v, 8);
    read_bits(v, 16);                          /* constraint flags, level */
    id = read_ue(v);
    if ((profile != PROFILE_BASELINE && profile != PROFILE_MAIN &&
         profile != PROFILE_EXTENDED && profile != PROFILE_HIGH) ||
        id >= MAX_SPS)
        return -1;
    sps.profile = profile;
    if (profile == PROFILE_HIGH)
    {
        if (read_ue(v) != 1 ||              /* chroma_format_idc: 4:2:0 */
            read_ue(v) != 0 || read_ue(v) != 0 || /* 8-bit luma, chroma */
            read_flag(v))                    /* lossless */
            return -1;
        if (read_flag(v))                    /* seq_scaling_matrix */
            read_scaling(v, &sps.scaling, 8);
    }
    sps.log2_max_frame_num = read_ue(v) + 4;
    sps.poc_type = read_ue(v);
    if (sps.poc_type == 0)
        sps.log2_max_poc_lsb = read_ue(v) + 4;
    else if (sps.poc_type == 1)
    {
        sps.delta_pic_order_always_zero = read_flag(v);
        sps.offset_for_non_ref_pic = read_se(v);
        sps.offset_for_top_to_bottom = read_se(v);
        n = read_ue(v);
        if (n > MAX_POC_CYCLE)
            return -1;
        sps.poc_cycle_len = n;
        for (i = 0; i < n && !v->error; i++)
            sps.offset_for_ref_frame[i] = read_se(v);
    }
    else if (sps.poc_type != 2)
        return -1;
    sps.num_ref_frames = read_ue(v);
    if (read_flag(v))                        /* gaps_in_frame_num_allowed */
        return -1;
    sps.wmb = read_ue(v) + 1;
    sps.hmb = read_ue(v) + 1;
    if (!read_flag(v))                       /* frame_mbs_only */
        return -1;
    sps.direct_8x8_inference = read_flag(v);
    if (read_flag(v))                        /* frame_cropping */
    {
        sps.crop_left = read_ue(v) * 2;
        sps.crop_right = read_ue(v) * 2;
        sps.crop_top = read_ue(v) * 2;
        sps.crop_bottom = read_ue(v) * 2;
    }
    sps.reorder = read_flag(v) ? skip_vui(v) : -1;

    if (v->error || sps.log2_max_frame_num > 16 ||
        sps.log2_max_poc_lsb > 16 || sps.num_ref_frames > MAX_REF_FRAMES ||
        sps.wmb > MAX_WIDTH / 16 || sps.hmb > MAX_HEIGHT / 16 ||
        sps.wmb * sps.hmb > MAX_FRAME_MBS ||
        sps.crop_left + sps.crop_right >= sps.wmb * 16 ||
        sps.crop_top + sps.crop_bottom >= sps.hmb * 16 ||
        !sps_fits(v, &sps))
        return -1;

    sps.valid = true;
    v->sps[id] = sps;
    return 0;
}

static int parse_pps(struct h264_dec *v)
{
    struct h264_pps pps;
    int id, sps_id;

    memset(&pps, 0, sizeof(pps));
    id = read_ue(v);
    sps_id = read_ue(v);
    if (id >= MAX_PPS || sps_id >= MAX_SPS || v->error)
        return -1;
    pps.sps_id = sps_id;
    pps.cabac = read_flag(v);
    pps.bottom_field_pic_order = read_flag(v);
    if (read_ue(v) != 0)                    /* num_slice_groups_minus1 */
        return -1;
    pps.num_ref_idx_default[0] = read_ue(v) + 1;
    pps.num_ref_idx_default[1] = read_ue(v) + 1;
    pps.weighted_pred = read_flag(v);
    pps.weighted_bipred = read_bits(v, 2);
    pps.pic_init_qp = 26 + read_se(v);
    read_se(v);                             /* pic_init_qs_minus26 */
    pps.chroma_qp_offset = read_se(v);
    pps.deblocking_control = read_flag(v);
    pps.constrained_intra = read_flag(v);
    pps.redundant_pic_cnt = read_flag(v);
    pps.chroma_qp_offset2 = pps.chroma_qp_offset;
    /* the High profile extension, if more data follows */
    if (more_rbsp_data(v))
    {
        pps.transform_8x8 = read_flag(v);
        if (read_flag(v))                    /* pic_scaling_matrix */
            read_scaling(v, &pps.scaling, pps.transform_8x8 ? 8 : 6);
        pps.chroma_qp_offset2 = read_se(v);
    }

    if (v->error || pps.num_ref_idx_default[0] > MAX_SLICE_REFS ||
        pps.num_ref_idx_default[1] > MAX_SLICE_REFS ||
        pps.weighted_bipred > 2 ||
        pps.pic_init_qp < 0 || pps.pic_init_qp > 51 ||
        pps.chroma_qp_offset < -12 || pps.chroma_qp_offset > 12 ||
        pps.chroma_qp_offset2 < -12 || pps.chroma_qp_offset2 > 12)
        return -1;

    pps.valid = true;
    v->pps[id] = pps;
    return 0;
}

/* ---- Reference lists and marking ---- */

static int max_frame_num(const struct h264_dec *v)
{
    return 1 << v->act_sps->log2_max_frame_num;
}

static int pic_num(const struct h264_dec *v, int s, int frame_num)
{
    int n = v->store[s].frame_num;
    return n > frame_num ? n - max_frame_num(v) : n;
}

static int num_refs(const struct h264_dec *v)
{
    int n = 0;
    for (int i = 0; i < v->num_stores; i++)
        n += v->store[i].ref;
    return n;
}

/* List 0 of a P slice: short-term references by descending PicNum. */
static void init_list_p(struct h264_dec *v, struct h264_slice *sl)
{
    int *list = sl->list[0];
    int n = 0;

    for (int i = 0; i < v->num_stores; i++)
    {
        int j;

        if (!v->store[i].ref)
            continue;
        for (j = n; j > 0 && pic_num(v, list[j - 1], sl->frame_num) <
                             pic_num(v, i, sl->frame_num); j--)
            list[j] = list[j - 1];
        list[j] = i;
        n++;
    }
    sl->list_size[0] = MIN(n, sl->num_ref_idx[0]);
}

/* The lists of a B slice: references before the current picture by
 * descending POC, then those after it by ascending POC (list 0), or
 * the other way round (list 1). */
static void init_lists_b(struct h264_dec *v, struct h264_slice *sl)
{
    int sorted[MAX_STORES];
    int n = 0, before = 0;

    for (int i = 0; i < v->num_stores; i++)
    {
        int j;

        if (!v->store[i].ref)
            continue;
        for (j = n; j > 0 && v->store[sorted[j - 1]].poc > v->store[i].poc;
             j--)
            sorted[j] = sorted[j - 1];
        sorted[j] = i;
        n++;
    }
    while (before < n && v->store[sorted[before]].poc < v->cur_poc)
        before++;

    for (int i = 0; i < n; i++)
    {
        sl->list[0][i] = i < before ? sorted[before - 1 - i] : sorted[i];
        sl->list[1][i] = i < n - before ? sorted[before + i]
                                        : sorted[n - 1 - i];
    }
    /* list 1 must differ from list 0 when it has two or more entries */
    if (n > 1)
    {
        int i;

        for (i = 0; i < n && sl->list[0][i] == sl->list[1][i]; i++)
            ;
        if (i == n)
        {
            int t = sl->list[1][0];
            sl->list[1][0] = sl->list[1][1];
            sl->list[1][1] = t;
        }
    }
    sl->list_size[0] = MIN(n, sl->num_ref_idx[0]);
    sl->list_size[1] = MIN(n, sl->num_ref_idx[1]);
}

/* ref_pic_list_modification() of list l, read while the header is
 * parsed */
static int modify_list(struct h264_dec *v, struct h264_slice *sl, int l)
{
    int max_pic = max_frame_num(v);
    int pred = sl->frame_num;
    int idx = 0;
    int list[MAX_SLICE_REFS + 1];
    int num_ref_idx = sl->num_ref_idx[l];

    int def = sl->list[l][0];

    for (int i = 0; i <= MAX_SLICE_REFS; i++)
        list[i] = i < sl->list_size[l] ? sl->list[l][i] : -1;

    for (;;)
    {
        int op = read_ue(v);
        int diff, num, s, i, j;

        if (v->error || op > 3)
            return -1;
        if (op == 3)
            break;
        if (op == 2 || idx >= num_ref_idx)
            return -1;                      /* long-term pictures */
        diff = read_ue(v) + 1;
        if (diff > max_pic)
            return -1;
        if (op == 0)
            pred = pred - diff < 0 ? pred - diff + max_pic : pred - diff;
        else
            pred = pred + diff >= max_pic ? pred + diff - max_pic
                                          : pred + diff;
        num = pred > sl->frame_num ? pred - max_pic : pred;

        for (s = 0; s < v->num_stores; s++)
            if (v->store[s].ref && pic_num(v, s, sl->frame_num) == num)
                break;
        if (s == v->num_stores)
            return -1;
        for (i = num_ref_idx; i > idx; i--)
            list[i] = list[i - 1];
        list[idx++] = s;
        for (i = j = idx; i <= num_ref_idx; i++)
            if (list[i] != s)
                list[j++] = list[i];
    }

    for (int i = 0; i < num_ref_idx; i++)
    {
        /* an entry nothing fills takes the first of the initial list */
        if (list[i] < 0)
            list[i] = def;
        sl->list[l][i] = list[i];
    }
    sl->list_size[l] = num_ref_idx;
    return 0;
}

/* Picture order count of a frame (8.2.1) */
static int decode_poc(struct h264_dec *v, const struct h264_slice *sl)
{
    const struct h264_sps *sps = v->act_sps;
    bool idr = sl->nal_type == NAL_IDR;
    int top, bottom;

    if (sps->poc_type == 0)
    {
        int max_lsb = 1 << sps->log2_max_poc_lsb;
        int msb;

        if (idr)
            v->prev_poc_msb = v->prev_poc_lsb = 0;
        if (sl->poc_lsb < v->prev_poc_lsb &&
            v->prev_poc_lsb - sl->poc_lsb >= max_lsb / 2)
            msb = v->prev_poc_msb + max_lsb;
        else if (sl->poc_lsb > v->prev_poc_lsb &&
                 sl->poc_lsb - v->prev_poc_lsb > max_lsb / 2)
            msb = v->prev_poc_msb - max_lsb;
        else
            msb = v->prev_poc_msb;
        top = msb + sl->poc_lsb;
        bottom = top + sl->delta_poc_bottom;
        v->poc_msb = msb;
    }
    else
    {
        int offset;

        if (idr)
            offset = 0;
        else if (v->prev_frame_num > sl->frame_num)
            offset = v->prev_frame_num_offset + max_frame_num(v);
        else
            offset = v->prev_frame_num_offset;
        v->frame_num_offset = offset;

        if (sps->poc_type == 2)
        {
            top = idr ? 0 : 2 * (offset + sl->frame_num) -
                            (sl->nal_ref_idc == 0);
            bottom = top;
        }
        else
        {
            int abs_num = sps->poc_cycle_len ? offset + sl->frame_num : 0;
            int expected = 0;

            if (sl->nal_ref_idc == 0 && abs_num > 0)
                abs_num--;
            if (abs_num > 0)
            {
                int cycle = (abs_num - 1) / sps->poc_cycle_len;
                int in_cycle = (abs_num - 1) % sps->poc_cycle_len;
                int delta = 0;

                for (int i = 0; i < sps->poc_cycle_len; i++)
                    delta += sps->offset_for_ref_frame[i];
                expected = cycle * delta;
                for (int i = 0; i <= in_cycle; i++)
                    expected += sps->offset_for_ref_frame[i];
            }
            if (sl->nal_ref_idc == 0)
                expected += sps->offset_for_non_ref_pic;
            top = expected + sl->delta_poc[0];
            bottom = top + sps->offset_for_top_to_bottom + sl->delta_poc[1];
        }
    }
    v->cur_poc_top = top;
    v->cur_poc_bottom = bottom;
    return MIN(top, bottom);
}

/* After a picture: the state the next picture's POC is derived from */
static void update_poc_state(struct h264_dec *v, const struct h264_slice *sl)
{
    if (v->act_sps->poc_type == 0)
    {
        if (sl->nal_ref_idc == 0)
            return;
        /* after operation 5 the frame counts as POC 0 */
        v->prev_poc_msb = sl->mmco5 ? 0 : v->poc_msb;
        v->prev_poc_lsb = sl->mmco5 ? 0 : sl->poc_lsb;
    }
    else
    {
        v->prev_frame_num_offset = sl->mmco5 ? 0 : v->frame_num_offset;
        v->prev_frame_num = sl->mmco5 ? 0 : sl->frame_num;
    }
}

/* dec_ref_pic_marking() of a reference picture, applied after decoding. */
static void mark_picture(struct h264_dec *v, const struct h264_slice *sl)
{
    struct frame_store *cur = &v->store[v->cur];
    int frame_num = sl->frame_num;
    int max_refs = MAX(v->act_sps->num_ref_frames, 1);
    int i, k;

    if (sl->nal_type == NAL_IDR)
    {
        for (i = 0; i < v->num_stores; i++)
            v->store[i].ref = false;
    }
    else if (sl->adaptive_marking)
    {
        for (k = 0; k < sl->mmco_count; k++)
        {
            if (sl->mmco_op[k] == 1)
            {
                int num = frame_num - sl->mmco_arg[k];
                for (i = 0; i < v->num_stores; i++)
                    if (v->store[i].ref &&
                        pic_num(v, i, sl->frame_num) == num)
                        v->store[i].ref = false;
            }
            else if (sl->mmco_op[k] == 5)
            {
                for (i = 0; i < v->num_stores; i++)
                    v->store[i].ref = false;
                frame_num = 0;
            }
            /* 2 and 4 concern long-term pictures, of which there are
             * none */
        }
    }

    /* sliding window; also bounds the DPB of a stream that marks too
     * many pictures adaptively */
    while (num_refs(v) >= max_refs)
    {
        int oldest = -1;
        for (i = 0; i < v->num_stores; i++)
            if (v->store[i].ref && (oldest < 0 ||
                pic_num(v, i, sl->frame_num) <
                pic_num(v, oldest, sl->frame_num)))
                oldest = i;
        v->store[oldest].ref = false;
    }

    cur->ref = true;
    cur->frame_num = frame_num;
    v->prev_ref_frame_num = frame_num;
}

/* ---- Slice header ---- */

/* pred_weight_table(): explicit weights, 1 << denominator and offset 0
 * where a reference has none */
static void read_weights(struct h264_dec *v, struct h264_slice *sl)
{
    int lists = sl->slice_type == SLICE_B ? 2 : 1;

    sl->luma_log2wd = read_ue(v);
    sl->chroma_log2wd = read_ue(v);
    for (int l = 0; l < lists; l++)
        for (int i = 0; i < sl->num_ref_idx[l] && !v->error; i++)
        {
            for (int c = 0; c < 3; c++)
            {
                sl->weight[l][i][c] = 1 << (c ? sl->chroma_log2wd
                                              : sl->luma_log2wd);
                sl->offset[l][i][c] = 0;
            }
            if (read_flag(v))
            {
                sl->weight[l][i][0] = read_se(v);
                sl->offset[l][i][0] = read_se(v);
            }
            if (read_flag(v))
                for (int c = 1; c < 3; c++)
                {
                    sl->weight[l][i][c] = read_se(v);
                    sl->offset[l][i][c] = read_se(v);
                }
        }
}

/* ---- Slice header ---- */

static int parse_slice_header(struct h264_dec *v, int hdr)
{
    struct h264_slice *sl = &v->slice;
    const struct h264_sps *sps;
    const struct h264_pps *pps;
    bool inter;

    sl->nal_type = hdr & 0x1f;
    sl->nal_ref_idc = (hdr >> 5) & 3;
    sl->first_mb = read_ue(v);
    sl->slice_type = read_ue(v);
    if (sl->slice_type > 4)
        sl->slice_type -= 5;
    sl->pps_id = read_ue(v);
    if (v->error || sl->pps_id >= MAX_PPS || !v->pps[sl->pps_id].valid ||
        sl->slice_type > SLICE_I ||
        (sl->nal_type == NAL_IDR && sl->slice_type != SLICE_I) ||
        (sl->nal_type == NAL_IDR && sl->nal_ref_idc == 0))
        return -1;
    pps = &v->pps[sl->pps_id];
    sps = &v->sps[pps->sps_id];
    if (!sps->valid)
        return -1;
    v->act_sps = sps;
    v->act_pps = pps;
    inter = sl->slice_type != SLICE_I;

    sl->direct_spatial = false;
    sl->frame_num = read_bits(v, sps->log2_max_frame_num);
    if (sl->nal_type == NAL_IDR)
        read_ue(v);                         /* idr_pic_id */
    sl->poc_lsb = 0;
    sl->delta_poc_bottom = 0;
    sl->delta_poc[0] = sl->delta_poc[1] = 0;
    if (sps->poc_type == 0)
    {
        sl->poc_lsb = read_bits(v, sps->log2_max_poc_lsb);
        if (pps->bottom_field_pic_order)
            sl->delta_poc_bottom = read_se(v);
    }
    else if (sps->poc_type == 1 && !sps->delta_pic_order_always_zero)
    {
        sl->delta_poc[0] = read_se(v);
        if (pps->bottom_field_pic_order)
            sl->delta_poc[1] = read_se(v);
    }
    if (pps->redundant_pic_cnt && read_ue(v) != 0)
        return 0;                           /* redundant slice: skip */
    if (v->cur < 0)                         /* first slice of a picture */
        v->cur_poc = decode_poc(v, sl);
    if (sl->slice_type == SLICE_B)
        sl->direct_spatial = read_flag(v);

    sl->num_ref_idx[0] = pps->num_ref_idx_default[0];
    sl->num_ref_idx[1] = sl->slice_type == SLICE_B
                         ? pps->num_ref_idx_default[1] : 0;
    sl->list_size[0] = sl->list_size[1] = 0;
    sl->list_modification = false;
    if (inter)
    {
        if (read_flag(v))                    /* num_ref_idx_override */
        {
            sl->num_ref_idx[0] = read_ue(v) + 1;
            if (sl->slice_type == SLICE_B)
                sl->num_ref_idx[1] = read_ue(v) + 1;
        }
        if (v->error || sl->num_ref_idx[0] > MAX_SLICE_REFS ||
            sl->num_ref_idx[1] > MAX_SLICE_REFS)
            return -1;
        if (sl->slice_type == SLICE_B)
            init_lists_b(v, sl);
        else
            init_list_p(v, sl);
        for (int l = 0; l < (sl->slice_type == SLICE_B ? 2 : 1); l++)
        {
            if (sl->list_size[l] == 0)
                return -1;                  /* no reference picture */
            if (read_flag(v))
            {
                sl->list_modification = true;
                if (modify_list(v, sl, l) < 0)
                    return -1;
            }
            else
            {
                /* entries the initial list lacks repeat its first */
                for (int i = sl->list_size[l]; i < sl->num_ref_idx[l]; i++)
                    sl->list[l][i] = sl->list[l][0];
                sl->list_size[l] = sl->num_ref_idx[l];
            }
        }
    }
    sl->weights = (pps->weighted_pred && sl->slice_type == SLICE_P) ||
                  (pps->weighted_bipred == 1 && sl->slice_type == SLICE_B);
    if (sl->weights)
        read_weights(v, sl);

    sl->long_term_reference = false;
    sl->no_output_of_prior_pics = false;
    sl->adaptive_marking = false;
    sl->mmco5 = false;
    sl->mmco_count = 0;
    if (sl->nal_ref_idc != 0)
    {
        if (sl->nal_type == NAL_IDR)
        {
            sl->no_output_of_prior_pics = read_flag(v);
            sl->long_term_reference = read_flag(v);
            if (sl->long_term_reference)
                return -1;
        }
        else if ((sl->adaptive_marking = read_flag(v)))
        {
            for (;;)
            {
                int op = read_ue(v);
                int arg = 0;

                if (v->error || op == 3 || op == 6 || op > 6)
                    return -1;              /* long-term marking */
                if (op == 0)
                    break;
                if (op == 1 || op == 2 || op == 4)
                    arg = read_ue(v) + (op == 1);
                if (sl->mmco_count >= (int)sizeof(sl->mmco_op) ||
                    arg > 0xffff)
                    return -1;
                sl->mmco5 |= op == 5;
                sl->mmco_op[sl->mmco_count] = op;
                sl->mmco_arg[sl->mmco_count++] = arg;
            }
        }
    }

    sl->cabac_init_idc = pps->cabac && inter ? read_ue(v) : 0;
    sl->qp = pps->pic_init_qp + read_se(v);
    sl->dbf_idc = 0;
    sl->dbf_alpha = 0;
    sl->dbf_beta = 0;
    if (pps->deblocking_control)
    {
        sl->dbf_idc = read_ue(v);
        if (sl->dbf_idc != 1)
        {
            sl->dbf_alpha = read_se(v) * 2;
            sl->dbf_beta = read_se(v) * 2;
        }
    }

    if (v->error || sl->qp < 0 || sl->qp > 51 || sl->dbf_idc > 2 ||
        sl->cabac_init_idc > 2 ||
        sl->dbf_alpha < -12 || sl->dbf_alpha > 12 ||
        sl->dbf_beta < -12 || sl->dbf_beta > 12 ||
        sl->first_mb >= sps->wmb * sps->hmb)
        return -1;
    sl->header_bits = 8 + v->rbsp_pos;
    return 1;
}

/* ---- Slice decoding ---- */

static int clip(int lo, int hi, int x)
{
    return x < lo ? lo : x > hi ? hi : x;
}

/* DistScaleFactor of a picture between the list 0 and list 1 ones
 * (8.4.1.2.3), or 1024 where they have the same POC */
static int dist_scale(int poc, int poc0, int poc1)
{
    int tb = clip(-128, 127, poc - poc0);
    int td = clip(-128, 127, poc1 - poc0);
    int tx;

    if (td == 0)
        return 1024;
    tx = (16384 + (td < 0 ? -td : td) / 2) / td;
    return clip(-1024, 1023, (tb * tx + 32) >> 6);
}

/* Default scaling lists (Table 7-3), zigzag order */
static const uint8_t default4[2][16] =
{
    { 6, 13, 13, 20, 20, 20, 28, 28, 28, 28, 32, 32, 32, 37, 37, 42 },
    { 10, 14, 14, 20, 20, 20, 24, 24, 24, 24, 27, 27, 27, 30, 30, 34 },
};
static const uint8_t default8[2][64] =
{
    { 6, 10, 10, 13, 11, 13, 16, 16, 16, 16, 18, 18, 18, 18, 18, 23,
      23, 23, 23, 23, 23, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27,
      27, 27, 27, 27, 29, 29, 29, 29, 29, 29, 29, 31, 31, 31, 31, 31,
      31, 33, 33, 33, 33, 33, 36, 36, 36, 36, 38, 38, 38, 40, 40, 42 },
    { 9, 13, 13, 15, 13, 15, 17, 17, 17, 17, 19, 19, 19, 19, 19, 21,
      21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 22, 24, 24, 24, 24,
      24, 24, 24, 24, 25, 25, 25, 25, 25, 25, 25, 27, 27, 27, 27, 27,
      27, 28, 28, 28, 28, 28, 30, 30, 30, 30, 32, 32, 32, 33, 33, 35 },
};
static const uint8_t raster_to_zigzag4[16] =
{
    0, 1, 5, 6, 2, 4, 7, 12, 3, 8, 11, 13, 9, 10, 14, 15,
};
static const uint8_t raster_to_zigzag8[64] =
{
    0, 1, 5, 6, 14, 15, 27, 28, 2, 4, 7, 13, 16, 26, 29, 42,
    3, 8, 12, 17, 25, 30, 41, 43, 9, 11, 18, 24, 31, 40, 44, 53,
    10, 19, 23, 32, 39, 45, 52, 54, 20, 22, 33, 38, 46, 51, 55, 60,
    21, 34, 37, 47, 50, 56, 59, 61, 35, 36, 48, 49, 57, 58, 62, 63,
};

/* The list a parameter set gives for list i (zigzag order), applying
 * fall-back rule A, or rule B with the sequence-level lists 'seq' */
static const uint8_t *scaling_list(const struct scaling *sc, int i,
                                   const uint8_t *const *seq,
                                   const uint8_t *const *prev)
{
    bool intra = i < 3 || i == 6;

    if (sc->src[i] == SL_LIST)
        return i < 6 ? sc->list4[i] : sc->list8[i - 6];
    if (sc->src[i] == SL_ABSENT)
    {
        if (i != 0 && i != 3 && i < 6)
            return prev[i - 1];
        if (seq)
            return seq[i];
    }
    return i < 6 ? default4[!intra] : default8[!intra];
}


/* ---- Pictures ---- */

/* A store neither referenced, waiting for output nor shown last; the one
 * shown before that only if there is no other */
static int pick_store(const struct h264_dec *v)
{
    int fallback = -1;

    for (int i = 0; i < v->num_stores; i++)
    {
        if (v->store[i].ref || v->store[i].waiting || i == v->last_out)
            continue;
        /* the output before the last may still be read by the display */
        if (i != v->prev_out)
            return i;
        fallback = i;
    }
    return fallback;
}

static void drop_waiting(struct h264_dec *v)
{
    for (int i = 0; i < v->num_stores; i++)
        v->store[i].waiting = false;
}

/* The pictures a stream may decode before an earlier one is output.
 * One store is being decoded and one is on the display; a full set of
 * stores outputs early (output_picture), so references need no share. */
static int reorder_depth(const struct h264_dec *v, const struct h264_sps *sps)
{
    int limit = v->num_stores - 3, depth;

    if (sps->reorder >= 0)
        depth = sps->reorder;
    else if (sps->profile == PROFILE_BASELINE || sps->poc_type == 2)
        depth = 0;                          /* no B pictures */
    else
        depth = MIN(MAX_DPB_MBS / (sps->wmb * sps->hmb), MAX_REF_FRAMES);
    return MIN(MAX(depth, v->reorder_min), limit);
}

/* Queues the decoded picture for output and outputs the earliest one
 * once more than the reordering depth wait, or when no store would be
 * left for the next picture. A picture ordered before one already
 * output came too late: it is not shown, and the depth grows so the
 * rest of the stream keeps its order. Returns the store output, or -1. */
static int output_picture(struct h264_dec *v)
{
    int waiting = 0, free = 0, first = -1;

    if (v->cur >= 0)
    {
        struct frame_store *cur = &v->store[v->cur];

        if (v->have_output && cur->epoch == v->last_out_epoch &&
            cur->poc <= v->last_out_poc)
        {
            if (v->reorder < v->num_stores - 3)
                v->reorder_min = v->reorder = v->reorder + 1;
        }
        else
            cur->waiting = true;
    }
    for (int i = 0; i < v->num_stores; i++)
    {
        const struct frame_store *fs = &v->store[i];

        if (!fs->waiting)
        {
            free += !fs->ref && i != v->last_out && i != v->prev_out;
            continue;
        }
        waiting++;
        if (first < 0 || fs->epoch < v->store[first].epoch ||
            (fs->epoch == v->store[first].epoch &&
             fs->poc < v->store[first].poc))
            first = i;
    }
    if (!waiting || (v->cur >= 0 && waiting <= v->reorder && free > 0))
        return -1;
    v->store[first].waiting = false;
    v->have_output = true;
    v->last_out_epoch = v->store[first].epoch;
    v->last_out_poc = v->store[first].poc;
    return first;
}


static int absdiff(int a, int b)
{
    return a > b ? a - b : b - a;
}

static int dist_scale_factor(const struct h264_dec *v, int s0, int s1)
{
    return dist_scale(v->cur_poc, v->store[s0].poc, v->store[s1].poc);
}

/* Implicit weight of the list 0 picture for a list 0 / list 1 pair
 * (8.4.2.3.1); the list 1 weight is 64 minus it */
static int implicit_weight(const struct h264_dec *v, int s0, int s1)
{
    int poc0 = v->store[s0].poc, poc1 = v->store[s1].poc;
    int w1;

    if (clip(-128, 127, poc1 - poc0) == 0)
        return 32;
    w1 = dist_scale_factor(v, s0, s1) >> 2;
    return w1 < -64 || w1 > 128 ? 32 : 64 - w1;
}

/* The scaling lists of the picture, in raster order (7.4.2.1.1) */
static void fill_scaling(const struct h264_dec *v, struct n5avc_slice *job)
{
    const struct scaling *sps = &v->act_sps->scaling;
    const struct scaling *pps = &v->act_pps->scaling;
    const uint8_t *seq[8], *pic[8];
    static const uint8_t flat[64] =
    {
        16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
        16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
        16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
        16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    };

    for (int i = 0; i < 8; i++)
        seq[i] = sps->present ? scaling_list(sps, i, NULL, seq) : flat;
    for (int i = 0; i < 8; i++)
        pic[i] = pps->present
                 ? scaling_list(pps, i, sps->present ? seq : NULL, pic)
                 : seq[i];

    for (int l = 0; l < 2; l++)
        for (int k = 0; k < 64; k++)
            job->scaling8[l][k] = pic[6 + l][raster_to_zigzag8[k]];
    for (int l = 0; l < 6; l++)
        for (int k = 0; k < 16; k++)
            job->scaling4[l][k] = pic[l][raster_to_zigzag4[k]];
}

/* Everything the engine needs of one slice, from the parsed header and the
 * picture buffer state; nal is the staged NAL unit. */
static void build_job(struct h264_dec *v, const struct h264_slice *sl,
                      const uint8_t *nal, unsigned nal_len, bool first,
                      bool more, struct n5avc_slice *job)
{
    const struct h264_sps *sps = v->act_sps;
    const struct h264_pps *pps = v->act_pps;
    bool b = sl->slice_type == SLICE_B;
    bool p = sl->slice_type == SLICE_P;
    bool intra = sl->slice_type == SLICE_I;
    bool explicit_w = (p && pps->weighted_pred) ||
                      (b && pps->weighted_bipred == 1);

    /* Fields the engine does not read for this slice keep what an earlier
     * slice left: list entries beyond the counts, weights of a slice
     * without explicit ones, scaling lists after the first slice. */
    job->nal = nal;
    job->nal_bytes = nal_len;
    job->header_bits = sl->header_bits;
    job->width = v->pic_w;
    job->height = v->pic_h;
    job->first_mb = sl->first_mb;
    job->slot = v->cur;
    job->first_slice = first;
    job->type = sl->slice_type;             /* P, B, I as the engine */
    job->qp = sl->qp;
    job->reference = sl->nal_ref_idc != 0;
    job->l0_count = intra ? pps->num_ref_idx_default[0] : sl->num_ref_idx[0];
    job->l1_count = b ? sl->num_ref_idx[1] : 0;
    for (int l = 0; l < 2; l++)
        for (unsigned i = 0; i < (l ? job->l1_count : (intra ? 0 : job->l0_count)); i++)
            job->ref_slot[l][i] = sl->list[l][i];
    job->chroma_qp[0] = pps->chroma_qp_offset;
    job->chroma_qp[1] = pps->chroma_qp_offset2;
    job->deblock = sl->dbf_idc;
    job->alpha = sl->dbf_alpha;
    job->beta = sl->dbf_beta;
    job->cabac = pps->cabac;
    job->cabac_init_idc = intra ? 0 : sl->cabac_init_idc;
    job->constrained_intra = pps->constrained_intra;
    job->direct_spatial = sl->direct_spatial;
    job->high_profile = sps->profile == PROFILE_HIGH;
    job->chroma_format = 1;
    job->transform_8x8 = pps->transform_8x8;
    job->weighted_pred = pps->weighted_pred;
    job->weighted_bipred = pps->weighted_bipred;
    job->luma_denom = job->chroma_denom = 0;
    if (explicit_w)
    {
        job->luma_denom = sl->luma_log2wd;
        job->chroma_denom = sl->chroma_log2wd;
        for (int l = 0; l < (b ? 2 : 1); l++)
            for (int i = 0; i < sl->num_ref_idx[l]; i++)
            {
                struct n5avc_weight *w = &job->weight[l][i];

                w->luma[0] = sl->weight[l][i][0];
                w->luma[1] = sl->offset[l][i][0];
                w->cb[0] = sl->weight[l][i][1];
                w->cb[1] = sl->offset[l][i][1];
                w->cr[0] = sl->weight[l][i][2];
                w->cr[1] = sl->offset[l][i][2];
            }
    }
    /* explicit P weights of 128 need their own flag words */
    job->p_weight_flags = 1;
    if (b)
    {
        const struct frame_store *col = &v->store[sl->list[1][0]];
        /* bit 0 frame, bit 2 parity of the co-located frame's closer field,
         * bit 3 short-term, bit 4 direct_8x8_inference, bit 5 progressive */
        bool parity = absdiff(col->poc_top, v->cur_poc) >=
                      absdiff(col->poc_bottom, v->cur_poc);

        job->colocated = 1 | (parity ? 4 : 0) | 8 |
                         (sps->direct_8x8_inference ? 16 : 0) | 32;
        for (int i = 0; i < sl->num_ref_idx[0]; i++)
            job->dist_scale[i] = dist_scale_factor(v, sl->list[0][i],
                                                   sl->list[1][0]);
        if (pps->weighted_bipred == 2)
            for (int l1 = 0; l1 < sl->num_ref_idx[1]; l1++)
                for (int l0 = 0; l0 < sl->num_ref_idx[0]; l0++)
                    job->implicit_w0[l1][l0] =
                        implicit_weight(v, sl->list[0][l0], sl->list[1][l1]);
    }
    /* the engine takes the scaling lists with a picture's first slice */
    job->scaling = sps->profile >= PROFILE_HIGH;
    if (job->scaling && first)
        fill_scaling(v, job);
    job->colocated = b ? job->colocated : 0;
    job->more_slices = more;
    job->planes_clean = 1;
    for (int i = 0; i < v->num_stores; i++)
    {
        job->frame[i].y = (struct n5avc_plane){ v->store[i].y, v->y_size };
        job->frame[i].uv = (struct n5avc_plane){ v->store[i].c, v->c_size };
        job->frame[i].motion = (struct n5avc_plane){ v->store[i].mv, v->mv_size };
    }
}

static int prepare_picture(struct h264_dec *v, const struct h264_slice *sl)
{
    const struct h264_sps *sps = v->act_sps;

    if (sl->first_mb != 0)
        return -1;
    if (sps->wmb * 16 != v->pic_w || sps->hmb * 16 != v->pic_h)
    {
        /* new picture size: only allowed at an IDR picture */
        if (sl->nal_type != NAL_IDR)
            return -1;
        v->pic_w = sps->wmb * 16;
        v->pic_h = sps->hmb * 16;
    }
    if (sl->nal_type != NAL_IDR &&
        sl->frame_num != v->prev_ref_frame_num &&
        sl->frame_num != (v->prev_ref_frame_num + 1) % max_frame_num(v))
        return -1;                          /* lost pictures */
    if (sl->nal_type == NAL_IDR)
    {
        for (int i = 0; i < v->num_stores; i++)
            v->store[i].ref = false;
        if (sl->no_output_of_prior_pics)
            drop_waiting(v);
    }
    /* pictures before an IDR picture or memory management operation 5
     * are output first */
    if (sl->nal_type == NAL_IDR || sl->mmco5)
        v->epoch++;
    v->reorder = reorder_depth(v, sps);
    v->pic_sps_id = v->act_pps->sps_id;
    return 0;
}

static int start_picture(struct h264_dec *v, const struct h264_slice *sl)
{
    struct frame_store *fs;

    if (prepare_picture(v, sl) < 0)
        return -1;
    v->cur = pick_store(v);
    if (v->cur < 0)
        return -1;
    fs = &v->store[v->cur];
    fs->poc = v->cur_poc;
    fs->poc_top = v->cur_poc_top;
    fs->poc_bottom = v->cur_poc_bottom;
    if (sl->mmco5)
    {
        /* after operation 5 the picture counts as POC 0 (8.2.1) */
        fs->poc_top -= v->cur_poc;
        fs->poc_bottom -= v->cur_poc;
        fs->poc = 0;
    }
    fs->epoch = v->epoch;
    return 0;
}

/* Splits the interleaved chroma plane of a picture for the player. */
static void split_chroma(const struct h264_dec *v, int out)
{
    const struct frame_store *fs = &v->store[out];
    const uint32_t *src = (const uint32_t *)fs->c;
    uint16_t *u = (uint16_t *)v->cb;
    uint16_t *w = (uint16_t *)v->cr;
    int n = v->pic_w * v->pic_h / 8;        /* two pixel pairs per word */

    while (n--)
    {
        uint32_t p = *src++;

        *u++ = (p & 0xff) | ((p >> 8) & 0xff00);
        *w++ = ((p >> 8) & 0xff) | ((p >> 16) & 0xff00);
    }
}

/* ---- Engine ---- */

static void engine_close(struct h264_dec *v)
{
    nano5g_avc_api.close();
    v->engine_open = false;
}

/* Waits for the slice in flight, if any. A slice error of a later slice
 * makes the engine ask for the whole picture again, from its first slice.
 * A failure is not fatal: the engine is closed and the picture goes on as
 * the engine left it; the next picture starts it again. */
static void engine_finish(struct h264_dec *v)
{
    int k = v->pend, rc;

    if (k < 0)
        return;
    v->pend = -1;
    rc = nano5g_avc_api.decode_wait();
    if (rc == N5AVC_REDO)
    {
        rc = k < KEPT_SLICES ? N5AVC_OK : N5AVC_STATUS;
        for (int i = 0; i <= k && rc == N5AVC_OK; i++)
            rc = nano5g_avc_api.decode(&v->kept[i].job);
        if (rc == N5AVC_REDO)
            rc = N5AVC_STATUS;
    }
    if (rc != N5AVC_OK)
    {
        engine_close(v);
        v->engine_errors++;
    }
}

/* ---- Public API ---- */

static void plane_sizes(int w, int h, int *y, int *c, int *mv)
{
    *y = ALIGN_UP(ALIGN_UP(h, 64) * w, BUF_ALIGN);
    *c = ALIGN_UP(ALIGN_UP(h / 2, 64) * w, BUF_ALIGN);
    *mv = ALIGN_UP(ALIGN_UP(h / 4, 64) * w, BUF_ALIGN);
}

static int stores_for(int max_w, int max_h)
{
    int mbs = (max_w / 16) * (max_h / 16);
    return MIN(MIN(MAX_DPB_MBS / mbs, MAX_REF_FRAMES) + 4, N5AVC_SLOTS);
}

static bool size_ok(int w, int h)
{
    return w >= 16 && h >= 16 && w <= MAX_WIDTH && h <= MAX_HEIGHT &&
           !(w & 15) && !(h & 15);
}

static size_t buf_size_stores(int max_w, int max_h, int stores)
{
    int y, c, mv;

    plane_sizes(max_w, max_h, &y, &c, &mv);
    return ALIGN_UP(sizeof(struct h264_dec), BUF_ALIGN) +
           ALIGN_UP(N5AVC_SCRATCH_BYTES, BUF_ALIGN) +
           2 * ALIGN_UP(STAGING_SIZE + KEPT_SLICES * SLICE_PAD, BUF_ALIGN) +
           2 * ALIGN_UP(max_w * max_h / 4, BUF_ALIGN) +
           (size_t)stores * (y + c + mv) + BUF_ALIGN;
}

static size_t h264_buf_size(int max_w, int max_h)
{
    if (!size_ok(max_w, max_h))
        return 0;
    return buf_size_stores(max_w, max_h, stores_for(max_w, max_h));
}

static struct hw_video_decoder *h264_open(void *buf, size_t size,
                                          int max_w, int max_h)
{
    /* Validate before multiplication and the macroblock-count division. */
    if (!buf || !size_ok(max_w, max_h))
        return NULL;
    uint8_t *p = (uint8_t *)ALIGN_UP((uintptr_t)buf, BUF_ALIGN);
    struct h264_dec *v = (struct h264_dec *)p;
    size_t chroma = ALIGN_UP(max_w * max_h / 4, BUF_ALIGN);

    /* A smaller buffer than buf_size holds fewer stores (at least four). */
    int stores = stores_for(max_w, max_h);
    while (stores >= 4 && size < buf_size_stores(max_w, max_h, stores))
        stores--;
    if (stores < 4)
        return NULL;

    memset(v, 0, sizeof(*v));
    p += ALIGN_UP(sizeof(*v), BUF_ALIGN);
    v->max_w = max_w;
    v->max_h = max_h;
    v->num_stores = stores;
    plane_sizes(max_w, max_h, &v->y_size, &v->c_size, &v->mv_size);
    v->scratch = p; p += ALIGN_UP(N5AVC_SCRATCH_BYTES, BUF_ALIGN);
    v->nal = p;     p += 2 * ALIGN_UP(STAGING_SIZE + KEPT_SLICES * SLICE_PAD,
                                      BUF_ALIGN);
    v->cb = p;      p += chroma;
    v->cr = p;      p += chroma;
    for (int i = 0; i < v->num_stores; i++)
    {
        v->store[i].y = p;  p += v->y_size;
        v->store[i].c = p;  p += v->c_size;
        v->store[i].mv = p; p += v->mv_size;
    }
    v->last_out = v->prev_out = -1;
    v->pend = -1;
    v->cur = -1;
    v->need_idr = true;

    /* the engine owns the NAL buffer, scratch area and frame stores while
     * it decodes: no dirty line of them may stay in the cache */
    commit_discard_dcache();
    return (struct hw_video_decoder *)v;
}

static int parameter_set(struct h264_dec *v, const uint8_t *nal, int len)
{
    if (len < 2 || (nal[0] & 0x80) || !load_rbsp(v, nal, len))
        return -1;
    switch (nal[0] & 0x1f)
    {
        case NAL_SPS:
            return parse_sps(v);
        case NAL_PPS:
            return parse_pps(v);
        default:
            return -1;
    }
}

static int h264_configure(struct hw_video_decoder *h, const uint8_t *avcc,
                          int len)
{
    struct h264_dec *v = (struct h264_dec *)h;
    int pos, count, ret = 0;

    if (!v || !avcc || len < 4 || (avcc[0] == 1 && len < 7))
        return -1;

    if (avcc[0] != 1)
    {
        pos = 0;
        while (pos < len)
        {
            int start, n;
            if (h264_annexb_next(avcc, len, &pos, &start, &n) <= 0 ||
                (avcc[start] & 0x80)) { ret = -1; break; }
            int type = avcc[start] & 0x1f;
            if (type != NAL_SPS && type != NAL_PPS) continue;
            if (parameter_set(v, avcc + start, n) < 0) { ret = -1; break; }
        }
    }
    else
    {
        pos = 5;
        for (int list = 0; list < 2 && ret == 0; list++)
        {
            count = list == 0 ? avcc[pos++] & 0x1f : avcc[pos++];
            for (int i = 0; i < count; i++)
            {
                int n;

                if (pos + 2 > len)
                {
                    ret = -1;
                    break;
                }
                n = avcc[pos] << 8 | avcc[pos + 1];
                pos += 2;
                if (n < 2 || pos + n > len ||
                    (avcc[pos] & 0x1f) != (list == 0 ? NAL_SPS : NAL_PPS))
                {
                    ret = -1;
                    break;
                }
                if (parameter_set(v, avcc + pos, n) < 0)
                {
                    ret = -1;
                    break;
                }
                pos += n;
            }
            if (ret == 0 && list == 0 && pos >= len)
                ret = -1;
        }
    }

    if (ret == 0)
    {
        /* the first picture must be an IDR picture of a known size */
        ret = -1;
        for (int i = 0; i < MAX_PPS; i++)
            if (v->pps[i].valid && v->sps[v->pps[i].sps_id].valid)
                ret = 0;
    }
    return ret;
}

/* One NAL unit of an access unit; returns 1 after a decoded slice.
 * Negative results identify the failing stage: -1 input, -3 slice header,
 * -4 picture setup, -5 inconsistent access unit or too many slices,
 * -6 engine cannot start, -7 parameter set. */
static int decode_nal(struct h264_dec *v, const uint8_t *nal, int len,
                      bool more)
{
    struct h264_slice *sl = &v->slice;
    bool new_picture;
    int hdr, type, ret, k, ki;
    unsigned offset;

    hdr = nal[0];
    if (hdr & 0x80)
        return -1;
    type = hdr & 0x1f;
    if (v->need_idr && type == NAL_SLICE)
        return 0;                           /* skipped */

    /* SEI, delimiters and other ignored NALs */
    if (type != NAL_SLICE && type != NAL_IDR &&
        type != NAL_SPS && type != NAL_PPS)
        return 0;

    if (type == NAL_SPS || type == NAL_PPS)
        return parameter_set(v, nal, len) < 0 ? -7 : 0;

    /* Everything up to the engine's start runs while the engine decodes
     * the previous slice. */
    if (len < 2 || !load_rbsp(v, nal, len))
        return -1;
    ret = parse_slice_header(v, hdr);
    if (ret <= 0)
        return ret < 0 ? -3 : 0;

    new_picture = v->cur < 0;
    if (new_picture)
    {
        if (start_picture(v, sl) < 0)
            return -4;
        v->pic = *sl;
        v->nal_half ^= 1;
        v->nal_used = 0;
        v->kept_count = 0;
    }
    else if (sl->nal_type != v->pic.nal_type ||
             sl->frame_num != v->pic.frame_num ||
             (sl->nal_ref_idc != 0) != (v->pic.nal_ref_idc != 0) ||
             v->act_pps->sps_id != v->pic_sps_id)
        return -5;          /* an access unit holds one picture */

    k = v->kept_count;
    offset = v->nal_used;
    if (len > N5AVC_MAX_NAL ||
        offset + len + SLICE_PAD > STAGING_SIZE + KEPT_SLICES * SLICE_PAD)
        return -5;
    /* The engine may read past the unit: zeros follow it. The unit is
     * copied into the half the slice in flight does not use. */
    offset += v->nal_half * ALIGN_UP(STAGING_SIZE + KEPT_SLICES * SLICE_PAD,
                                     BUF_ALIGN);
    memcpy(v->nal + offset, nal, len);
    memset(v->nal + offset + len, 0, SLICE_PAD);
    v->nal_used = ALIGN_UP(v->nal_used + len + SLICE_PAD, 64);

    /* The kept jobs of a finished picture are only needed until its
     * slices are done, and a job in flight must not be written. */
    if (new_picture || k >= KEPT_SLICES)
        engine_finish(v);
    if (!v->engine_open)
    {
        /* The rest of a picture the engine failed on is not decoded. The
         * next picture starts the engine again; the frame stores outlive
         * it, so decoding goes on from the references as they are. */
        if (!new_picture)
            return 1;
        if (nano5g_avc_api.open(v->scratch, N5AVC_SCRATCH_BYTES) != 0)
            return -6;
        v->engine_open = true;
    }

    /* Slices beyond the kept ones decode as well; a repeat of such a
     * picture is not possible. */
    ki = MIN(k, KEPT_SLICES - 1);
    build_job(v, sl, v->nal + offset, len, new_picture, more,
              &v->kept[ki].job);
    v->kept_count++;

    /* The engine takes one slice at a time */
    if (!new_picture && k < KEPT_SLICES)
    {
        engine_finish(v);
        if (!v->engine_open)
            return 1;
    }
    if (nano5g_avc_api.decode_start(&v->kept[ki].job) != N5AVC_OK)
    {
        /* Keep playing: the picture is shown as the engine left it */
        engine_close(v);
        v->engine_errors++;
    }
    else
        v->pend = k;
    return 1;
}

/* The last slice NAL unit of the access unit, or NULL */
static const uint8_t *last_slice_nal(const uint8_t *sample, int len,
                                     int nalu_len_size)
{
    const uint8_t *last = NULL;
    int pos = 0;

    while (pos < len)
    {
        int start, n;

        if (nalu_len_size == 0)
        {
            if (h264_annexb_next(sample, len, &pos, &start, &n) <= 0)
                break;
        }
        else
        {
            uint32_t length = 0;

            if (pos + nalu_len_size > len)
                break;
            for (int i = 0; i < nalu_len_size; i++)
                length = length << 8 | sample[pos + i];
            pos += nalu_len_size;
            if (length < 1 || length > (uint32_t)(len - pos))
                break;
            start = pos;
            pos += length;
        }
        if ((sample[start] & 0x1f) == NAL_SLICE ||
            (sample[start] & 0x1f) == NAL_IDR)
            last = sample + start;
    }
    return last;
}

static int h264_decode_sample(struct hw_video_decoder *h,
                              const uint8_t *sample, int len,
                              int nalu_len_size)
{
    struct h264_dec *v = (struct h264_dec *)h;
    int pos = 0, ret = 0, out, cur;
    const uint8_t *last;

    if (!v || !sample || len <= 0 || nalu_len_size < 0 || nalu_len_size > 4)
        return -1;

    last = last_slice_nal(sample, len, nalu_len_size);
    v->cur = -1;
    while (pos < len)
    {
        int start, n;
        if (nalu_len_size == 0)
        {
            if (h264_annexb_next(sample, len, &pos, &start, &n) <= 0)
            { ret = -1; break; }
        }
        else
        {
            uint32_t length = 0;
            if (pos + nalu_len_size > len) { ret = -1; break; }
            for (int i = 0; i < nalu_len_size; i++)
                length = length << 8 | sample[pos + i];
            pos += nalu_len_size;
            if (length < 1 || length > (uint32_t)(len - pos))
            { ret = -1; break; }
            start = pos;
            n = length;
            pos += n;
        }
        ret = decode_nal(v, sample + start, n, sample + start != last);
        if (ret < 0) break;
    }

    if (ret < 0 || pos != len)
    {
        /* resume at the next IDR picture */
        engine_finish(v);
        v->need_idr = true;
        v->cur = -1;
        drop_waiting(v);
        return ret < 0 ? ret : -1;
    }
    if (v->cur < 0)
        return 0;

    cur = v->cur;
    v->need_idr = false;
    if (v->pic.nal_ref_idc != 0)
        mark_picture(v, &v->pic);
    update_poc_state(v, &v->pic);
    out = output_picture(v);
    v->cur = -1;
    if (out < 0)
        return 0;
    /* A picture that is not output yet may still be decoding while the
     * caller shows an earlier one; the one output now must be complete. */
    if (out == cur)
        engine_finish(v);
    v->prev_out = v->last_out;
    v->last_out = out;
    return 1;
}

static void h264_get_frame(const struct hw_video_decoder *d,
                           const uint8_t **y, const uint8_t **cb,
                           const uint8_t **cr, int *w, int *h, int *stride)
{
    const struct h264_dec *v = (const struct h264_dec *)d;
    const struct h264_sps *sps = v->act_sps;
    int luma = 0, chroma = 0;
    int out = v->last_out < 0 ? 0 : v->last_out;

    split_chroma(v, out);

    if (sps)
    {
        luma = sps->crop_top * v->pic_w + sps->crop_left;
        chroma = (sps->crop_top / 2) * (v->pic_w / 2) + sps->crop_left / 2;
    }
    if (y)
        *y = v->store[out].y + luma;
    if (cb)
        *cb = v->cb + chroma;
    if (cr)
        *cr = v->cr + chroma;
    if (w)
        *w = sps ? v->pic_w - sps->crop_left - sps->crop_right : 0;
    if (h)
        *h = sps ? v->pic_h - sps->crop_top - sps->crop_bottom : 0;
    if (stride)
        *stride = v->pic_w;
}

/* The engine's picture as it is: luma and interleaved Cb/Cr planes with
 * the coded width as pitch, the pointers at the visible crop. */
static int h264_native(const struct hw_video_decoder *h,
                       struct hw_video_frame *frame)
{
    const struct h264_dec *v = (const struct h264_dec *)h;
    const struct h264_sps *sps = v->act_sps;

    if (v->last_out < 0 || !sps)
        return -1;
    int crop = sps->crop_top * v->pic_w + sps->crop_left;
    frame->plane[0] = v->store[v->last_out].y + crop;
    frame->plane[1] = v->store[v->last_out].c +
        (sps->crop_top / 2) * v->pic_w + sps->crop_left;
    frame->stride[0] = frame->stride[1] = v->pic_w;
    frame->width = v->pic_w - sps->crop_left - sps->crop_right;
    frame->height = v->pic_h - sps->crop_top - sps->crop_bottom;
    frame->plane[2] = NULL;
    frame->stride[2] = 0;
    frame->format = HW_VIDEO_NV12;
    return 0;
}

static int h264_drain(struct hw_video_decoder *h)
{
    struct h264_dec *v = (struct h264_dec *)h;
    int out;

    engine_finish(v);
    out = output_picture(v);

    if (out < 0)
        return 0;
    v->prev_out = v->last_out;
    v->last_out = out;
    return 1;
}

static void h264_close(struct hw_video_decoder *h)
{
    struct h264_dec *v = (struct h264_dec *)h;

    if (!v)
        return;
    engine_finish(v);
    engine_close(v);
}

const struct hw_video_decoder_api n5g_h264_api =
{
    .buf_size = h264_buf_size,
    .open = h264_open,
    .configure = h264_configure,
    .decode_sample = h264_decode_sample,
    .get_frame = h264_get_frame,
    .close = h264_close,
    .get_native_frame = h264_native,
    .drain = h264_drain,
};
