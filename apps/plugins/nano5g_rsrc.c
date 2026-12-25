/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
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

#include "plugin.h"

static long next_update;

static void progress(enum n5r_phase phase, uint32_t done, uint32_t total)
{
    static const char *const labels[] = {
        "Checking", "Copying rsrc", "Verifying rsrc", "Setting status",
        "Saving rsrc.bin.old", "Verifying backup"
    };
    rb->reset_poweroff_timer();
    if (TIME_AFTER(*rb->current_tick, next_update) || done == total) {
        next_update = *rb->current_tick + HZ / 4;
        rb->lcd_clear_display();
        rb->lcd_puts(0, 0, "Resource installer");
        rb->lcd_puts(0, 2, labels[phase]);
        if (total && phase != N5R_STATUS)
            rb->lcd_putsf(0, 4, "%lu / %lu KiB",
                         (unsigned long)(done / 1024),
                         (unsigned long)(total / 1024));
        rb->lcd_puts(0, 6, "Keep power connected.");
        rb->lcd_update();
    }
    rb->yield();
}

static int choose_action(void)
{
    bool backup = rb->file_exists(N5R_BACKUP_PATH), released = false;
    rb->lcd_clear_display();
    rb->lcd_puts(0, 0, "Resource installer");
    rb->lcd_puts(0, 2, "PLAY: Install update");
    if (backup) rb->lcd_puts(0, 4, "SELECT: Restore rsrc.bin.old");
    rb->lcd_puts(0, 6, "MENU: Cancel");
    rb->lcd_update();
    while (1) {
        int keys = rb->button_status();
        if (keys & BUTTON_MENU) return -1;
        if (!keys) released = true;
        if (released && keys == BUTTON_PLAY) return 0;
        if (released && backup && keys == BUTTON_SELECT) return 1;
        rb->reset_poweroff_timer();
        rb->sleep(HZ / 50);
    }
}

static bool confirm_action(bool restore)
{
    struct n5r_hold hold = {0};
    int previous = -1;
    while (1) {
        int keys = rb->button_status();
        int rc = n5r_hold_poll(&hold, (uint32_t)*rb->current_tick, 5 * HZ,
                              keys == 0, keys == BUTTON_SELECT,
                              (keys & BUTTON_MENU) != 0);
        if (rc) return rc > 0;
        int seconds = hold.active ? ((uint32_t)*rb->current_tick - hold.start) / HZ : 0;
        if (seconds != previous) {
            previous = seconds;
            rb->lcd_clear_display();
            rb->lcd_puts(0, 0, restore ? "RESTORE rsrc.bin.old" : "INSTALL update");
            rb->lcd_puts(0, 2, "Replaces firmware rsrc.");
            if (!restore) rb->lcd_puts(0, 3, "Overwrites rsrc.bin.old.");
            rb->lcd_puts(0, 5, "Release, then hold SELECT");
            rb->lcd_putsf(0, 6, "for 5 seconds: %d / 5", seconds);
            rb->lcd_puts(0, 8, "MENU: Cancel");
            rb->lcd_update();
        }
        rb->reset_poweroff_timer();
        rb->sleep(HZ / 50);
    }
}

enum plugin_status plugin_start(const void *parameter)
{
    (void)parameter;
    size_t bytes;
    uintptr_t buffer = (uintptr_t)rb->plugin_get_buffer(&bytes);
    size_t padding = (-buffer) & 31;
    if (!buffer || bytes < padding + sizeof(struct n5r_work))
        return PLUGIN_ERROR;
    rb->audio_stop();
    int action = choose_action();
    if (action < 0 || !confirm_action(action == 1)) return PLUGIN_OK;
    int rc = rb->nano5g_rsrc_install((struct n5r_work *)(buffer + padding), progress, action == 1);
    if (rc == N5R_OK) {
        rb->splash(5 * HZ, "rsrc verified. Status mask 0x2 set.");
        return PLUGIN_OK;
    }
    const char *error;
    switch (rc) {
    case N5R_SIZE: error = "rsrc sizes differ; unchanged"; break;
    case N5R_LAYOUT: error = "Invalid firmware/partition layout"; break;
    case N5R_PRIVATE: error = "Invalid private header/tag"; break;
    case N5R_CRYPTO: error = "Private header crypto failed"; break;
    case N5R_VERIFY: error = "Read-back verification failed"; break;
    case N5R_CHANGED: error = "Partition/header changed"; break;
    case N5R_BACKUP: error = "Backup failed; rsrc unchanged"; break;
    default: error = "I/O failed; check source in /install"; break;
    }
    rb->splash(5 * HZ, error);
    return PLUGIN_ERROR;
}
