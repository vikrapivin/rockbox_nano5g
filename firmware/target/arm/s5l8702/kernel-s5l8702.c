/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright © 2009 Bertrik Sikken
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
#include "clocking-s5l8702.h"

/*  S5L8702 driver for the kernel timer

    Timer B is configured as a 10 kHz timer
 */

void INT_TIMERB(void)
{
    /* clear interrupt */
    TBCON = TBCON;

    call_tick_tasks();  /* Run through the list of tick tasks */
}

void tick_start(unsigned int interval_in_ms)
{
#if CONFIG_CPU == S5L8730
    /* Source 0x140 selects OSC0 / 4: 6 MHz on nano5g. The old 3 MHz
     * assumption matches the reported double-speed running-time counter.
     * Derive the reload from the target oscillator definition, keeping the
     * rate correction here rather than compensating in individual users.
     * Both timer-1 gates are required. */
    clockgate_enable(CLOCKGATE_TIMERB, true);
    clockgate_enable(CLOCKGATE_TIMERB_2, true);
    TBCMD = 0;
    unsigned int period = (S5L8702_OSC0_HZ / 4 / 1000) * interval_in_ms;
    unsigned int divisor = 1;
    while (period / divisor > 0xffff)
        divisor++;
    TBDATA0 = period / divisor;
    TBPRE = divisor - 1;
    TBCON = 0x1140; /* oscillator / 4, interval, DATA0 interrupt */
    TBCMD = 3;
#else
    int cycles = 10 * interval_in_ms;

    /* configure timer for 10 kHz (crystal / 16 / prescaler) */
    TBCMD = (1 << 1);   /* TB_CLR */
    TBPRE = S5L8702_OSC0_HZ / 16 / 10000 - 1;
    TBCON = (0 << 13) | /* TB_INT1_EN */
            (1 << 12) | /* TB_INT0_EN */
            (0 << 11) | /* TB_START */
            (2 << 8) |  /* TB_CS = ECLK / 16 */
            (1 << 6) |  /* select ECLK */
            (0 << 4);   /* TB_MODE_SEL = interval mode */
    TBDATA0 = cycles;   /* set interval period */
    TBCMD = (1 << 0);   /* TB_EN */
#endif
}

