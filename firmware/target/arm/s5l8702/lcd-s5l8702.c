/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2009 by Dave Chapman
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
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "config.h"

#include "kernel.h"
#include "system.h"
#include "cpu.h"
#include "lcd.h"
#ifdef IPOD_6G
#include "pmu-target.h"
#endif
#include "backlight-target.h"

#include "s5l87xx.h"
#include "clocking-s5l8702.h"
#include "dma-s5l8702.h"
#include "lcd-s5l8702.h"
#include "lcd-target.h"
#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
#include "nano5g-video.h"
#include "video-display-nano5g.h"
#endif
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
#include "videoout.h"
#endif


// TODO TODO TODO: HAVE_LCD_ENABLE

/* Switch command/frame mode:
 *
 * XXX: WIP, TBC
 *
 * Configures MPU interface and pixel mode.
 *
 * Frame mode:
 *   6g:
 *       16-bit 8080-series parallel MPU interface
 *       pixel mode: RBG565/1-transfer
 *       APB[15:0] -> D[17:10,8:1]
 *   nano3g:
 *       9-bit 8080-series parallel PMU interface (TBC)
 *       pixel mode: RGB565/2-transfers (TBC)
 *       APB[15:0] -> D[8:1] + D[8:1] (TBC)
 *
 * Command mode:
 *   LCD HW that uses 8-bit command set (6g, nano3g):
 *       8-bit 8080-series parallel MPU interface
 *       APB[7:0] -> D[8:1]
 *   LCD HW that uses 16-bit command set (6g):
 *       18-bit 8080-series parallel MPU interface (TBC)
 *       APB[15:0] -> D[17:10,8:1]
 *
 * See ILI9320, ILI9326, ILI9340 DS.
 */
/* XXX: see ili9340, pg.27 for MCU interface selection,
 *      bit31 could be the one that selects interface D[7:0] or D[8:1] for 8-bit), Type-I uses D[7:0] and Type-II uses D[17:10] (ILI9340)
 *                                                                           9-bit               D[8:0]                D[17:9]
 *                                                                          16-bit               D[15:0]               D[17:10],D[8:1]
 *                                                                          18-bit               D[17:0]               D[17:0]
 *      bit24 could be the one that selects interface D[8:1] or D[17:10]
 *                                          MCU_interface Mode          Pins            Write                           Read
 * #define LCD_MODE_8      0x80000c20       8080 MCU 8-bit bus iface    D[8:1]          APB[7:0] -> D[8:1]              D[8:1] -> LCD_DBUFF[8:1]
 * #define LCD_MODE_9      0x81100db8                9-bit
 * #define LCD_MODE_16     0x80100db0               16-bit              D[17:10,8:1]    APB[15:0] -> D[17:10,8:1]
 * #define LCD_MODE_18     0x80000da8               18-bit              D[17:0]         APB[17:0] -> D[17:0] (TBC)
 *
 * #define LCD_MODE_8      0x80000c20          // LCD_MODE_P8T1        // paralled 8-bit, 1 transfer, TBC: DB[17:10] or DB[8:1] ???
 * #define LCD_MODE_9      0x81100db8          // LCD_MODE_P9T2        // TBC: DB[8:1] or DB[17:10] ???, 2-transfers or 1.5-transfers, RGB565 or RBG666 ???
 * #define LCD_MODE_16     0x80100db0          // LCD_MODE_P16T1       // TBC: DB[17:10,8:1]
 * #define LCD_MODE_18     0x80000da8          // LCD_MODE_P18T1       // TBC: DB[17:10,8:1]
 */

#define LCD_MODE_P8     0x80000c20          // LCD_MODE_P8T1        // paralled 8-bit, 1 transfer, TBC: DB[17:10] or DB[8:1] ???
#define LCD_MODE_P8b    0x80100c20          // TODO: see if it influences, so far we are using it in nano3g with 0x80000c20 and it seems to be working fine
                                            // It may be a "pixel format" setting for 8 bit, which would only affect DATA and not CMD ???
#define LCD_MODE_P9     0x81100db8          // LCD_MODE_P9T2        // TBC: DB[8:1] or DB[17:10] ???, 2-transfers or 1.5-transfers, RGB565 or RBG666 ???
#define LCD_MODE_P16    0x80100db0          // LCD_MODE_P16T1       // TBC: DB[17:10,8:1]
#define LCD_MODE_P18    0x80000da8          // LCD_MODE_P18T1       // TBC: DB[17:10,8:1]

#if CONFIG_CPU == S5L8730
#define LCD_MODE_S8     0x01000c20          // nano5g: as the nano4g but bits 31..30 clear
#define LCD_MODE_S9     0x01100db8          // nano5g
#else
#define LCD_MODE_S8     0x41000c20          // nano4g
#define LCD_MODE_S9     0x41100db8          // nano4g
#endif



#ifdef S5L_LCD_WITH_CMDSET16
/* LCD type 16-bit register defines */
#define R_HORIZ_GRAM_ADDR_SET     0x200
#define R_VERT_GRAM_ADDR_SET      0x201
#define R_WRITE_DATA_TO_GRAM      0x202
#define R_HORIZ_ADDR_START_POS    0x210
#define R_HORIZ_ADDR_END_POS      0x211
#define R_VERT_ADDR_START_POS     0x212
#define R_VERT_ADDR_END_POS       0x213
#endif

/* LCD type 8-bit register defines */
#define R_COLUMN_ADDR_SET         0x2a
#define R_ROW_ADDR_SET            0x2b
#define R_MEMORY_WRITE            0x2c


/** globals **/

int lcd_type; /* also needed in debug-s5l8702.c */
static struct mutex lcd_mutex;
static uint16_t lcd_dblbuf[LCD_HEIGHT][LCD_WIDTH] CACHEALIGN_ATTR;
#if defined(IPOD_NANO4G) && !defined(BOOTLOADER)
#define LCD_DMA_OVERLAP
/* Convert the next frame while the previous buffer is still being sent.
 * Access to the buffers and the index is serialized by lcd_mutex. */
static uint16_t lcd_nextbuf[LCD_HEIGHT][LCD_WIDTH] CACHEALIGN_ATTR;
static bool lcd_use_nextbuf;
#endif
static bool lcd_ispowered;
#ifdef HAVE_HW_VIDEO_DISPLAY
/* Set when a display controller could not hand the LCD interface back;
 * the LCD then stays off instead of waiting on its FIFO forever. */
static bool lcd_video_fault;
/* Completion of a display controller transfer still running. It runs
 * once, under lcd_mutex, before any other LCD interface user, and must
 * not take the mutex. */
static void (*lcd_video_pending)(void);
static void lcd_video_complete(void)
{
    void (*complete)(void) = lcd_video_pending;
    lcd_video_pending = NULL;
    if (complete)
        complete();
}
#else
#define lcd_video_complete() do { } while (0)
#endif

/* TODO: there is no info about these specific drivers,
   some useful info on similar HW such as ILI9320, ILI9326, ILI9340 and */

static struct lcd_info_rec *lcd_info;
static void (*lcd_run_seq)(void*);

/* LCD_CONFIG values for command/frame modes */
static uint32_t lcd_cmd_mode IDATA_ATTR;
static uint32_t lcd_frame_mode IDATA_ATTR;


// TODO
/* Each target must define a list containing all supported LCD types */
// extern struct lcd_info_rec lcd_info_list[];
// static struct lcd_info_rec lcd_info_list[];


/* DMA configuration */

/* One single transfer at once, needed LLIs:
 *   screen_size / (DMAC_LLI_MAX_COUNT << swidth) =
 *   (320*240*2) / (4095*2) = 19
 */
#define LCD_DMA_TSKBUF_SZ   1   /* N tasks, MUST be pow2 */
#define LCD_DMA_LLIBUF_SZ   32  /* N LLIs, MUST be pow2 */

static struct dmac_tsk lcd_dma_tskbuf[LCD_DMA_TSKBUF_SZ];
static struct dmac_lli volatile \
            lcd_dma_llibuf[LCD_DMA_LLIBUF_SZ] CACHEALIGN_ATTR;

#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
static void lcd_dma_done(void *cb_data);
#define LCD_DMA_CB lcd_dma_done
#else
#define LCD_DMA_CB NULL
#endif
static struct dmac_ch lcd_dma_ch =
{
    .dmac = &s5l8702_dmac0,
    .prio = DMAC_CH_PRIO(4),
    .cb_fn = LCD_DMA_CB,

    .tskbuf = lcd_dma_tskbuf,
    .tskbuf_mask = LCD_DMA_TSKBUF_SZ - 1,
    .queue_mode = QUEUE_NORMAL,

    .llibuf = lcd_dma_llibuf,
    .llibuf_mask = LCD_DMA_LLIBUF_SZ - 1,
    .llibuf_bus = DMAC_MASTER_AHB1,
};

#if !defined(IPOD_NANO5G) || !defined(BOOTLOADER)
static struct dmac_ch_cfg lcd_dma_ch_cfg =
{
    .srcperi = S5L8702_DMAC0_PERI_MEM,
    .dstperi = S5L8702_DMAC0_PERI_LCD_WR,
    .sbsize  = DMACCxCONTROL_BSIZE_1,
    .dbsize  = DMACCxCONTROL_BSIZE_1,
    .swidth  = DMACCxCONTROL_WIDTH_16,
    .dwidth  = DMACCxCONTROL_WIDTH_16,
    .sbus    = DMAC_MASTER_AHB1,
    .dbus    = DMAC_MASTER_AHB1,
    .sinc    = DMACCxCONTROL_INC_ENABLE,
    .dinc    = DMACCxCONTROL_INC_DISABLE,
    .prot    = DMAC_PROT_CACH | DMAC_PROT_BUFF | DMAC_PROT_PRIV,
    .lli_xfer_max_count = DMAC_LLI_MAX_COUNT,
};
#endif


/*** clocks ***/

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
static bool lcd_clocks_requested = true;
#endif

// TODO: In mks5lboot --mkraw put a command to specify the address of the binary,
// for example --address 0x6000, it must be greater than 0x310 which would be the default address,
// pass this address (0x310..128Kb) in the dfu_options flag

// TODO: to lcd-target.c
static void lcd_target_enable_clocks(bool enable)
{
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    lcd_clocks_requested = enable;

    /* The composite mixer shares this LCD AHB gate. Keep the controller
     * clocked while video output is scanning even if the backlight sleeps. */
    if (!enable && videoout_lcd_clock_required())
        return;
#endif

    clockgate_enable(CLOCKGATE_LCD, enable);
#if defined(IPOD_NANO4G) || defined(IPOD_NANO5G)
    clockgate_enable(CLOCKGATE_LCD_2, enable);
#endif
}

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
void lcd_videoout_clock_acquire(void)
{
    clockgate_enable(CLOCKGATE_LCD, true);
}

void lcd_videoout_clock_release(void)
{
    if (!lcd_clocks_requested)
        clockgate_enable(CLOCKGATE_LCD, false);
}
#endif


/*** LCD controller - low level functions ***/

#ifdef IPOD_NANO5G
/* Latch a controller failure: continuing a partial command sequence is not
 * safe. The loader can inspect this even if the LCD cannot display an error. */
static bool lcd_fault;
static bool lcd_in_panic;

void lcd_prepare_panic(void)
{
    /* Also route updates made by the backtrace code through polled output. */
    lcd_in_panic = true;
}

static bool lcd_wait_status(uint32_t mask, uint32_t value)
{
    if (lcd_fault)
        return false;
    if ((LCD_STATUS & mask) == value)
        return true;
    uint32_t start = USEC_TIMER;
    unsigned polls = 100000;
    while ((LCD_STATUS & mask) != value)
    {
        if ((uint32_t)(USEC_TIMER - start) >= 10000 || !--polls)
        {
            lcd_fault = true;
            lcd_ispowered = false;
            return false;
        }
    }
    return true;
}
#endif

static void s5l_lcd_write_config(uint32_t config) ICODE_ATTR;
static void s5l_lcd_write_config(uint32_t config)
{
#ifdef IPOD_NANO5G
    if (!lcd_wait_status(2, 2)) return;
#else
    while (!(LCD_STATUS & 0x2));
#endif
    udelay(1);
    LCD_CON = config;
}

static void s5l_lcd_write_cmd(uint16_t cmd) ICODE_ATTR;
static void s5l_lcd_write_cmd(uint16_t cmd)
{
#ifdef IPOD_NANO5G
    if (!lcd_wait_status(0x10, 0)) return;
#else
    while (LCD_STATUS & 0x10);
#endif
    LCD_WCMD = cmd;
}

static void s5l_lcd_write_data(uint16_t data) ICODE_ATTR;
static void s5l_lcd_write_data(uint16_t data)
{
#ifdef IPOD_NANO5G
    if (!lcd_wait_status(0x10, 0)) return;
#else
    while (LCD_STATUS & 0x10);
#endif
    LCD_WDATA = data;
}

static void s5l_lcd_send_cmd8(uint8_t cmd, int len, uint8_t *data) ICODE_ATTR;
static void s5l_lcd_send_cmd8(uint8_t cmd, int len, uint8_t *data)
{
    s5l_lcd_write_cmd(cmd);
    while (len--)
        s5l_lcd_write_data(*data++);
}

#ifdef S5L_LCD_WITH_READID
static void s5l_lcd_recv_cmd8(uint8_t cmd, int len, uint8_t *buf)
{
    s5l_lcd_write_cmd(cmd);
    while (len--) {
#ifdef IPOD_NANO5G
        /* The original firmware waits for FIFO space before starting a read,
         * then gives the response 100 us. A missing panel must not hang
         * startup forever; a zero ID lets the target retry detection. */
        if (!lcd_wait_status(0x10, 0))
        {
            memset(buf, 0, len + 1);
            return;
        }
        LCD_RDATA = 0;
        uint32_t start = USEC_TIMER;
        unsigned polls = 10000;
        while (!(LCD_STATUS & 1))
        {
            if ((uint32_t)(USEC_TIMER - start) >= 100 || !--polls)
            {
                memset(buf, 0, len + 1);
                return;
            }
        }
#else
        while (!(LCD_STATUS & 0x2));
        LCD_RDATA = 0;
        while (!(LCD_STATUS & 1));
#endif
        *buf++ = LCD_DBUFF >> 1;
    }
}
#endif

#define s5l_lcd_set_command_mode()  s5l_lcd_write_config(lcd_cmd_mode)
#define s5l_lcd_set_frame_mode()    s5l_lcd_write_config(lcd_frame_mode)

#ifdef S5L_LCD_WITH_FILL
static void displaylcd_setup(int x, int y, int width, int height);
#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
/* lcd_awake(): the iPod OS re-runs the panel's init table with the current
 * image in place of the white fill (sequence op 1 with an image), so the panel comes back showing the screen instead of
 * flashing white first. */
static bool lcd_fill_from_fb;
#endif
#endif

/* The three sequence steps. A target that defines S5L_LCD_SEQ_FUNCTIONS
 * writes its sequences as C functions calling these; the others use the
 * byte-coded sequences below. */
#ifndef S5L_LCD_SEQ_FUNCTIONS
static
#endif
void s5l_lcd_seq_cmd(uint8_t cmd, int len, const uint8_t *data)
{
    s5l_lcd_send_cmd8(cmd, len, (uint8_t *)data);
}

#ifndef S5L_LCD_SEQ_FUNCTIONS
static
#endif
void s5l_lcd_seq_sleep(int ticks)
{
#if defined(IPOD_NANO5G) && defined(BOOTLOADER)
    /* The first screen must work with interrupts still masked. */
    udelay(ticks * (1000000 / HZ));
#else
    sleep(ticks);
#endif
}

#ifdef S5L_LCD_WITH_FILL
#ifndef S5L_LCD_SEQ_FUNCTIONS
static
#endif
void s5l_lcd_seq_fill(void)
{
    /* Paint the whole panel memory white (the original firmware does this
     * inside its init and power-down sequences, so no stale picture is
     * shown when the display is switched on). */
    int n = LCD_WIDTH * LCD_HEIGHT;
    displaylcd_setup(0, 0, LCD_WIDTH, LCD_HEIGHT);
    s5l_lcd_set_frame_mode();
#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
    if (lcd_fill_from_fb)
    {
        const fb_data *p = FBADDR(0, 0);
        while (n--)
            s5l_lcd_write_data(*p++);
    }
    else
#endif
    while (n--)
        s5l_lcd_write_data(0xffff);
    s5l_lcd_set_command_mode();
}
#endif

#ifdef S5L_LCD_SEQ_FUNCTIONS
static void s5l_lcd_run_seqfn(void *fn)
{
    ((void (*)(void))fn)();
}
#else
static void s5l_lcd_run_seq8(void *seq8)
{
    uint8_t *seq = seq8;

    while (1) switch (*seq++)
    {
        case CMD:
        {
            uint8_t cmd = *seq++;
            int len = *seq++;
            s5l_lcd_seq_cmd(cmd, len, seq);
            seq += len;
            break;
        }
        case SLEEP:
            s5l_lcd_seq_sleep(*seq++);
            break;
#ifdef S5L_LCD_WITH_FILL
        case FILL:
            s5l_lcd_seq_fill();
            break;
#endif
        case END:
        default:
            /* bye */
            return;
    }
}
#endif

#ifdef S5L_LCD_WITH_CMDSET16
static void s5l_lcd_write_reg(uint16_t cmd, uint16_t data) ICODE_ATTR;
static void s5l_lcd_write_reg(uint16_t cmd, uint16_t data)
{
    s5l_lcd_write_cmd(cmd);
    s5l_lcd_write_data(data);
}

static void s5l_lcd_run_seq16(void *seq16)
{
    uint16_t *seq = seq16;
    int action, param;
    uint16_t reg;

    while (1)
    {
        action = *seq & 0xff;
        param = *seq++ >> 8;

        switch (action)
        {
            case CMD:
                s5l_lcd_write_cmd(*seq++);
                break;
            case MREG:
                reg = *seq++;
                while (param--)
                    s5l_lcd_write_reg(reg++, *seq++);
                break;
            case SLEEP:
                sleep(param);
                break;
            case DELAY:
                udelay(param<<6);
                break;
            case END:
            default:
                /* bye */
                return;
        }
    }
}
#endif /* S5L_LCD_WITH_CMDSET16 */


/*** Update functions ***/

/* Update the display.
   This must be called after all other LCD functions that change the display. */
void lcd_update(void) ICODE_ATTR;
void lcd_update(void)
{
    lcd_update_rect(0, 0, LCD_WIDTH, LCD_HEIGHT);
}

static void displaylcd_setup(int x, int y, int width, int height) ICODE_ATTR;
static void displaylcd_setup(int x, int y, int width, int height)
{
    int xe = (x + width) - 1;           /* max horiz */
    int ye = (y + height) - 1;          /* max vert */

    s5l_lcd_set_command_mode();

#ifdef S5L_LCD_WITH_CMDSET16
    if (lcd_info->cmdset == LCD_CMDSET_16BIT)
    {
        s5l_lcd_write_reg(R_HORIZ_ADDR_START_POS, x);
        s5l_lcd_write_reg(R_HORIZ_ADDR_END_POS,   xe);
        s5l_lcd_write_reg(R_VERT_ADDR_START_POS,  y);
        s5l_lcd_write_reg(R_VERT_ADDR_END_POS,    ye);

        s5l_lcd_write_reg(R_HORIZ_GRAM_ADDR_SET,  x);
        s5l_lcd_write_reg(R_VERT_GRAM_ADDR_SET,   y);

        s5l_lcd_write_cmd(R_WRITE_DATA_TO_GRAM);
    }
    else
#endif
    {
        uint8_t col[] = { x >> 8, x & 0xff, xe >> 8, xe & 0xff };
        uint8_t row[] = { y >> 8, y & 0xff, ye >> 8, ye & 0xff };
        s5l_lcd_send_cmd8(R_COLUMN_ADDR_SET, 4, col);
        s5l_lcd_send_cmd8(R_ROW_ADDR_SET, 4, row);

        s5l_lcd_write_cmd(R_MEMORY_WRITE);
    }
}

static uint16_t *displaylcd_buffer(void)
{
#ifdef LCD_DMA_OVERLAP
    if (lcd_use_nextbuf)
        return lcd_nextbuf[0];
#endif
    return lcd_dblbuf[0];
}

static void displaylcd_dma(int pixels) ICODE_ATTR;
static void displaylcd_dma(int pixels)
{
    s5l_lcd_set_frame_mode();
#ifdef IPOD_NANO5G
    if (lcd_fault) return;
#endif
    commit_dcache();
    dmac_ch_queue(&lcd_dma_ch, displaylcd_buffer(),
            (void*)S5L8702_DADDR_PERI_LCD_WR, pixels*2, NULL);
#ifdef LCD_DMA_OVERLAP
    lcd_use_nextbuf = !lcd_use_nextbuf;
#endif
}

#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
static bool composed_pending, composed_failed;
static void drain_composed(void);
/* video transfers: started by present_rgb565/present_nv12_planes */
static volatile int video_inflight;  /* 0 none, 1 direct RGB DMA, 2 composed */
static void video_done(void)
{
    video_inflight=0;
}
static void video_submitted(int kind)
{
    video_inflight=kind;
}
/* DMA completion interrupt: cb_data marks a direct video transfer */
static void lcd_dma_done(void *cb_data)
{
    if(cb_data && video_inflight==1) video_done();
}
#endif

// TODO: wait if there is a DMA transfer in progress
static bool displaylcd_wait_dma(void) ICODE_ATTR;
static bool displaylcd_wait_dma(void)
{
#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
    drain_composed(); /* ordinary LCD DMA, power saving and video share the bus */
#endif
#ifdef IPOD_NANO5G
    uint32_t start = USEC_TIMER;
    unsigned polls = 100000;
#endif
    while (dmac_ch_running(&lcd_dma_ch))
    {
#ifdef IPOD_NANO5G
        if ((uint32_t)(USEC_TIMER - start) >= 100000 || !--polls)
        {
            /* A direct video source may be freed after this fence returns.
             * Stop the reader even when completion never arrives. */
            dmac_ch_stop(&lcd_dma_ch);
#if !defined(BOOTLOADER)
            if (video_inflight == 1) video_done();
#endif
            lcd_fault = true;
            lcd_ispowered = false;
            return false;
        }
#endif
        yield();
    }
    return true;
}

#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
#define COMPOSE_REG(o) (*(volatile uint32_t *)(0x38300000u+(o)))
static bool composed_wait(void)
{
    uint32_t start=USEC_TIMER;
    unsigned polls=100000;
    while(COMPOSE_REG(0x8c)&3) {
        if((uint32_t)(USEC_TIMER-start)>=100000 || !--polls) {
            if(video_inflight==2) video_done();
            return false;
        }
        yield();
    }
    if(video_inflight==2) video_done();
    return true;
}
static void drain_composed(void)
{
    if(!composed_pending) return;
    bool complete=composed_wait();
    n5video_finish(complete);
    composed_pending=false;
    composed_failed|=!complete;
}
static int finish_camera_frame(void)
{
    mutex_lock(&lcd_mutex);
    bool complete=displaylcd_wait_dma(); /* also drains the compositor */
    int result=!complete || composed_failed || lcd_fault ? -1 : 0;
    composed_failed=false;
    mutex_unlock(&lcd_mutex);
    return result;
}
static bool video_transfer_busy(void)
{
    static bool waiting;
    static uint32_t since;
    static unsigned polls;
    if(!(composed_pending && (COMPOSE_REG(0x8c)&3)) &&
       !dmac_ch_running(&lcd_dma_ch)) {
        if(video_inflight==2) video_done();
        waiting=false;
        return false;
    }
    uint32_t now=USEC_TIMER;
    if(!waiting) {waiting=true;since=now;polls=0;}
    /* Healthy transfers never block the decoder. A stuck reader must still
     * enter the existing bounded fence/abort path, including at EOF when no
     * further queue-slot reuse would otherwise trigger a fence. */
    if((uint32_t)(now-since)>=100000 || ++polls>=100000) {
        waiting=false;
        return false;
    }
    return true;
}
static int present_planes(const uint8_t *luma,const uint8_t *chroma,unsigned pitch,
                          unsigned width,unsigned height,
                          unsigned sar_num,unsigned sar_den,
                          const struct n5video_placement *placement)
{
    if(lcd_in_panic) return -1;
    mutex_lock(&lcd_mutex);
    if(video_transfer_busy()) {
        mutex_unlock(&lcd_mutex);
        return N5VIDEO_BUSY;
    }
    drain_composed();
    int result=!lcd_fault && !lcd_ispowered ? N5VIDEO_ASLEEP : -1;
    if(composed_failed) {
        composed_failed=false;result=-1;
    } else if(!lcd_fault && lcd_ispowered && displaylcd_wait_dma() && composed_wait()) {
        extern uint8_t lcd_id[4];
        if(placement ? n5video_prepare_placed(luma,chroma,pitch,width,height,placement,lcd_id[2])
                     : n5video_prepare_planes(luma,chroma,pitch,width,height,sar_num,sar_den,lcd_id[2])) {
            /* Hold the composed transfer, select full-panel
             * GRAM, then release. Source ownership lasts until the next
             * submission/finish; all ordinary LCD users drain it first. */
            COMPOSE_REG(0x80)=1;
            displaylcd_setup(0,0,LCD_WIDTH,LCD_HEIGHT);
            s5l_lcd_set_frame_mode();
            if(!lcd_fault) {
                COMPOSE_REG(0x80)=0;
                video_submitted(2);
                composed_pending=true;result=0;
            } else n5video_finish(false);
        }
    }
    mutex_unlock(&lcd_mutex);
    return result;
}
static int present_nv12_planes(const uint8_t *luma,const uint8_t *chroma,unsigned pitch,
                               unsigned width,unsigned height,
                               unsigned sar_num,unsigned sar_den)
{
    return present_planes(luma,chroma,pitch,width,height,sar_num,sar_den,NULL);
}
static int present_nv12_placed(const uint8_t *luma,const uint8_t *chroma,unsigned pitch,
                               unsigned width,unsigned height,
                               const struct n5video_placement *placement)
{
    return present_planes(luma,chroma,pitch,width,height,1,1,placement);
}
static int placed_supported(unsigned width,unsigned height,const struct n5video_placement *placement)
{
    return n5video_placed_supported(width,height,placement);
}
static int present_nv12_frame(const uint8_t *nv12,unsigned width,unsigned height,
                              unsigned sar_num,unsigned sar_den)
{
    return present_nv12_planes(nv12,nv12+width*height,width,width,height,sar_num,sar_den);
}
static int present_rgb565_frame(const uint16_t *pixels)
{
    if(lcd_in_panic) return -1;
    mutex_lock(&lcd_mutex);
    if(video_transfer_busy()) {
        mutex_unlock(&lcd_mutex);
        return N5VIDEO_BUSY;
    }
    /* BUSY retains the preceding source; other results release it. */
    bool complete=displaylcd_wait_dma();
    int result=-1;
    uintptr_t address=(uintptr_t)pixels & 0x7fffffffu;
    const unsigned bytes=LCD_WIDTH*LCD_HEIGHT*sizeof(*pixels);
    if(complete && !composed_failed && !lcd_fault) {
        if(!lcd_ispowered) result=N5VIDEO_ASLEEP;
        else if(!(address&31) && address>=0x08000000u &&
                address<=0x0c000000u-bytes) {
            displaylcd_setup(0,0,LCD_WIDTH,LCD_HEIGHT);
            s5l_lcd_set_frame_mode();
            if(!lcd_fault) {
                /* The frame stays owned by the caller until the next fence.
                 * Publish only this source; dmac_ch_queue publishes its LLIs. */
                commit_dcache_range(pixels,bytes);
                video_submitted(1);
                dmac_ch_queue(&lcd_dma_ch,(void *)address,
                        (void *)S5L8702_DADDR_PERI_LCD_WR,bytes,(void *)&video_inflight);
                result=0;
            }
        }
    }
    composed_failed=false;
    mutex_unlock(&lcd_mutex);
    return result;
}
static int nv12_supported(unsigned width,unsigned height,unsigned sar_num,unsigned sar_den)
{
    return n5video_supported(width,height,sar_num,sar_den);
}
#ifdef HAVE_HW_VIDEO_DISPLAY
extern struct n5video_options n5video_display_options;
#define N5VIDEO_OPTIONS &n5video_display_options
#else
#define N5VIDEO_OPTIONS NULL
#endif
const struct n5video_api nano5g_video_api={
    finish_camera_frame,present_rgb565_frame,
    present_nv12_frame,nv12_supported,present_nv12_planes,
    present_nv12_placed,placed_supported,N5VIDEO_OPTIONS
};
#endif

#ifdef HAVE_HW_VIDEO_DISPLAY
void lcd_video_delay(void)
{
    /* One timer tick for controller writes to settle. The spin bound
     * keeps a stopped timer from stranding the recovery. */
    uint32_t start = USEC_TIMER;
    for (unsigned spins = 0; spins < 4096 && USEC_TIMER == start; spins++);
}

static bool lcd_video_wait(uint32_t mask, uint32_t wanted)
{
    uint32_t start = USEC_TIMER;
    long until = current_tick + HZ / 4 + 1;
    while ((LCD_STATUS & mask) != wanted)
    {
        if ((uint32_t)(USEC_TIMER - start) >= 250000 ||
            TIME_AFTER(current_tick, until))
            return false;
        yield();
    }
    return true;
}

int lcd_video_begin(uint32_t *saved_mode)
{
    mutex_lock(&lcd_mutex);
    lcd_video_complete();
    if (!lcd_ispowered || lcd_video_fault ||
        lcd_info->mpuiface != LCD_MPUIFACE_SERIAL)
        goto fail;
    uint32_t start = USEC_TIMER;
    long until = current_tick + HZ / 4 + 1;
    while (dmac_ch_running(&lcd_dma_ch))
    {
        if ((uint32_t)(USEC_TIMER - start) >= 250000 ||
            TIME_AFTER(current_tick, until))
            goto fail;
        yield();
    }
    if (!lcd_video_wait(0x12, 2))
        goto fail;
    *saved_mode = LCD_CON;
    return 0;
fail:
    mutex_unlock(&lcd_mutex);
    return -1;
}

int lcd_video_window(int x, int y, int width, int height)
{
    /* Same panel command sequence as displaylcd_setup, with bounded waits.
     * The caller owns lcd_mutex and has stopped both DMA and its own reads. */
    if (!lcd_video_wait(2, 2))
        return -1;
    lcd_video_delay();
    LCD_CON = lcd_cmd_mode;
    int xe = x + width - 1, ye = y + height - 1;
    const uint16_t sequence[] = {
        0x100 | R_COLUMN_ADDR_SET, x >> 8, x & 255, xe >> 8, xe & 255,
        0x100 | R_ROW_ADDR_SET, y >> 8, y & 255, ye >> 8, ye & 255,
        0x100 | R_MEMORY_WRITE
    };
    for (unsigned i = 0; i < sizeof(sequence) / sizeof(sequence[0]); i++)
    {
        if (!lcd_video_wait(0x10, 0))
            return -1;
        if (sequence[i] & 0x100)
            LCD_WCMD = sequence[i] & 255;
        else
            LCD_WDATA = sequence[i];
    }
    if (!lcd_video_wait(2, 2))
        return -1;
    lcd_video_delay();
    LCD_CON = lcd_frame_mode;
    return 0;
}

int lcd_video_restore(uint32_t saved_mode)
{
    bool ready = lcd_video_wait(0x12, 2);
    if (ready && LCD_CON != saved_mode)
    {
        lcd_video_delay();
        LCD_CON = saved_mode;
    }
    else if (!ready)
    {
        lcd_video_fault = true;
        lcd_ispowered = false;
    }
    return ready ? 0 : -1;
}

int lcd_video_end(uint32_t saved_mode)
{
    int result = lcd_video_restore(saved_mode);
    mutex_unlock(&lcd_mutex);
    return result;
}

void lcd_video_release(void (*complete)(void))
{
    lcd_video_pending = complete;
    mutex_unlock(&lcd_mutex);
}

void lcd_video_finish(void)
{
    mutex_lock(&lcd_mutex);
    lcd_video_complete();
    mutex_unlock(&lcd_mutex);
}
#endif

/* Update a fraction of the display. */
void lcd_update_rect(int, int, int, int) ICODE_ATTR;
void lcd_update_rect(int x, int y, int width, int height)
{
#ifdef IPOD_NANO5G
    if (lcd_in_panic)
    {
        lcd_update_panic();
        return;
    }
#endif
#if defined(IPOD_NANO5G) && defined(BOOTLOADER)
    /* Polled +0x40 data port, as the original firmware uses. Boot messages do not
     * need DMA and must also work during an interrupt/startup failure. */
    if (!lcd_ispowered || width <= 0 || height <= 0)
        return;
    displaylcd_setup(x, y, width, height);
    s5l_lcd_set_frame_mode();
    for (int row = 0; row < height; row++)
    {
        const fb_data *p = FBADDR(x, y + row);
        for (int col = 0; col < width; col++)
            s5l_lcd_write_data(p[col]);
    }
#else
    int pixels = width * height;
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    int original_height = height;
#endif
    fb_data* p = FBADDR(x,y);
    uint16_t* out;

    /* FIXME: ISR()->panicf()->lcd_update() blocks forever */
    mutex_lock(&lcd_mutex);
    lcd_video_complete();
    if (lcd_ispowered)
    {
        out = displaylcd_buffer();
        // XXX: We contemplate the case where the LCD has entered SLEEP,
        //      the s5l_lcd_set_command_mode() writes LCD_CONFIG
        // XXX: It is also possible that if the LCD clockgate has been disabled,
        //      the LCD_CONFIG = xxx may still be blocked by the while(status == ok),
        //      since it does not check the same status bit as when writing command/data

#ifndef LCD_DMA_OVERLAP
        if (!displaylcd_wait_dma())
        {
            mutex_unlock(&lcd_mutex);
            return;
        }

        displaylcd_setup(x, y, width, height);
#endif

        /* Copy display bitmap to hardware */
        if (LCD_WIDTH == width) {
            /* Write all lines at once */
            memcpy(out, p, pixels * 2);
        } else {
            int rows = height;
            do {
                /* Write a single line */
                memcpy(out, p, width * 2);
                p += LCD_WIDTH;
                out += width;
            } while (--rows);
        }

#ifdef LCD_DMA_OVERLAP
        /* Only command writes and buffer submission wait for the previous
         * transfer. The copy above uses the other, idle buffer. */
        displaylcd_wait_dma();
        displaylcd_setup(x, y, width, height);
#endif
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        videoout_mirror_rgb565(displaylcd_buffer(), x, y, width,
                                      original_height, width);
#endif
        displaylcd_dma(pixels);
    }
    mutex_unlock(&lcd_mutex);
#endif
}

#ifdef IPOD_NANO5G
void lcd_update_panic(void)
{
    if (lcd_fault || !lcd_ispowered)
        return;
#ifndef BOOTLOADER
    if(composed_pending) {
        n5video_finish(false);composed_pending=false;
    }
    /* IRQs are masked and the scheduler is no longer available. Cancel the
     * LCD channel directly; dmac_ch_stop itself has an unbounded active wait.
     * This is terminal panic handling, so the task queue is never reused. */
    uint32_t base = lcd_dma_ch.baddr;
    if (base)
    {
        DMACCxCONFIG(base) &= ~DMACCxCONFIG_E_BIT;
        uint32_t start = USEC_TIMER;
        unsigned polls = 100000;
        while (DMACCxCONFIG(base) & DMACCxCONFIG_A_BIT)
            if ((uint32_t)(USEC_TIMER - start) >= 10000 || !--polls)
            {
                lcd_fault = true;
                lcd_ispowered = false;
                return;
            }
    }
#endif
    displaylcd_setup(0, 0, LCD_WIDTH, LCD_HEIGHT);
    s5l_lcd_set_frame_mode();
    for (int y = 0; y < LCD_HEIGHT && !lcd_fault; y++)
    {
        const fb_data *p = FBADDR(0, y);
        for (int x = 0; x < LCD_WIDTH && !lcd_fault; x++)
            s5l_lcd_write_data(p[x]);
    }
}
#endif

/* Line write helper function for lcd_yuv_blit. Writes two lines of yuv420. */
extern void lcd_write_yuv420_lines(unsigned char const * const src[3],
                                   uint16_t* outbuf,
                                   int width,
                                   int stride);

#if LCD_WIDTH < LCD_HEIGHT
/* The panel is portrait (LCD_WIDTH x LCD_HEIGHT) while video is landscape.
 * As on the other portrait targets, callers of lcd_blit_yuv (mpegplayer,
 * test_fps) pass landscape coordinates on a LCD_HEIGHT x LCD_WIDTH screen,
 * and the picture is shown turned by 90 degrees: landscape pixel (u, v)
 * of the blitted rectangle lands in panel column LCD_WIDTH - 1 - (y + v),
 * row x + u. This is the mapping mpegplayer uses for its own overlays.
 * The panel window is written row by row, so each converted pair of
 * landscape lines becomes two columns of the window. */
static uint16_t yuv_lines[2 * LCD_HEIGHT] CACHEALIGN_ATTR;

static void lcd_yuv_rotate(unsigned char const *yuv_src[3], uint16_t *out,
                           int width, int height, int stride)
{
    for (int v = 0; v < height; v += 2)
    {
        /* converts lines v and v + 1 into yuv_lines[0..2*width-1] */
        lcd_write_yuv420_lines(yuv_src, yuv_lines, width, stride);

        uint16_t *dst = out + (height - 1 - v);
        for (int u = 0; u < width; u++)
        {
            dst[0] = yuv_lines[u];
            dst[-1] = yuv_lines[width + u];
            dst += height;
        }

        yuv_src[0] += stride << 1;
        yuv_src[1] += stride >> 1; /* Skip down one chroma line */
        yuv_src[2] += stride >> 1;
    }
}
#endif

/* Blit a YUV bitmap directly to the LCD */
void lcd_blit_yuv(unsigned char * const src[3],
                  int src_x, int src_y, int stride,
                  int x, int y, int width, int height) ICODE_ATTR;
void lcd_blit_yuv(unsigned char * const src[3],
                  int src_x, int src_y, int stride,
                  int x, int y, int width, int height)
{
    unsigned int z;
    unsigned char const * yuv_src[3];

#ifdef IPOD_NANO5G
    /* MPEG uses landscape coordinates on portrait displays. */
    const int screen_width = LCD_HEIGHT, screen_height = LCD_WIDTH;

    /* The converter consumes 2x2 blocks. Never round past the source or
     * enter the do/while with zero row pairs. */
    if (src_x < 0 || src_y < 0 || x < 0 || y < 0 ||
        x >= screen_width || y >= screen_height || stride <= src_x)
        return;
    width = MIN(width, MIN(stride - src_x, screen_width - x)) & ~1;
    height = MIN(height, screen_height - y) & ~1;
    if (width <= 0 || height <= 0)
        return;
#else
    width = (width + 1) & ~1;       /* ensure width is even */

#if LCD_WIDTH < LCD_HEIGHT
    height &= ~1;                   /* lines are converted in pairs */
    if (x < 0 || y < 0 || width <= 0 || height <= 0 ||
        x + width > LCD_HEIGHT || y + height > LCD_WIDTH)
        return;
#endif
#endif

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    int original_height = height;
#endif
    int pixels = width * height;
    uint16_t* out;
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    bool videoout_yuv_mirrored = false;
#endif

    z = stride * src_y;
    yuv_src[0] = src[0] + z + src_x;
    yuv_src[1] = src[1] + (z >> 2) + (src_x >> 1);
    yuv_src[2] = src[2] + (yuv_src[1] - src[1]);

    /* TODO: ISR()->panicf()->lcd_update() blocks forever */
    mutex_lock(&lcd_mutex);
    lcd_video_complete();
    if (lcd_ispowered)
    {
        out = displaylcd_buffer();
#ifndef LCD_DMA_OVERLAP
        if (!displaylcd_wait_dma())
        {
            mutex_unlock(&lcd_mutex);
            return;
        }
#endif

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        /* MPEG playback already supplies planar YUV420. Send those planes
         * directly to the qualified VP path instead of converting twice. */
        videoout_yuv_mirrored = videoout_mirror_yuv420(
            yuv_src[0], yuv_src[1], yuv_src[2], 0, 0, stride,
            x, y, width, height);
#endif

#if LCD_WIDTH < LCD_HEIGHT
#ifndef LCD_DMA_OVERLAP
        displaylcd_setup(LCD_WIDTH - y - height, x, height, width);
#endif
        lcd_yuv_rotate(yuv_src, out, width, height, stride);
#ifdef LCD_DMA_OVERLAP
        /* The lines above went to the idle buffer. */
        displaylcd_wait_dma();
        displaylcd_setup(LCD_WIDTH - y - height, x, height, width);
#endif
#else
#ifndef LCD_DMA_OVERLAP
        displaylcd_setup(x, y, width, height);
#endif

        int rows = height >> 1;

        do {
            lcd_write_yuv420_lines(yuv_src, out, width, stride);
            yuv_src[0] += stride << 1;
            yuv_src[1] += stride >> 1;
            yuv_src[2] += stride >> 1;
            out += width << 1;
        } while (--rows);

#ifdef LCD_DMA_OVERLAP
        /* The lines above went to the idle buffer. */
        displaylcd_wait_dma();
        displaylcd_setup(x, y, width, height);
#endif
#endif /* LCD_WIDTH < LCD_HEIGHT */

#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
        if (!videoout_yuv_mirrored)
            videoout_mirror_rgb565(lcd_dblbuf[0], x, y, width,
                                          original_height, width);
#endif

        displaylcd_dma(pixels);
    }
    mutex_unlock(&lcd_mutex);
}


/*** hardware configuration ***/

int lcd_default_contrast(void)
{
    return 0x1f;
}

void lcd_set_contrast(int val)
{
    (void)val;
}

void lcd_set_invert_display(bool yesno)
{
    (void)yesno;
}

void lcd_set_flip(bool yesno)
{
    (void)yesno;
}

#if defined(HAVE_LCD_ENABLE) || defined(HAVE_LCD_SLEEP)
bool lcd_active(void)
{
    return lcd_ispowered;
}
#endif

#if defined(HAVE_LCD_SHUTDOWN) || defined(HAVE_LCD_SLEEP)
static void lcd_powersave(void)
{
    mutex_lock(&lcd_mutex);
    lcd_video_complete();
#ifdef IPOD_NANO5G
    if (lcd_fault || !lcd_ispowered || !lcd_info || !lcd_run_seq)
    {
        mutex_unlock(&lcd_mutex);
        return;
    }
#endif

    /* Shutdown can follow automatic LCD sleep. Its clock is already
     * gated, so do not poll the controller or send another sleep sequence. */
    if (!lcd_ispowered)
    {
        mutex_unlock(&lcd_mutex);
        return;
    }

    if (!displaylcd_wait_dma())
    {
        mutex_unlock(&lcd_mutex);
        return;
    }
                                   // XXX: Do not change modes while data is being sent
    s5l_lcd_set_command_mode();
    lcd_run_seq(lcd_info->seq_sleep);

#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
    n5video_invalidate();
#endif
    lcd_target_enable_clocks(false);

    lcd_ispowered = false;

    mutex_unlock(&lcd_mutex);
}
#endif /* HAVE_LCD_SHUTDOWN || HAVE_LCD_SLEEP */

#ifdef HAVE_LCD_SHUTDOWN
void lcd_shutdown(void)
{
    backlight_hw_kill();  /* Kill the backlight, instantly. */
    lcd_powersave();
}
#endif

#ifdef HAVE_LCD_SLEEP
void lcd_sleep(void)
{
#if defined(HAVE_COMPOSITE_VIDEO_OUT) && !defined(BOOTLOADER)
    if (videoout_lcd_clock_required())
        return;
#endif
    lcd_powersave();
}

void lcd_awake(void)
{
    mutex_lock(&lcd_mutex);
    lcd_video_complete();
#ifdef HAVE_HW_VIDEO_DISPLAY
    if (lcd_video_fault)
    {
        mutex_unlock(&lcd_mutex);
        return;
    }
#endif
#ifdef IPOD_NANO5G
    if (lcd_fault || lcd_ispowered || !lcd_info || !lcd_run_seq)
    {
        mutex_unlock(&lcd_mutex);
        return;
    }
#endif

    lcd_target_enable_clocks(true);
                                 // XXX: Do not change modes while data is being sent
    s5l_lcd_set_command_mode();
#if defined(IPOD_NANO5G) && !defined(BOOTLOADER)
    lcd_fill_from_fb = true;
    lcd_run_seq(lcd_info->seq_awake);
    lcd_fill_from_fb = false;
#else
    lcd_run_seq(lcd_info->seq_awake);
#endif
#ifdef IPOD_NANO5G
    lcd_ispowered = !lcd_fault;
#else
    lcd_ispowered = true;
#endif

    lcd_update();               // XXX: update the display and wait for the update to finish before returning,

    bool completed = displaylcd_wait_dma(); // sleep_out + update + display_on
                                //      we can put a command in the sequence to do it

    mutex_unlock(&lcd_mutex);
    if (completed && lcd_ispowered)
        send_event(LCD_EVENT_ACTIVATION, NULL);
}
#endif

#ifdef S5L_LCD_WITH_READID
// TODO: protect it with mutex and while(dma) if you want to call it from other places (e.g. DEBUG)
void lcd_read_display_id(int mpuiface, uint8_t *lcd_id)
{
    s5l_lcd_write_config(
            (mpuiface == LCD_MPUIFACE_SERIAL) ? LCD_MODE_S8 : LCD_MODE_P8);
    s5l_lcd_recv_cmd8(4, 4, lcd_id);
}
#endif

/* LCD init */
void lcd_init_device(void)
{
#ifdef IPOD_NANO5G
    lcd_fault = false;
#endif
    mutex_init(&lcd_mutex);

    lcd_target_enable_clocks(true);
#if defined(IPOD_6G) || defined(IPOD_NANO3G)
    LCD_PHTIME = 0x33;
#elif defined(IPOD_NANO4G) && defined(BOOTLOADER)
    cg16_config(&CG16_LCD, true, CG16_SEL_PLL0, 16, 1, 0x0);
    s5l_lcd_write_config(LCD_MODE_S9);
    cg16_config(&CG16_LCD, false, CG16_SEL_PLL0, 16, 1, 0x0);
    LCD_PHTIME = 0x11;
#elif defined(IPOD_NANO5G) && defined(BOOTLOADER)
    /* LCD clock: PLL0 / 5 / 2 (CLKCON2 low half 0x1014), left running */
    cg16_config(&CG16_LCD, true, CG16_SEL_PLL0, 5, 2, 0x0);
    /* DFU leaves the LCD unconfigured. Bootstrap the controller directly,
     * as the original nano 5G firmware does; waiting for idle before this
     * first write can stall startup. Later mode changes still wait for idle. */
    LCD_CON = LCD_MODE_S9;
    /* LCD-IF +0x88 after LCD_CON, +0x7c after PHTIME */
    *(volatile uint32_t *)(LCD_BASE + 0x88) = 0x01000000;
    LCD_PHTIME = 0x11;
    *(volatile uint32_t *)(LCD_BASE + 0x7c) = 0x00000201;
#elif defined(IPOD_NANO5G)
    /* The two LCD-IF words the iPod OS interface init writes
     * (+0x88 then +0x7c); a bootloader that never wrote them leaves them at
     * reset. On the nano 4G without them every CLCD stream slipped one
     * pixel every two panel rows. */
    *(volatile uint32_t *)(LCD_BASE + 0x88) = 0x01000000;
    *(volatile uint32_t *)(LCD_BASE + 0x7c) = 0x00000201;
#endif

    lcd_info = lcd_target_get_info();
#ifdef IPOD_NANO5G
    if (!lcd_info)
    {
        lcd_fault = true;
        lcd_ispowered = false;
        return;
    }
#endif
    lcd_type = lcd_info->lcd_type;

    /* select mode to send commands */
#ifdef S5L_LCD_WITH_CMDSET16
    if (lcd_info->cmdset == LCD_CMDSET_16BIT)
    {
        lcd_cmd_mode = LCD_MODE_P18;
        lcd_run_seq = s5l_lcd_run_seq16;
    }
    else /* LCD_CMDSET_8BIT */
#endif
    {
        if (lcd_info->mpuiface == LCD_MPUIFACE_SERIAL)
            lcd_cmd_mode = LCD_MODE_S8;
        else
            lcd_cmd_mode = LCD_MODE_P8;
#ifdef S5L_LCD_SEQ_FUNCTIONS
        lcd_run_seq = s5l_lcd_run_seqfn;
#else
        lcd_run_seq = s5l_lcd_run_seq8;
#endif
    }

    /* select mode to send RGB565 data */
    if (lcd_info->mpuiface == LCD_MPUIFACE_PAR9)
        lcd_frame_mode = LCD_MODE_P9;
    else if (lcd_info->mpuiface == LCD_MPUIFACE_PAR18)
        lcd_frame_mode = LCD_MODE_P16;
    else /* LCD_MPUIFACE_SERIAL */
        lcd_frame_mode = LCD_MODE_S9;

    s5l_lcd_set_command_mode();

    /* Configure DMA channel */                             // TODO: this right after mutex_init()
#if !defined(IPOD_NANO5G) || !defined(BOOTLOADER)
    dmac_ch_init(&lcd_dma_ch, &lcd_dma_ch_cfg);
#endif

#ifdef BOOTLOADER
    lcd_run_seq(lcd_info->seq_init);
#endif

#ifdef IPOD_NANO5G
    lcd_ispowered = !lcd_fault;
#else
    lcd_ispowered = true;
#endif
}
