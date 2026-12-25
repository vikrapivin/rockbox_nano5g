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

/* Command loop of the original encoder control program. */
#include "hw.h"
#include "codec.h"

extern uint32_t command_wait(void);   /* crt0.S: returns (stream << 8) | command; 4 when 10c is set */
extern void halt(void);               /* crt0.S: `b .` */

void main(void)
{
    HOST(H_PARTS) = 0xdeaddeadu;      /* start-up marker */
    HOST(H_DMA_MODE) = 3;             /* start the writer's output stream; the mode-5 copies depend on it */
    HOST(H_DMA_START) = 1;
    codec_init();
    for (;;) {
        uint32_t w = command_wait(), stream = w >> 8;
        switch (w & 0xff) {
        case 1: cmd_headers(stream); break;
        case 2: cmd_frame(stream); break;
        case 4:
            HOST(H_IDLE) = 1;         /* stop acknowledged: the host waits for IRQ bit 5, then resets the engine */
            halt();
            break;
        case 5: cmd_bypass(stream); break;
        default: break;               /* 0, 3: ignored */
        }
    }
}
