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
/* Nano5g AVC control, following the iPod OS. Progressive 8-bit 4:2:0 Baseline/Main/High slices. */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "clocking-s5l8702.h"
#include "s5l87xx.h"
#include "nano5g-avc.h"
#include "nano5g-mp4v.h"
#include <string.h>
#define REG(off) (*(volatile uint32_t *)(0x38f00000u+(off)))
#define PHYS(p) ((uintptr_t)(p)&0x7fffffffu)
#define IRQ_BIT (1u << 3)
static bool opened;
static struct semaphore completion;
static uint32_t saved_bus;
static struct n5avc_status diagnostics;
static volatile unsigned irq_count;
static const struct n5avc_slice *in_flight;  /* started, not yet completed */
static void decoder_status(struct n5avc_status *out) { *out=diagnostics; }
int nano5g_avc_is_open(void) { return opened; }
static int snapshot(int result)
{
    diagnostics.result=result;
    diagnostics.irqs=irq_count;
    if (opened) {
        diagnostics.reset=REG(0x1004);
        diagnostics.header=REG(0x1628);
        diagnostics.completion=REG(0x1074);
        diagnostics.irq_pending=VIC1RAWINTR;
        diagnostics.irq_enabled=VIC1INTENABLE;
    }
    return result;
}
static void gates(bool on)
{
    /* The iPod OS clock_gate_set(0x41): the clock table has masks in
     * columns +10/+14, selecting 3c500068 bit2 / 3c50006c bit18. */
    clockgate_enable(98,on); clockgate_enable(146,on);
}
void INT_IRQ35(void)
{
    REG(0x10c0)=0;
    irq_count++;
    semaphore_release(&completion);
}
static bool reset(unsigned mask)
{
    REG(0x1004)=mask;
    for (unsigned i=0;i<10000;i++) if (!(REG(0x1004)&1)) return true;
    return false;
}
/* After a slice error the iPod OS resets the decoding core
 * (0x3e0) and polls the whole register to 0, then goes on with the next
 * slice of the same picture. */
static bool core_reset(void)
{
    REG(0x1004)=0x3e0;
    for (unsigned i=0;i<10000;i++) if (!REG(0x1004)) return true;
    return false;
}
static void decoder_close(void)
{
    if (!opened) return;
    in_flight=NULL;
    VIC1INTENCLEAR=IRQ_BIT;
    REG(0x10c0)=0;
    reset(REG(0x1004)|0x7ff);
    gates(false);
    /* Restore only the bit this driver owns. */
    *(volatile uint32_t *)0x3e000004 =
        (*(volatile uint32_t *)0x3e000004 & ~1u) | saved_bus;
    opened=false;
}
static bool aligned(const void *p)
{
    return p && !(PHYS(p)&1023);
}
static bool dma_range(const void *p, size_t bytes)
{
    uintptr_t address=PHYS(p);
    return address>=0x08000000u && address<0x0c000000u &&
           bytes<=0x0c000000u-address;
}
static int decoder_open(void *scratch,size_t bytes)
{
    /* 0x3e000004 bit 0 selects one engine: never while the MPEG-4 one is open */
    if (opened || nano5g_mp4v_is_open() || !aligned(scratch) || bytes<N5AVC_SCRATCH_BYTES ||
        !dma_range(scratch,N5AVC_SCRATCH_BYTES)) return -1;
    memset(&diagnostics,0,sizeof(diagnostics));irq_count=0;
    semaphore_init(&completion,1,0);
    memset(scratch,0,N5AVC_SCRATCH_BYTES);
    commit_dcache_range(scratch,N5AVC_SCRATCH_BYTES);
    discard_dcache_range(scratch,N5AVC_SCRATCH_BYTES);
    gates(true);opened=true;
    uint32_t bus=*(volatile uint32_t *)0x3e000004;
    saved_bus=bus & 1;
    *(volatile uint32_t *)0x3e000004=bus | 1;
    if (!reset(REG(0x1004)|0x7ff)) { snapshot(N5AVC_RESET);decoder_close();return N5AVC_RESET; }
    REG(0x1204)=PHYS(scratch)>>10;
    REG(0x1208)=(PHYS(scratch)+0x4000)>>10;
    REG(0x10c4)=1;REG(0x1808)=0;REG(0x10d0)=0xff;
    REG(0x10d8)=(REG(0x10d8)&~3u)|3;
    REG(0x10d8)=(REG(0x10d8)&~3u)|1;
    VIC1INTENABLE=IRQ_BIT;
    return 0;
}
static bool plane_valid(const struct n5avc_plane *p,size_t bytes)
{
    return aligned(p->data) && p->bytes>=bytes && dma_range(p->data,bytes);
}
static bool slice_valid(const struct n5avc_slice *s)
{
    if (!s->nal || !s->nal_bytes || s->nal_bytes>N5AVC_MAX_NAL ||
        !dma_range(s->nal,s->nal_bytes) ||
        s->header_bits<8 || s->header_bits>s->nal_bytes*8 ||
        !s->width || !s->height || s->width>N5AVC_ENGINE_MAX_WIDTH || s->height>N5AVC_ENGINE_MAX_HEIGHT ||
        ((s->width|s->height)&15) || s->slot>=N5AVC_SLOTS ||
        s->first_mb>=s->width/16*(s->height/16) ||
        s->type>N5AVC_I || s->qp>51 || s->deblock<0 || s->deblock>2 ||
        s->alpha < -12 || s->alpha>12 || s->beta < -12 || s->beta>12 ||
        s->chroma_qp[0] < -12 || s->chroma_qp[0]>12 ||
        s->chroma_qp[1] < -12 || s->chroma_qp[1]>12 ||
        s->cabac>1 || s->cabac_init_idc>2 || s->chroma_format!=1 ||
        s->weighted_pred>1 || s->weighted_bipred>2 ||
        s->luma_denom>7 || s->chroma_denom>7 || s->colocated>63)
        return false;
    unsigned lists=s->type==N5AVC_B ? 2 : s->type==N5AVC_P ? 1 : 0;
    if (s->type!=N5AVC_I && (!s->l0_count || s->l0_count>N5AVC_MAX_REFS)) return false;
    if (s->type==N5AVC_B && (!s->l1_count || s->l1_count>N5AVC_MAX_REFS)) return false;
    for (unsigned l=0;l<lists;l++)
        for (unsigned i=0;i<(l?s->l1_count:s->l0_count);i++)
            if (s->ref_slot[l][i]>=N5AVC_SLOTS || s->ref_slot[l][i]==s->slot) return false;
    return true;
}
static uint32_t weight_word(const int16_t a[2], const int16_t *b)
{
    uint32_t w=(a[0]&255)|((a[1]&255)<<8);
    if (b) w|=((uint32_t)(b[0]&255)<<16)|((uint32_t)(b[1]&255)<<24);
    return w;
}
/* Explicit B weights flag a weight of +128 (the default with
 * denominator 7, stored as 0x80); implicit B weights store w0 only, four
 * list-0 entries per word. The iPod OS writes no flag words for explicit P. Device:
 * a P picture with such a weight decodes wrong without them (the 0x80 byte
 * is not +128), so P writes the list-0 flags as B does. p_weight_flags 0
 * clears them instead: words left by an earlier slice
 * would otherwise still be in place. */
static void weights(const struct n5avc_slice *s)
{
    if (s->type==N5AVC_P && s->weighted_pred) {
        for (unsigned i=0;i<s->l0_count;i++) {
            const struct n5avc_weight *w=&s->weight[0][i];
            REG(0x400+4*i)=weight_word(w->luma,NULL);
            REG(0x480+4*i)=weight_word(w->cb,w->cr);
            bool flags=s->p_weight_flags;
            REG(0x3400+4*i)=flags && w->luma[0]==128;
            REG(0x3480+4*i)=flags ? (w->cb[0]==128)|((w->cr[0]==128)<<1) : 0;
        }
    } else if (s->type==N5AVC_B && s->weighted_bipred==1) {
        for (unsigned l=0;l<2;l++)
            for (unsigned i=0;i<(l?s->l1_count:s->l0_count);i++) {
                const struct n5avc_weight *w=&s->weight[l][i];
                unsigned k=4*(64*l+i);
                REG(0x400+k)=weight_word(w->luma,NULL);
                REG(0x480+k)=weight_word(w->cb,w->cr);
                REG(0x3400+k)=w->luma[0]==128;
                REG(0x3480+k)=(w->cb[0]==128)|((w->cr[0]==128)<<1);
            }
    } else if (s->type==N5AVC_B && s->weighted_bipred==2) {
        for (unsigned l1=0;l1<s->l1_count;l1++)
            for (unsigned g=0;g<(s->l0_count+3)/4;g++) {
                uint32_t word=0,flags=0;
                for (unsigned k=0;k<4 && 4*g+k<s->l0_count;k++) {
                    int w0=s->implicit_w0[l1][4*g+k];
                    word|=(uint32_t)(w0&255)<<(8*k);
                    flags|=(uint32_t)(w0==128)<<k;
                }
                REG(0x400+4*((l1<<3)+g))=word;
                REG(0x3400+4*((l1<<3)+g))=flags;
            }
    }
}
/* Final lists, reverse map from list 0 (lowest duplicate index
 * wins), temporal-direct scale factors and the co-located picture bits. */
static void lists(const struct n5avc_slice *s)
{
    unsigned n0=s->type==N5AVC_I ? 0 : s->l0_count;
    unsigned n1=s->type==N5AVC_B ? s->l1_count : 0;
    for (unsigned i=0;i<n0;i++) {
        unsigned r=s->ref_slot[0][i];
        REG(0x100+4*i)=((23+r)<<8)|(3+r);
    }
    for (unsigned i=0;i<n1;i++) {
        unsigned r=s->ref_slot[1][i];
        REG(0x180+4*i)=((23+r)<<8)|(3+r);
    }
    for (unsigned i=n0;i-- > 0;) REG(4*((3+s->ref_slot[0][i])&31))=i;
    if (n1) for (unsigned i=0;i<n0;i++) REG(0x200+4*i)=s->dist_scale[i]&0xfff;
    REG(0x1048)=(REG(0x1048)&~63u)|(n1 ? s->colocated : 0);
}
static void scaling(const struct n5avc_slice *s)
{
    for (unsigned i=0;i<64;i++) REG(0x2800+4*i)=s->scaling8[0][i];
    for (unsigned i=0;i<64;i++) REG(0x2900+4*i)=s->scaling8[1][i];
    for (unsigned k=0;k<6;k++)
        for (unsigned i=0;i<16;i++) REG(0x2a00+0x40*k+4*i)=s->scaling4[k][i];
}
static void plane_bytes(const struct n5avc_slice *s,size_t *y,size_t *uv,size_t *motion)
{
    *y=s->width*ALIGN_UP(s->height,64);
    *uv=s->width*ALIGN_UP(s->height/2,64);
    *motion=s->width*ALIGN_UP(s->height/4,64);
}
/* Everything up to the engine's start; a failure closes the driver and
 * returns its code. */
static int program_slice(const struct n5avc_slice *s,bool retry)
{
    unsigned used=1u<<s->slot;
    for (unsigned i=0;s->type!=N5AVC_I && i<s->l0_count;i++) used|=1u<<s->ref_slot[0][i];
    for (unsigned i=0;s->type==N5AVC_B && i<s->l1_count;i++) used|=1u<<s->ref_slot[1][i];
    size_t y,uv,motion;
    plane_bytes(s,&y,&uv,&motion);
    int result=N5AVC_RESET;
    /* Every slice has its own parser reset, NAL window,
     * scalar block, start and completion IRQ. */
    if (!reset((REG(0x1004)&~15u)|12)) goto fail;
    /* The iPod OS writes the plane descriptors on a picture's first
     * slice only; rewriting them between the slices of a picture is
     * traffic the iPod OS never makes. A retry after a core reset writes
     * them again. Before them it writes the second-output register, 0
     * when no second copy of the picture is wanted. */
    if (s->first_slice || retry) REG(0x10e0)=0;
    if (s->first_slice || retry) for(unsigned i=0;i<N5AVC_SLOTS;i++) if(used&(1u<<i)) {
        const struct n5avc_frame *f=&s->frame[i];
        REG(0x120c+4*i)=PHYS(f->y.data)>>10;
        REG(0x125c+4*i)=PHYS(f->uv.data)>>10;
        REG(0x12ac+4*i)=PHYS(f->motion.data)>>10;
    }
    commit_dcache_range(s->nal,s->nal_bytes+N5AVC_NAL_PADDING);
    const struct n5avc_frame *f=&s->frame[s->slot];
    if (s->first_slice && !retry) {
        /* Only CPU-written (zeroed) lines can be dirty; never write back
         * over planes the engine has already filled for this picture. A
         * caller that never writes them has nothing to clean, and the
         * engine's output is invalidated after its slices. */
        if (!s->planes_clean) {
            commit_dcache_range(f->y.data,y);discard_dcache_range(f->y.data,y);
            commit_dcache_range(f->uv.data,uv);discard_dcache_range(f->uv.data,uv);
            commit_dcache_range(f->motion.data,motion);discard_dcache_range(f->motion.data,motion);
        }
    }
    REG(0x1200)=(REG(0x1200)&0xffc00000)|(PHYS(s->nal)>>10);
    REG(0x180c)=(REG(0x180c)&0xff800000)|(PHYS(s->nal)&1023);
    REG(0x1810)=(REG(0x1810)&0xff800000)|((PHYS(s->nal)&1023)+s->nal_bytes);
    REG(0x1628)&=~0x1ffu;
    REG(0x1814)=(REG(0x1814)&0xc0000000)|32;
    REG(0x1818)=(REG(0x1818)&0xc0000000)|8;
    REG(0x1804)|=1;
    /* The iPod OS reads the input-enable write back before parser start.
     * Keep this access even though its returned value is not consumed. */
    (void)REG(0x1804);
    REG(0x1600)=(REG(0x1600)&0xfffff000)|0x801;
    unsigned i;
    for(i=0;i<10000 && !(REG(0x1628)&0x100);i++);
    result=N5AVC_HEADER;
    if(i==10000) goto fail;
    /* The frontend supplies the RBSP bit count, including the NAL header.
     * Hardware removes emulation-prevention bytes while consuming bits.
     * For CABAC this is the end of the slice header, before alignment. */
    unsigned bits=s->header_bits-8;
    while(bits) { unsigned n=MIN(bits,31u);(void)REG(0x1400+n*4);bits-=n; }
    /* The iPod OS order is scaling lists (first slice, High profile), first
     * macroblock row/column, weights, cabac_init_idc, lists, scalars. */
    if (s->first_slice && s->scaling) scaling(s);
    REG(0x1038)=s->first_mb/(s->width/16);
    REG(0x103c)=s->first_mb%(s->width/16);
    weights(s);
    REG(0x10cc)=s->cabac ? s->cabac_init_idc : 0;
    lists(s);
    bool implicit=s->type==N5AVC_B && s->weighted_bipred==2;
    REG(0x1008)=0;REG(0x100c)=1;REG(0x1010)=s->type==N5AVC_B && s->direct_spatial;
    REG(0x1014)=0;REG(0x1018)=s->constrained_intra;REG(0x101c)=s->reference!=0;
    REG(0x1020)=s->cabac;
    REG(0x1024)=(s->chroma_qp[0]&31)|((s->chroma_qp[1]&31)<<5);
    REG(0x1028)=s->qp;REG(0x102c)=s->type;
    REG(0x1030)=s->width/16;REG(0x1034)=s->height/16;
    REG(0x1040)=s->l0_count-1;
    REG(0x1044)=s->type==N5AVC_B ? s->l1_count-1 : ~0u;
    REG(0x104c)=s->weighted_pred;REG(0x1050)=s->weighted_bipred;
    REG(0x1054)=implicit ? 5 : s->luma_denom;
    REG(0x1058)=implicit ? 5 : s->chroma_denom;
    REG(0x105c)=s->deblock;REG(0x1060)=s->alpha;REG(0x1064)=s->beta;
    REG(0x1068)=0x02010000|(43+s->slot)|
        (s->type==N5AVC_B ? (43+s->ref_slot[1][0])<<8 : 0);
    REG(0x106c)=((23+s->slot)<<8)|(3+s->slot);
    REG(0x10d4)=(s->high_profile!=0)|(s->chroma_format<<1)|((s->transform_8x8!=0)<<3);
    REG(0x1078)=0;
    semaphore_wait(&completion,TIMEOUT_NOBLOCK);
    REG(0x1000)=1;
    return 0;
fail:
    snapshot(result);decoder_close();return result;
}
/* The engine's completion: status, slice-error recovery and the output
 * planes' cache lines. */
static int complete_slice(const struct n5avc_slice *s)
{
    bool retry=false;
    size_t y,uv,motion;
    plane_bytes(s,&y,&uv,&motion);
    const struct n5avc_frame *f=&s->frame[s->slot];
    int result;
again:
    result=N5AVC_TIMEOUT;
    /* sleep(0) waits for the next tick even if the IRQ has already fired.
     * A semaphore also retains a completion arriving before we block. */
    if(semaphore_wait(&completion,HZ)==OBJ_WAIT_TIMEDOUT) goto fail;
    unsigned status=REG(0x1074);
    snapshot(status>1 ? N5AVC_STATUS : N5AVC_OK);
    REG(0x1074)=status;REG(0x10c0)=0;REG(0x1508)=0;
    REG(0x10d8)=(REG(0x10d8)&~3u)|3;
    REG(0x10d8)=(REG(0x10d8)&~3u)|1;
    /* Status bits 1..6 are slice errors the iPod OS recovers from with a
     * core reset (then the next slice). They come rarely and at random,
     * whatever the time between slices. A first slice decoded once more
     * after the reset is correct; a later slice is not, since the reset
     * loses what the earlier slices left in the core, so
     * the caller decodes the picture again from its first slice. */
    if(status>1 && (status&0x7e) && !(status&~0x7fu)) {
        diagnostics.slice_errors++;diagnostics.last_error=status;
        if(s->first_slice && !retry && core_reset()) {
            retry=true;
            int rc=program_slice(s,true);
            if(rc) return rc;
            goto again;
        }
        else if(!s->first_slice && core_reset()) return N5AVC_REDO;
    }
    if(status>1) { decoder_close();return N5AVC_STATUS; }
    if(retry) diagnostics.retried_ok++;
    /* a picture's output planes are invalidated once, after its last slice */
    if(!s->more_slices) {
        discard_dcache_range(f->y.data,y);discard_dcache_range(f->uv.data,uv);
    }
    return 0;
fail:
    snapshot(result);decoder_close();return result;
}
static int decoder_decode_start(const struct n5avc_slice *s)
{
    diagnostics.attempts++;
    diagnostics.result=N5AVC_INVALID;
    if (s) { diagnostics.nal_bytes=s->nal_bytes;diagnostics.header_bits=s->header_bits; }
    if (!opened || !s || in_flight || !slice_valid(s)) return -1;
    size_t y,uv,motion;
    plane_bytes(s,&y,&uv,&motion);
    unsigned used=1u<<s->slot;
    for (unsigned i=0;s->type!=N5AVC_I && i<s->l0_count;i++) used|=1u<<s->ref_slot[0][i];
    for (unsigned i=0;s->type==N5AVC_B && i<s->l1_count;i++) used|=1u<<s->ref_slot[1][i];
    for(unsigned i=0;i<N5AVC_SLOTS;i++) if(used&(1u<<i)) {
        const struct n5avc_frame *f=&s->frame[i];
        if(!plane_valid(&f->y,y)||!plane_valid(&f->uv,uv)||!plane_valid(&f->motion,motion)) return -1;
    }
    int rc=program_slice(s,false);
    if(rc) return rc;
    in_flight=s;
    return 0;
}
static int decoder_decode_wait(void)
{
    const struct n5avc_slice *s=in_flight;
    in_flight=NULL;
    if (!s || !opened) return N5AVC_INVALID;
    return complete_slice(s);
}
static int decoder_decode(const struct n5avc_slice *s)
{
    int rc=decoder_decode_start(s);
    return rc ? rc : decoder_decode_wait();
}
const struct n5avc_api nano5g_avc_api={decoder_open,decoder_decode,decoder_close,decoder_status,
    decoder_decode_start,decoder_decode_wait};
