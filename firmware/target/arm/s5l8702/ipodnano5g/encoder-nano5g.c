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

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "s5l87xx.h"
#include "clocking-s5l8702.h"
#include "camera.h"
#include "encoder-regs.h"
#include "encoder-config.h"
#include "encoder-rate.h"
#include <string.h>

/* The encoder-core program (firmware/target/arm/s5l8702/ipodnano5g/venc),
 * codecs/nano5g-venc.bin. */
#define OWN_MAX 0x4800
#define OWN_MIN 0x100
#define REFERENCE_BYTES 0x7e900
#define RING_BYTES 0x5e400
#define IRQ_MASK (1u << (59-32))
#define PHYS(p) ((uint32_t)(uintptr_t)(p) & 0x7fffffff)
#define UPLOAD (1u << 7)
#define COMPLETE (1u << 8)
#define IDLE (1u << 5)

static struct {
    bool opened, running, failed;
    volatile unsigned events;
    struct semaphore completion;
    CameraEncoder regs;
    CameraCodecConfig config;
    CameraRateControl rate;
    CameraLookaheadSample samples[20];
    CameraLookaheadSecondary secondary[20];
    uint8_t *ring, *metadata;
    uint8_t headers[512];
    unsigned header_bytes, frame, last_type;
} enc;

/* Clock gates of the encoder: +58 mask 80, +68 mask 30000 in the iPod OS clock table. */
static void gates(bool enabled)
{
    clockgate_enable(71, enabled);
    clockgate_enable(112, enabled);
    clockgate_enable(113, enabled);
}

void INT_IRQ59(void)
{
    unsigned status=ENC_REG(0x514);
    ENC_REG(0x508)=1;
    /* The acknowledgement clears the interrupt as a whole. Preserve every
     * observed completion when multiple status bits arrive together. */
    enc.events |= status & (IDLE | UPLOAD | COMPLETE);
    if (status & (IDLE | UPLOAD | COMPLETE)) semaphore_release(&enc.completion);
}

static int wait_event(unsigned event)
{
    long until=current_tick+2*HZ;
    while (!(enc.events & event)) {
        if (TIME_AFTER(current_tick,until)) {
            enc.failed=true;
            return CAMERA_ERR_TIMEOUT;
        }
        /* Wake directly on completion, rather than adding up to a scheduler
         * tick of polling latency to every encoded frame. */
        semaphore_wait(&enc.completion, MAX(1, until-current_tick));
    }
    return CAMERA_OK;
}

static int command(unsigned value)
{
    enc.events=0;
    n5g_encoder_command(&enc.regs,0,value);
    return wait_event(COMPLETE);
}

/* Always stop DMA before the caller can reuse its arena, including failure. */
int camera_encoder_close(void)
{
    if (!enc.opened) return CAMERA_OK;
    int rc=CAMERA_OK;
    if (enc.running && !enc.failed) {
        enc.events=0;
        ENC_REG(0x10c)=1;
        rc=wait_event(IDLE);
    }
    VIC1INTENCLEAR=IRQ_MASK;
    ENC_REG(0x10c)=0;
    ENC_REG(0x134)=0;
    ENC_REG(0x130)=1;
    ENC_REG(0x130)=0;
    ENC_REG(0x108)=0;
    ENC_REG(0x048)=1;
    ENC_REG(0x508)=1;
    gates(false);
    enc.opened=enc.running=false;
    return rc;
}

static uint8_t *allocate(uint8_t **arena, unsigned bytes)
{
    uint8_t *result=*arena;
    *arena+=ALIGN_UP(bytes,CACHEALIGN_SIZE);
    return result;
}

static uint32_t be32(const uint8_t *p)
{ return (uint32_t)p[0]<<24 | (uint32_t)p[1]<<16 | (uint32_t)p[2]<<8 | p[3]; }

/* Copy a completed output before another command can overwrite the ring.
 * Hardware offsets and byte counts are checked before any memory access. */
static int output(uint8_t *dest, size_t capacity, unsigned *length)
{
    uint32_t offset,bytes;
    uint32_t cursor=ENC_REG(0x034), base=PHYS(enc.ring);
    if (cursor < base || cursor > base+RING_BYTES) return CAMERA_ERR_HW;
    n5g_encoder_output(&enc.regs,&offset,&bytes);
    if (offset==RING_BYTES) offset=0;
    if (offset>=RING_BYTES || !bytes || bytes>RING_BYTES || bytes>capacity)
        return CAMERA_ERR_BUFFER;
    discard_dcache_range(enc.ring,RING_BYTES);
    unsigned first=MIN(bytes,RING_BYTES-offset);
    memcpy(dest,enc.ring+offset,first);
    memcpy(dest+first,enc.ring,bytes-first);
    *length=bytes;
    return CAMERA_OK;
}

int camera_encoder_open(void *memory, size_t bytes)
{
    if (enc.opened) return CAMERA_ERR_STATE;
    if (!memory || bytes<CAMERA_ENCODER_BUFFER_SIZE) return CAMERA_ERR_BUFFER;
    memset(&enc,0,sizeof(enc));
    semaphore_init(&enc.completion,1,0);
    uint8_t *arena=(uint8_t *)ALIGN_UP((uintptr_t)memory,CACHEALIGN_SIZE);
    uint32_t references[4];
    for (unsigned i=0;i<4;i++) references[i]=PHYS(allocate(&arena,REFERENCE_BYTES));
    uint8_t *scratch=allocate(&arena,0x5a00);
    enc.metadata=allocate(&arena,0x210);
    enc.ring=allocate(&arena,RING_BYTES);
    uint8_t *program=allocate(&arena,OWN_MAX);
    unsigned program_bytes=0;
    memset(memory,0,bytes);
    /* Our program. */
    {
        int fd=open(ROCKBOX_DIR "/codecs/nano5g-venc.bin",O_RDONLY);
        if (fd<0) return CAMERA_ERR_FIRMWARE;
        off_t fsize=ffilesize(fd);
        bool valid=fsize>=OWN_MIN && fsize<=OWN_MAX && !(fsize&3) &&
                   read(fd,program,fsize)==fsize;
        close(fd);
        if (!valid) return CAMERA_ERR_FIRMWARE;
        program_bytes=(unsigned)fsize;
        for (unsigned i=0;i<8;i++)      /* vector table: eight ARM branches */
            if ((((uint32_t *)program)[i] >> 24) != 0xea) return CAMERA_ERR_FIRMWARE;
    }
    commit_dcache_range(memory,bytes);
    discard_dcache_range(memory,bytes);
    gates(true);
    enc.opened=true;
    n5g_encoder_irq_reset(&enc.regs);
    enc.events=0;
    VIC1INTENABLE=IRQ_MASK;
    ENC_REG(0x110)=1;
    n5g_encoder_dma_start(&enc.regs,PHYS(program),program_bytes);
    int rc=wait_event(UPLOAD);
    ENC_REG(0x110)=0;
    if (rc) { camera_encoder_close(); return rc; }
    n5g_encoder_reset(&enc.regs);
    n5g_codec_default_config(&enc.config);
    n5g_encoder_apply_config(&enc.regs,enc.config.word);
    n5g_encoder_bind_references(&enc.regs,references,2,2);
    n5g_encoder_scratch(&enc.regs,PHYS(scratch));
    n5g_encoder_metadata(&enc.regs,PHYS(enc.metadata));
    n5g_encoder_output_ring(&enc.regs,PHYS(enc.ring),RING_BYTES);
    n5g_encoder_enable(&enc.regs);
    enc.running=true;
    enc.rate.lookahead.samples=enc.samples;
    enc.rate.lookahead.secondary=enc.secondary;
    n5g_rate_initialize(&enc.rate);
    const CameraRateConfig rate={1,{0},30,640,480,2500000.0,30.0,0x0fffffff,0};
    n5g_rate_configure(&enc.rate,&rate);
    enc.last_type=UINT32_MAX;
    rc=command(1);
    if (!rc) rc=output(enc.headers,sizeof(enc.headers),&enc.header_bytes);
    if (!rc) {
        uint32_t a,b;
        n5g_encoder_header_lengths(&enc.regs,&a,&b);
        if (a<5 || b<5 || a+b!=enc.header_bytes ||
            be32(enc.headers)!=1 || be32(enc.headers+a)!=1) rc=CAMERA_ERR_HW;
    }
    if (rc) { enc.failed=true; camera_encoder_close(); }
    return rc;
}

int camera_encoder_frame(const struct camera_frame *frame, void *destination,
                          size_t capacity, size_t *bytes, bool *keyframe)
{
    if (!enc.running || enc.failed) return CAMERA_ERR_STATE;
    if (!destination || !bytes || !keyframe || capacity<CAMERA_ENCODER_PACKET_SIZE)
        return CAMERA_ERR_BUFFER;
    if (frame && (frame->width!=640 || frame->height!=480 || frame->stride!=640))
        return CAMERA_ERR_BUFFER;
    if (!frame && !enc.frame) return CAMERA_ERR_STATE;
    uint32_t maximum,minimum;
    unsigned qp=n5g_rate_qp(&enc.rate,0,enc.frame,&maximum,&minimum);
    unsigned type=n5g_rate_picture_type(&enc.rate);
    if (type==2 && enc.last_type==2) type=0;
    if (!frame) type=1;
    enc.last_type=type;
    n5g_encoder_qp_limits(&enc.regs,maximum,minimum);
    n5g_encoder_qp(&enc.regs,qp);
    n5g_encoder_references(&enc.regs,enc.frame,0);
    n5g_encoder_field3d4(&enc.regs,1,type);
    n5g_encoder_reg344(&enc.regs,frame?0:1);
    if (frame) {
        commit_dcache_range(frame->y,640*480);
        commit_dcache_range(frame->cbcr,640*480/2);
        n5g_encoder_input_planes(&enc.regs,PHYS(frame->y),PHYS(frame->cbcr));
    }
    int rc=command(2);
    unsigned prefix=enc.frame==0 ? enc.header_bytes : 0, count=0;
    uint8_t *dest=destination;
    if (!rc) rc=output(dest+prefix,capacity-prefix,&count);
    if (!rc && (count<5 || be32(dest+prefix)!=1)) rc=CAMERA_ERR_HW;
    if (rc) { enc.failed=true; return rc; }
    if (prefix) memcpy(dest,enc.headers,prefix);
    discard_dcache_range(enc.metadata,ALIGN_UP(0x210,CACHEALIGN_SIZE));
    CameraRateObservation observation={0};
    observation.slices=1; observation.bytes=count;
    n5g_encoder_partition_counts(&enc.regs,&observation.partition0,&observation.partition1);
    observation.other_macroblocks=1200-observation.partition0-observation.partition1;
    n5g_encoder_status(&enc.regs,&observation.status);
    observation.slice_cost=be32(enc.metadata+8);
    observation.slice_bytes=be32(enc.metadata+12)>>3;
    observation.slice_aux=be32(enc.metadata+16);
    n5g_rate_observe(&enc.rate,0,&observation,enc.frame);
    *bytes=count+prefix; *keyframe=type==2;
    ++enc.frame;
    return CAMERA_OK;
}
