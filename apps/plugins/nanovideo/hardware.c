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
/* FFmpeg owns parsing, DPB and frame ordering. This adapter hands each
 * eligible slice of a progressive 8-bit 4:2:0 Baseline/Main/High stream to
 * the nano5g decoder peripheral; register programming follows the iPod OS (see nano5g-avc.h).
 * Verification: until every picture class (I, P, B, reference B) seen since
 * the last IDR has matched software once, software decodes every picture as
 * well and the hardware result is compared. Software state therefore stays
 * complete from that IDR, so a mismatch then falls back without corruption.
 * A failure after that point leaves software without the motion data of
 * hardware pictures; software skips to the next IDR instead of showing
 * mispredicted pictures. */

#include "hardware.h"
#include "mp4v.h"
#include "../../../firmware/export/nano5g-avc.h"
#include "libavcodec/h264dec.h"
#include "libavutil/mem.h"
#include <string.h>
#include <stdbool.h>
#include <stdio.h>
static bool enabled=true;
#define FEATURE_MASK (NVHW_ALL|NVHW_WIDE)
int nv_hardware_send(AVCodecContext *c, const AVPacket *p)
{ return avcodec_send_packet(c, p); }
int nv_hardware_receive(AVCodecContext *c, AVFrame *f)
{ return avcodec_receive_frame(c, f); }
/* MPEG-4 Part 2 / H.263 inverse transforms need not be bit-exact: the
 * engine's pictures differ from FFmpeg's by at most 2 (device). */
static unsigned mp4v_tolerance=2;
void nv_hardware_enable(int value) { enabled=value!=0; }
static bool present_in_place=true;
void nv_hardware_zero_copy(int value) { present_in_place=value!=0; }
extern const struct n5avc_api *nv_avc_api(void);
#define SLOTS N5AVC_SLOTS
/* CLASS_W128: a P picture with an explicit weight of +128 (the default at
 * denominator 7), which needs its own flag words; verified on its own. */
enum { CLASS_I=1, CLASS_P=2, CLASS_B=4, CLASS_BREF=8, CLASS_W128=16 };
/* Pictures a presentation queue may hold beyond the decoder's own: at
 * least the iPod OS's DPB + 4 plus the picture still being shown, and as
 * many as the 12 MiB the player's copy queue would otherwise take, so the
 * queue (and the demuxer's read-ahead to the next audio packet) keeps the
 * depth it has with copies. */
#define PRESENT_SLOTS 5
#define PRESENT_BYTES (12u << 20)
struct slot {
    const uint8_t *key;
    int poc;
    void *allocation;
    struct n5avc_frame frame;
    bool ready, materialized;
    bool orphan;           /* released by the decoder while held: freed on the last release */
    unsigned holds;        /* presentation references */
};
/* A picture's slices so far, to decode it again from its first slice when
 * the engine asks for it (N5AVC_REDO). Their NAL units sit one after the
 * other in the NAL buffer, each followed by zero padding. */
#define KEPT_SLICES 64
struct kept_slice { struct n5avc_slice job; unsigned offset; };
struct hardware {
    const struct n5avc_api *api;
    void *scratch_alloc,*scratch,*nal_alloc,*nal;
    unsigned nal_capacity, nal_used, width,height;
    struct kept_slice *kept;
    unsigned kept_count;   /* slices of the picture in progress; KEPT_SLICES+1: too many to keep */
    bool opened, failed;
    /* picture in progress */
    unsigned current, classes;
    bool picture_hw, shadow;
    /* verification */
    unsigned verified, seen;
    bool shadow_phase;
    bool resync;           /* skipping non-IDR pictures after a late fallback */
    unsigned hw_only;      /* pictures since the last IDR software did not decode */
    enum AVDiscard saved_skip;
    unsigned pictures, unverified_pictures;
    unsigned pending;        /* classes decoded unverified, to compare after the next IDR */
    struct nv_hw_stats stats;
    const char *fallback;
    struct n5avc_status diagnostic;
    struct n5avc_slice job;
    struct nv_hw_pool pool;
    unsigned held_slots;   /* slots with holds, orphans included */
    struct slot slots[SLOTS];
};
static void *alloc_aligned(void **base,size_t size)
{
    *base=av_mallocz(size+1023);
    return *base ? (void *)(((uintptr_t)*base+1023)&~(uintptr_t)1023) : NULL;
}
static void free_slot(struct slot *slot)
{
    av_freep(&slot->allocation);
    memset(slot,0,sizeof(*slot));
}
/* A held slot keeps its planes for the display until its last release. */
static void shutdown(struct hardware *d)
{
    if(d->opened) d->api->close();
    d->opened=false;
    av_freep(&d->scratch_alloc);av_freep(&d->nal_alloc);av_freep(&d->kept);
    d->scratch=d->nal=NULL;d->nal_capacity=d->nal_used=d->kept_count=0;
    for(unsigned i=0;i<SLOTS;i++) {
        struct slot *slot=&d->slots[i];
        if(slot->holds) {
            slot->orphan=true;slot->key=NULL;slot->ready=slot->materialized=false;
        } else free_slot(slot);
    }
    d->picture_hw=d->shadow=false;
}
static size_t slot_planes(const struct hardware *d,size_t *y,size_t *uv,size_t *motion)
{
    *y=FFALIGN(d->width*FFALIGN(d->height,64),1024);
    *uv=FFALIGN(d->width*FFALIGN(d->height/2,64),1024);
    *motion=FFALIGN(d->width*FFALIGN(d->height/4,64),1024);
    return *y+*uv+*motion;
}
static bool allocate_slot(struct hardware *d,struct slot *slot)
{
    size_t y,uv,motion;slot_planes(d,&y,&uv,&motion);
    uint8_t *p=alloc_aligned(&slot->allocation,y+uv+motion);
    if(!p) return false;
    slot->frame=(struct n5avc_frame){{p,y},{p+y,uv},{p+y+uv,motion}};
    return true;
}
/* Pictures the decoder itself keeps: references, pictures waiting for
 * output (FFmpeg derives num_reorder_frames from the level's DPB when the
 * SPS has no bitstream restriction), the picture being decoded and the one
 * being output. */
static unsigned decode_slots(const H264Context *h)
{
    const SPS *s=h->ps.sps;
    unsigned n=s->ref_frame_count+s->num_reorder_frames+2;
    return n<SLOTS ? n : SLOTS;
}
/* At open: allocate the decoder's pictures plus the presentation budget
 * once (pool sized from the stream at open). Slots beyond it
 * are still allocated on demand if FFmpeg keeps more than estimated. */
static void size_pool(struct hardware *d,const H264Context *h)
{
    struct nv_hw_pool *p=&d->pool;
    size_t y,uv,motion;
    p->slot_bytes=slot_planes(d,&y,&uv,&motion);
    p->decode_slots=decode_slots(h);
    unsigned room=present_in_place ? SLOTS-p->decode_slots : 0;
    unsigned depth=PRESENT_BYTES/p->slot_bytes;
    if(depth<PRESENT_SLOTS) depth=PRESENT_SLOTS;
    p->hold_limit=room<depth ? room : depth;
    if(p->hold_limit<3) p->hold_limit=0;  /* too few to show in place: copy */
    unsigned want=p->decode_slots+p->hold_limit,have=0;
    for(unsigned i=0;i<SLOTS && have<want;i++) {
        struct slot *slot=&d->slots[i];
        if(slot->holds) continue;          /* orphan of the previous session */
        if(!slot->allocation && !allocate_slot(d,slot)) break;
        have++;
    }
    if(have>p->slots) p->slots=have;
}
static int find(struct hardware *d,const H264Picture *p)
{
    if(!p || !p->f) return -1;
    for(unsigned i=0;i<SLOTS;i++)
        if(d->slots[i].key && d->slots[i].key==p->f->data[0] && d->slots[i].poc==p->poc) return i;
    return -1;
}
static void protect(struct hardware *d,const H264Picture *p,unsigned *mask)
{
    int k=find(d,p);if(k>=0) *mask|=1u<<k;
}
static int frame_slot(struct hardware *d,H264Context *h)
{
    /* References and pictures still waiting in display order keep their
     * planes; B frames make the second set non-empty. */
    unsigned protected=0;
    for(unsigned i=0;i<SLOTS;i++) if(d->slots[i].holds) protected|=1u<<i;
    for(int i=0;i<h->short_ref_count;i++) protect(d,h->short_ref[i],&protected);
    for(int i=0;i<32;i++) protect(d,h->long_ref[i],&protected);
    for(int i=0;h->delayed_pic[i];i++) protect(d,h->delayed_pic[i],&protected);
    protect(d,h->next_output_pic,&protected);
    /* an allocated free slot first, a new allocation only when none is */
    int k,lazy=-1;
    for(k=0;k<SLOTS;k++) if(!(protected&(1u<<k))) {
        if(d->slots[k].allocation) break;
        if(lazy<0) lazy=k;
    }
    if(k==SLOTS) k=lazy;
    if(k<0) return -1;
    struct slot *slot=&d->slots[k];
    if(!slot->allocation) {
        if(!allocate_slot(d,slot)) return -1;
        unsigned n=0;
        for(unsigned i=0;i<SLOTS;i++) if(d->slots[i].allocation && !d->slots[i].orphan) n++;
        if(n>d->pool.slots) d->pool.slots=n;
    }
    /* FFmpeg may recycle a buffer after its last reference is released.
     * Invalidate the older mapping before associating that address again. */
    for(unsigned i=0;i<SLOTS;i++)
        if(d->slots[i].key==h->cur_pic_ptr->f->data[0]) d->slots[i].key=NULL;
    slot->key=h->cur_pic_ptr->f->data[0];slot->poc=h->cur_pic_ptr->poc;
    slot->ready=slot->materialized=false;
    return k;
}
/* Copy (compare=false) or compare hardware NV12 against the AVFrame. On a
 * difference, describe the first differing macroblock and count them. */
static bool pixels(struct hardware *d,unsigned index,AVFrame *f,bool compare)
{
    struct n5avc_frame *src=&d->slots[index].frame;
    const uint8_t *y=src->y.data,*uv=src->uv.data;
    const unsigned width=d->width,height=d->height;
    if(!compare) {
        for(unsigned row=0;row<height;row++)
            memcpy(f->data[0]+row*f->linesize[0],y+row*width,width);
        for(unsigned row=0;row<height/2;row++) {
            uint8_t *u=f->data[1]+row*f->linesize[1];
            uint8_t *v=f->data[2]+row*f->linesize[2];
            const uint8_t *in=uv+row*width;
            /* Hoist frame metadata out of the inner loop: byte stores may
             * alias the AVFrame itself, so the compiler cannot. */
            for(unsigned col=0;col<width/2;col++) { u[col]=in[col*2];v[col]=in[col*2+1]; }
        }
        return true;
    }
    unsigned bad=0,first_x=0,first_y=0;const char *plane=NULL;
    for(unsigned row=0;row<height;row++) {
        const uint8_t *a=f->data[0]+row*f->linesize[0],*b=y+row*width;
        if(!memcmp(a,b,width)) continue;
        for(unsigned col=0;col<width;col++) if(a[col]!=b[col]) {
            if(!plane) { plane="Y";first_x=col/16;first_y=row/16; }
            bad++;break;
        }
    }
    for(unsigned row=0;row<height/2;row++) {
        const uint8_t *u=f->data[1]+row*f->linesize[1],*v=f->data[2]+row*f->linesize[2];
        const uint8_t *in=uv+row*width;
        for(unsigned col=0;col<width/2;col++)
            if(u[col]!=in[col*2] || v[col]!=in[col*2+1]) {
                if(!plane) { plane="UV";first_x=col/8;first_y=row/8; }
                bad++;break;
            }
    }
    if(!plane) return true;
    if(!d->stats.mismatches)
        snprintf(d->stats.mismatch,sizeof(d->stats.mismatch),
                 "picture %u class %x: first %s MB %u,%u; %u rows differ",
                 d->pictures-1,d->classes,plane,first_x,first_y,bad);
    return false;
}
/* get_scale_factor of FFmpeg, with the iPod OS's 0x400 marker for td == 0 or a
 * long-term list-0 picture (FFmpeg uses 256 there). */
static int scale_factor(const H264SliceContext *sl,int poc,int i)
{
    int poc0=sl->ref_list[0][i].poc, poc1=sl->ref_list[1][0].poc;
    int td=av_clip_int8(poc1-poc0);
    if(!td || sl->ref_list[0][i].parent->long_ref) return 0x400;
    int tb=av_clip_int8(poc-poc0), tx=(16384+(FFABS(td)>>1))/td;
    return av_clip_intp2((tb*tx+32)>>6,10);
}
static int implicit_w0(const H264SliceContext *sl,int poc,int l0,int l1)
{
    const H264Ref *a=&sl->ref_list[0][l0],*b=&sl->ref_list[1][l1];
    if(a->parent->long_ref || b->parent->long_ref) return 32;
    int td=av_clip_int8(b->poc-a->poc);
    if(!td) return 32;
    int tb=av_clip_int8(poc-a->poc), tx=(16384+(FFABS(td)>>1))/td;
    int w1=(tb*tx+32)>>8;
    return w1>=-64 && w1<=128 ? 64-w1 : 32;
}
static unsigned slice_count(const H264Context *h,const H2645NAL *nal,bool *last)
{
    unsigned count=0;*last=true;
    for(int i=0;i<h->pkt.nb_nals;i++) {
        int t=h->pkt.nals[i].type;
        if(t!=H264_NAL_SLICE && t!=H264_NAL_IDR_SLICE) continue;
        count++;
        if(&h->pkt.nals[i]>nal) *last=false;
    }
    return count;
}
/* Returns NULL if the slice can use the hardware, else the reason. */
static const char *eligible(struct hardware *d,H264Context *h,const H2645NAL *nal,unsigned *features)
{
    H264SliceContext *sl=&h->slice_ctx[0];
    const SPS *s=h->ps.sps;const PPS *p=h->ps.pps;
    bool last;unsigned count=slice_count(h,nal,&last);
    unsigned f=0;
    if((s->profile_idc!=66 && s->profile_idc!=77 && s->profile_idc!=88 && s->profile_idc!=100) ||
       s->bit_depth_luma!=8 || s->bit_depth_chroma!=8 || s->chroma_format_idc!=1 ||
       !s->frame_mbs_only_flag || p->slice_group_count>1 || p->redundant_pic_cnt_present ||
       sl->slice_type==AV_PICTURE_TYPE_SP || sl->slice_type==AV_PICTURE_TYPE_SI ||
       h->mb_width>N5AVC_ENGINE_MAX_WIDTH/16 || h->mb_height>N5AVC_ENGINE_MAX_HEIGHT/16 ||
       sl->ref_count[0]>N5AVC_MAX_REFS || sl->ref_count[1]>N5AVC_MAX_REFS ||
       nal->raw_size<=0 || nal->raw_size>N5AVC_MAX_NAL)
        return "Software: format";
    if(p->cabac) f|=NVHW_CABAC;
    if(count>1 || sl->first_mb_addr) f|=NVHW_SLICES;
    if(sl->slice_type_nos==AV_PICTURE_TYPE_B) f|=NVHW_B;
    if((p->weighted_pred && sl->slice_type_nos==AV_PICTURE_TYPE_P) ||
       (p->weighted_bipred_idc && sl->slice_type_nos==AV_PICTURE_TYPE_B)) f|=NVHW_WEIGHTED;
    if(p->transform_8x8_mode) f|=NVHW_8X8;
    if(s->scaling_matrix_present || p->pic_scaling_matrix_present_flag) f|=NVHW_SCALING;
    if(h->mb_width>40 || h->mb_height>30) f|=NVHW_LARGE;
    if(h->mb_width>N5AVC_MAX_WIDTH/16 || h->mb_height>N5AVC_MAX_HEIGHT/16) f|=NVHW_WIDE;
    *features=f;
    d->stats.features_seen|=f;
    if(f&~FEATURE_MASK) return "Software: feature disabled";
    return NULL;
}
static void fill_job(struct hardware *d,H264Context *h,const H2645NAL *nal,struct n5avc_slice *job)
{
    H264SliceContext *sl=&h->slice_ctx[0];
    const SPS *s=h->ps.sps;const PPS *p=h->ps.pps;
    unsigned type=sl->slice_type_nos==AV_PICTURE_TYPE_I ? N5AVC_I :
                  sl->slice_type_nos==AV_PICTURE_TYPE_B ? N5AVC_B : N5AVC_P;
    int poc=h->cur_pic_ptr->poc;
    job->nal=d->nal;job->nal_bytes=nal->raw_size;
    /* End of the slice header; CABAC alignment bits are left to hardware. */
    job->header_bits=get_bits_count(&sl->gb);
    job->width=d->width;job->height=d->height;
    job->first_mb=sl->first_mb_addr;job->first_slice=h->current_slice==1;
    job->type=type;job->qp=sl->qscale;job->reference=nal->ref_idc!=0;
    job->l0_count=type==N5AVC_I ? p->ref_count[0] : sl->ref_count[0];
    job->l1_count=type==N5AVC_B ? sl->ref_count[1] : 0;
    job->chroma_qp[0]=p->chroma_qp_index_offset[0];job->chroma_qp[1]=p->chroma_qp_index_offset[1];
    job->deblock=sl->deblocking_filter<2 ? sl->deblocking_filter^1 : 2;
    job->alpha=sl->slice_alpha_c0_offset;job->beta=sl->slice_beta_offset;
    job->cabac=p->cabac;job->cabac_init_idc=type==N5AVC_I ? 0 : sl->cabac_init_idc;
    job->constrained_intra=p->constrained_intra_pred;
    job->direct_spatial=sl->direct_spatial_mv_pred;
    job->high_profile=s->profile_idc==100;job->chroma_format=s->chroma_format_idc;
    job->transform_8x8=p->transform_8x8_mode;
    job->weighted_pred=p->weighted_pred;job->weighted_bipred=p->weighted_bipred_idc;
    job->luma_denom=job->chroma_denom=0;
    bool explicit=(type==N5AVC_P && p->weighted_pred) || (type==N5AVC_B && p->weighted_bipred_idc==1);
    if(explicit) {
        job->luma_denom=sl->pwt.luma_log2_weight_denom;
        job->chroma_denom=sl->pwt.chroma_log2_weight_denom;
        for(unsigned l=0;l<(type==N5AVC_B?2u:1u);l++)
            for(unsigned i=0;i<sl->ref_count[l];i++) {
                struct n5avc_weight *w=&job->weight[l][i];
                for(unsigned j=0;j<2;j++) {
                    w->luma[j]=sl->pwt.luma_weight[i][l][j];
                    w->cb[j]=sl->pwt.chroma_weight[i][l][0][j];
                    w->cr[j]=sl->pwt.chroma_weight[i][l][1][j];
                }
            }
    }
    job->p_weight_flags=1;
    job->colocated=0;
    if(type==N5AVC_B) {
        const H264Picture *col=sl->ref_list[1][0].parent;
        /* bit0 frame-coded, bit1 MBAFF (0), bit2 col_parity, bit3 not
         * long-term, bit4 direct_8x8_inference, bit5 frame_mbs_only */
        job->colocated=1|(sl->col_parity?4:0)|(col->long_ref?0:8)|
            (s->direct_8x8_inference_flag?16:0)|(s->frame_mbs_only_flag?32:0);
        for(unsigned i=0;i<sl->ref_count[0];i++) job->dist_scale[i]=scale_factor(sl,poc,i);
        if(p->weighted_bipred_idc==2)
            for(unsigned l1=0;l1<sl->ref_count[1];l1++)
                for(unsigned l0=0;l0<sl->ref_count[0];l0++)
                    job->implicit_w0[l1][l0]=implicit_w0(sl,poc,l0,l1);
    }
    /* The iPod OS uploads the fall-back-resolved lists for every profile >= 100
     * stream (flat 16s when none are coded). FFmpeg's PPS copies are already
     * resolved and in raster order. */
    job->scaling=s->profile_idc>=100;
    if(job->scaling) {
        memcpy(job->scaling4,p->scaling_matrix4,sizeof(job->scaling4));
        memcpy(job->scaling8[0],p->scaling_matrix8[0],64);
        memcpy(job->scaling8[1],p->scaling_matrix8[3],64);
    }
}
static bool lists_to_slots(struct hardware *d,H264Context *h,struct n5avc_slice *job)
{
    H264SliceContext *sl=&h->slice_ctx[0];
    unsigned n[2]={job->type==N5AVC_I ? 0 : job->l0_count, job->l1_count};
    for(unsigned l=0;l<2;l++)
        for(unsigned i=0;i<n[l];i++) {
            int k=find(d,sl->ref_list[l][i].parent);
            if(k<0) return false;
            job->ref_slot[l][i]=k;
        }
    return true;
}
static bool weight128(const H264Context *h)
{
    const H264SliceContext *sl=&h->slice_ctx[0];
    if(!h->ps.pps->weighted_pred) return false;
    for(unsigned i=0;i<sl->ref_count[0];i++)
        if(sl->pwt.luma_weight[i][0][0]==128 || sl->pwt.chroma_weight[i][0][0][0]==128 ||
           sl->pwt.chroma_weight[i][0][1][0]==128) return true;
    return false;
}
static unsigned picture_class(H264Context *h,const H2645NAL *nal)
{
    H264SliceContext *sl=&h->slice_ctx[0];
    if(sl->slice_type_nos==AV_PICTURE_TYPE_I) return CLASS_I;
    if(sl->slice_type_nos==AV_PICTURE_TYPE_P) return CLASS_P|(weight128(h) ? CLASS_W128 : 0);
    return nal->ref_idc ? CLASS_BREF : CLASS_B;
}
static void verified_class(struct hardware *d,AVCodecContext *avctx)
{
    unsigned need=CLASS_I|CLASS_P|(avctx->has_b_frames ? CLASS_B : 0)|d->pending;
    if((d->verified&need)==need && !(d->seen&~d->verified)) d->shadow_phase=false;
}
static int decode(H264Context *h,const H2645NAL *nal,void *opaque,int after)
{
    struct hardware *d=opaque;
    if(after) {
        bool last;slice_count(h,nal,&last);
        if(!d->shadow || !d->picture_hw || !last) return 0;
        d->shadow=false;d->stats.compared++;
        if(pixels(d,d->current,h->cur_pic_ptr->f,true)) {
            d->slots[d->current].ready=d->slots[d->current].materialized=true;
            d->verified|=d->classes;
            verified_class(d,h->avctx);
            return 0;
        }
        if(!d->stats.mismatches) d->stats.first_mismatch=d->pictures-1;
        d->stats.mismatches++;
        d->fallback="Software: pixels";
        goto fail;
    }
    /* Resume on the first slice of a new IDR, not on later slices of the
     * IDR picture whose decoding failed. */
    if(d->resync && nal->type==H264_NAL_IDR_SLICE && h->current_slice==1) {
        h->avctx->skip_frame=d->saved_skip;d->resync=false;
    }
    /* Later slices follow their picture's first slice: never decode into
     * a slot that belongs to an earlier picture. */
    if(h->current_slice==1) d->picture_hw=d->shadow=false;
    if(!d->api || d->failed || !h->ps.sps || !h->ps.pps) return 0;
    unsigned features;
    const char *why=eligible(d,h,nal,&features);
    if(why) {
        d->fallback=why;
        /* A stream changing format cannot keep stale hardware references. */
        if(d->opened) goto fail;
        return 0;
    }
    d->fallback="Software: setup";
    if(!d->opened) {
        if(nal->type!=H264_NAL_IDR_SLICE || h->current_slice!=1) return 0;
        d->width=h->mb_width*16;d->height=h->mb_height*16;
        d->scratch=alloc_aligned(&d->scratch_alloc,N5AVC_SCRATCH_BYTES);
        if(!d->scratch) goto fail;
        int rc=d->api->open(d->scratch,N5AVC_SCRATCH_BYTES);
        if(rc) {
            if(d->api->get_status) d->api->get_status(&d->diagnostic);
            d->diagnostic.result=rc;goto fail;
        }
        d->opened=true;
        size_pool(d,h);
    }
    if(d->width!=(unsigned)h->mb_width*16 || d->height!=(unsigned)h->mb_height*16) goto fail;
    bool first=h->current_slice==1;
    if(first) {
        if(nal->type==H264_NAL_IDR_SLICE) {
            d->seen=0;d->hw_only=0;
            /* Software state is complete again from an IDR on. */
            /* A class first seen after the comparison ended (reference B
             * pictures, say) keeps comparing after this IDR until one picture
             * of it matched; a whole GOP compared without one gives it up. */
            if(d->shadow_phase) d->pending&=d->verified;
            d->shadow_phase=
                ((d->verified&(CLASS_I|CLASS_P))!=(CLASS_I|CLASS_P) ||
                 (h->avctx->has_b_frames && !(d->verified&CLASS_B)) || (d->pending&~d->verified));
            d->unverified_pictures=0;
        }
        d->pictures++;d->classes=0;
        int k=frame_slot(d,h);if(k<0) goto fail;
        d->current=k;d->picture_hw=true;
        d->shadow=d->shadow_phase;
    } else if(!d->picture_hw) return 0;
    unsigned cls=picture_class(h,nal);
    d->classes|=cls;d->seen|=cls;
    if(!d->shadow && (cls&~d->verified)) {
        /* A class first seen after the software shadow ended: decode it in
         * hardware and verify it again from the next IDR. */
        d->unverified_pictures++;
        d->pending|=cls&~d->verified;
    }
    if(first) d->nal_used=d->kept_count=0;
    unsigned offset=d->nal_used,need=offset+FFALIGN(nal->raw_size+128,64);
    if(need>d->nal_capacity) {
        /* grow, keeping the picture's earlier slices */
        void *old_alloc=d->nal_alloc,*old=d->nal;
        unsigned capacity=FFALIGN(need+need/2,1024);
        void *grown=alloc_aligned(&d->nal_alloc,capacity);
        if(!grown) { d->nal_alloc=old_alloc;goto fail; }
        if(offset) memcpy(grown,old,offset);
        av_free(old_alloc);
        d->nal=grown;d->nal_capacity=capacity;
    }
    d->nal_used=need;
    memcpy((uint8_t *)d->nal+offset,nal->raw_data,nal->raw_size);
    memset((uint8_t *)d->nal+offset+nal->raw_size,0,need-offset-nal->raw_size);
    struct n5avc_slice *job=&d->job;
    fill_job(d,h,nal,job);
    job->nal=(uint8_t *)d->nal+offset;
    if(!lists_to_slots(d,h,job)) goto fail;
    job->slot=d->current;
    for(unsigned i=0;i<SLOTS;i++)
        job->frame[i]=d->slots[i].orphan ? (struct n5avc_frame){0} : d->slots[i].frame;
    if(!d->kept) d->kept=av_malloc(KEPT_SLICES*sizeof(*d->kept));
    if(d->kept && d->kept_count<KEPT_SLICES) d->kept[d->kept_count]=(struct kept_slice){*job,offset};
    if(d->kept_count<=KEPT_SLICES) d->kept_count++;
    int rc=d->api->decode(job);
    d->stats.submitted++;
    if(rc==N5AVC_REDO) {
        /* once per slice: the picture from its first slice through this one */
        d->stats.picture_redos++;
        size_t used=strlen(d->stats.redo_pictures);
        if(used+12<sizeof(d->stats.redo_pictures))
            snprintf(d->stats.redo_pictures+used,sizeof(d->stats.redo_pictures)-used,"%s%u",used?",":"",d->pictures-1);
        rc=d->kept && d->kept_count<=KEPT_SLICES ? N5AVC_OK : N5AVC_STATUS;
        for(unsigned i=0;!rc && i<d->kept_count;i++) {
            struct n5avc_slice again=d->kept[i].job;
            again.nal=(uint8_t *)d->nal+d->kept[i].offset;
            rc=d->api->decode(&again);
            d->stats.submitted++;
        }
        if(rc==N5AVC_REDO) rc=N5AVC_STATUS;
        else if(!rc) d->stats.picture_redos_ok++;
    }
    if(d->api->get_status) d->api->get_status(&d->diagnostic);
    if(rc) {
        d->diagnostic.result=rc;
        switch(rc) {
        case N5AVC_INVALID:d->fallback="Software: parameters";break;
        case N5AVC_RESET:d->fallback="Software: reset";break;
        case N5AVC_HEADER:d->fallback="Software: NAL timeout";break;
        case N5AVC_TIMEOUT:d->fallback="Software: IRQ timeout";break;
        case N5AVC_STATUS:d->fallback="Software: HW status";break;
        default:d->fallback="Software: decoder";break;
        }
        goto fail;
    }
    if(cls&CLASS_W128) d->stats.weight128++;
    bool last;slice_count(h,nal,&last);
    if(last) d->stats.hardware_pictures++;
    if(d->shadow) return 0;          /* software decodes too; compared after */
    if(job->first_slice) d->hw_only++;
    if(last) d->slots[d->current].ready=true;
    return 1;
fail:
    /* Software fallback may use any live reference or delayed output.
     * Materialize those pictures before releasing the peripheral's buffers.
     * Never copy an unverified/failed hardware result over software pixels. */
    for(unsigned i=0;i<H264_MAX_PICTURE_COUNT;i++) {
        H264Picture *p=&h->DPB[i];int slot=find(d,p);
        if(slot>=0 && d->slots[slot].ready && !d->slots[slot].materialized) {
            pixels(d,slot,p->f,false);d->slots[slot].materialized=true;
        }
    }
    snprintf(d->stats.fallback,sizeof(d->stats.fallback),"%s",d->fallback?d->fallback:"");
    /* Software state is complete unless some picture since the last IDR was
     * decoded by hardware alone. Then resume at the next IDR. */
    if(d->opened && d->hw_only && !d->resync) {
        d->resync=true;d->saved_skip=h->avctx->skip_frame;
        if(h->avctx->skip_frame<AVDISCARD_NONKEY) h->avctx->skip_frame=AVDISCARD_NONKEY;
        d->stats.resyncs++;
        /* The picture in flight is incomplete or mispredicted: FFmpeg drops
         * unrecovered pictures from output (h264_slice.c select_output). */
        if(h->cur_pic_ptr) h->cur_pic_ptr->recovered=0;
    }
    shutdown(d);d->failed=true;return 0;
}
static struct hardware *image_slot(AVCodecContext *c,AVFrame *f,unsigned *index)
{
    if(!c || c->codec_id!=AV_CODEC_ID_H264) return NULL;
    struct hardware *d=((H264Context *)c->priv_data)->nano5g_opaque;
    if(!d || !d->opened || d->failed) return NULL;
    for(unsigned i=0;i<SLOTS;i++) if(d->slots[i].ready && d->slots[i].key==f->data[0]) {
        *index=i;return d;
    }
    return NULL;
}
int nv_hardware_image(AVCodecContext *c,AVFrame *f,const uint8_t *planes[3],int strides[3])
{
    if(nv_mp4v_codec(c)) return nv_mp4v_image(c,f,planes,strides);
    unsigned i;struct hardware *d=image_slot(c,f,&i);
    /* A materialized slot equals the software pixels; either is correct.
     */
    if(!d) return 0;
    planes[0]=d->slots[i].frame.y.data;
    planes[1]=d->slots[i].frame.uv.data;planes[2]=planes[1]+1;
    strides[0]=strides[1]=strides[2]=d->width;
    return 1;
}
void nv_hardware_materialize(AVCodecContext *c,AVFrame *f)
{
    if(nv_mp4v_codec(c)) { nv_mp4v_materialize(c,f);return; }
    unsigned i;struct hardware *d=image_slot(c,f,&i);
    if(d && !d->slots[i].materialized) {
        pixels(d,i,f,false);d->slots[i].materialized=true;
    }
}
int nv_hardware_hold(AVCodecContext *c,AVFrame *f,struct nv_hw_picture *out,int hold)
{
    unsigned i;struct hardware *d=image_slot(c,f,&i);
    if(!d || !d->pool.hold_limit) return 0;
    const SPS *s=((H264Context *)c->priv_data)->ps.sps;
    if(!s || s->crop_left || s->crop_top) return 0;
    struct slot *slot=&d->slots[i];
    if(hold) {
        if(!slot->holds && d->held_slots>=d->pool.hold_limit) {d->pool.hold_refusals++;return -1;}
        if(!slot->holds++) d->held_slots++;
        if(d->held_slots>d->pool.holds_peak) d->pool.holds_peak=d->held_slots;
    }
    out->luma=slot->frame.y.data;out->chroma=slot->frame.uv.data;
    out->pitch=d->width;out->handle=i;
    return 1;
}
static struct slot *held(AVCodecContext *c,int handle,struct hardware **out)
{
    if(!c || c->codec_id!=AV_CODEC_ID_H264 || handle<0 || handle>=SLOTS) return NULL;
    struct hardware *d=((H264Context *)c->priv_data)->nano5g_opaque;
    if(!d || !d->slots[handle].holds) return NULL;
    *out=d;return &d->slots[handle];
}
void nv_hardware_retain(AVCodecContext *c,int handle)
{
    struct hardware *d;struct slot *slot=held(c,handle,&d);
    if(slot) slot->holds++;
}
void nv_hardware_release(AVCodecContext *c,int handle)
{
    struct hardware *d;struct slot *slot=held(c,handle,&d);
    if(!slot || --slot->holds) return;
    d->held_slots--;
    if(slot->orphan) free_slot(slot);
}
void nv_hardware_attach(AVCodecContext *c)
{
    if(enabled && nv_mp4v_codec(c)) { nv_mp4v_attach(c,mp4v_tolerance);return; }
    if(!enabled || !c || c->codec_id!=AV_CODEC_ID_H264 || !nv_avc_api()) return;
    struct hardware *d=av_mallocz(sizeof(*d));if(!d) return;
    d->api=nv_avc_api();d->stats.first_mismatch=-1;
    H264Context *h=c->priv_data;h->nano5g_decode=decode;h->nano5g_opaque=d;
}
void nv_hardware_reset(AVCodecContext *c)
{
    if(nv_mp4v_codec(c)) { nv_mp4v_reset(c);return; }
    if(!c || c->codec_id!=AV_CODEC_ID_H264) return;
    H264Context *h=c->priv_data;struct hardware *d=h->nano5g_opaque;
    if(d) {
        if(d->resync) { c->skip_frame=d->saved_skip;d->resync=false; }
        shutdown(d);d->seen=0;d->shadow_phase=false;
    }
}
void nv_hardware_close(AVCodecContext *c)
{
    if(nv_mp4v_codec(c)) { nv_mp4v_close(c);return; }
    if(!c || c->codec_id!=AV_CODEC_ID_H264) return;
    H264Context *h=c->priv_data;struct hardware *d=h->nano5g_opaque;
    nv_hardware_reset(c);
    /* the display has finished with every held picture by now */
    if(d) for(unsigned i=0;i<SLOTS;i++) free_slot(&d->slots[i]);
    av_freep(&h->nano5g_opaque);h->nano5g_decode=NULL;
}
const char *nv_hardware_name(AVCodecContext *c)
{
    if(nv_mp4v_codec(c)) return nv_mp4v_name(c);
    if(c && c->codec_id==AV_CODEC_ID_H264) {
        H264Context *h=c->priv_data;struct hardware *d=h->nano5g_opaque;
        if(d && d->opened && d->verified && !d->shadow_phase) return "Hardware";
        if(d && d->opened && !d->failed) return "Checking hardware";
        if(d && d->fallback) return d->fallback;
    }
    return "Software";
}
void nv_hardware_report(AVCodecContext *c,char *out,unsigned size)
{
    if(nv_mp4v_codec(c)) { nv_mp4v_report(c,out,size);return; }
    struct hardware *d=NULL;
    if(c && c->codec_id==AV_CODEC_ID_H264) d=((H264Context *)c->priv_data)->nano5g_opaque;
    if(d && d->api && d->api->get_status) {
        int result=d->diagnostic.result;
        d->api->get_status(&d->diagnostic);d->diagnostic.result=result;
    }
    const struct n5avc_status *s=d?&d->diagnostic:NULL;
    snprintf(out,size,"Backend: %s\nResult: %d  Attempts: %u  IRQs: %u\n"
        "Slice errors: %u  Retried OK: %u  Last error: %08lx\n"
        "NAL: %u bytes  Header: %u bits\nReset: %08lx  NAL status: %08lx\n"
        "Completion: %08lx\nIRQ pending: %08lx  Enabled: %08lx\n"
        "Slices: %u  HW pictures: %u  Compared: %u  Mismatches: %u\n%s\n",
        nv_hardware_name(c),s?s->result:0,s?s->attempts:0,s?s->irqs:0,
        s?s->slice_errors:0,s?s->retried_ok:0,(unsigned long)(s?s->last_error:0),
        s?s->nal_bytes:0,s?s->header_bits:0,(unsigned long)(s?s->reset:0),
        (unsigned long)(s?s->header:0),(unsigned long)(s?s->completion:0),
        (unsigned long)(s?s->irq_pending:0),(unsigned long)(s?s->irq_enabled:0),
        d?d->stats.submitted:0,d?d->stats.hardware_pictures:0,d?d->stats.compared:0,
        d?d->stats.mismatches:0,d?d->stats.mismatch:"");
}
