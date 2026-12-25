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

/* iPod nano 5G click wheel controller, as the iPod OS programs it
:
 *
 *   init     pins 0x57..0x5a = (10,7) (11,0) (11,1) (11,2) to
 *                        function 2 (1 ms after the first), WHEEL00 bits
 *                        0..19 and 22 cleared, WHEELINT = 7, WHEEL10 |= 1,
 *                        WHEEL08 = 0x3a980, WHEEL00 |= 1<<20, |= 1<<21
 *   send     WHEEL00 bit 21 low for 1 ms, WHEELTX =
 *                        (packet >> 1) | 1<<31, WHEEL04 |= 1, wait for
 *                        WHEEL0C bit 3 to clear (1500 us)
 *   exchange WHEEL10 saved and cleared (no interrupt while
 *                        polling), WHEELINT = 1 twice, send, wait up to
 *                        2000 us for WHEELINT bit 0 with WHEEL0C bit 0,
 *                        data = WHEELRX, WHEELINT = 1, WHEEL10 restored
 *   query    packet 0x8000023a up to five times; the reply has
 *                        (reply & 0x8000ffff) == 0x8000023a, buttons in
 *                        bits 16..20
 *   ISR      VIC line 23: WHEEL0C bit 0 -> WHEELRX; packets
 *                        0x8000001a (buttons bits 8..12, touch bit 30,
 *                        position bits 16..), 0x8000005a (buttons bits
 *                        24..28, two positions in bits 8..15 / 16..23,
 *                        0x7f = no finger) and the query reply; then
 *                        WHEELINT = 7
 *   hold     PMU register 5 bit 0 clear = held: pins 0x59 then
 *                        0x57 to cfg 0xe (output low); set = released: 0x57
 *                        then 0x59 to function 2 again
 *
 * Button bit order (bit 0 select,
 * bit 1 next/right, bit 2 previous/left, bit 3 play, bit 4 menu. */

#include "config.h"
#include "system.h"
#include "s5l87xx.h"
#include "clocking-s5l8702.h"
#include "wheel-nano5g.h"

#define WHEEL_QUERY         0x8000023a
#define WHEEL_SEND_US       1500
#define WHEEL_REPLY_US      2000
#define WHEEL_QUERY_TRIES   5

#define GPIO_FUNC(port, pin, cfg)  (GPIOCMD = ((port) << 16) | ((pin) << 8) | (cfg))

static void wheel_pins(unsigned cfg_data, unsigned cfg_clock)
{
    /* 0x57 = (10,7), 0x58 = (11,0), 0x59 = (11,1), 0x5a = (11,2) */
    GPIO_FUNC(10, 7, cfg_data);
    udelay(1000);
    GPIO_FUNC(11, 0, cfg_clock);
    GPIO_FUNC(11, 1, cfg_data);
    GPIO_FUNC(11, 2, cfg_clock);
}

static void wheel_setup(bool interrupts)
{
    WHEEL10 = 0;
    clockgate_enable(CLOCKGATE_CWHEEL, true);
    wheel_pins(2, 2);
    WHEEL00 &= 0xffff0000;
    WHEEL00 &= ~0x00070000;
    WHEEL00 &= ~0x00080000;
    WHEEL00 &= ~0x00400000;
    WHEELINT = 7;
    WHEEL10 = interrupts ? 1 : 0;
    WHEEL08 = 0x3a980;
    WHEEL00 |= 0x100000;
    WHEEL00 |= 0x200000;
}

void wheel_nano5g_init(void)
{
    wheel_setup(true);
}

/* Run in a thread: the handshake contains millisecond delays and must not
 * starve PCM DMA interrupts in the button timer callback. Leave receive
 * IRQs disabled until the caller has checked the current hold state. */
uint32_t wheel_nano5g_resync(void)
{
    wheel_setup(false);
    return wheel_nano5g_query();
}

void wheel_nano5g_enable_events(void)
{
    WHEELINT = 7;
    WHEEL10 |= 1;
}

void wheel_nano5g_hold(bool held)
{
    /* the OS touches only the two lines 0x57 and 0x59: held drives them low
     * (gpio_pin_config(pin, 1, 0) = cfg 0xe), 0x59 first;
     * released returns them to the controller, 0x57 first */
    if (held) {
        GPIO_FUNC(11, 1, 0xe);
        GPIO_FUNC(10, 7, 0xe);
    } else {
        GPIO_FUNC(10, 7, 2);
        GPIO_FUNC(11, 1, 2);
    }
}

void wheel_nano5g_quiesce(void)
{
    WHEEL10 &= ~1;
    WHEELINT = 7;
}

static void wheel_send(uint32_t packet)
{
    uint32_t start;
    WHEEL00 &= ~0x200000;
    udelay(1000);
    WHEEL00 |= 0x200000;
    WHEELTX = (packet >> 1) | 0x80000000;
    WHEEL04 |= 1;
    start = USEC_TIMER;
    while (WHEEL0C & 8)
    {
        if ((uint32_t)(USEC_TIMER - start) >= WHEEL_SEND_US)
            break;
    }
}

uint32_t wheel_nano5g_xfer(uint32_t packet)
{
    uint32_t saved = WHEEL10, data = 0, start;
    WHEEL10 = 0;
    WHEELINT = 1;
    WHEELINT = 1;
    wheel_send(packet);
    start = USEC_TIMER;
    for (;;)
    {
        if (WHEELINT & 1)
        {
            if (WHEEL0C & 1)
                break;
            WHEELINT = 1;
        }
        if ((uint32_t)(USEC_TIMER - start) >= WHEEL_REPLY_US)
            break;
    }
    if (WHEEL0C & 1)
        data = WHEELRX;
    WHEELINT = 1;
    WHEEL10 = saved;
    return data;
}

uint32_t wheel_nano5g_query(void)
{
    int tries;
    for (tries = 0; tries < WHEEL_QUERY_TRIES; tries++)
    {
        uint32_t reply;
        reply = wheel_nano5g_xfer(WHEEL_QUERY);
        if (reply == 0)
            continue;
        if ((reply & 0x8000ffff) == WHEEL_QUERY)
            return reply;
    }
    return 0;
}

bool wheel_nano5g_receive(uint32_t *data)
{
    if (!(WHEEL0C & 1))
        return false;
    *data = WHEELRX;
    return true;
}

void wheel_nano5g_ack(void)
{
    WHEELINT = 7;
}

int wheel_nano5g_decode(uint32_t data, struct wheel_nano5g_packet *p)
{
    p->buttons = 0;
    p->touched = false;
    p->position = p->position2 = 0x7f;
    if ((data & 0x800000ff) == 0x8000001a)
    {
        p->kind = WHEEL_NANO5G_STATE;
        p->buttons = (data >> 8) & 0x1f;
        p->touched = (data & 0x40000000) != 0;
        if (p->touched)
            p->position = (data >> 16) & 0x3ff;
    }
    else if ((data & 0x800000ff) == 0x8000005a)
    {
        unsigned a = (data >> 8) & 0xff, b = (data >> 16) & 0xff;
        p->kind = WHEEL_NANO5G_TWOFINGER;
        p->buttons = (data >> 24) & 0x1f;
        p->touched = a != 0x7f && b != 0x7f;
        if (p->touched)
        {
            p->position = a;
            p->position2 = b;
        }
    }
    else if ((data & 0x8000ffff) == WHEEL_QUERY)
    {
        p->kind = WHEEL_NANO5G_REPLY;
        p->buttons = (data >> 16) & 0x1f;
    }
    else
    {
        p->kind = WHEEL_NANO5G_NONE;
    }
    return p->kind;
}
