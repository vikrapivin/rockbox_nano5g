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
/* Copyright (C) 2026 Viktor Krapivin
 * SPDX-License-Identifier: GPL-2.0-or-later */
/* Local RAM of the encoder core: stores hold up to 0x5ffc (0x6000..0x7fff keeps nothing, 0x8000 aliases 0).
 * Code at 0 (the uploaded image), bss after it, one stack below 0x5f00 shared by all modes (exceptions only
 * stop the core). */
OUTPUT_ARCH(arm)
ENTRY(_start)
MEMORY { RAM (rwx) : ORIGIN = 0, LENGTH = 0x5e00 }
SECTIONS
{
    .text : { KEEP(*(.vectors)) *(.text .text.*) *(.rodata .rodata.*) . = ALIGN(4); } > RAM
    .bss (NOLOAD) : { __bss_start = .; *(.bss .bss.* COMMON) . = ALIGN(4); __bss_end = .; } > RAM
    __stack_top = 0x5f00;
    ASSERT(__bss_end <= 0x5700, "program + data leave less than 2 KiB of stack")
    /DISCARD/ : { *(.comment .note* .ARM.attributes .eh_frame*) }
}
