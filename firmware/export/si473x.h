/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Silicon Labs Si47xx FM receivers with the command interface
 * (Si4704/05/06, Si472x, Si473x and relatives)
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

#ifndef _SI473X_H_
#define _SI473X_H_

#include <stdint.h>
#include <stdbool.h>

#define HAVE_RADIO_REGION
#define HAVE_RADIO_RSSI

struct si473x_dbg_info
{
    uint8_t rev[8];         /* GET_REV response bytes 1..8 */
    uint8_t tune[8];        /* last FM_TUNE_STATUS response */
    uint8_t rsq[8];         /* FM_RSQ_STATUS response */
    uint16_t dclk_khz;      /* reference clock source on DCLK */
    uint16_t sample_rate;   /* digital output sample rate */
    uint32_t audio_blocks;  /* audio blocks the target received */
    uint32_t audio_slips;   /* blocks the target dropped or filled */
    uint16_t audio_peak;    /* peak level of a recent block */
};

bool si473x_detect(void);
void si473x_init(void) INIT_ATTR;
int si473x_set(int setting, int value);
int si473x_get(int setting);
void si473x_dbg_info(struct si473x_dbg_info *nfo);

/* Target interface, implemented by the target */

/* DCLK and DFS the target drives while the tuner is powered; the
 * receiver takes its reference clock from DCLK */
unsigned long si473x_target_dclk(void);
unsigned long si473x_target_sample_rate(void);
/* POWER_UP command for the part number from the library query; writes
 * the command into cmd (up to 8 bytes) and returns its length */
int si473x_target_power_up_cmd(uint8_t part, uint8_t *cmd);
/* Antenna selection after power-up (switches and FM_ANTENNA_INPUT) */
void si473x_target_antenna(void);
/* Received digital audio, for the debug screen */
void si473x_target_audio_stats(uint32_t *blocks, uint32_t *slips,
                               uint16_t *peak);

#ifdef HAVE_RDS_CAP
void si473x_rds_init(void) INIT_ATTR;
void si473x_rds_powerup(bool on);
void si473x_rds_process(void);
#endif

#ifndef CONFIG_TUNER_MULTI
#define tuner_set si473x_set
#define tuner_get si473x_get
#endif

/* Commands */
#define SI473X_POWER_UP             0x01
#define SI473X_GET_REV              0x10
#define SI473X_POWER_DOWN           0x11
#define SI473X_SET_PROPERTY         0x12
#define SI473X_GET_PROPERTY         0x13
#define SI473X_GET_INT_STATUS       0x14
#define SI473X_FM_TUNE_FREQ         0x20
#define SI473X_FM_SEEK_START        0x21
#define SI473X_FM_TUNE_STATUS       0x22
#define SI473X_FM_RSQ_STATUS        0x23
#define SI473X_FM_RDS_STATUS        0x24
#define SI473X_GPIO_CTL             0x80
#define SI473X_GPIO_SET             0x81

/* Status byte */
#define SI473X_STATUS_CTS           0x80
#define SI473X_STATUS_ERR           0x40
#define SI473X_STATUS_RSQINT        0x08
#define SI473X_STATUS_RDSINT        0x04
#define SI473X_STATUS_STCINT        0x01

/* POWER_UP arguments */
#define SI473X_PU_GPO2OEN           0x40
#define SI473X_PU_PATCH             0x20
#define SI473X_PU_XOSCEN            0x10
#define SI473X_PU_FUNC_FM_RX        0x00
#define SI473X_PU_FUNC_QUERY        0x0f
#define SI473X_PU_OPMODE_ANALOG     0x05
#define SI473X_PU_OPMODE_DIGITAL    0xb0

/* Properties */
#define SI473X_PROP_GPO_IEN                 0x0001
#define SI473X_PROP_DIGITAL_OUTPUT_FORMAT   0x0102
#define SI473X_PROP_DIGITAL_OUTPUT_RATE     0x0104
#define SI473X_PROP_REFCLK_FREQ             0x0201
#define SI473X_PROP_REFCLK_PRESCALE         0x0202
#define SI473X_PROP_FM_DEEMPHASIS           0x1100
#define SI473X_PROP_FM_ANTENNA_INPUT        0x1107
#define SI473X_PROP_FM_SEEK_BAND_BOTTOM     0x1400
#define SI473X_PROP_FM_SEEK_BAND_TOP        0x1401
#define SI473X_PROP_FM_SEEK_FREQ_SPACING    0x1402
#define SI473X_PROP_FM_SEEK_SNR_THRESHOLD   0x1403
#define SI473X_PROP_FM_SEEK_RSSI_THRESHOLD  0x1404
#define SI473X_PROP_RDS_INT_SOURCE          0x1500
#define SI473X_PROP_RDS_INT_FIFO_COUNT      0x1501
#define SI473X_PROP_RDS_CONFIG              0x1502
#define SI473X_PROP_FM_BLEND_RSSI_STEREO    0x1800
#define SI473X_PROP_FM_BLEND_RSSI_MONO      0x1801
#define SI473X_PROP_FM_BLEND_SNR_STEREO     0x1804
#define SI473X_PROP_FM_BLEND_SNR_MONO       0x1805
#define SI473X_PROP_RX_VOLUME               0x4000
#define SI473X_PROP_RX_HARD_MUTE            0x4001

#define SI473X_REFCLK_FROM_DCLK     0x1000

/* Fixed 7-bit address with SEN low, as an 8-bit write address */
#define SI473X_I2C_ADDR             0xc6

#endif /* _SI473X_H_ */
