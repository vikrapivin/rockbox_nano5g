/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright © 2008 Rafaël Carré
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
#include "powermgmt.h"
#include "pmu-target.h"
#include "power.h"
#include "audiohw.h"
#include "adc-target.h"

const unsigned short battery_level_disksafe = 3500;
const unsigned short battery_level_shutoff = 3300;

#ifdef IPOD_NANO5G
/* Nano 5G iPod OS: 15 ADC thresholds with a lookup, conversion and level
 * scaling. The stock level
 * uses the same thresholds on and off external power. Rockbox supplies
 * its filtered voltage here; changing charger state must not change the
 * voltage/percentage relationship. No per-device fitted curve is used. */
int battery_level_from_voltage(int millivolts)
{
    static const unsigned short thresholds[] = {
        542, 557, 581, 590, 600, 607, 620, 628,
        643, 660, 685, 707, 733, 756, 790
    };
    if (millivolts < 0)
        return -1;
    unsigned int level = 0;
    while (level < sizeof(thresholds) / sizeof(thresholds[0]) &&
           millivolts >= 2500 + thresholds[level] * 2000 / 1023)
        level++;
    /* The iPod OS returns 0..256; express that result as a Rockbox percentage. */
    return (level * 256 / 15) * 100 / 256;
}
#else
/* voltages (millivolt) of 0%, 10%, ... 100% when charging disabled */
const unsigned short percent_to_volt_discharge[11] =
{
    3500, 3670, 3720, 3750, 3770, 3800, 3860, 3920, 3980, 4070, 4170
};

#if CONFIG_CHARGING
/* voltages (millivolt) of 0%, 10%, ... 100% when charging enabled */
const unsigned short percent_to_volt_charge[11] =
{
    3700, 3820, 3900, 3950, 3990, 4030, 4070, 4120, 4170, 4190, 4200
};
#endif /* CONFIG_CHARGING */
#endif /* IPOD_NANO5G */

/* Returns battery voltage from ADC [millivolts] */
int _battery_voltage(void)
{
    return adc_read_battery_voltage();
}

#ifdef HAVE_ACCESSORY_SUPPLY
void accessory_supply_set(bool enable)
{
    if (enable)
    {
        /* Accessory voltage supply on */
//         pmu_ldo_power_on(6);
    }
    else
    {
        /* Accessory voltage supply off */
//         pmu_ldo_power_off(6);
    }
}
#endif

#ifdef HAVE_LINEOUT_POWEROFF
void lineout_set(bool enable)
{
    /* Call audio hardware driver implementation */
    audiohw_enable_lineout(enable);
}
#endif
