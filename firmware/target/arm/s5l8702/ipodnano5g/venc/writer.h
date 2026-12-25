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

#ifndef WRITER_H
#define WRITER_H
#include <stdint.h>

/* error bits reported in host a04 when a handshake does not finish */
#define E_PORT   0x01 /* writer port ready flag (+34) */
#define E_KICK   0x02 /* kick done flag (+20 / +50) */
#define E_FETCH  0x04 /* macroblock fetch handshake (+c8) */
#define E_FLUSH  0x08 /* writer flush handshake */
#define E_DMA    0x10 /* DMA done (030) */
extern unsigned g_err;

void bs_bits(uint32_t value, unsigned count);  /* raw bits, count 1..32 */
void bs_ue(uint32_t v);
void bs_se(int32_t v);
void bs_golomb(uint32_t value, uint32_t mode); /* mode 2: intra cbp code, 3: inter cbp code */
void bs_trailing(void);                        /* stop bit + alignment */
void bs_flush(int header);                     /* push the stream into the output ring */
void kick(uint32_t value, uint32_t done_reg);  /* write kick, wait for completion flag */
void mb_handshake(void);                       /* +c8 = 1, wait for 0 */
void mb_fetch(uint32_t index);                 /* handshake, then +10 = macroblock address */
void dma_to_host(uint32_t local, uint32_t sys, uint32_t words);
#endif
