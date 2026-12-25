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

/* Bitstream-writer port protocol.
 * Every port write polls +34 first and nothing polls after one, as the engine expects. */
#include "hw.h"
#include "writer.h"

#define SPIN 100000u
unsigned g_err;

#define BSA(off)   (0x00520000u + (off))
#define HOSTA(off) (0x00500000u + (off))

static void wait_ne(uint32_t addr, uint32_t val, unsigned flag) /* poll until *addr != val */
{
    for (unsigned i = 0; i < SPIN; i++)
        if (*(volatile uint32_t *)addr != val) return;
    g_err |= flag;
}
static void wait_eq(uint32_t addr, uint32_t val, unsigned flag)
{
    for (unsigned i = 0; i < SPIN; i++)
        if (*(volatile uint32_t *)addr == val) return;
    g_err |= flag;
}

void bs_bits(uint32_t value, unsigned count)
{
    wait_ne(BSA(0x34), 0, E_PORT);   /* raw port: ready flag non-zero */
    BS(0x40) = value;
    BS(0x3c) = count;
    BS(0x38) = 1;                    /* strobe last */
}
void bs_golomb(uint32_t value, uint32_t mode)
{
    wait_eq(BSA(0x34), 1, E_PORT);   /* Golomb port: ready flag exactly 1 */
    BS(0x0c) = (value << 16) | mode;
}
void bs_ue(uint32_t v) { bs_golomb(v, 0); }
void bs_se(int32_t v)  { bs_golomb((uint32_t)v, 1); }

void bs_trailing(void)
{
    uint32_t n = BS(0x44) & 7;       /* bits already in the current byte */
    if (n == 0) bs_bits(0x80, 8);
    else bs_bits(1u << (7 - n), 8 - n);   /* rbsp_stop_one_bit and zero alignment */
}

/* The writer's output-state word: 0x80, or 1; the second read only when the first is not 0x80. */
static void wait_out_state(void)
{
    for (unsigned i = 0; i < SPIN; i++) {
        if (HOST(H_WR_STATE) == 0x80) return;
        if (HOST(H_WR_STATE) == 1) return;
    }
    g_err |= E_FLUSH;
}

void bs_flush(int header)
{
    bs_bits(0xffffffffu, 32);
    uint32_t state = BS(0x68);       /* alignment state: 8/0x10/0x18 complete the 32-bit word */
    if (state == 0x08) bs_bits(0x00ffffffu, 24);
    else if (state == 0x10) bs_bits(0x0000ffffu, 16);
    else if (state == 0x18) bs_bits(0xffu, 8);
    BS(0x30) &= 0x1f;                /* no emulation prevention for the filler */
    HOST(H_OUT_ALIGN) = 0;
    for (unsigned i = 0; i < SPIN && HOST(H_WR_LEVEL) >= 8; i++) ;
    wait_out_state();
    if (HOST(H_WR_LEVEL) != 0) {
        for (int32_t pad = 8 - (int32_t)HOST(H_WR_LEVEL); pad != 0 && pad > -8; pad--)
            bs_bits(0xffffffffu, 32);    /* fill the 8-word burst */
        wait_eq(HOSTA(H_WR_LEVEL), 0, E_FLUSH);
        wait_eq(HOSTA(H_WR_STATE), 0x80, E_FLUSH);
    }
    BS(0x30) |= 0x20;
    for (unsigned i = 0; i < SPIN; i++) {    /* +dc == 1 (frames only) and +f0 == 0 in one pass */
        if (!header && BS(0xdc) != 1) continue;
        if (BS(0xf0) == 0) return;
    }
    g_err |= E_FLUSH;
}

void kick(uint32_t value, uint32_t done_reg)
{
    BS(0x04) = value;
    wait_ne(BSA(done_reg), 0, E_KICK);
}

void mb_handshake(void)
{
    BS(0xc8) = 1;
    wait_eq(BSA(0xc8), 0, E_FETCH);
}

void mb_fetch(uint32_t index)
{
    mb_handshake();
    BS(0x10) = index;
}

void dma_to_host(uint32_t local, uint32_t sys, uint32_t words)
{
    HOST(H_DMA_LOCAL) = local;
    HOST(H_DMA_SYS) = sys;
    HOST(H_DMA_WORDS) = words;
    HOST(H_DMA_MODE) = 5;
    HOST(H_DMA_START) = 1;
    wait_eq(HOSTA(H_DMA_DONE), 1, E_DMA);
}
