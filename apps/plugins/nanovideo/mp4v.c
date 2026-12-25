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
/* MPEG-4 Part 2 Simple Profile and H.263 (short header) pictures on the
 * nano5g engine at 0x39600000 (nano5g-mp4v.h). FFmpeg parses the VOL and
 * the picture header and owns frame order; this adapter hands the
 * macroblock layer of each eligible I or P picture to the engine, with the
 * previous I/P picture as the reference and NV12 frame stores of its own.
 * Verification: a picture whose class (I, P) has not yet matched software
 * is decoded by software as well and compared. Prediction from a P or I
 * picture needs only its pixels, so a hardware picture copied into
 * FFmpeg's frame ("materialized") leaves software state complete: every
 * fallback continues in software without a gap. The exception is a B-VOP
 * whose future reference was decoded by hardware alone (direct mode reads
 * that picture's motion vectors): such B-VOPs are dropped. */

#include "mp4v.h"
#include "../../../firmware/export/nano5g-mp4v.h"
#include "libavcodec/mpegvideo.h"
#include "libavcodec/mpeg4videodec.h"
#include "libavcodec/mpeg4videodefs.h"
#include "libavutil/mem.h"
#include <string.h>
#include <stdbool.h>
#include <stdio.h>
extern const struct n5mp4v_api *nv_mp4v_api(void);
#define SLOTS 3
enum { CLASS_I = 1, CLASS_P = 2 };
struct slot {
    const uint8_t *key;          /* FFmpeg frame data[0] of the picture */
    void *allocation;
    struct n5mp4v_frame frame;
    bool ready;                  /* holds the decoded picture */
    bool materialized;           /* FFmpeg's frame holds the same pixels */
    bool software;               /* software decoded it too (motion data complete) */
};
struct mp4v {
    const struct n5mp4v_api *api;
    unsigned tolerance;
    void *bits_alloc;
    uint8_t *bits;
    unsigned bits_capacity;
    unsigned width, height, pw, ph;   /* visible size; frame-store size */
    bool opened, failed, picture_hw, shadow;
    unsigned current, cls, verified, pictures;
    const uint8_t *drop_key;     /* B-VOPs predicted from this picture are dropped */
    struct nv_hw_stats stats;
    const char *fallback;
    struct n5mp4v_status diagnostic;
    struct n5mp4v_picture job;
    struct slot slots[SLOTS];
};

int nv_mp4v_codec(const AVCodecContext *c)
{
    return c && (c->codec_id == AV_CODEC_ID_MPEG4 || c->codec_id == AV_CODEC_ID_H263);
}
static struct mp4v *context(AVCodecContext *c)
{
    return nv_mp4v_codec(c) && c->priv_data ? ((MpegEncContext *)c->priv_data)->nano5g_opaque : NULL;
}
static void *alloc_aligned(void **base, size_t size)
{
    *base = av_mallocz(size + 1023);
    return *base ? (void *)(((uintptr_t)*base + 1023) & ~(uintptr_t)1023) : NULL;
}
static void shutdown(struct mp4v *d)
{
    if (d->opened) d->api->close();
    d->opened = false;
    av_freep(&d->bits_alloc);
    d->bits = NULL; d->bits_capacity = 0;
    for (unsigned i = 0; i < SLOTS; i++) {
        av_freep(&d->slots[i].allocation);
        memset(&d->slots[i], 0, sizeof(d->slots[i]));
    }
    d->picture_hw = d->shadow = false;
}
static const uint8_t *key_of(const MPVWorkPicture *p)
{
    return p->ptr && p->ptr->f ? p->ptr->f->data[0] : NULL;
}
static int find(struct mp4v *d, const uint8_t *key)
{
    if (!key) return -1;
    for (unsigned i = 0; i < SLOTS; i++) if (d->slots[i].key == key) return i;
    return -1;
}
/* Copy the visible part of a frame store into an FFmpeg YUV420P frame. */
static void copy_out(struct mp4v *d, unsigned index, AVFrame *f)
{
    const uint8_t *y = d->slots[index].frame.y.data, *uv = d->slots[index].frame.uv.data;
    for (unsigned row = 0; row < d->height; row++)
        memcpy(f->data[0] + row * f->linesize[0], y + row * d->pw, d->width);
    for (unsigned row = 0; row < d->height / 2; row++) {
        uint8_t *u = f->data[1] + row * f->linesize[1], *v = f->data[2] + row * f->linesize[2];
        const uint8_t *in = uv + row * d->pw;
        for (unsigned col = 0; col < d->width / 2; col++) { u[col] = in[2 * col]; v[col] = in[2 * col + 1]; }
    }
}
/* Largest per-pixel difference between the frame store and FFmpeg's frame
 * (0: identical). Describes the first difference once. */
static unsigned compare(struct mp4v *d, unsigned index, const AVFrame *f)
{
    const uint8_t *y = d->slots[index].frame.y.data, *uv = d->slots[index].frame.uv.data;
    unsigned max = 0, rows = 0, fx = 0, fy = 0;
    const char *plane = NULL;
    for (unsigned row = 0; row < d->height; row++) {
        const uint8_t *a = f->data[0] + row * f->linesize[0], *b = y + row * d->pw;
        if (!memcmp(a, b, d->width)) continue;
        rows++;
        for (unsigned col = 0; col < d->width; col++) {
            unsigned diff = a[col] > b[col] ? a[col] - b[col] : b[col] - a[col];
            if (diff && !plane) { plane = "Y"; fx = col / 16; fy = row / 16; }
            if (diff > max) max = diff;
        }
    }
    bool uv_bad = false;
    for (unsigned row = 0; row < d->height / 2; row++) {
        const uint8_t *u = f->data[1] + row * f->linesize[1], *v = f->data[2] + row * f->linesize[2];
        const uint8_t *in = uv + row * d->pw;
        bool bad = false;
        for (unsigned col = 0; col < d->width / 2; col++) {
            unsigned du = u[col] > in[2 * col] ? u[col] - in[2 * col] : in[2 * col] - u[col];
            unsigned dv = v[col] > in[2 * col + 1] ? v[col] - in[2 * col + 1] : in[2 * col + 1] - v[col];
            unsigned diff = du > dv ? du : dv;
            if (diff) {
                bad = true;
                if (!plane) { plane = "UV"; fx = col / 8; fy = row / 8; }
            }
            if (diff > max) max = diff;
        }
        rows += bad; uv_bad |= bad;
    }
    if (!max) return 0;
    /* The chroma layout of a frame store is inferred (interleaved); on a
     * chroma difference also try two planes (Cb then Cr). */
    bool planar = uv_bad;
    for (unsigned row = 0; planar && row < d->height / 2; row++) {
        const uint8_t *cb = uv + row * (d->pw / 2), *cr = uv + d->pw * d->ph / 4 + row * (d->pw / 2);
        planar = !memcmp(f->data[1] + row * f->linesize[1], cb, d->width / 2) &&
                 !memcmp(f->data[2] + row * f->linesize[2], cr, d->width / 2);
    }
    if (!d->stats.mismatch[0])
        snprintf(d->stats.mismatch, sizeof(d->stats.mismatch),
                 "picture %u class %x: first %s MB %u,%u; %u rows, max %u%s",
                 d->pictures - 1, d->cls, plane, fx, fy, rows, max, planar ? "; uv planar" : "");
    return max;
}
static void materialize(struct mp4v *d, const MPVWorkPicture *p)
{
    int k = find(d, key_of(p));
    if (k >= 0 && d->slots[k].ready && !d->slots[k].materialized) {
        copy_out(d, k, p->ptr->f);
        d->slots[k].materialized = true;
    }
}
static const unsigned h263_formats[][4] = {   /* width, height, MBs per GOB, GOBs */
    {128, 96, 8, 6}, {176, 144, 11, 9}, {352, 288, 22, 18}, {704, 576, 88, 18}, {1408, 1152, 352, 18},
};
static int h263_format(const MpegEncContext *s)
{
    for (unsigned i = 0; i < sizeof(h263_formats) / sizeof(h263_formats[0]); i++)
        if (s->width == (int)h263_formats[i][0] && s->height == (int)h263_formats[i][1]) return i;
    return -1;
}
/* NULL if the picture can use the engine, else the reason. */
static const char *eligible(struct mp4v *d, MpegEncContext *s)
{
    unsigned f = 0;
    if (s->width <= 0 || s->height <= 0 || s->width > N5MP4V_MAX_WIDTH || s->height > N5MP4V_MAX_HEIGHT ||
        s->avctx->pix_fmt != AV_PIX_FMT_YUV420P || !s->cur_pic.ptr || !s->cur_pic.ptr->f ||
        s->gb.size_in_bits <= 0 || s->gb.size_in_bits / 8 > N5MP4V_MAX_BYTES)
        return "Software: format";
    if (s->codec_id == AV_CODEC_ID_MPEG4) {
        const Mpeg4DecContext *ctx = (const Mpeg4DecContext *)s;
        /* the VOL features the iPod OS refuses, and
         * data partitioning, which it parses but does not pass on */
        if (s->studio_profile || ctx->shape != RECT_SHAPE || !s->progressive_sequence ||
            ctx->vol_sprite_usage || s->mpeg_quant || ctx->quant_precision != 5 || ctx->new_pred ||
            ctx->scalability || s->data_partitioning || ctx->rvlc || ctx->cplx_estimation_trash_i ||
            ctx->cplx_estimation_trash_p || ctx->cplx_estimation_trash_b || ctx->time_increment_bits > 16)
            return "Software: format";
        if (s->quarter_sample) f |= NVHW_QPEL;
        if (ctx->resync_marker) f |= NVHW_RESYNC;
    } else {
        /* baseline H.263 only: the iPod OS reads and discards the optional
         * mode bits */
        if (s->h263_plus || s->h263_long_vectors || s->obmc || s->pb_frame || s->h263_aic ||
            s->umvplus || s->loop_filter || s->modified_quant || s->alt_inter_vlc ||
            s->h263_slice_structured || h263_format(s) < 0)
            return "Software: format";
        f |= NVHW_SHORT_HEADER;
    }
    d->stats.features_seen |= f;
    if (s->pict_type == AV_PICTURE_TYPE_B) return "Software: B-VOP";
    if (s->pict_type != AV_PICTURE_TYPE_I && s->pict_type != AV_PICTURE_TYPE_P) return "Software: format";
    return NULL;
}
static int frame_slot(struct mp4v *d, MpegEncContext *s)
{
    int keep[2] = {find(d, key_of(&s->last_pic)), find(d, key_of(&s->next_pic))};
    const uint8_t *key = key_of(&s->cur_pic);
    int k;
    for (k = 0; k < SLOTS; k++) if (k != keep[0] && k != keep[1] && d->slots[k].key != key) break;
    if (k == SLOTS) for (k = 0; k < SLOTS; k++) if (k != keep[0] && k != keep[1]) break;
    if (k == SLOTS) return -1;
    struct slot *slot = &d->slots[k];
    if (!slot->allocation) {
        size_t y = (size_t)d->pw * d->ph;
        uint8_t *p = alloc_aligned(&slot->allocation, y + FFALIGN(y / 2, 1024));
        if (!p) return -1;
        slot->frame = (struct n5mp4v_frame){{p, y}, {p + y, y / 2}};
    }
    /* FFmpeg recycles frame buffers: drop an older mapping of this key. */
    for (unsigned i = 0; i < SLOTS; i++) if (d->slots[i].key == key) d->slots[i].key = NULL;
    slot->key = key;
    slot->ready = slot->materialized = slot->software = false;
    return k;
}
/* Copy the access unit into the DMA buffer, starting at the VOP start code
 * (MPEG-4) or the picture start code (H.263) as the iPod OS does. */
static bool load_bits(struct mp4v *d, MpegEncContext *s, struct n5mp4v_picture *p)
{
    const uint8_t *buf = s->gb.buffer;
    unsigned size = s->gb.size_in_bits / 8, bits = get_bits_count(&s->gb), start = 0;
    for (unsigned i = 0; i + 4 <= size && 8 * (i + 4) <= bits; i++) {
        if (buf[i] || buf[i + 1]) continue;
        if (s->codec_id == AV_CODEC_ID_MPEG4 ? buf[i + 2] == 1 && buf[i + 3] == 0xb6 : (buf[i + 2] & 0xfc) == 0x80) {
            start = i;
            if (s->codec_id != AV_CODEC_ID_MPEG4) break;
        }
    }
    unsigned bytes = size - start;
    if (bytes + N5MP4V_PADDING > d->bits_capacity) {
        av_freep(&d->bits_alloc);
        d->bits_capacity = FFALIGN(bytes + N5MP4V_PADDING, 1024);
        d->bits = alloc_aligned(&d->bits_alloc, d->bits_capacity);
        if (!d->bits) { d->bits_capacity = 0; return false; }
    }
    memcpy(d->bits, buf + start, bytes);
    memset(d->bits + bytes, 0, N5MP4V_PADDING);
    p->data = d->bits; p->bytes = bytes; p->header_bits = bits - 8 * start;
    return p->header_bits < 8 * bytes;
}
static void fill(struct mp4v *d, MpegEncContext *s, struct n5mp4v_picture *p)
{
    p->width = d->pw; p->height = d->ph;
    p->type = s->pict_type == AV_PICTURE_TYPE_I ? N5MP4V_I : N5MP4V_P;
    p->quant = s->qscale;
    p->fcode_backward = 0;
    if (s->codec_id == AV_CODEC_ID_MPEG4) {
        const Mpeg4DecContext *ctx = (const Mpeg4DecContext *)s;
        p->short_header = 0;
        p->fcode_forward = p->type == N5MP4V_I ? 1 : s->f_code;
        p->rounding = s->no_rounding;
        p->intra_dc_vlc_thr = ctx->nano5g_intra_dc_vlc_thr;
        p->quarter_sample = s->quarter_sample;
        p->quant_type = 0;
        p->time_increment = ctx->nano5g_time_increment;
        p->time_increment_bits = ctx->time_increment_bits;
        p->gob_mbs = p->gobs = 0;
    } else {
        /* fcode 1, rounding 0, threshold 0, no time fields */
        const unsigned *fmt = h263_formats[h263_format(s)];
        p->short_header = 1;
        p->fcode_forward = 1; p->rounding = 0; p->intra_dc_vlc_thr = 0;
        p->quarter_sample = p->quant_type = 0;
        p->time_increment = p->time_increment_bits = 0;
        p->gob_mbs = fmt[2]; p->gobs = fmt[3];
    }
}
static int fail(struct mp4v *d, MpegEncContext *s)
{
    /* Software may predict from any live reference: copy hardware-only
     * pictures into FFmpeg's frames before the frame stores go away. */
    materialize(d, &s->last_pic);
    materialize(d, &s->next_pic);
    int k = find(d, key_of(&s->next_pic));
    if (k >= 0 && d->slots[k].ready && !d->slots[k].software) {
        d->drop_key = d->slots[k].key;
        d->stats.resyncs++;
    }
    snprintf(d->stats.fallback, sizeof(d->stats.fallback), "%s", d->fallback ? d->fallback : "");
    shutdown(d);
    d->failed = true;
    return 0;
}
static int decode(MpegEncContext *s, void *opaque, int after)
{
    struct mp4v *d = opaque;
    if (after) {
        if (!d->shadow || !d->picture_hw) return 0;
        d->shadow = false;
        d->stats.compared++;
        unsigned max = compare(d, d->current, s->cur_pic.ptr->f);
        d->slots[d->current].software = true;
        if (max > d->stats.max_diff) d->stats.max_diff = max;
        if (max <= d->tolerance) {
            if (max) d->stats.inexact++;
            d->slots[d->current].ready = d->slots[d->current].materialized = true;
            d->verified |= d->cls;
            return 0;
        }
        if (!d->stats.mismatches) d->stats.first_mismatch = d->pictures - 1;
        d->stats.mismatches++;
        d->fallback = "Software: pixels";
        return fail(d, s);
    }
    d->picture_hw = d->shadow = false;
    if (s->pict_type != AV_PICTURE_TYPE_B) d->drop_key = NULL;
    if (!d->api) return 0;
    const char *why = d->failed ? NULL : eligible(d, s);
    if (why) {
        d->fallback = why;
        if (d->opened) fail(d, s);
    }
    /* Direct mode of a B-VOP reads its future reference's motion vectors,
     * which software lacks for a picture only the engine decoded: drop. */
    if (d->failed || why)
        return s->pict_type == AV_PICTURE_TYPE_B && d->drop_key && key_of(&s->next_pic) == d->drop_key ? -1 : 0;
    d->fallback = "Software: setup";
    if (!d->opened) {
        if (s->pict_type != AV_PICTURE_TYPE_I) return 0;     /* start at an I picture */
        d->width = s->width; d->height = s->height;
        d->pw = FFALIGN(s->width, 16); d->ph = FFALIGN(s->height, 16);
        int rc = d->api->open();
        if (rc) {
            if (d->api->get_status) d->api->get_status(&d->diagnostic);
            d->diagnostic.result = rc;
            d->fallback = "Software: engine busy";
            return fail(d, s);
        }
        d->opened = true;
    }
    if (d->width != (unsigned)s->width || d->height != (unsigned)s->height) return fail(d, s);
    unsigned cls = s->pict_type == AV_PICTURE_TYPE_I ? CLASS_I : CLASS_P;
    struct n5mp4v_picture *p = &d->job;
    memset(p, 0, sizeof(*p));
    /* The iPod OS programs the previous picture as the reference of an I
     * picture too; P pictures need it. */
    int ref = find(d, key_of(&s->last_pic));
    if (cls == CLASS_P && ref < 0) return fail(d, s);
    d->pictures++;
    d->cls = cls;
    int k = frame_slot(d, s);
    if (k < 0) return fail(d, s);
    d->current = k;
    bool shadow = !(d->verified & cls);
    /* software decodes this picture too: it predicts from FFmpeg's frame */
    if (shadow && cls == CLASS_P) materialize(d, &s->last_pic);
    if (!load_bits(d, s, p)) return fail(d, s);
    fill(d, s, p);
    if (ref >= 0) p->reference = d->slots[ref].frame;
    p->current = d->slots[k].frame;
    int rc = d->api->decode(p);
    d->stats.submitted++;
    if (d->api->get_status) d->api->get_status(&d->diagnostic);
    if (rc) {
        d->diagnostic.result = rc;
        d->fallback = rc == N5MP4V_TIMEOUT ? "Software: IRQ timeout" :
                      rc == N5MP4V_INVALID ? "Software: parameters" : "Software: decoder";
        return fail(d, s);
    }
    d->stats.hardware_pictures++;
    d->picture_hw = true;
    if (shadow) { d->shadow = true; return 0; }   /* compared after software */
    d->slots[k].ready = true;
    return 1;
}
void nv_mp4v_attach(AVCodecContext *c, unsigned tolerance)
{
    if (!nv_mp4v_codec(c) || !c->priv_data || !nv_mp4v_api()) return;
    struct mp4v *d = av_mallocz(sizeof(*d));
    if (!d) return;
    d->api = nv_mp4v_api(); d->tolerance = tolerance;
    d->stats.first_mismatch = -1;
    MpegEncContext *s = c->priv_data;
    s->nano5g_decode = decode; s->nano5g_opaque = d;
}
static struct mp4v *usable(AVCodecContext *c, AVFrame *f, unsigned *index)
{
    struct mp4v *d = context(c);
    if (!d || !d->opened || d->failed || !f) return NULL;
    int k = find(d, f->data[0]);
    if (k < 0 || !d->slots[k].ready) return NULL;
    *index = k;
    return d;
}
int nv_mp4v_image(AVCodecContext *c, AVFrame *f, const uint8_t *planes[3], int strides[3])
{
    unsigned i;
    struct mp4v *d = usable(c, f, &i);
    if (!d) return 0;
    planes[0] = d->slots[i].frame.y.data;
    planes[1] = d->slots[i].frame.uv.data; planes[2] = planes[1] + 1;
    strides[0] = strides[1] = strides[2] = d->pw;
    return 1;
}
void nv_mp4v_materialize(AVCodecContext *c, AVFrame *f)
{
    unsigned i;
    struct mp4v *d = usable(c, f, &i);
    if (d && !d->slots[i].materialized) { copy_out(d, i, f); d->slots[i].materialized = true; }
}
void nv_mp4v_reset(AVCodecContext *c)
{
    struct mp4v *d = context(c);
    if (d) { shutdown(d); d->drop_key = NULL; }
}
void nv_mp4v_close(AVCodecContext *c)
{
    struct mp4v *d = context(c);
    if (!d) return;
    shutdown(d);
    MpegEncContext *s = c->priv_data;
    s->nano5g_decode = NULL;
    av_freep(&s->nano5g_opaque);
}
const char *nv_mp4v_name(AVCodecContext *c)
{
    struct mp4v *d = context(c);
    if (d && d->opened && d->verified) return "Hardware";
    if (d && d->opened && !d->failed) return "Checking hardware";
    if (d && d->fallback) return d->fallback;
    return "Software";
}
/* Compact: the report value is kept short. */
void nv_mp4v_report(AVCodecContext *c, char *out, unsigned size)
{
    struct mp4v *d = context(c);
    const struct n5mp4v_status *s = d ? &d->diagnostic : NULL;
    snprintf(out, size, "r%d a%u i%u lost %u to %lx/%lx/%lx/%lx top %lx vld %lx blk %lx dma %lx par %lx q %lx "
        "t %lx sel %lx skip %u/%u hdr %u len %u pend %lx en %lx\n%s\n",
        s ? s->result : 0, s ? s->attempts : 0, s ? s->irqs : 0, s ? s->lost_irqs : 0,
        (unsigned long)(s ? s->timeout_top : 0), (unsigned long)(s ? s->timeout_dma : 0),
        (unsigned long)(s ? s->timeout_vld : 0), (unsigned long)(s ? s->timeout_block : 0),
        (unsigned long)(s ? s->top : 0), (unsigned long)(s ? s->vld : 0),
        (unsigned long)(s ? s->block : 0), (unsigned long)(s ? s->dma : 0),
        (unsigned long)(s ? s->params : 0), (unsigned long)(s ? s->quant : 0),
        (unsigned long)(s ? s->time : 0), (unsigned long)(s ? s->select : 0),
        s ? s->skip_bytes : 0, s ? s->skip_bits : 0, s ? s->header_bits : 0, s ? s->bytes : 0,
        (unsigned long)(s ? s->irq_pending : 0), (unsigned long)(s ? s->irq_enabled : 0),
        nv_mp4v_name(c));
}
