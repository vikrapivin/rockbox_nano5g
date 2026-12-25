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

/* Register windows of the encoder block as seen by the embedded ARM7TDMI core. */
#ifndef HW_H
#define HW_H
#include <stdint.h>

#define REG(base, off) (*(volatile uint32_t *)((base) + (off)))
#define HOST(off) REG(0x00500000u, off) /* host register file, same offsets as 0x3e400000+off */
#define BS(off)   REG(0x00520000u, off) /* bitstream writer / entropy coder */
#define PE(off)   REG(0x00550000u, off) /* picture engine */
#define PR(off)   REG(0x00560000u, off) /* reference engine */
#define MBREC(off) REG(0x00200000u, off) /* per-macroblock record, valid after the fetch handshake */
#define TBL(idx)  (*(volatile uint32_t *)(0x00600000u + 4u * (idx))) /* table RAM, 32-bit words */

/* host registers used by the program */
#define H_DMA_START 0x000
#define H_DMA_MODE  0x008
#define H_DMA_WORDS 0x00c
#define H_OUT_ALIGN 0x010
#define H_DMA_SYS   0x014
#define H_DMA_LOCAL 0x020
#define H_DMA_DONE  0x030
#define H_WR_STATE  0x038
#define H_WR_LEVEL  0x03c
#define H_ABORT     0x10c
#define H_DOORBELL  0x114
#define H_WIDTH     0x118
#define H_HEIGHT    0x11c
#define H_PROFILE   0x300
#define H_PERIOD    0x308
#define H_ENTROPY   0x310
#define H_SLICEMODE 0x31c
#define H_SLICELIM  0x324
#define H_SLICEMODE2 0x320   /* slice limit mode 0, 1, 2 */
#define H_SLICETAB  0x34c    /* mode 2: limit of slice n at 34c + 4n (low 12 bits) */
#define H_OPT32C    0x32c
#define H_REFS      0x330
#define H_REFW0     0x334
#define H_REFW1     0x338
#define H_REFR0     0x33c
#define H_REFR1     0x340
#define H_FORCE_I   0x328    /* slice mode: bit n forces slice n to I (not in IDR pictures) */
#define H_REFRESH   0x344    /* slice mode: bit n requests a refresh of P slice n */
#define H_STATS     0x348
#define H_BITLIMIT  0x3cc    /* bit 31 enable, [30:0] picture bits after which slices refresh */
#define H_FORCE     0x3d4
#define H_MINFRAME  0x3d0
#define H_DEBLOCK   0x314
#define H_VECDUMP   0xc08    /* bit 31 enable, [30:0] motion-vector rows */
#define H_INPUT0    0x800
#define H_INPUT1    0x804
#define H_QP        0x900
#define H_RATE_A    0x904
#define H_RATE_B    0x908
#define H_QPWIN     0x90c
#define H_RATE_C    0x910
#define H_OPT914    0x914
#define H_SCRATCH   0x814
#define H_LASTQP    0x918
#define H_PARTS     0xa00
#define H_STATUS    0xa04
#define H_HDRLEN    0xa08
#define H_BYTES     0xa0c
#define H_BYTES_NP  0xa10
#define H_IRQSTAT   0x514
#define H_DONE      0x50c
#define H_IDLE      0x510
#define H_CMD       0xc0c

#endif
