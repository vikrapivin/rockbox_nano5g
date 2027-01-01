/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Tuner driver for Silicon Labs Si47xx FM receivers that use the command
 * interface: every transfer is a command byte with arguments, answered by
 * a status byte and response bytes once the part reports clear-to-send.
 * The receiver runs with its digital audio output; it takes its reference
 * clock from the DCLK line the host drives.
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
#include "system.h"
#include <string.h>
#include "kernel.h"
#include "power.h"
#include "tuner.h"
#include "fmradio.h"
#include "fmradio_i2c.h"
#ifdef HAVE_RDS_CAP
#include "rds.h"
#endif
#include "audio.h"
#include "backlight.h"

/* Levels in dBuV and dB */
#define RSSI_MIN            0
#define RSSI_MAX            70
#define SEEK_SNR_THRESHOLD  3
#define SEEK_RSSI_THRESHOLD 10

/* Stereo blend thresholds used while stereo is allowed */
#define BLEND_RSSI_STEREO   0x10
#define BLEND_RSSI_MONO     0x05
#define BLEND_SNR_STEREO    0x1b
#define BLEND_SNR_MONO      0x0e
#define BLEND_FORCE_MONO    127

/* The part reports clear-to-send within this time after any command;
 * power-up takes longest */
#define CTS_TIMEOUT         (HZ / 2)
/* Tuning completes within 60 ms when the reference clock is valid */
#define STC_TIMEOUT         (HZ / 4)

static bool tuner_present = false;
static bool tuner_ready = false;    /* powered up and configured */
static int curr_frequency = 87500000;
static int curr_region = REGION_EUROPE;
static bool force_mono = false;
static bool muted = false;
static unsigned long dclk_hz;
static unsigned long sample_rate;
static uint8_t rev[8];
static uint8_t tune_resp[8];
static uint8_t rsq_resp[8];
static uint8_t status;

static struct mutex fmr_mutex SHAREDBSS_ATTR;

/* Poll the status byte until the part accepts a new command */
static bool si473x_wait_cts(void)
{
    long timeout = current_tick + CTS_TIMEOUT;
    int fast = 20;

    while (1)
    {
        if (fmradio_i2c_read(SI473X_I2C_ADDR, &status, 1) == 0 &&
            (status & SI473X_STATUS_CTS))
            return true;
        if (TIME_AFTER(current_tick, timeout))
            return false;
        if (fast > 0)
        {
            fast--;
            udelay(100);
        }
        else
            sleep(1);
    }
}

/* Send a command and collect resp_len response bytes, status included.
 * Returns 0, or -1 when the part did not answer or reported an error. */
static int si473x_command(const uint8_t *cmd, int cmd_len,
                          uint8_t *resp, int resp_len)
{
    if (!si473x_wait_cts())
        return -1;
    if (fmradio_i2c_write(SI473X_I2C_ADDR, cmd, cmd_len) != 0)
        return -1;
    if (!si473x_wait_cts())
        return -1;
    if (resp_len > 0)
    {
        if (fmradio_i2c_read(SI473X_I2C_ADDR, resp, resp_len) != 0)
            return -1;
        status = resp[0];
    }
    return (status & SI473X_STATUS_ERR) ? -1 : 0;
}

static int si473x_set_property(uint16_t prop, uint16_t value)
{
    const uint8_t cmd[6] = {
        SI473X_SET_PROPERTY, 0, prop >> 8, prop & 0xff, value >> 8, value & 0xff
    };
    int rc = si473x_command(cmd, sizeof(cmd), NULL, 0);
    /* a property takes effect within 10 ms */
    sleep(HZ / 100 + 1);
    return rc;
}

static void si473x_set_refclk(void)
{
    /* REFCLK must lie in 31130..34406 Hz: pick the prescaler that lands
     * nearest to 32768 Hz */
    unsigned long prescale = (dclk_hz + 16384) / 32768;
    if (prescale < 1)
        prescale = 1;
    if (prescale > 0xfff)
        prescale = 0xfff;
    si473x_set_property(SI473X_PROP_REFCLK_PRESCALE,
                        SI473X_REFCLK_FROM_DCLK | prescale);
    si473x_set_property(SI473X_PROP_REFCLK_FREQ, dclk_hz / prescale);
}

static void si473x_set_blend(void)
{
    if (force_mono)
    {
        si473x_set_property(SI473X_PROP_FM_BLEND_RSSI_STEREO, BLEND_FORCE_MONO);
        si473x_set_property(SI473X_PROP_FM_BLEND_RSSI_MONO, BLEND_FORCE_MONO);
        si473x_set_property(SI473X_PROP_FM_BLEND_SNR_STEREO, BLEND_FORCE_MONO);
        si473x_set_property(SI473X_PROP_FM_BLEND_SNR_MONO, BLEND_FORCE_MONO);
    }
    else
    {
        si473x_set_property(SI473X_PROP_FM_BLEND_RSSI_STEREO, BLEND_RSSI_STEREO);
        si473x_set_property(SI473X_PROP_FM_BLEND_RSSI_MONO, BLEND_RSSI_MONO);
        si473x_set_property(SI473X_PROP_FM_BLEND_SNR_STEREO, BLEND_SNR_STEREO);
        si473x_set_property(SI473X_PROP_FM_BLEND_SNR_MONO, BLEND_SNR_MONO);
    }
}

static void si473x_set_region(int region)
{
    const struct fm_region_data *rd = &fm_region_data[region];

    curr_region = region;
    if (!tuner_ready)
        return;
    si473x_set_property(SI473X_PROP_FM_DEEMPHASIS, rd->deemphasis == 75 ? 2 : 1);
    si473x_set_property(SI473X_PROP_FM_SEEK_BAND_BOTTOM, rd->freq_min / 10000);
    si473x_set_property(SI473X_PROP_FM_SEEK_BAND_TOP, rd->freq_max / 10000);
    si473x_set_property(SI473X_PROP_FM_SEEK_FREQ_SPACING, rd->freq_step / 10000);
}

static void si473x_set_mute(bool mute)
{
    muted = mute;
    if (tuner_ready)
        si473x_set_property(SI473X_PROP_RX_HARD_MUTE, mute ? 3 : 0);
}

static bool si473x_wait_stc(void)
{
    long timeout = current_tick + STC_TIMEOUT;
    const uint8_t cmd = SI473X_GET_INT_STATUS;

    while (1)
    {
        sleep(1);
        if (si473x_command(&cmd, 1, NULL, 0) == 0 &&
            (status & SI473X_STATUS_STCINT))
            return true;
        if (TIME_AFTER(current_tick, timeout))
            return false;
    }
}

/* Tune and read the result; returns true when the part considers the
 * channel valid with the seek thresholds */
static bool si473x_tune(int freq)
{
    unsigned f = freq / 10000;  /* 10 kHz units */
    const uint8_t cmd[5] = { SI473X_FM_TUNE_FREQ, 0, f >> 8, f & 0xff, 0 };
    const uint8_t ack[2] = { SI473X_FM_TUNE_STATUS, 0x01 }; /* INTACK */

    curr_frequency = freq;
    if (!tuner_ready)
        return false;
    if (si473x_command(cmd, sizeof(cmd), NULL, 0) != 0)
        return false;
    si473x_wait_stc();
    if (si473x_command(ack, sizeof(ack), tune_resp, sizeof(tune_resp)) != 0)
        return false;
    return (tune_resp[1] & 0x01) != 0;     /* VALID */
}

static void si473x_read_rsq(void)
{
    const uint8_t cmd[2] = { SI473X_FM_RSQ_STATUS, 0 };
    if (si473x_command(cmd, sizeof(cmd), rsq_resp, sizeof(rsq_resp)) != 0)
        memset(rsq_resp, 0, sizeof(rsq_resp));
}

static void si473x_configure(void)
{
    si473x_set_property(SI473X_PROP_DIGITAL_OUTPUT_RATE, 0);
    si473x_set_refclk();
    /* I2S, 16-bit stereo */
    si473x_set_property(SI473X_PROP_DIGITAL_OUTPUT_FORMAT, 0x0000);
    si473x_set_property(SI473X_PROP_DIGITAL_OUTPUT_RATE, sample_rate);
    si473x_target_antenna();
    si473x_set_property(SI473X_PROP_FM_SEEK_SNR_THRESHOLD, SEEK_SNR_THRESHOLD);
    si473x_set_property(SI473X_PROP_FM_SEEK_RSSI_THRESHOLD, SEEK_RSSI_THRESHOLD);
    si473x_set_blend();
    si473x_set_property(SI473X_PROP_RX_VOLUME, 63);
#ifdef HAVE_RDS_CAP
    /* RDS on, blocks with any error level reported; the driver drops
     * groups with uncorrectable blocks */
    si473x_set_property(SI473X_PROP_RDS_INT_FIFO_COUNT, 1);
    si473x_set_property(SI473X_PROP_RDS_CONFIG, 0xff01);
#endif
}

/* Query the part, then power it up in FM receive mode with digital output.
 * Returns false when the part does not answer. */
static bool si473x_power_up(void)
{
    const uint8_t query[3] = {
        SI473X_POWER_UP, SI473X_PU_FUNC_QUERY, SI473X_PU_OPMODE_DIGITAL
    };
    uint8_t lib[8], cmd[8];

    if (si473x_command(query, sizeof(query), lib, sizeof(lib)) != 0)
        return false;

    int len = si473x_target_power_up_cmd(lib[1], cmd);
    if (fmradio_i2c_write(SI473X_I2C_ADDR, cmd, len) != 0)
        return false;
    /* power-up time with an external reference clock */
    sleep(HZ * 110 / 1000 + 1);
    if (!si473x_wait_cts() || (status & SI473X_STATUS_ERR))
        return false;
    return true;
}

static void si473x_sleep(int snooze)
{
    if (snooze)
    {
        if (!tuner_powered())
            return;
#ifdef HAVE_RDS_CAP
        si473x_rds_powerup(false);
#endif
        if (tuner_ready)
        {
            const uint8_t cmd = SI473X_POWER_DOWN;
            si473x_command(&cmd, 1, NULL, 0);
        }
        tuner_ready = false;
        tuner_power(false);
        return;
    }

    if (tuner_ready)
        return;

    /* The target starts DCLK/DFS and releases reset in tuner_power() */
    tuner_power(true);
    dclk_hz = si473x_target_dclk();
    sample_rate = si473x_target_sample_rate();

    if (!si473x_power_up())
        return;

    const uint8_t gr = SI473X_GET_REV;
    uint8_t r[9];
    if (si473x_command(&gr, 1, r, sizeof(r)) == 0)
        memcpy(rev, &r[1], sizeof(rev));

    tuner_ready = true;
    si473x_configure();
    si473x_set_region(curr_region);
    si473x_set_mute(muted);
    si473x_tune(curr_frequency);
#ifdef HAVE_RDS_CAP
    si473x_rds_powerup(true);
#endif
}

bool si473x_detect(void)
{
#ifdef SI473X_BUILT_IN
    /* Fitted on every unit: identified at the first power-up instead */
    tuner_present = true;
#endif
    if (!tuner_present)
    {
        /* Power up long enough to identify the part */
        tuner_power(true);
        if (si473x_power_up())
        {
            const uint8_t gr = SI473X_GET_REV;
            uint8_t r[9];
            if (si473x_command(&gr, 1, r, sizeof(r)) == 0)
            {
                memcpy(rev, &r[1], sizeof(rev));
                tuner_present = true;
            }
            const uint8_t pd = SI473X_POWER_DOWN;
            si473x_command(&pd, 1, NULL, 0);
        }
        tuner_power(false);
    }
    return tuner_present;
}

void si473x_init(void)
{
    mutex_init(&fmr_mutex);
    if (si473x_detect())
    {
#ifdef HAVE_RDS_CAP
        rds_init();
        si473x_rds_init();
#endif
    }
}

int si473x_set(int setting, int value)
{
    int val = 1;

    /* Region, mute and mono are kept while the tuner is off and applied
     * at power-up */
    if (!tuner_powered() && setting != RADIO_SLEEP && setting != RADIO_REGION &&
        setting != RADIO_MUTE && setting != RADIO_FORCE_MONO)
        return -1;

    mutex_lock(&fmr_mutex);

    switch (setting)
    {
        case RADIO_SLEEP:
            si473x_sleep(value);
            break;

        case RADIO_FREQUENCY:
#ifdef HAVE_RDS_CAP
            rds_reset();
#endif
            si473x_tune(value);
            break;

        case RADIO_SCAN_FREQUENCY:
#ifdef HAVE_RDS_CAP
            rds_reset();
#endif
            val = si473x_tune(value) ? 1 : 0;
            break;

        case RADIO_MUTE:
            si473x_set_mute(value);
            break;

        case RADIO_REGION:
            si473x_set_region(value);
            break;

        case RADIO_FORCE_MONO:
            force_mono = value;
            if (tuner_ready)
                si473x_set_blend();
            break;

        default:
            val = -1;
            break;
    }

    mutex_unlock(&fmr_mutex);
    return val;
}

int si473x_get(int setting)
{
    int val = -1;

    if (!tuner_powered() && setting != RADIO_PRESENT)
        return -1;

    mutex_lock(&fmr_mutex);

    /* While recording or with the display off, avoid bus traffic */
    bool quiet = (audio_status() & AUDIO_STATUS_RECORD) || !is_backlight_on(true);

    switch (setting)
    {
        case RADIO_PRESENT:
            val = tuner_present;
            break;

        case RADIO_TUNED:
            if (quiet || !tuner_ready)
                val = 1;
            else
            {
                si473x_read_rsq();
                val = rsq_resp[2] & 0x01;   /* VALID */
            }
            break;

        case RADIO_STEREO:
            if (quiet || !tuner_ready)
                val = !force_mono;
            else
            {
                si473x_read_rsq();
                val = (rsq_resp[3] & 0x80) ? 1 : 0;   /* PILOT */
            }
            break;

        case RADIO_RSSI:
            if (quiet || !tuner_ready)
                val = RSSI_MAX;
            else
            {
                si473x_read_rsq();
                val = rsq_resp[4];
            }
            break;

        case RADIO_RSSI_MIN:
            val = RSSI_MIN;
            break;

        case RADIO_RSSI_MAX:
            val = RSSI_MAX;
            break;
    }

    mutex_unlock(&fmr_mutex);
    return val;
}

void si473x_dbg_info(struct si473x_dbg_info *nfo)
{
    mutex_lock(&fmr_mutex);
    if (tuner_ready)
        si473x_read_rsq();
    memcpy(nfo->rev, rev, sizeof(nfo->rev));
    memcpy(nfo->tune, tune_resp, sizeof(nfo->tune));
    memcpy(nfo->rsq, rsq_resp, sizeof(nfo->rsq));
    nfo->dclk_khz = dclk_hz / 1000;
    nfo->sample_rate = sample_rate;
    si473x_target_audio_stats(&nfo->audio_blocks, &nfo->audio_slips,
                              &nfo->audio_peak);
    mutex_unlock(&fmr_mutex);
}

#ifdef HAVE_RDS_CAP
/* Drain the RDS FIFO; groups with an uncorrectable block are dropped */
void si473x_rds_process(void)
{
    mutex_lock(&fmr_mutex);

    if (tuner_ready)
    {
        for (int n = 0; n < 8; n++)
        {
            const uint8_t cmd[2] = { SI473X_FM_RDS_STATUS, 0x01 }; /* INTACK */
            uint8_t r[13];
            if (si473x_command(cmd, sizeof(cmd), r, sizeof(r)) != 0)
                break;
            if (r[3] == 0)      /* RDSFIFOUSED */
                break;
            uint8_t ble = r[12];
            if (((ble >> 6) & 3) == 3 || ((ble >> 4) & 3) == 3 ||
                ((ble >> 2) & 3) == 3 || (ble & 3) == 3)
                continue;
            uint16_t data[4];
            for (int i = 0; i < 4; i++)
                data[i] = (r[4 + 2*i] << 8) | r[5 + 2*i];
            rds_process(data);
        }
    }

    mutex_unlock(&fmr_mutex);
}

static struct event_queue rds_queue;
static uint32_t rds_stack[DEFAULT_STACK_SIZE / sizeof(uint32_t)];

enum {
    Q_POWERUP,
};

static void NORETURN_ATTR rds_thread(void)
{
    int timeout = TIMEOUT_BLOCK;
    struct queue_event ev;

    while (true)
    {
        queue_wait_w_tmo(&rds_queue, &ev, timeout);
        switch (ev.id)
        {
            case Q_POWERUP:
                timeout = ev.data ? CONFIG_RDS_POLL_TICKS : TIMEOUT_BLOCK;
                break;
            case SYS_TIMEOUT:
                si473x_rds_process();
                break;
        }
    }
}

void si473x_rds_powerup(bool on)
{
    queue_post(&rds_queue, Q_POWERUP, on);
}

void si473x_rds_init(void)
{
    queue_init(&rds_queue, false);
    create_thread(rds_thread, rds_stack, sizeof(rds_stack), 0, "rds"
        IF_PRIO(, PRIORITY_PLAYBACK) IF_COP(, CPU));
}
#endif /* HAVE_RDS_CAP */
