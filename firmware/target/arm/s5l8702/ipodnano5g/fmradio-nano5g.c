/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * iPod nano 5G built-in FM receiver: reset and bus access for the Si47xx,
 * its digital audio on I2S1, and the path from there to the headphones and
 * to the recorder.
 *
 * I2S1 runs as clock master: mclk1 (the 24 MHz oscillator / 10 = 2.4 MHz)
 * is the bit clock DCLK, and DFS = DCLK / 50 = 48000 Hz. The receiver
 * takes its reference clock from DCLK as well. The codec runs from the
 * same oscillator, so capture and playback never drift apart; output
 * rates other than 48000 Hz are converted here.
 *
 * Captured audio goes through a ring at the output rate: the playback
 * mixer plays from it, and FM recording copies from it.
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
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "audio.h"
#include "power.h"
#include "i2c-s5l8702.h"
#include "s5l87xx.h"
#include "dma-s5l8702.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "pcm_mixer.h"
#include "pcm_sampr.h"
#include "tuner.h"
#include "fmradio_i2c.h"
#include "fmradio-nano5g.h"

/* I2S1 */
#define FM_I2S_BASE     0x3cd00000
#define FM_REG(off)     (*(volatile uint32_t *)(FM_I2S_BASE + (off)))
#define FM_CLKCON       FM_REG(0x00)
#define FM_TXCON        FM_REG(0x04)
#define FM_RXCON        FM_REG(0x30)
#define FM_RXCOM        FM_REG(0x34)
#define FM_RXFIFO       (FM_I2S_BASE + 0x38)
#define FM_CLKDIV       FM_REG(0x40)
#define FM_CLOCK_BIT    10                  /* PWRCON(1) gate */

/* TXCON: master mode, as the original firmware programs it for the radio,
 * with a bit clock to master clock ratio of 1 (bit 7) */
#define FM_TXCON_MODE   0x0b000019
#define FM_TXCON_KEEP   0x780
#define FM_TXCON_RATIO1 0x80
#define FM_RXCON_SETUP  0x1000

/* mclk1: CLKCON3 bits 31:16; source 29:28 (0 = oscillator), divider
 * 19:16 (value + 1), bit 31 stops the clock */
#define MCLK1_MASK      0x7fff0000
#define MCLK1_OFF       0x80000000
#define MCLK1_OSC_DIV10 (9 << 16)

#define CAPTURE_RATE    48000
#define DCLK_HZ         2400000
#define DFS_DIV         (DCLK_HZ / CAPTURE_RATE)

/* Receiver reset: port 9 pin 3, active low. The receiver selects its bus
 * mode from GPO2 at the rising edge of reset; GPO2 is wired to pad 9.0,
 * whose pad control bit 0 at 0x3cf0012c the original firmware clears
 * while reset is low. */
#define FM_GPIO_PORT    9
#define FM_RESET_PIN    3
#define FM_PAD9         (*(volatile uint32_t *)0x3cf0012c)
#define GPIO_FUNC(port, pin, f) (GPIOCMD = ((port) << 16) | ((pin) << 8) | (f))
#define GPIO_LOW        0xe
#define GPIO_HIGH       0xf

/* Capture: DMA blocks at 48000 Hz */
#define CAP_FRAMES      512
#define CAP_BYTES       (CAP_FRAMES * 4)
#define CAP_BLOCKS      4           /* MUST be pow2 */
#define CAP_AHEAD       2           /* blocks queued ahead of the CPU */

/* Output ring at the output rate, read by the mixer and the recorder */
#define OUT_BLOCKS      16          /* MUST be pow2 */
#define OUT_LATENCY     4           /* blocks between capture and playback */

struct out_block
{
    int16_t pcm[CAP_FRAMES * 2];
    size_t bytes;
};

static int16_t cap_buf[CAP_BLOCKS][CAP_FRAMES * 2] CACHEALIGN_ATTR;
static struct out_block out_ring[OUT_BLOCKS] CACHEALIGN_ATTR;
static int16_t silence[CAP_FRAMES * 2] CACHEALIGN_ATTR;

static volatile unsigned out_written;   /* blocks produced */
static unsigned out_read;               /* next block for the mixer */
static unsigned long blocks_total;      /* blocks received since boot */
static unsigned long slips;             /* blocks dropped or filled */
static uint16_t last_peak;

/* Rate conversion 48000 Hz -> output rate: optional averaging of n input
 * frames, then linear interpolation with a 16.16 step */
static int average_n = 1;
static uint32_t step = 1 << 16;
static uint32_t phase;
static int32_t prev_l, prev_r;

static bool powered = false;
static bool dma_ready = false;
static bool capturing = false;
static bool monitor = false;

/* FM recording */
static bool rec_source_fm = false;
static bool rec_running = false;
static uint8_t *rec_addr;
static size_t rec_size;
static size_t rec_pos;

#define DMA_FM_TSKBUF_SZ    4   /* MUST be pow2 */
#define DMA_FM_LLIBUF_SZ    4   /* MUST be pow2 */
static struct dmac_tsk dma_fm_tskbuf[DMA_FM_TSKBUF_SZ];
static struct dmac_lli volatile dma_fm_llibuf[DMA_FM_LLIBUF_SZ] CACHEALIGN_ATTR;

static void dma_fm_callback(void *cb_data);

static struct dmac_ch dma_fm_ch = {
    .dmac = &s5l8702_dmac1,
    .prio = DMAC_CH_PRIO(1),
    .cb_fn = dma_fm_callback,

    .tskbuf = dma_fm_tskbuf,
    .tskbuf_mask = DMA_FM_TSKBUF_SZ - 1,
    .queue_mode = QUEUE_LINK,

    .llibuf = dma_fm_llibuf,
    .llibuf_mask = DMA_FM_LLIBUF_SZ - 1,
    .llibuf_bus = DMAC_MASTER_AHB1,
};

static struct dmac_ch_cfg dma_fm_ch_cfg = {
    .srcperi = S5L8702_DMAC1_PERI_IIS1_RX,
    .dstperi = S5L8702_DMAC1_PERI_MEM,
    .sbsize  = DMACCxCONTROL_BSIZE_4,
    .dbsize  = DMACCxCONTROL_BSIZE_4,
    .swidth  = DMACCxCONTROL_WIDTH_16,
    .dwidth  = DMACCxCONTROL_WIDTH_16,
    .sbus    = DMAC_MASTER_AHB1,
    .dbus    = DMAC_MASTER_AHB1,
    .sinc    = DMACCxCONTROL_INC_DISABLE,
    .dinc    = DMACCxCONTROL_INC_ENABLE,
    .prot    = DMAC_PROT_CACH | DMAC_PROT_BUFF | DMAC_PROT_PRIV,
    .lli_xfer_max_count = DMAC_LLI_MAX_COUNT & ~1,
};

/** Clocks **/

static void fm_clock_start(void)
{
    PWRCON(1) &= ~(1 << FM_CLOCK_BIT);
    FM_CLKCON = 1;
    FM_TXCON = (FM_TXCON & FM_TXCON_KEEP) | FM_TXCON_MODE;
    FM_RXCON = FM_RXCON_SETUP;

    /* mclk1 = oscillator / 10, then start it */
    CLKCON3 = (CLKCON3 & ~MCLK1_MASK) | MCLK1_OFF | MCLK1_OSC_DIV10;
    udelay(100);
    CLKCON3 &= ~MCLK1_OFF;

    FM_TXCON |= FM_TXCON_RATIO1;
    FM_CLKDIV = DFS_DIV;

    /* I2S1 pads: function 2 */
    GPIO_FUNC(FM_GPIO_PORT, 1, 2);
    GPIO_FUNC(FM_GPIO_PORT, 2, 2);

    /* DCLK/DFS run once the receiver side is started */
    FM_RXCOM = 0x6;
}

static void fm_clock_stop(void)
{
    FM_RXCOM = 0;
    CLKCON3 |= MCLK1_OFF;
    FM_CLKCON = 0;
    PWRCON(1) |= 1 << FM_CLOCK_BIT;
}

/** Rate conversion **/

/* The codec divides its 6 MHz master clock: the 44.1 kHz family comes out
 * at 6 MHz / 136 (and / 272, / 544), the other rates exactly */
static unsigned long output_hz_x100(unsigned long sampr)
{
    switch (sampr)
    {
        case SAMPR_44: return 600000000 / 136;
        case SAMPR_22: return 600000000 / 272;
        case SAMPR_11: return 600000000 / 544;
        default:       return sampr * 100;
    }
}

static void choose_conversion(void)
{
    unsigned long out = output_hz_x100(pcm_get_frequency());

    average_n = 1;
    while ((unsigned long)CAPTURE_RATE * 100 / (average_n * 2) >= out)
        average_n *= 2;
    /* input frames (after averaging) per output frame, 16.16 */
    step = (uint32_t)(((uint64_t)CAPTURE_RATE * 100 << 16) / average_n / out);
    phase = 0;
}

/* Convert one capture block into out; returns the output byte count */
static size_t convert(const int16_t *src, int16_t *out)
{
    int frames = CAP_FRAMES / average_n;
    int o = 0;

    if (average_n == 1 && step == (1 << 16))
    {
        memcpy(out, src, CAP_BYTES);
        return CAP_BYTES;
    }

    for (int f = 0; f < frames; f++)
    {
        int32_t l = 0, r = 0;
        for (int k = 0; k < average_n; k++)
        {
            l += src[2 * (f * average_n + k)];
            r += src[2 * (f * average_n + k) + 1];
        }
        l /= average_n;
        r /= average_n;

        /* emit the output frames that fall between prev and this frame */
        while (phase < (1 << 16) && o < CAP_FRAMES)
        {
            out[2 * o]     = prev_l + (((l - prev_l) * (int32_t)phase) >> 16);
            out[2 * o + 1] = prev_r + (((r - prev_r) * (int32_t)phase) >> 16);
            o++;
            phase += step;
        }
        phase -= 1 << 16;
        prev_l = l;
        prev_r = r;
    }
    return o * 4;
}

/** Capture **/

static void cap_queue(int i)
{
    discard_dcache_range(cap_buf[i], CAP_BYTES);
    dmac_ch_queue(&dma_fm_ch, (void *)FM_RXFIFO, cap_buf[i], CAP_BYTES,
                  (void *)(intptr_t)i);
}

static void rec_feed(const uint8_t *src, size_t bytes)
{
    while (bytes > 0 && rec_running)
    {
        size_t n = MIN(bytes, rec_size - rec_pos);
        memcpy(rec_addr + rec_pos, src, n);
        rec_pos += n;
        src += n;
        bytes -= n;
        if (rec_pos >= rec_size)
        {
            void *addr = rec_addr;
            size_t size = rec_size;
            if (!pcm_rec_dma_complete_callback(PCM_DMAST_OK, &addr, &size))
            {
                rec_running = false;
                break;
            }
            rec_addr = addr;
            rec_size = size;
            rec_pos = 0;
            pcm_rec_dma_status_callback(PCM_DMAST_STARTED);
        }
    }
}

static void dma_fm_callback(void *cb_data)
{
    int i = (intptr_t)cb_data;
    const int16_t *src = cap_buf[i];
    struct out_block *ob = &out_ring[out_written & (OUT_BLOCKS - 1)];

    ob->bytes = convert(src, ob->pcm);
    out_written++;

    if ((++blocks_total & 15) == 0)
    {
        int peak = 0;
        for (int k = 0; k < CAP_FRAMES * 2; k += 8)
        {
            int v = src[k] < 0 ? -src[k] : src[k];
            if (v > peak)
                peak = v;
        }
        last_peak = peak;
    }

    if (rec_running)
        rec_feed((const uint8_t *)ob->pcm, ob->bytes);

    if (capturing)
        cap_queue((i + CAP_AHEAD) & (CAP_BLOCKS - 1));
}

static void fm_capture_start(void)
{
    if (capturing || !powered)
        return;

    choose_conversion();
    out_written = 0;
    out_read = 0;
    capturing = true;
    for (int i = 0; i < CAP_AHEAD; i++)
        cap_queue(i);
}

static void fm_capture_stop(void)
{
    if (!capturing)
        return;
    capturing = false;
    dmac_ch_stop(&dma_fm_ch);
}

/** Playback of the captured audio **/

static void monitor_get_more(const void **start, size_t *size)
{
    unsigned avail = out_written - out_read;

    if (avail > OUT_BLOCKS - 2)
    {
        /* capture ran ahead after a stall: drop the excess */
        out_read = out_written - OUT_LATENCY;
        slips++;
    }
    else if (avail == 0)
    {
        /* capture behind: play a short silence */
        *start = silence;
        *size = CAP_BYTES / 4;
        slips++;
        return;
    }

    struct out_block *ob = &out_ring[out_read & (OUT_BLOCKS - 1)];
    out_read++;
    *start = ob->pcm;
    *size = ob->bytes;
}

static const struct mixer_play_cbs monitor_cbs = {
    .get_more = monitor_get_more,
    .sampr_changed = NULL,
};

static void fm_monitor_start(void)
{
    monitor = true;
    /* the playback engine sets this channel's level only once it has run */
    mixer_channel_set_amplitude(PCM_MIXER_CHAN_PLAYBACK, MIX_AMP_UNITY);
    if (mixer_channel_status(PCM_MIXER_CHAN_PLAYBACK) == CHANNEL_PLAYING)
        return;
    int flags = disable_irq_save();
    out_read = out_written - MIN(out_written, (unsigned)OUT_LATENCY);
    restore_irq(flags);
    mixer_channel_play_data(PCM_MIXER_CHAN_PLAYBACK, &monitor_cbs,
                            silence, CAP_BYTES / 4);
}

static void fm_monitor_stop(void)
{
    if (!monitor)
        return;
    monitor = false;
    mixer_channel_stop(PCM_MIXER_CHAN_PLAYBACK);
}

/** Called from the PCM driver after the output rate changed **/
void fmradio_nano5g_output_rate_changed(void)
{
    if (!capturing)
        return;
    if (dma_ready)
        dmac_ch_lock_int(&dma_fm_ch);
    choose_conversion();
    if (dma_ready)
        dmac_ch_unlock_int(&dma_fm_ch);
}

/** Tuner power **/

bool tuner_power(bool status)
{
    bool old = powered;
    if (status == powered)
        return old;

    if (status)
    {
        if (!dma_ready)
        {
            /* DMAC1 is left gated off at boot: I2S1 is its only user */
            dma_init_ctrl(&s5l8702_dmac1, IRQ_DMAC1, CLOCKGATE_DMAC1, 1);
            dmac_ch_init(&dma_fm_ch, &dma_fm_ch_cfg);
            dma_ready = true;
        }
        /* The reference clock (DCLK) runs before the receiver leaves
         * reset, as in the original firmware */
        fm_clock_start();
        GPIO_FUNC(FM_GPIO_PORT, FM_RESET_PIN, GPIO_LOW);
        FM_PAD9 &= ~1;
        udelay(250);
        GPIO_FUNC(FM_GPIO_PORT, FM_RESET_PIN, GPIO_HIGH);
        FM_PAD9 |= 1;
        udelay(10);
        powered = true;
    }
    else
    {
        fm_monitor_stop();
        fm_capture_stop();
        GPIO_FUNC(FM_GPIO_PORT, FM_RESET_PIN, GPIO_LOW);
        fm_clock_stop();
        powered = false;
    }
    return old;
}

bool tuner_powered(void)
{
    return powered;
}

unsigned long si473x_target_dclk(void)
{
    return DCLK_HZ;
}

unsigned long si473x_target_sample_rate(void)
{
    return CAPTURE_RATE;
}

/* The original firmware powers part 0x2b up with three further argument
 * bytes and the other parts with the plain form; GPO2 is the interrupt
 * output. */
int si473x_target_power_up_cmd(uint8_t part, uint8_t *cmd)
{
    cmd[0] = SI473X_POWER_UP;
    cmd[1] = SI473X_PU_GPO2OEN | SI473X_PU_FUNC_FM_RX;
    cmd[2] = SI473X_PU_OPMODE_DIGITAL;
    if (part == 0x2b)
    {
        cmd[3] = 0x00;
        cmd[4] = 0xe7;
        cmd[5] = 0xe5;
        return 6;
    }
    return 3;
}

/* GPO1 drives the antenna switch; property 0x1107 = 0 selects FMI. The
 * original firmware chooses the GPO1 level by board revision; high is the
 * level for revisions 5 and later. */
void si473x_target_antenna(void)
{
    static const uint8_t ctl[2] = { SI473X_GPIO_CTL, 0x02 };
    static const uint8_t set[2] = { SI473X_GPIO_SET, 0x02 };
    static const uint8_t prop[6] = {
        SI473X_SET_PROPERTY, 0, SI473X_PROP_FM_ANTENNA_INPUT >> 8,
        SI473X_PROP_FM_ANTENNA_INPUT & 0xff, 0, 0
    };
    uint8_t st;
    fmradio_i2c_write(SI473X_I2C_ADDR, ctl, sizeof(ctl));
    fmradio_i2c_read(SI473X_I2C_ADDR, &st, 1);
    fmradio_i2c_write(SI473X_I2C_ADDR, set, sizeof(set));
    fmradio_i2c_read(SI473X_I2C_ADDR, &st, 1);
    fmradio_i2c_write(SI473X_I2C_ADDR, prop, sizeof(prop));
    sleep(HZ / 100 + 1);
}

void si473x_target_audio_stats(uint32_t *blocks, uint32_t *slipped,
                               uint16_t *peak)
{
    *blocks = blocks_total;
    *slipped = slips;
    *peak = last_peak;
}

/** Bus **/

void fmradio_i2c_init(void)
{
}

int fmradio_i2c_write(unsigned char address, const unsigned char *buf, int count)
{
    i2c_lock(0);
    int rc = i2c_wr(0, address, -1, count, buf);
    i2c_unlock(0);
    return rc;
}

int fmradio_i2c_read(unsigned char address, unsigned char *buf, int count)
{
    i2c_lock(0);
    int rc = i2c_rd_raw(0, address, count, buf);
    i2c_unlock(0);
    return rc;
}

/** Audio source selection **/

void fmradio_nano5g_input(int source, unsigned flags)
{
    rec_source_fm = (source == AUDIO_SRC_FMRADIO);

    if (source == AUDIO_SRC_FMRADIO && !(flags & SRCF_FMRADIO_PAUSED))
    {
        fm_capture_start();
        fm_monitor_start();
    }
    else
    {
        fm_monitor_stop();
        if (!rec_running)
            fm_capture_stop();
    }
}

/** Recording from the radio (the PCM layer holds pcm_rec_lock()) **/

bool fmradio_nano5g_rec_source(void)
{
    return rec_source_fm;
}

void fmradio_nano5g_rec_lock(void)
{
    if (dma_ready)
        dmac_ch_lock_int(&dma_fm_ch);
}

void fmradio_nano5g_rec_unlock(void)
{
    if (dma_ready)
        dmac_ch_unlock_int(&dma_fm_ch);
}

void fmradio_nano5g_rec_start(void *addr, size_t size)
{
    rec_addr = addr;
    rec_size = size;
    rec_pos = 0;
    rec_running = true;
    fm_capture_start();
}

void fmradio_nano5g_rec_stop(void)
{
    rec_running = false;
    if (!monitor)
        fm_capture_stop();
}

const void *fmradio_nano5g_rec_peak_buffer(void)
{
    return rec_addr + (rec_pos & ~3u);
}
