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
#ifndef __WHEEL_NANO5G_H__
#define __WHEEL_NANO5G_H__

#include <stdint.h>
#include <stdbool.h>

/* Click wheel controller of the iPod nano 5G (0x3c200000), driven the way
 * the iPod OS drives it. */

/* Raw button bits of every packet type, in the controller's order. */
#define WHEEL_NANO5G_SELECT  0x01
#define WHEEL_NANO5G_RIGHT   0x02
#define WHEEL_NANO5G_LEFT    0x04
#define WHEEL_NANO5G_PLAY    0x08
#define WHEEL_NANO5G_MENU    0x10

/* Packet kinds returned by wheel_nano5g_decode() */
enum {
    WHEEL_NANO5G_NONE = 0,     /* not a packet this driver knows */
    WHEEL_NANO5G_STATE,        /* 0x8000001a: buttons, touch, position */
    WHEEL_NANO5G_TWOFINGER,    /* 0x8000005a: buttons, two positions */
    WHEEL_NANO5G_REPLY,        /* 0x8000023a: answer to the query packet */
};

struct wheel_nano5g_packet {
    int kind;
    unsigned buttons;          /* WHEEL_NANO5G_* bits */
    bool touched;              /* a finger on the wheel (STATE / TWOFINGER) */
    unsigned position;         /* wheel position while touched */
    unsigned position2;        /* second finger (TWOFINGER), 0x7f = none */
};

/* Controller and pins as the iPod OS: clock gate on, the four wheel lines
 * to their peripheral function, then the register sequence of the OS. The
 * receive interrupt is enabled; nothing else is sent. */
void wheel_nano5g_init(void);
/* Thread-context recovery after hold; caller subsequently enables events. */
uint32_t wheel_nano5g_resync(void);
void wheel_nano5g_enable_events(void);

/* Pins while the hold switch is engaged (true) or released (false), as the
 * iPod OS does it: the controller itself keeps running. */
void wheel_nano5g_hold(bool held);

/* Quiet the controller before handing it to someone else: receive interrupt
 * off, pending flags cleared. The next wheel_nano5g_init() starts over. */
void wheel_nano5g_quiesce(void);

/* One polled exchange: send a packet with the receive interrupt disabled
 * and wait up to 2 ms for the answer. Returns the raw answer or 0. */
uint32_t wheel_nano5g_xfer(uint32_t packet);

/* The OS's button query: up to five exchanges until a reply comes back.
 * Returns the raw reply or 0. */
uint32_t wheel_nano5g_query(void);

/* Interrupt / polling side: take a packet from the receive register if the
 * controller holds one. Returns false when nothing is pending. */
bool wheel_nano5g_receive(uint32_t *data);

/* Clear the controller's interrupt flags (the OS ISR writes 7). */
void wheel_nano5g_ack(void);

/* Classify a raw packet. Returns the kind (also stored in *p). */
int wheel_nano5g_decode(uint32_t data, struct wheel_nano5g_packet *p);

#endif /* __WHEEL_NANO5G_H__ */
