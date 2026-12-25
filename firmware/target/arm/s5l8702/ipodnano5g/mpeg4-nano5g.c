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
/* Nano5g MPEG-4 Part 2 / H.263 picture decoder at 0x39600000 (IRQ45).
 * Register order and values follow the iPod OS picture sequence (open, decode: reset, stream
 * set-up, geometry, frame stores, picture registers, VLD start, interrupt).
 * It has not run on this hardware yet. */

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "clocking-s5l8702.h"
#include "s5l87xx.h"
#include "nano5g-mp4v.h"
#include <string.h>
#define REG(off) (*(volatile uint32_t *)(0x39600000u+(off)))
#define SELECT (*(volatile uint32_t *)0x3e000004u)
#define PHYS(p) ((uintptr_t)(p)&0x7fffffffu)
#define IRQ_BIT (1u << (45-32))
#define GATE 99                         /* 0x3c500068 bit 3, iPod OS clock ID 0x40 */
#define TIMEOUT (HZ/2)                  /* iPod OS: 0x42 kernel ticks */

/* MPEG-4 default intra and inter matrices in raster order, as the iPod OS
 * loads them. */
static const uint8_t intra_matrix[64] = {
     8,17,18,19,21,23,25,27, 17,18,19,21,23,25,27,28,
    20,21,22,23,24,26,28,30, 21,22,23,24,26,28,30,32,
    22,23,24,26,28,30,32,35, 23,24,26,28,30,32,35,38,
    25,26,28,30,32,35,38,41, 27,28,30,32,35,38,41,45 };
static const uint8_t inter_matrix[64] = {
    16,17,18,19,20,21,22,23, 17,18,19,20,21,22,23,24,
    18,19,20,21,22,23,24,25, 19,20,21,22,23,24,26,27,
    20,21,22,23,25,26,27,28, 21,22,23,24,26,27,28,30,
    22,23,24,26,27,28,30,31, 23,24,25,27,28,30,31,33 };

static bool opened;
static uint32_t saved_select;
static struct semaphore done;
static struct n5mp4v_status diagnostics;
static volatile unsigned irq_count;

int nano5g_mp4v_is_open(void) { return opened; }
static void get_status(struct n5mp4v_status *out) { *out=diagnostics; }

/* Interrupt handler. The VLD and block-unit status words are also read
 * (diagnostics only) before the writes that clear them. */
void INT_IRQ45(void)
{
    uint32_t top=REG(0x00000),dma=0;
    if(top&(1u<<8)) { diagnostics.vld=REG(0x10000);REG(0x10000)=0xffffffffu; }
    if(top&(1u<<1)) { diagnostics.block=REG(0x30100);REG(0x30100)=0xffffffffu; }
    if(top&(1u<<6)) dma=REG(0x60000);
    REG(0x60000)=0xffffffffu;
    diagnostics.top=top;diagnostics.dma=dma;
    irq_count++;
    if(dma&2) semaphore_release(&done);
    REG(0x00000)=0xffffffffu;
}
/* engine reset */
static void reset(void)
{
    REG(0x0002c)=2;REG(0x0001c)=0xffffffffu;REG(0x0000c)=0;
    REG(0x10000)=0xffffffffu;REG(0x10000)=0xffffffffu;
    REG(0x50000)=0xffffffffu;REG(0x30100)=0xffffffffu;
    REG(0x60000)=0xffffffffu;REG(0x60000)=0xffffffffu;
}
static int decoder_open(void)
{
    if(opened || nano5g_avc_is_open()) return N5MP4V_BUSY;
    memset(&diagnostics,0,sizeof(diagnostics));irq_count=0;
    semaphore_init(&done,1,0);
    clockgate_enable(GATE,true);
    uint32_t s=SELECT;saved_select=s&1;
    SELECT=s&~1u;                       /* the OS clears bit 0 */
    diagnostics.select=SELECT;
    opened=true;
    /* VIC1 +4 bit 13, IRQ45
     * latched on its edge; the ISR acknowledges through +0xc. Never cleared.
     * The ISR acknowledges first:
     * a picture's DMA-done edge can follow its VLD edge while the handler
     * runs, and a late acknowledge would drop it (device: timeouts with
     * the VLD event alone, more interrupts than pictures). */
    VIC1EDGE0|=IRQ_BIT;
    VIC1EDGE1=IRQ_BIT;
    vic1_ack_first|=IRQ_BIT;
    VIC1INTENABLE=IRQ_BIT;
    return 0;
}
static void decoder_close(void)
{
    if(!opened) return;
    VIC1INTENCLEAR=IRQ_BIT;
    vic1_ack_first&=~IRQ_BIT;
    reset();
    clockgate_enable(GATE,false);
    SELECT=(SELECT&~1u)|saved_select;   /* only the bit this driver changed */
    opened=false;
}
static bool dma_range(const void *p,size_t bytes)
{
    uintptr_t a=PHYS(p);
    return p && !(a&3) && a>=0x08000000u && a<0x0c000000u && bytes<=0x0c000000u-a;
}
static bool frame_valid(const struct n5mp4v_frame *f,size_t y)
{
    return f->y.bytes>=y && f->uv.bytes>=y/2 && dma_range(f->y.data,y) && dma_range(f->uv.data,y/2);
}
static bool picture_valid(const struct n5mp4v_picture *p,size_t y)
{
    if(!p->data || !p->bytes || p->bytes>N5MP4V_MAX_BYTES ||
       !p->width || !p->height || p->width>N5MP4V_MAX_WIDTH || p->height>N5MP4V_MAX_HEIGHT ||
       p->header_bits>=p->bytes*8 || p->type>N5MP4V_P || p->short_header>1 ||
       !p->quant || p->quant>31 || p->fcode_forward<1 || p->fcode_forward>7 || p->fcode_backward>7 ||
       p->rounding>1 || p->intra_dc_vlc_thr>7 || p->quarter_sample>1 || p->quant_type>1 ||
       p->time_increment_bits>16 || p->time_increment>=(1u<<p->time_increment_bits) ||
       (p->short_header && (!p->gob_mbs || p->gob_mbs>0x1ff || !p->gobs || p->gobs>0x1f)))
        return false;
    uintptr_t a=(uintptr_t)p->data;
    if(PHYS(a)<0x08000000u || PHYS(a)+p->bytes+N5MP4V_PADDING>0x0c000000u) return false;
    if(!frame_valid(&p->current,y)) return false;
    /* an I picture's reference store is optional (the iPod OS writes the
     * previous picture, or 0 for the first one) */
    return (p->type==N5MP4V_I && !p->reference.y.data) || frame_valid(&p->reference,y);
}
static void frame_store(uint32_t off,const struct n5mp4v_frame *f)
{
    /* bit 31 cleared; the odd words are written 0 */
    REG(off)=f->y.data ? PHYS(f->y.data) : 0;REG(off+4)=0;
    REG(off+8)=f->uv.data ? PHYS(f->uv.data) : 0;REG(off+12)=0;
}
static int decoder_decode(const struct n5mp4v_picture *p)
{
    diagnostics.attempts++;
    diagnostics.result=N5MP4V_INVALID;
    if(!opened || !p) return N5MP4V_INVALID;
    diagnostics.bytes=p->bytes;diagnostics.header_bits=p->header_bits;
    unsigned mbw=(p->width+15)/16,mbh=(p->height+15)/16;
    size_t y=(size_t)mbw*16*mbh*16;
    if(!picture_valid(p,y)) return N5MP4V_INVALID;
    commit_dcache_range(p->data,p->bytes+N5MP4V_PADDING);
    if(p->reference.y.data) {
        commit_dcache_range(p->reference.y.data,y);commit_dcache_range(p->reference.uv.data,y/2);
    }
    commit_dcache_range(p->current.y.data,y);discard_dcache_range(p->current.y.data,y);
    commit_dcache_range(p->current.uv.data,y/2);discard_dcache_range(p->current.uv.data,y/2);
    const uint8_t *data=p->data;

    reset();
    /* stream set-up with {data,0,0,0,0} */
    REG(0x60018)=PHYS(data);REG(0x60020)=0;REG(0x60024)=0;
    REG(0x60078)=0;REG(0x6007c)=0;REG(0x60080)=0;
    REG(0x00010)=0x80000000u;
    REG(0x1001c)=1;
    REG(0x00004)=0x142;REG(0x30104)=0x14;REG(0x10004)=0x3f;REG(0x60004)=0x12;
    for(unsigned i=0;i<64;i++) { REG(0x41200+4*i)=intra_matrix[i];REG(0x41300+4*i)=inter_matrix[i]; }
    /* geometry (0, mb_width, 0, mb_height) */
    REG(0x6006c)=(mbw<<16)|mbh;
    REG(0x00010)|=((mbw-1)<<16)|((mbh-1)<<8);
    REG(0x60010)=0x200;
    /* reference store, then current */
    static const struct n5mp4v_frame none;
    frame_store(0x6002c,p->reference.y.data ? &p->reference : &none);
    frame_store(0x6003c,&p->current);
    /* picture registers */
    unsigned sh=p->short_header;
    REG(0x41804)=(p->quant_type<<8)|(sh<<7)|0x20;
    REG(0x50010)=0xc02+(p->rounding<<2);
    uint32_t params=(p->quarter_sample<<17)|(p->intra_dc_vlc_thr<<11)|(p->fcode_backward<<5)|
        (p->fcode_forward<<2)|p->type|(sh<<10);
    REG(0x10010)=params;
    uint32_t quant=sh ? (((p->gob_mbs&0x1ff)-1)<<6)|(((p->gobs&0x1f)-1)<<15)|p->quant : p->quant;
    REG(0x10014)=quant;
    REG(0x10034)=0;
    unsigned bits=0;
    for(unsigned n=mbw*mbh;n;n>>=1) bits++;
    uint32_t time=(p->time_increment<<8)|(bits<<4)|p->time_increment_bits;
    REG(0x1009c)=time;
    REG(0x100a0)=0;REG(0x100a4)=0;REG(0x100a8)=0;
    REG(0x30100)=0x20;
    REG(0x10000)=4;
    REG(0x60000)=0xffffffffu;
    const uint8_t *start=data+p->header_bits/8;
    REG(0x60018)=PHYS(start);
    REG(0x6001c)=PHYS(data+p->bytes+0x103);
    REG(0x30110)=sh ? 0x102 : 2;
    semaphore_wait(&done,TIMEOUT_NOBLOCK);
    REG(0x6000c)=3;                     /* VLD start (1, 3) */
    /* Each read drops one byte (to the word boundary) or one bit. */
    unsigned skip_bytes=(uintptr_t)start&3,skip_bits=p->header_bits&7;
    for(unsigned i=0;i<skip_bytes;i++) (void)REG(0x30020);
    for(unsigned i=0;i<skip_bits;i++) (void)REG(0x30004);
    REG(0x1000c)=0xc;                   /* VLD start (2, 0xc) */
    diagnostics.params=params;diagnostics.quant=quant;diagnostics.time=time;
    diagnostics.skip_bytes=skip_bytes;diagnostics.skip_bits=skip_bits;
    int result=semaphore_wait(&done,TIMEOUT)==OBJ_WAIT_TIMEDOUT ? N5MP4V_TIMEOUT : N5MP4V_OK;
    diagnostics.irqs=irq_count;
    diagnostics.irq_pending=VIC1RAWINTR;diagnostics.irq_enabled=VIC1INTENABLE;
    if(result) {
        /* The picture may have finished with its interrupt lost: DMA status
         * bit 1 is the completion the ISR waits for. The iPod OS resets on a
         * timeout and goes on. */
        uint32_t top=REG(0x00000),dma=REG(0x60000);
        diagnostics.timeout_top=top;diagnostics.timeout_dma=dma;
        diagnostics.timeout_vld=REG(0x10000);diagnostics.timeout_block=REG(0x30100);
        if(dma&2) {
            diagnostics.lost_irqs++;
            REG(0x10000)=0xffffffffu;REG(0x30100)=0xffffffffu;
            REG(0x60000)=0xffffffffu;REG(0x00000)=0xffffffffu;
            result=N5MP4V_OK;
        }
    }
    diagnostics.result=result;
    if(result) {
        /* whatever the engine wrote is examined by the caller */
        discard_dcache_range(p->current.y.data,y);discard_dcache_range(p->current.uv.data,y/2);
        reset();return result;          /* iPod OS: reset on timeout */
    }
    discard_dcache_range(p->current.y.data,y);discard_dcache_range(p->current.uv.data,y/2);
    return 0;
}
const struct n5mp4v_api nano5g_mp4v_api={decoder_open,decoder_decode,decoder_close,get_status};
