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

#include "encoder-config.h"

typedef struct { uint16_t offset; uint32_t value; } ConfigDefault;
/* Common assignments of the original configuration, translated from recorder offsets to config offsets.
 * In particular matrix words after +68 and +e0 are NOT initialized here by the iPod OS. */
static const ConfigDefault defaults[] = {
    {0x00,0}, {0x08,14}, {0x10,6}, {0x14,352}, {0x18,288},
    {0x24,1}, {0x28,30}, {0x2c,29},
    {0x30,0}, {0x34,0}, {0x38,0}, {0x3c,0}, {0x40,0},
    {0x44,11}, {0x48,11}, {0x4c,22}, {0x50,44}, {0x54,22},
    {0x58,44}, {0x5c,88}, {0x60,22}, {0x64,44}, {0x68,88},
    {0xc4,0}, {0xc8,0}, {0xcc,0}, {0xd0,0}, {0xd4,0}, {0xd8,0}, {0xdc,0},
    {0xe4,0}, {0xe8,1}, {0xec,0}, {0xf0,0}, {0xf4,0}, {0xf8,0},
    {0xfc,0}, {0x100,0}, {0x108,30}, {0x10c,1000000},
    {0x110,0}, {0x114,0}, {0x118,2}, {0x11c,20}, {0x120,0}, {0x124,0},
    {0x128,0}, {0x12c,0}, {0x130,0}, {0x134,0}, {0x138,0}, {0x13c,0},
    {0x140,0}, {0x144,0}, {0x148,0}, {0x14c,0}, {0x150,0},
    {0x154,0}, {0x158,0}, {0x15c,0}, {0x160,0}
};

/* Helpers factor repeated branches of the original; no separate original entry. */
static void size(CameraCodecConfig *c, uint32_t width, uint32_t height)
{
    CODEC_FIELD(c,CFG_WIDTH)=width;
    CODEC_FIELD(c,CFG_HEIGHT)=height;
}
static void qp_range(CameraCodecConfig *c)
{
    CODEC_FIELD(c,0x114)=1;
    CODEC_FIELD(c,CFG_MAX_QP)=51;
}
static void vga(CameraCodecConfig *c)
{
    size(c,640,480);
    CODEC_FIELD(c,CFG_PROFILE)=0;
    CODEC_FIELD(c,0xd8)=1;
    CODEC_FIELD(c,0xc4)=1;
    CODEC_FIELD(c,CFG_KEY_INTERVAL)=30;
    CODEC_FIELD(c,CFG_BITRATE)=2500000;
}
static void stock_options(CameraCodecConfig *c)
{
    CODEC_FIELD(c,0x118)=120;
    CODEC_FIELD(c,CFG_INITIAL_QP)=36;
    qp_range(c);
    CODEC_FIELD(c,0x128)=1;
    CODEC_FIELD(c,0x12c)=1;
    CODEC_FIELD(c,0x130)=1;
    CODEC_FIELD(c,CFG_SLICE_ENABLE)=1;
    CODEC_FIELD(c,CFG_SLICE_SIZE)=1200;
}

/* The recorder configuration of the VGA H.264 preset: 640x480, 30 fps,
 * 2.5 Mbit/s, one slice of 1200 macroblocks. Unset fields keep their value;
 * initialize the storage before first use. */
void n5g_codec_default_config(CameraCodecConfig *c)
{
    for (unsigned i=0;i<sizeof(defaults)/sizeof(defaults[0]);++i)
        CODEC_FIELD(c,defaults[i].offset)=defaults[i].value;
    /* Only the low byte is written, preserving the three padding bytes. */
    CODEC_FIELD(c,CFG_RATE_MODE)&=0xffffff00u;
    CODEC_FIELD(c,CFG_PRESET)=5;
    CODEC_FIELD(c,0x104)=0;
    CODEC_FIELD(c,CFG_RATE_MODE)|=1;
    CODEC_FIELD(c,CFG_CODEC)=1;
    CODEC_FIELD(c,CFG_FRAME_LIMIT)=0x0fffffff;
    vga(c);
    stock_options(c);
    CODEC_FIELD(c,0xe8)=0;
    CODEC_FIELD(c,0xd8)=1;
    CODEC_FIELD(c,CFG_PADDED_WIDTH)=(CODEC_FIELD(c,CFG_WIDTH)+15)&~15u;
    CODEC_FIELD(c,CFG_PADDED_HEIGHT)=(CODEC_FIELD(c,CFG_HEIGHT)+15)&~15u;
}
