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
#ifndef __LCD_TARGET_H__
#define __LCD_TARGET_H__
#include <stdbool.h>

/* define this to add support for LCDs with 16-bit command set */
// #define S5L_LCD_WITH_CMDSET16

/* define this to include support for LCD read ID command */
#define S5L_LCD_WITH_READID

/* the panel init and power-down sequences paint the panel memory white */
#define S5L_LCD_WITH_FILL

/* the panel sequences are C functions (lcd-nano5g.c) */
#define S5L_LCD_SEQ_FUNCTIONS

/* Backlight calibration of the detected panel as the iPod OS stores it in
 * its panel descriptors: levels for 0 %, 40 % and 100 %. */
void lcd_target_backlight_points(unsigned char points[3]);
/* Called only after panic has masked IRQ/FIQ; never takes a mutex or yields. */
void lcd_update_panic(void);
void lcd_prepare_panic(void);

#endif /* __LCD_TARGET_H__ */
