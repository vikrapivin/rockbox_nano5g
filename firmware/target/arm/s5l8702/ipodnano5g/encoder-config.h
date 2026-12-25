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
/* Register and rate-control behavior independently reconstructed from the iPod OS. */

/* The iPod OS recorder configuration at recorder+0x10, length 0x164.
 * Offsets below are relative to that configuration, not to the recorder.
 * Register-field names are retained where the codec meaning is not established. */
#ifndef N5G_CAMERA_CODEC_CONFIG_H
#define N5G_CAMERA_CODEC_CONFIG_H
#include <stdint.h>
typedef struct { uint32_t word[0x164 / 4]; } CameraCodecConfig;
enum CameraCodecField {
    CFG_CODEC = 0x00, CFG_PRESET = 0x04, CFG_FRAME_LIMIT = 0x08,
    CFG_RATE_MODE = 0x0c,
    CFG_WIDTH = 0x14, CFG_HEIGHT = 0x18,
    CFG_PADDED_WIDTH = 0x1c, CFG_PADDED_HEIGHT = 0x20,
    CFG_PROFILE = 0x24, CFG_KEY_INTERVAL = 0x2c,
    CFG_SLICE_ENABLE = 0x30, CFG_SLICE_SIZE = 0x38,
    CFG_BITRATE = 0x10c, CFG_INITIAL_QP = 0x11c,
    CFG_MAX_QP = 0x120
};
#define CODEC_FIELD(config, offset) ((config)->word[(offset) / 4])
/* Fills the configuration of the VGA H.264 recording preset. */
void n5g_codec_default_config(CameraCodecConfig *output);
#endif
