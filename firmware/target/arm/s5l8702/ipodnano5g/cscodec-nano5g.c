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
/* the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. */

#include "system.h"
#include "audiohw.h"
#include "i2c-s5l8702.h"
#include "s5l87xx.h"
#include "cscodec.h"
#include "pmu-target.h"
#include "logf.h"
#include "kernel.h"
#include "thread.h"
#include "pcm-internal.h"

/* Codec transport, reset, rail and clock-out as the iPod OS does them.
 * Rockbox's I2C API takes an eight-bit slave address. */
void audiohw_init(void)
{
    audiohw_preinit();
}

/* A transfer the I2C driver reports as failed is tried again; a register
 * access that still fails is logged and the caller carries on, as on the
 * other CS42L55 iPods. A lost volume step is better than a panic. */
#define CODEC_I2C_TRIES 3

unsigned char cscodec_read(int reg)
{
    unsigned char data = 0;
    for (int i = 0; i < CODEC_I2C_TRIES; i++)
        if (!i2c_read(0, 0x94, reg, 1, &data))
            return data;
    logf("codec: read %02x failed", reg);
    return 0;
}

void cscodec_write(int reg, unsigned char data)
{
    for (int i = 0; i < CODEC_I2C_TRIES; i++)
        if (!i2c_write(0, 0x94, reg, 1, &data))
            return;
    logf("codec: write %02x failed", reg);
}

static void nano5g_audio_power_state(bool on);

void cscodec_power(bool on)
{
    nano5g_audio_power_state(on);
    if (on)
        pmu_write(0x21, 6); /* 1.8 V */
    pmu_write(0x11, (pmu_read(0x11) & ~4) | (on ? 4 : 0));
}

void cscodec_reset(bool asserted)
{
    GPIOCMD = (14 << 16) | (4 << 8) | 1; /* pin 0x74, output */
    if (asserted)
        PDAT(14) &= ~(1 << 4);
    else
        PDAT(14) |= 1 << 4;
    udelay(1000);
}

void cscodec_clock(bool on)
{
    /* Clock-out 12: oscillator / 4; low 15 bits are source/divider. */
    CLKCON4 = (CLKCON4 & ~0xffffu) | 0x8003;
    udelay(100);
    if (on)
        CLKCON4 &= ~0x8000u;
}

/* The nano 5G jack controller is not the classic's GPIO input. The iPod OS
 * reads bit 3 of register 0x0c at 7-bit address 0x39, on bus 0 before
 * board revision 4 and bus 1 thereafter. DFU boots have no OS system-descriptor pointer;
 * discover the responding control bus instead of assuming a revision. */
static volatile bool jack_present = true; /* unknown: keep Auto speaker off */
static int control_bus = -1;
static bool audio_powered;
static bool control_started;
static bool amp_initialized;
static bool amp_enabled;
static bool recording_input;
/* The speaker is shut down once no PCM has played for SPEAKER_IDLE_TICKS
 * and enabled again when playback starts.  After a video player exits (it
 * restores the sample rate with nothing playing) the idle codec is otherwise
 * audible through the speaker as a buzz.  The iPod OS keeps the speaker on in
 * silence but its video player turns it off (speaker enable 0). */
#define SPEAKER_IDLE_TICKS (HZ / 2)
static bool playback_active;
static long playback_seen;
static int speaker_mode; /* Off until settings are applied after codec init. */
static struct mutex amp_mutex;
static long jack_stack[DEFAULT_STACK_SIZE / sizeof(long)];

bool headphones_inserted(void)
{
    return jack_present;
}

static int amp_write(unsigned char command)
{
    return i2c_write(control_bus, 0xde, -1, 1, &command);
}

static void update_speaker(void)
{
    /* Called with amp_mutex held, including by the jack polling thread. */
    bool on = speaker_mode == 1 || (speaker_mode == 2 && !jack_present);
    on = on && audio_powered && !recording_input && playback_active && control_bus >= 0;
    if (control_bus >= 0 && (!amp_initialized || on != amp_enabled)) {
        int rc = 0;
        if (on) {
            /* The OS amp initialization, then the playback
             * worker's default gain 160 -> index 13 -> command 0x9c.
             * Headphone DAC volume remains the master volume control. */
            rc = amp_write(3);
            if (!rc) { sleep(MAX(1, HZ * 3 / 1000)); rc = amp_write(2); }
            if (!rc) { sleep(MAX(1, HZ * 3 / 1000)); rc = amp_write(1); }
            if (!rc) rc = amp_write(0x80);
            if (!rc) rc = amp_write(0x9c);
            if (rc) amp_write(2); /* muted shutdown after any failure */
        } else {
            rc = amp_write(2);
        }
        amp_initialized = rc == 0;
        amp_enabled = on && amp_initialized;
    }
}

void audiohw_set_speaker_mode(int mode)
{
    if (!control_started)
        return;
    mutex_lock(&amp_mutex);
    speaker_mode = mode >= 0 && mode <= 2 ? mode : 0;
    update_speaker();
    mutex_unlock(&amp_mutex);
}

void audiohw_enable_speaker(bool on)
{
    audiohw_set_speaker_mode(on ? 1 : 0);
}

void audiohw_speaker_recording(bool active)
{
    if (!control_started)
        return;
    mutex_lock(&amp_mutex);
    recording_input = active;
    update_speaker();
    mutex_unlock(&amp_mutex);
}

static void jack_thread(void)
{
    bool candidate = true;
    unsigned stable = 0;
    for (;;) {
        unsigned char value;
        if (control_bus < 0) {
            /* Both devices share this revision-dependent bus. Reading
             * jack status is non-destructive; only a responding bus is used. */
            for (int bus = 1; bus >= 0; bus--) {
                if (i2c_read(bus, 0x72, 0x0c, 1, &value) == 0) {
                    /* The OS idle jack detection: mask remote
                     * events, leave plug detection armed, mode 1. */
                    unsigned char mask;
                    if (!i2c_read(bus, 0x72, 8, 1, &mask)) {
                        mask |= 0xdf; i2c_write(bus, 0x72, 8, 1, &mask);
                    }
                    if (!i2c_read(bus, 0x72, 9, 1, &mask)) {
                        mask = (mask | 0xdc) & ~3;
                        i2c_write(bus, 0x72, 9, 1, &mask);
                    }
                    mask = 0x16; i2c_write(bus, 0x72, 3, 1, &mask);
                    mask = 1; i2c_write(bus, 0x72, 0, 1, &mask);
                    mutex_lock(&amp_mutex);
                    control_bus = bus;
                    amp_write(2);
                    amp_initialized = false;
                    mutex_unlock(&amp_mutex);
                    break;
                }
            }
        }
        if (control_started) {
            bool playing = pcm_is_playing();
            if (playing) playback_seen = current_tick;
            bool active = playing || TIME_BEFORE(current_tick, playback_seen + SPEAKER_IDLE_TICKS);
            if (active != playback_active) {
                mutex_lock(&amp_mutex);
                playback_active = active;
                update_speaker();
                mutex_unlock(&amp_mutex);
            }
        }
        if (control_bus >= 0 && !i2c_read(control_bus, 0x72, 0x0c, 1, &value)) {
            bool present = (value & 8) != 0;
            if (present != candidate) { candidate = present; stable = 0; }
            if (++stable >= 2) {
                mutex_lock(&amp_mutex);
                jack_present = candidate;
                update_speaker();
                mutex_unlock(&amp_mutex);
                stable = 2;
            }
        }
        sleep(MAX(1, HZ / 20));
    }
}

static void nano5g_audio_power_state(bool on)
{
    if (on && !control_started) {
        mutex_init(&amp_mutex);
        audio_powered = true;
        control_started = true;
        create_thread(jack_thread, jack_stack, sizeof(jack_stack), 0,
                      "audio jack" IF_PRIO(, PRIORITY_SYSTEM) IF_COP(, CPU));
    } else if (control_started) {
        mutex_lock(&amp_mutex);
        audio_powered = on;
        update_speaker();
        mutex_unlock(&amp_mutex);
    }
}
