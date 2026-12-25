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

#ifndef PLUGIN_MEDIA_CLOCK_H
#define PLUGIN_MEDIA_CLOCK_H
#include <stdint.h>
#include <stdbool.h>

/* The only wall-clock source for capture, playback and their diagnostics.
 * Include plugin.h first. The non-nano fallback keeps other camera targets
 * buildable; nano5g media never converts scheduler ticks into media time. */
static inline uint32_t media_clock_now(void)
{
#ifdef IPOD_NANO5G
    return USEC_TIMER;
#else
    return (uint32_t)*rb->current_tick * (1000000 / HZ);
#endif
}

struct media_clock {
    uint64_t elapsed_us;
    uint32_t stamp;
    unsigned sample_rate; /* 0: wall clock; otherwise PCM is the media master */
    bool paused;
};

static inline void media_clock_init(struct media_clock *c, uint32_t now,
                                    unsigned sample_rate)
{
    *c = (struct media_clock){.stamp=now, .sample_rate=sample_rate};
}

/* One owner updates this accumulator, at least once per 32-bit timer wrap
 * while running (about 71 minutes). IRQ callbacks only publish PCM anchors. */
static inline uint64_t media_clock_elapsed(struct media_clock *c, uint32_t now)
{
    if (!c->paused) {
        c->elapsed_us += (uint32_t)(now-c->stamp);
        c->stamp = now;
    }
    return c->elapsed_us;
}

/* Return the pause duration to shift a caller's PCM anchor on resume.
 * Stop the PCM callback before pausing; resume it after shifting the anchor. */
static inline uint32_t media_clock_pause(struct media_clock *c, bool paused,
                                         uint32_t now)
{
    if (paused == c->paused) return 0;
    uint32_t gap = c->paused ? now-c->stamp : 0;
    media_clock_elapsed(c, now);
    c->stamp = now;
    c->paused = paused;
    return gap;
}

/* A caller supplies one coherent PCM snapshot: completed samples, timestamp
 * and how many additional samples may be interpolated. Zero pending samples
 * freezes an underrun; UINT32_MAX permits the EOF drain tail. Rate selection
 * happens once at initialization, and this is the sole timeline-policy branch. */
static inline uint64_t media_clock_position(struct media_clock *c, uint32_t now,
        uint64_t samples, uint32_t sample_stamp, uint32_t pending_samples)
{
    uint64_t wall = media_clock_elapsed(c, now);
    if (!c->sample_rate) return wall;
    uint32_t at = c->paused ? c->stamp : now;
    int32_t delta = (int32_t)(at-sample_stamp);
    uint64_t partial = delta > 0 ? (uint64_t)delta*c->sample_rate/1000000 : 0;
    if (partial > pending_samples) partial = pending_samples;
    return (samples+partial)*1000000/c->sample_rate;
}

#endif
