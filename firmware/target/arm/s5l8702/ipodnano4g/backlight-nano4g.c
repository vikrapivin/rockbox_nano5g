/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2009 by Dave Chapman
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
#include "kernel.h"
#include "backlight.h"
#include "backlight-target.h"
#include "pmu-target.h"

#ifdef HAVE_LCD_SLEEP
#include "lcd.h"
#include "lcd-s5l8702.h"
#endif

static unsigned char led_out = DEFAULT_BRIGHTNESS_SETTING << 2;
static bool led_on;

#ifdef IPOD_NANO5G
/* ipodnano5g/lcd-target.h (this file's own directory shadows the include) */
void lcd_target_backlight_points(unsigned char points[3]);

static int backlight_error;

bool backlight_hw_ready(void)
{
    return backlight_error == 0;
}

static void led_update(void)
{
    int rc = pmu_set_backlight(led_out, led_on);

    if (rc)
        backlight_error = rc;
}

#ifndef BOOTLOADER
/* The nano 5G OS brightness curve: the user's
 * percentage is interpolated between the panel's 0 %, 40 % and 100 %
 * calibration levels, so the OS never drives the LED below them. Setting
 * 1..21 = 0..100 %. */
static unsigned char backlight_level(int setting)
{
    unsigned char p[3];
    int percent = (setting - MIN_BRIGHTNESS_SETTING) * 100
                  / (MAX_BRIGHTNESS_SETTING - MIN_BRIGHTNESS_SETTING);

    lcd_target_backlight_points(p);
    if (percent <= 40)
        return p[0] + (p[1] - p[0]) * percent / 40;
    return p[2] - (p[2] - p[1]) * (100 - percent) / 60;
}
#endif
#else
static void led_update(void)
{
    pmu_set_backlight(led_out, led_on);
}
#endif

void backlight_hw_brightness(int brightness)
{
#ifdef IPOD_NANO5G
    if (brightness < MIN_BRIGHTNESS_SETTING)
        brightness = MIN_BRIGHTNESS_SETTING;
    if (brightness > MAX_BRIGHTNESS_SETTING)
        brightness = MAX_BRIGHTNESS_SETTING;
#ifndef BOOTLOADER
    led_out = backlight_level(brightness);
    led_update();
    return;
#endif
#endif
    led_out = brightness << 2;
    led_update();
}

void backlight_hw_on(void)
{
#ifdef HAVE_LCD_SLEEP
    if (!lcd_active())
        lcd_awake();
#endif
    led_on = true;
    led_update();
}

void backlight_hw_off(void)
{
    led_on = false;
    led_update();
}

bool backlight_hw_init(void)
{
#ifdef IPOD_NANO5G
    backlight_error = 0;
    backlight_hw_brightness(DEFAULT_BRIGHTNESS_SETTING);
    backlight_hw_on();
    return backlight_hw_ready();
#else
    led_out = DEFAULT_BRIGHTNESS_SETTING << 2;
    backlight_hw_on();
    return true;
#endif
}

/* Kill the backlight, instantly. */
void backlight_hw_kill(void)
{
    backlight_hw_off();
}
