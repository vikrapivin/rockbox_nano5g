/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * iPod nano 5G built-in FM receiver: audio path hooks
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
#ifndef FMRADIO_NANO5G_H
#define FMRADIO_NANO5G_H

#include <stdbool.h>
#include <stddef.h>

/* Source selection, from audio_input_mux() */
void fmradio_nano5g_input(int source, unsigned flags);
/* The PCM output rate changed */
void fmradio_nano5g_output_rate_changed(void);

/* Recording from the radio: the PCM recording driver forwards to these
 * while the radio is the recording source */
bool fmradio_nano5g_rec_source(void);
void fmradio_nano5g_rec_lock(void);
void fmradio_nano5g_rec_unlock(void);
void fmradio_nano5g_rec_start(void *addr, size_t size);
void fmradio_nano5g_rec_stop(void);
const void *fmradio_nano5g_rec_peak_buffer(void);

#endif /* FMRADIO_NANO5G_H */
