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
/* iPod nano 5G accelerometer: LIS331-family part on I2C bus 0.
 *
 * The sequences follow the iPod OS driver. Output frame: the OS's axis
 * transform (rows (0,-1,0) (1,0,0) (0,0,-1)) applied to the three
 * high bytes, scaled to milli-g for the +-4 g range the OS selects at start
 * (one high-byte step = 31.25 mg): x = -rawY, y = rawX, z = -rawZ. */
#ifndef ACCEL_NANO5G_H
#define ACCEL_NANO5G_H

#define ACCEL_BUS        0
#define ACCEL_SLAVE      0x12      /* 7-bit address 0x09, write form */

#define ACCEL_REG_WHOAMI 0x0f
#define ACCEL_WHOAMI     0x12
#define ACCEL_REG_CTRL1  0x20      /* b7:5 power mode, b4:3 rate, b2:0 axes */
#define ACCEL_REG_CTRL2  0x21
#define ACCEL_REG_CTRL4  0x23      /* b5:4 range */
#define ACCEL_REG_CTRL5  0x24
#define ACCEL_REG_OUT_X  0x29      /* high bytes: X 0x29, Y 0x2b, Z 0x2d */
#define ACCEL_REG_OUT_Y  0x2b
#define ACCEL_REG_OUT_Z  0x2d
#define ACCEL_SUB_INC    0x80      /* sub-address bit: auto-increment */

#define ACCEL_CTRL1_ON   0x2f      /* the OS value */
#define ACCEL_CTRL1_OFF  0x00      /* the OS value for its off mode */
#define ACCEL_RANGE_BITS 0x10      /* reg 0x23 b5:4 = 1: +-4 g */

/* One high-byte step in 1/4 mg: 31.25 mg at +-4 g (OS scale 0x800 / 65536) */
#define ACCEL_MG_PER_STEP_X4 125

int  accel_init(void);
int  accel_read(int *x, int *y, int *z);
void accel_shutdown(void);

#endif
