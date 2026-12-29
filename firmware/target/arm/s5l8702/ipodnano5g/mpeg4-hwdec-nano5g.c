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

/*
 * MPEG-4 Part 2 pictures on the nano 5G engine (nano5g_mp4v_api).
 *
 * Software parses the VOL once and the VOP header of every picture; the
 * engine decodes the macroblock layer from the first bit after the header,
 * predicting from the previous picture. Two frame stores take turns as the
 * reference and the current picture, so the picture returned by the last
 * decode stays valid until the next one. A VOP with vop_coded = 0 repeats
 * the previous picture without touching the engine.
 *
 * Only rectangular, progressive, 8 bit, H.263-quantised video without
 * sprites, OBMC, data partitioning, scalability or complexity estimation
 * is accepted, as the engine takes nothing else. Pictures coded at reduced
 * resolution are dropped.
 * Without a VOL in the configuration the stream is taken as H.263 baseline
 * (short header): pictures start with the H.263 picture start code and
 * the picture size follows from the source format of the first picture.
 * B-VOPs need a third reference and are skipped. Every frame store holds a
 * luma plane and an interleaved CbCr plane, macroblock-aligned in width.
 */

#include "config.h"
#include "system.h"
#include "string.h"
#include "hw_video_decoder.h"
#include "nano5g-mp4v.h"

#define BUF_ALIGN           1024
#define MIN_SIZE            16

/* Chroma byte order in the interleaved plane (Cb first as in NV12) */
#define CHROMA_CB_FIRST     1

#define VOP_START_CODE      0xb6
#define VOP_I               0
#define VOP_P               1
#define VOP_B               2

/* VOL video_object_type_indication values of the studio profiles */
#define OBJECT_STUDIO_CORE  14
#define OBJECT_STUDIO_SIMPLE 15

/* decode_sample() result below zero: no usable decoder or sample pointer */
#define ERR_INPUT           (-1)

struct bits
{
    const uint8_t *p;
    int len;                                /* bytes */
    int pos;                                /* bits */
};

struct vol
{
    int w, h;
    int time_bits, quant_bits;
    bool qpel, resync, reduced_res;
};

struct vop
{
    int type;
    int time_inc;
    bool coded;
    int rounding;
    int dc_thr;
    int quant;
    int fcode_f;
    int bitpos;                             /* of the macroblock data */
};

/* H.263 source formats 1..5: width, height, macroblocks per GOB, GOBs */
static const uint16_t h263_format[5][4] =
{
    { 128, 96, 8, 6 }, { 176, 144, 11, 9 }, { 352, 288, 22, 18 },
    { 704, 576, 88, 18 }, { 1408, 1152, 352, 18 },
};

struct hw_mpeg4
{
    int max_w, max_h;
    struct vol vol;
    int mbw, mbh;
    size_t y_size, c_size;                  /* of one frame store */
    bool engine_open, configured;
    bool short_header;                      /* H.263 baseline stream */
    bool sized;                             /* geometry is known */
    int format;                             /* H.263 source format */
    uint8_t *bits;                          /* access unit for the engine */
    uint8_t *cb, *cr;                       /* planar copy for get_frame() */
    struct n5mp4v_frame store[2];
    int cur;                                /* store the next VOP goes to */
    int last_out;
    bool have_ref;                          /* the other store is valid */
};

/* ---- Bitstream headers ---- */

static uint32_t get_bits(struct bits *b, int n)
{
    uint32_t v = 0;

    while (n--)
    {
        int byte = b->pos >> 3;
        int bit = byte < b->len ? (b->p[byte] >> (7 - (b->pos & 7))) & 1 : 0;

        v = v << 1 | bit;
        b->pos++;
    }
    return v;
}

static int bit_length(uint32_t v)
{
    int n = 0;

    for (; v; v >>= 1)
        n++;
    return n;
}

/* Offset of the start code 00 00 01 <code> (code & mask), or -1 */
static int find_start_code(const uint8_t *p, int len, int code, int mask)
{
    for (int i = 0; i + 3 < len; i++)
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 &&
            (p[i + 3] & mask) == code)
            return i;
    return -1;
}

/* Parses the VOL at its start code. Returns 0, or -1 when the header is
 * damaged or describes video the engine cannot decode. */
static int parse_vol(struct vol *v, const uint8_t *cfg, int len)
{
    int off = find_start_code(cfg, len, 0x20, 0xf0);
    struct bits b;
    int verid = 1, res, shape;

    if (off < 0)
        return -1;
    b.p = cfg + off + 4;
    b.len = len - off - 4;
    b.pos = 0;
    memset(v, 0, sizeof(*v));

    get_bits(&b, 1);                        /* random_accessible_vol */
    res = get_bits(&b, 8);                  /* video_object_type_indication */
    if (res == OBJECT_STUDIO_CORE || res == OBJECT_STUDIO_SIMPLE)
        return -1;
    if (get_bits(&b, 1))                    /* is_object_layer_identifier */
    {
        verid = get_bits(&b, 4);
        get_bits(&b, 3);
    }
    if (get_bits(&b, 4) == 15)              /* aspect_ratio_info */
        get_bits(&b, 16);
    if (get_bits(&b, 1))                    /* vol_control_parameters */
    {
        get_bits(&b, 3);
        if (get_bits(&b, 1))                /* vbv_parameters */
            b.pos += 79;
    }
    shape = get_bits(&b, 2);
    if (shape != 0)                         /* rectangular only */
        return -1;
    get_bits(&b, 1);                        /* marker */
    res = get_bits(&b, 16);                 /* vop_time_increment_resolution */
    get_bits(&b, 1);
    if (res == 0)
        return -1;
    v->time_bits = res < 2 ? 1 : bit_length(res - 1);
    if (v->time_bits > 16)
        return -1;
    if (get_bits(&b, 1))                    /* fixed_vop_rate */
        get_bits(&b, v->time_bits);
    get_bits(&b, 1);
    v->w = get_bits(&b, 13);
    get_bits(&b, 1);
    v->h = get_bits(&b, 13);
    get_bits(&b, 1);
    if (v->w == 0 || v->h == 0 || v->w > N5MP4V_MAX_WIDTH ||
        v->h > N5MP4V_MAX_HEIGHT)
        return -1;
    if (get_bits(&b, 1))                    /* interlaced */
        return -1;
    if (!get_bits(&b, 1))                   /* obmc_disable */
        return -1;
    if (get_bits(&b, verid == 1 ? 1 : 2))   /* sprite_enable */
        return -1;
    v->quant_bits = 5;
    if (get_bits(&b, 1))                    /* not_8_bit */
    {
        /* the engine takes 8 bit video and quantisers up to 31 */
        v->quant_bits = get_bits(&b, 4);
        if (v->quant_bits < 3 || v->quant_bits > 5 || get_bits(&b, 4) != 8)
            return -1;
    }
    if (get_bits(&b, 1))                    /* quant_type: matrices */
        return -1;
    v->qpel = verid != 1 && get_bits(&b, 1);
    if (!get_bits(&b, 1))                   /* complexity_estimation_disable */
        return -1;
    v->resync = !get_bits(&b, 1);           /* resync_marker_disable */
    if (get_bits(&b, 1))                    /* data_partitioned */
        return -1;
    if (verid != 1)
    {
        if (get_bits(&b, 1))                /* newpred_enable */
            return -1;
        v->reduced_res = get_bits(&b, 1);   /* reduced_resolution_vop_enable */
    }
    if (get_bits(&b, 1))                    /* scalability */
        return -1;
    return b.pos > b.len * 8 ? -1 : 0;
}

/* Parses the VOP header at the start code; bit positions count from it. */
static int parse_vop(const struct vol *v, const uint8_t *p, int len,
                     struct vop *vop)
{
    struct bits b = { p, len, 32 };

    memset(vop, 0, sizeof(*vop));
    vop->type = get_bits(&b, 2);
    while (get_bits(&b, 1))                 /* modulo_time_base */
        if (b.pos > len * 8)
            return -1;
    get_bits(&b, 1);
    vop->time_inc = get_bits(&b, v->time_bits);
    get_bits(&b, 1);
    vop->coded = get_bits(&b, 1);
    vop->fcode_f = 1;
    if (vop->coded)
    {
        if (vop->type == VOP_P)
            vop->rounding = get_bits(&b, 1);
        /* a picture coded at reduced resolution cannot be decoded */
        if (v->reduced_res && vop->type <= VOP_P && get_bits(&b, 1))
            return -1;
        vop->dc_thr = get_bits(&b, 3);
        vop->quant = get_bits(&b, v->quant_bits);
        if (vop->type != VOP_I)
            vop->fcode_f = get_bits(&b, 3);
    }
    vop->bitpos = b.pos;
    return b.pos > len * 8 ? -1 : 0;
}

/* Parses the H.263 picture header at its start code (22 bits, byte aligned
 * in the stream). Fills the picture type, source format and quantiser;
 * returns 0, or -1 for a damaged header or one with optional modes. */
static int parse_h263(const uint8_t *p, int len, struct vop *vop, int *format)
{
    struct bits b = { p, len, 22 };

    memset(vop, 0, sizeof(*vop));
    get_bits(&b, 8);                        /* temporal reference */
    if (get_bits(&b, 2) != 2)               /* marker, zero */
        return -1;
    get_bits(&b, 3);                        /* split screen, camera, freeze */
    *format = get_bits(&b, 3);
    if (*format < 1 || *format > 5)         /* 7: extended picture type */
        return -1;
    vop->type = get_bits(&b, 1);            /* 0: I, 1: P */
    if (get_bits(&b, 4))                    /* UMV, SAC, AP, PB */
        return -1;
    if (get_bits(&b, 1))                    /* CPM */
        return -1;
    vop->quant = get_bits(&b, 5);
    vop->coded = true;
    vop->fcode_f = 1;
    while (get_bits(&b, 1))                 /* PEI */
    {
        get_bits(&b, 8);
        if (b.pos > len * 8)
            return -1;
    }
    vop->bitpos = b.pos;
    return b.pos > len * 8 ? -1 : 0;
}

/* Sets the picture geometry; -1 when it does not fit the buffer */
static int set_size(struct hw_mpeg4 *d, int w, int h)
{
    d->mbw = (w + 15) / 16;
    d->mbh = (h + 15) / 16;
    if (d->mbw * 16 > d->max_w || d->mbh * 16 > d->max_h)
        return -1;
    d->vol.w = w;
    d->vol.h = h;
    d->y_size = (size_t)d->mbw * d->mbh * 256;
    d->c_size = d->y_size / 2;
    d->cur = 0;
    d->last_out = -1;
    d->have_ref = false;
    d->sized = true;
    return 0;
}

/* ---- Output ---- */

/* Splits the interleaved chroma plane of the last picture for get_frame() */
static void split_chroma(const struct hw_mpeg4 *d)
{
    const uint32_t *src = (const uint32_t *)d->store[d->last_out].uv.data;
    uint16_t *u = (uint16_t *)d->cb;
    uint16_t *w = (uint16_t *)d->cr;
    size_t n = d->c_size / 4;               /* two pixel pairs per word */

    while (n--)
    {
        uint32_t p = *src++;
        uint32_t even = (p & 0xff) | ((p >> 8) & 0xff00);
        uint32_t odd = ((p >> 8) & 0xff) | ((p >> 16) & 0xff00);
#if CHROMA_CB_FIRST
        *u++ = even;
        *w++ = odd;
#else
        *u++ = odd;
        *w++ = even;
#endif
    }
}

/* ---- Public API ----
 *
 * The caller's buffer holds this structure, the access unit copy handed to
 * the engine, two frame stores and the planar chroma planes. */

static struct hw_mpeg4 *dec(struct hw_video_decoder *h)
{
    return (struct hw_mpeg4 *)h;
}

static bool size_ok(int w, int h)
{
    return w >= MIN_SIZE && h >= MIN_SIZE && w <= N5MP4V_MAX_WIDTH &&
           h <= N5MP4V_MAX_HEIGHT && !(w & 15) && !(h & 15);
}

static size_t bits_size(void)
{
    return ALIGN_UP(N5MP4V_MAX_BYTES + N5MP4V_PADDING, BUF_ALIGN);
}

static size_t mpeg4_buf_size(int max_w, int max_h)
{
    size_t y = (size_t)max_w * max_h;

    if (!size_ok(max_w, max_h))
        return 0;
    return ALIGN_UP(sizeof(struct hw_mpeg4), BUF_ALIGN) + bits_size() +
           2 * (ALIGN_UP(y, BUF_ALIGN) + ALIGN_UP(y / 2, BUF_ALIGN)) +
           2 * ALIGN_UP(y / 4, BUF_ALIGN) + BUF_ALIGN;
}

static struct hw_video_decoder *mpeg4_open(void *buf, size_t size,
                                           int max_w, int max_h)
{
    uint8_t *p;
    struct hw_mpeg4 *d;
    size_t y = (size_t)max_w * max_h;

    if (!buf || !size_ok(max_w, max_h) || size < mpeg4_buf_size(max_w, max_h))
        return NULL;
    p = (uint8_t *)ALIGN_UP((uintptr_t)buf, BUF_ALIGN);
    d = (struct hw_mpeg4 *)p;
    memset(d, 0, sizeof(*d));
    p += ALIGN_UP(sizeof(*d), BUF_ALIGN);
    d->max_w = max_w;
    d->max_h = max_h;
    d->bits = p;
    p += bits_size();
    for (int i = 0; i < 2; i++)
    {
        d->store[i].y = (struct n5mp4v_plane){ p, y };
        p += ALIGN_UP(y, BUF_ALIGN);
        d->store[i].uv = (struct n5mp4v_plane){ p, y / 2 };
        p += ALIGN_UP(y / 2, BUF_ALIGN);
    }
    d->cb = p;
    p += ALIGN_UP(y / 4, BUF_ALIGN);
    d->cr = p;
    d->last_out = -1;
    if (nano5g_mp4v_api.open() != N5MP4V_OK)
        return NULL;
    d->engine_open = true;
    return (struct hw_video_decoder *)d;
}

/* cfg: the DecoderSpecificInfo of the esds (the VOL, possibly after the
 * VOS and VO headers). Returns 0, or -1 for video the engine cannot decode. */
static int mpeg4_configure(struct hw_video_decoder *h,
                           const uint8_t *cfg, int cfg_len)
{
    struct hw_mpeg4 *d = dec(h);

    if (!d)
        return -1;
    d->sized = d->short_header = false;
    d->configured = false;
    if (!cfg || cfg_len <= 0 || find_start_code(cfg, cfg_len, 0x20, 0xf0) < 0)
    {
        /* no VOL: H.263 short header, sized by its first picture */
        memset(&d->vol, 0, sizeof(d->vol));
        d->short_header = true;
        d->format = 0;
    }
    else if (parse_vol(&d->vol, cfg, cfg_len) < 0 ||
             set_size(d, d->vol.w, d->vol.h) < 0)
        return -1;
    d->configured = true;
    return 0;
}

/* A picture that cannot be decoded is dropped, and with it the reference:
 * decoding resumes at the next I-VOP, and playback goes on. */
static int drop(struct hw_mpeg4 *d)
{
    d->have_ref = false;
    return 0;
}

/* Decodes the VOP (or H.263 picture) in one sample: 1 picture, 0 no
 * picture (B-VOP skipped, no reference yet, or the picture was invalid or
 * the engine timed out and was dropped), -1 for a missing decoder or sample.
 * A repeated VOL that differs from the configured one drops the picture. */
static int mpeg4_decode_sample(struct hw_video_decoder *h,
                               const uint8_t *sample, int len,
                               int nalu_len_size)
{
    struct hw_mpeg4 *d = dec(h);
    struct n5mp4v_picture pic;
    struct vop vop;
    int off, vol_off, rc;

    (void)nalu_len_size;
    if (!d || !d->configured || !sample || len <= 0)
        return ERR_INPUT;
    if (len > N5MP4V_MAX_BYTES)
        return drop(d);
    if (d->short_header)
    {
        int fmt = 0;

        for (off = 0; off + 3 <= len; off++)
            if (!sample[off] && !sample[off + 1] &&
                (sample[off + 2] & 0xfc) == 0x80)
                break;
        if (off + 3 > len || parse_h263(sample + off, len - off, &vop, &fmt) < 0)
            return drop(d);
        if (!d->sized)
        {
            if (set_size(d, h263_format[fmt - 1][0], h263_format[fmt - 1][1]) < 0)
                return drop(d);
            d->format = fmt;
        }
        else if (fmt != d->format)
            return drop(d);
    }
    else
    {
        off = find_start_code(sample, len, VOP_START_CODE, 0xff);
        if (off < 0)
            return drop(d);
        vol_off = find_start_code(sample, off, 0x20, 0xf0);
        if (vol_off >= 0)
        {
            struct vol v;

            if (parse_vol(&v, sample + vol_off, off - vol_off) == 0 &&
                memcmp(&v, &d->vol, sizeof(v)))
                return drop(d);
        }
        if (parse_vop(&d->vol, sample + off, len - off, &vop) < 0)
            return drop(d);
        if (vop.type > VOP_P)
            return 0;                       /* B-VOP: skipped */
    }

    if (!vop.coded)
    {
        /* repeat the previous picture */
        return d->have_ref ? 1 : 0;
    }
    if (vop.type == VOP_P && !d->have_ref)
        return 0;                           /* wait for an I-VOP */

    len -= off;
    memcpy(d->bits, sample + off, len);
    memset(d->bits + len, 0, N5MP4V_PADDING);

    memset(&pic, 0, sizeof(pic));
    pic.data = d->bits;
    pic.bytes = len;
    pic.header_bits = vop.bitpos;
    pic.width = d->mbw * 16;
    pic.height = d->mbh * 16;
    pic.type = vop.type == VOP_I ? N5MP4V_I : N5MP4V_P;
    pic.quant = vop.quant;
    pic.fcode_forward = vop.fcode_f;
    pic.rounding = vop.rounding;
    pic.intra_dc_vlc_thr = vop.dc_thr;
    pic.quarter_sample = d->vol.qpel;
    pic.time_increment = vop.time_inc;
    pic.time_increment_bits = d->vol.time_bits;
    if (d->short_header)
    {
        pic.short_header = 1;
        pic.gob_mbs = h263_format[d->format - 1][2];
        pic.gobs = h263_format[d->format - 1][3];
    }
    if (d->have_ref)
        pic.reference = d->store[!d->cur];
    pic.current = d->store[d->cur];

    rc = nano5g_mp4v_api.decode(&pic);
    if (rc != N5MP4V_OK)
    {
        /* resume at the next I-VOP */
        return drop(d);
    }
    d->last_out = d->cur;
    d->have_ref = true;
    d->cur = !d->cur;
    return 1;
}

static void mpeg4_get_frame(const struct hw_video_decoder *h,
                            const uint8_t **y, const uint8_t **cb,
                            const uint8_t **cr, int *w, int *ht,
                            int *stride)
{
    const struct hw_mpeg4 *d = (const struct hw_mpeg4 *)h;
    bool have = d->configured && d->sized && d->last_out >= 0;

    if (have)
        split_chroma(d);
    if (y)
        *y = d->store[have ? d->last_out : 0].y.data;
    if (cb)
        *cb = d->cb;
    if (cr)
        *cr = d->cr;
    if (w)
        *w = have ? d->vol.w : 0;
    if (ht)
        *ht = have ? d->vol.h : 0;
    if (stride)
        *stride = d->mbw * 16;
}

static int mpeg4_get_native_frame(const struct hw_video_decoder *h,
                                  struct hw_video_frame *frame)
{
    const struct hw_mpeg4 *d = (const struct hw_mpeg4 *)h;

    if (!d->configured || !d->sized || d->last_out < 0)
        return -1;
    frame->plane[0] = d->store[d->last_out].y.data;
    frame->plane[1] = d->store[d->last_out].uv.data;
    frame->plane[2] = NULL;
    frame->stride[0] = frame->stride[1] = d->mbw * 16;
    frame->stride[2] = 0;
    frame->width = d->vol.w;
    frame->height = d->vol.h;
    frame->format = CHROMA_CB_FIRST ? HW_VIDEO_NV12 : HW_VIDEO_NV21;
    return 0;
}

static void mpeg4_close(struct hw_video_decoder *h)
{
    struct hw_mpeg4 *d = dec(h);

    if (d && d->engine_open)
    {
        nano5g_mp4v_api.close();
        d->engine_open = false;
    }
}

const struct hw_video_decoder_api n5g_mpeg4_api =
{
    .buf_size = mpeg4_buf_size,
    .open = mpeg4_open,
    .configure = mpeg4_configure,
    .decode_sample = mpeg4_decode_sample,
    .get_frame = mpeg4_get_frame,
    .close = mpeg4_close,
    .get_native_frame = mpeg4_get_native_frame,
};
