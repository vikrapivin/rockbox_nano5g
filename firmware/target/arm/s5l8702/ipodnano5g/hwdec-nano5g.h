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
#ifndef HWDEC_NANO5G_H
#define HWDEC_NANO5G_H

#include "config.h"
#include "hw_video_decoder.h"

/* The hardware video decoders of the nano 5G, which
 * target_get_hw_decoder() returns. Both use the same decoding engine, so
 * only one decoder is open at a time. */
#if (HAVE_HW_VIDEO_DECODER & VIDEO_H264)
extern const struct hw_video_decoder_api n5g_h264_api;
#endif
#if (HAVE_HW_VIDEO_DECODER & VIDEO_MPEG4)
extern const struct hw_video_decoder_api n5g_mpeg4_api;
#endif

#endif /* HWDEC_NANO5G_H */
