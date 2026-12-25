/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 The Rockbox contributors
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
#include "rtc.h"
#include "pmu-target.h"
#include "timefuncs.h"

/* Nano 5G PMU 0x50..0x55: binary second, minute, hour, day, month,
 * year since 2000. The weekday is not stored. Bit 6 of seconds is control,
 * not calendar data. Do not use the nano4g seven-byte/BCD layout here. */
#define RTC_FIRST_REG 0x50
#define RTC_SECONDS_CONTROL 0x40

static const unsigned char month_days[] =
    {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

static int days_in_month(int year, int month)
{
    /* The supported range is 2000..2099, including leap year 2000. */
    return month_days[month] + (month == 1 && year % 4 == 0);
}

static bool calendar_valid(const struct tm *tm)
{
    return tm->tm_year >= 100 && tm->tm_year <= 199 &&
           tm->tm_mon >= 0 && tm->tm_mon < 12 &&
           tm->tm_mday >= 1 &&
           tm->tm_mday <= days_in_month(tm->tm_year, tm->tm_mon) &&
           tm->tm_hour >= 0 && tm->tm_hour < 24 &&
           tm->tm_min >= 0 && tm->tm_min < 60 &&
           tm->tm_sec >= 0 && tm->tm_sec < 60;
}

void rtc_init(void)
{
    /* Preserve the calendar set by the user or the original firmware. */
}

int rtc_read_datetime(struct tm *tm)
{
    unsigned char buf[6], second;
    for (int attempt = 0; attempt < 3; attempt++)
    {
        if (pmu_read_multiple(RTC_FIRST_REG, sizeof(buf), buf) != 0 ||
            pmu_read_multiple(RTC_FIRST_REG, 1, &second) != 0)
            return -1;

        buf[0] &= ~RTC_SECONDS_CONTROL;
        second &= ~RTC_SECONDS_CONTROL;
        /* Retry a calendar block that straddled a second boundary. */
        if (buf[0] != second)
            continue;

        struct tm value = {0};
        value.tm_sec = buf[0];
        value.tm_min = buf[1];
        value.tm_hour = buf[2];
        value.tm_mday = buf[3];
        value.tm_mon = buf[4] - 1;
        value.tm_year = buf[5] + 100;
        if (!calendar_valid(&value))
            return -1;

        set_day_of_week(&value);
        value.tm_yday = value.tm_mday - 1;
        for (int m = 0; m < value.tm_mon; m++)
            value.tm_yday += days_in_month(value.tm_year, m);
        value.tm_isdst = -1;
        *tm = value;
        return 0;
    }
    return -1;
}

int rtc_write_datetime(const struct tm *tm)
{
    if (!calendar_valid(tm))
        return -1;

    const unsigned char buf[6] = {
        tm->tm_sec | RTC_SECONDS_CONTROL, tm->tm_min, tm->tm_hour,
        tm->tm_mday, tm->tm_mon + 1, tm->tm_year - 100
    };
    /* Follow the nano5g disk OS: six separate writes, seconds first.
     * Do not touch the alarm registers (0x56 onward). */
    for (unsigned int i = 0; i < sizeof(buf); i++)
        if (pmu_write(RTC_FIRST_REG + i, buf[i]) != 0)
            return -1;
    return 0;
}
