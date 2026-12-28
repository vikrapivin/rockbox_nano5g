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
/* A VGP Lite program set: the vertex programs of one program list (vgp/programs.h is the
 * library's), packed into instruction slots from 0 by tools/vgpasm. The generated header holds
 * one set and the handles of its programs; the driver loads a set with mbx_vp_load_set() and
 * a program runs when its stage's range word points at its slots (mbx_vp_use()).
 *
 * Range word of a stage: first slot (bits 7:0), last slot (15:8), passes - 1 (19:16),
 * constant base / 16 (23:20). */
#ifndef VGP_SET_H
#define VGP_SET_H
#include <stdint.h>

struct vgp_prog {
    uint8_t stage;              /* the stage of the program's step (its place in the list) */
    uint8_t first;              /* first instruction slot */
    uint16_t count;             /* instructions */
    uint32_t range;             /* range word, one pass */
};

struct vgp_set {
    const uint32_t *words;      /* two words per instruction, slot 0 first */
    uint16_t slots;             /* instructions = slots used, from slot 0 */
    uint16_t nprogs;
    const struct vgp_prog *progs;   /* indexed by the handles of the generated header */
};

#endif
