/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Debug menu page: the private header and the osos/disk swap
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
#include "config.h"
#include "lcd.h"
#include "fwpart-target.h"

static int swap_result = 1;     /* 1: not done, else the result */

/* The private header whose FirmwareStatus decides whether the original
 * boot loader checks the resource image, and the osos and disk entries of
 * the firmware directory; SELECT exchanges their names */
void fwpart_debug_page(int line)
{
    struct fwpart_prvd prvd;
    int osos, disk;
    int rc = fwpart_read_prvd(&prvd);

    lcd_putsf(0, line++, "Private header");
    if (rc == FWPART_IO)
        lcd_putsf(0, line++, "Not readable: NAND error");
    else if (rc)
        lcd_putsf(0, line++, "Not readable: layout %d", rc);
    else
    {
        lcd_putsf(0, line++, "Header: version %d%s", prvd.version,
                  prvd.version == 2 ? " (PRVD)" : " (no status)");
        lcd_putsf(0, line++, "FirmwareStatus: %08lx", (unsigned long)prvd.status);
        lcd_putsf(0, line++, "Resource check: %s",
                  FWPART_SKIPS_RSRC(prvd.status) ? "skipped" : "done");
        if (prvd.version == 2)
            lcd_putsf(0, line++, "Validation: %s",
                      prvd.tag_valid ? "passed" : "FAILED (tag)");
        else
            lcd_putsf(0, line++, "Validation: no tag in version 1");
    }

    rc = fwpart_find_osos_disk(&osos, &disk);
    if (rc == FWPART_IO)
        lcd_putsf(0, line++, "Directory: NAND error");
    else if (rc && osos < 0 && disk < 0)
        lcd_putsf(0, line++, "Directory: layout %d", rc);
    else
    {
        if (osos >= 0)
            lcd_putsf(0, line++, "osos: entry %d", osos);
        else
            lcd_putsf(0, line++, "osos: not found");
        if (disk >= 0)
            lcd_putsf(0, line++, "disk: entry %d", disk);
        else
            lcd_putsf(0, line++, "disk: not found");
    }
    line++;
    lcd_putsf(0, line++, "[SELECT] Swap osos and disk");
    if (swap_result == 0)
        lcd_putsf(0, line++, "osos and disk swapped");
    else if (swap_result != 1)
        lcd_putsf(0, line++, "Swap failed (%d)", swap_result);
}

void fwpart_debug_swap(void)
{
    swap_result = fwpart_swap_osos_disk();
}
