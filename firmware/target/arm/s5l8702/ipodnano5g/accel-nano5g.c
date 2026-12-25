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
#include <stdbool.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "i2c-s5l8702.h"
#include "accel-nano5g.h"
#include "nano5g-accel.h"

/* The first transfer after the controller was re-initialised is NACKed, so
 * every register access retries. */
#define TRIES 3
/* The OS 'Accelerometer' thread loops with a 20 ms period; polling faster
 * only costs bus time. */
#define MIN_POLL_TICKS (HZ / 50 ? HZ / 50 : 1)
#define FAIL_LIMIT 5

static struct
{
    bool running;
    int block;                  /* 0 unverified, 1 block reads work, -1 use single reads */
    int fails;                  /* consecutive failed polls */
    long last_poll;             /* tick of the last bus access */
    int x, y, z;
} acc;

/* caller holds the bus lock */
static int reg_read(int reg, int len, unsigned char *v)
{
    int rc = -1;
    for (int i = 0; i < TRIES && rc; i++)
        rc = i2c_rd(ACCEL_BUS, ACCEL_SLAVE, reg, len, v);
    return rc;
}

static int reg_write(int reg, unsigned char v)
{
    int rc = -1;
    for (int i = 0; i < TRIES && rc; i++)
        rc = i2c_wr(ACCEL_BUS, ACCEL_SLAVE, reg, 1, &v);
    return rc;
}

/* three signed high bytes -> OS frame in mg (out[i] = sum_j raw[j] * M[i][j], then * 0x800 for the +-4 g range) */
static void set_values(const signed char raw[3])
{
    acc.x = -(raw[1] * ACCEL_MG_PER_STEP_X4) / 4;
    acc.y =  (raw[0] * ACCEL_MG_PER_STEP_X4) / 4;
    acc.z = -(raw[2] * ACCEL_MG_PER_STEP_X4) / 4;
}

/* The OS reads the five bytes from sub-address 0xa9 (0x29 | 0x80) in one
 * transfer and takes bytes 0, 2 and 4. The diagnostics
 * read one register per transfer. */
static int read_block(signed char raw[3])
{
    unsigned char b[5];
    int rc = reg_read(ACCEL_REG_OUT_X | ACCEL_SUB_INC, 5, b);
    if (rc == 0)
    {
        raw[0] = (signed char)b[0];
        raw[1] = (signed char)b[2];
        raw[2] = (signed char)b[4];
    }
    return rc;
}

static int read_singles(signed char raw[3])
{
    unsigned char b[3];
    int rc = reg_read(ACCEL_REG_OUT_X, 1, &b[0]);
    if (rc == 0) rc = reg_read(ACCEL_REG_OUT_Y, 1, &b[1]);
    if (rc == 0) rc = reg_read(ACCEL_REG_OUT_Z, 1, &b[2]);
    if (rc == 0)
        for (int i = 0; i < 3; i++) raw[i] = (signed char)b[i];
    return rc;
}

int accel_init(void)
{
    unsigned char id = 0, r4 = 0;
    int rc;

    if (acc.running)
        return 0;

    i2c_lock(ACCEL_BUS);
    /* read register 0x0f, require 0x12 */
    rc = reg_read(ACCEL_REG_WHOAMI, 1, &id);
    if (rc == 0 && id == ACCEL_WHOAMI)
    {
        /* 0x20 = 0x2f */
        rc = reg_write(ACCEL_REG_CTRL1, ACCEL_CTRL1_ON);
        /* mode 0: 0x20 = 0x2f, 0x24 = 0, 0x21 = 0 */
        if (rc == 0) rc = reg_write(ACCEL_REG_CTRL1, ACCEL_CTRL1_ON);
        if (rc == 0) rc = reg_write(ACCEL_REG_CTRL5, 0);
        if (rc == 0) rc = reg_write(ACCEL_REG_CTRL2, 0);
        /* range (the OS range word starts as 4): read 0x23, clear b5:4, set for +-4 g */
        if (rc == 0) rc = reg_read(ACCEL_REG_CTRL4, 1, &r4);
        if (rc == 0) rc = reg_write(ACCEL_REG_CTRL4, (r4 & 0xcf) | ACCEL_RANGE_BITS);
    }
    else
        rc = -1;
    i2c_unlock(ACCEL_BUS);
    if (rc != 0)
        return -1;

    acc.x = acc.y = acc.z = 0;
    acc.fails = 0;
    acc.block = 0;
    acc.last_poll = current_tick - MIN_POLL_TICKS;
    acc.running = true;
    return 0;
}

int accel_read(int *x, int *y, int *z)
{
    if (!acc.running)
        return -1;

    if (TIME_AFTER(current_tick, acc.last_poll + MIN_POLL_TICKS - 1))
    {
        signed char raw[3], chk[3];
        int rc;

        acc.last_poll = current_tick;
        i2c_lock(ACCEL_BUS);
        if (acc.block >= 0)
            rc = read_block(raw);
        else
            rc = read_singles(raw);
        /* first block read: compare with single reads once, so a part
         * without auto-increment is never used as if it had it */
        if (rc == 0 && acc.block == 0)
        {
            if (read_singles(chk) == 0)
            {
                int ok = 1;
                for (int i = 0; i < 3; i++)
                {
                    int d = raw[i] - chk[i];
                    if (d < -3 || d > 3) ok = 0;
                }
                acc.block = ok ? 1 : -1;
                if (!ok)
                    for (int i = 0; i < 3; i++) raw[i] = chk[i];
            }
        }
        i2c_unlock(ACCEL_BUS);
        if (rc == 0)
        {
            set_values(raw);
            acc.fails = 0;
        }
        else if (acc.fails < FAIL_LIMIT)
            acc.fails++;
    }

    *x = acc.x;
    *y = acc.y;
    *z = acc.z;
    return acc.fails >= FAIL_LIMIT ? -1 : 0;
}

void accel_shutdown(void)
{
    if (!acc.running)
        return;
    acc.running = false;
    i2c_lock(ACCEL_BUS);
    /* mode 4: 0x20 = 0 */
    reg_write(ACCEL_REG_CTRL1, ACCEL_CTRL1_OFF);
    i2c_unlock(ACCEL_BUS);
}

const struct n5accel_api nano5g_accel_api = {
    .init = accel_init,
    .read = accel_read,
    .shutdown = accel_shutdown,
};
