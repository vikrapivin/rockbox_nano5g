/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * iPod nano 5G camera: OmniVision sensor on I2C0 behind the S5L8730 camera
 * interface. Register use and the sensor sequences follow the iPod OS
 * behaviour; nothing here is copied from that firmware.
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
#include "s5l87xx.h"
#include "i2c-s5l8702.h"
#include "clocking-s5l8702.h"
#include "camera.h"

/* ---- hardware ---------------------------------------------------------- */
#define CAMIF_BASE      0x39900000
#define CAMAUX_BASE     0x39a00000
#define CAMIF(off)      (*(REG32_PTR_T)(CAMIF_BASE + (off)))
#define CAMAUX(off)     (*(REG32_PTR_T)(CAMAUX_BASE + (off)))

#define CAMIF_CON       CAMIF(0x00)   /* b0 run, b12 reset, b13 reset busy  */
#define CAMIF_INMODE    CAMIF(0x10)   /* low five bits: input mode          */
#define CAMIF_OUTFMT    CAMIF(0x18)   /* output format                      */
#define CAMIF_SIZE      CAMIF(0x20)   /* height << 16 | width               */
#define CAMIF_PITCH     CAMIF(0x24)   /* pixels                             */
#define CAMIF_PLANE0    CAMIF(0x30)   /* luma DMA target                    */
#define CAMIF_PLANE1    CAMIF(0x34)   /* chroma DMA target                  */
#define CAMIF_STATUS    CAMIF(0x40)   /* b0 pending, b4 frame, b5, b6+b8..10 overflow */
#define CAMIF_HANDSHAKE CAMIF(0x44)   /* b0/b1 start/stop acknowledgement   */

#define CAMIF_RUN       (1u << 0)
#define CAMIF_RESET     (1u << 12)
#define CAMIF_RESET_BUSY (1u << 13)
#define ST_PENDING      (1u << 0)
#define ST_FRAME        (1u << 4)
#define ST_RELEASE      (1u << 5)
#define ST_OVERFLOW     (1u << 6)
#define ST_OVERFLOW_SRC 0x700u

/* Clock gates (clockgate_enable numbering: PWRCON(n>>5) bit n&31):
 * 17, 18 in +0x48 and 111 (= 3*32+15) in +0x68. */
#define CAMERA_GATE_A   17
#define CAMERA_GATE_B   18
#define CAMERA_GATE_C   111
/* Sensor clock: CLKCON5 upper half = (divisor-1) << 16, bit 31 = off */
#define SENSOR_CLK      CLKCON5

/* Sensor power/enable pins: port 16 pins 2 and 3 (pin ids 0x82/0x83). */
#define CAM_GPIO_PORT   16
#define CAM_GPIO_A      2
#define CAM_GPIO_B      3
#define gpio_out(port, pin, level) \
    (GPIOCMD = ((port) << 16) | ((pin) << 8) | 0xe | ((level) & 1))

/* Sensor bus */
#define SENSOR_BUS      0
#define SENSOR_ADDR     0x78          /* 7-bit 0x3c, write form */

#define CAM_WIDTH       640
#define CAM_HEIGHT      480
#define CAM_BUFFERS 8
#define CAM_IRQ_MASK (1u << (57-32))
#define CAM_FRAME_ALLOC (CAM_WIDTH * CAM_HEIGHT * 2 + 0x800)

/* ---- sensor register tables -------------------------------------------- */
struct reg8 { uint8_t reg, val; };
struct reg16 { uint16_t reg; uint8_t val; };
#include "camera-sensor-tables.h"

/* ---- state ------------------------------------------------------------- */
enum { ST_CLOSED, ST_OPEN, ST_RUNNING };

struct frame_buf
{
    uint8_t *y, *cbcr;
};

static struct
{
    int state;
    int sensor;              /* 0, 7692 or 7739 */
    unsigned divisor;        /* sensor clock divisor selected by the probe */
    struct frame_buf buf[CAM_BUFFERS];
    int active;              /* buffer the hardware fills next           */
    int held;                /* buffer owned by the caller, or -1        */
    uint32_t stamp[CAM_BUFFERS], sequence[CAM_BUFFERS];
    volatile unsigned produced, consumed, occupied;
    unsigned ready[CAM_BUFFERS];
    struct camera_info info;
} cam;

/* ---- I2C --------------------------------------------------------------- */
static unsigned sensor_read(unsigned reg)
{
    unsigned char v = 0;
    i2c_lock(SENSOR_BUS);
    if (cam.sensor == 0x7739) {
        unsigned char lo = reg & 0xff;
        int rc = i2c_wr(SENSOR_BUS, SENSOR_ADDR, reg >> 8, 1, &lo);
        if (rc == 0)
            i2c_rd_raw(SENSOR_BUS, SENSOR_ADDR, 1, &v);
    }
    else {
        i2c_rd(SENSOR_BUS, SENSOR_ADDR, reg & 0xff, 1, &v);
    }
    i2c_unlock(SENSOR_BUS);
    return v;
}

static void sensor_write(unsigned reg, unsigned val)
{
    unsigned char bytes[3];
    int n;
    if (cam.sensor == 0x7739) {
        bytes[0] = reg >> 8;
        bytes[1] = reg & 0xff;
        bytes[2] = val;
        n = 3;
    }
    else {
        bytes[0] = reg & 0xff;
        bytes[1] = val;
        n = 2;
    }
    i2c_lock(SENSOR_BUS);
    i2c_wr(SENSOR_BUS, SENSOR_ADDR, -1, n, bytes);
    i2c_unlock(SENSOR_BUS);
}

/* ---- sensor power and clocks ------------------------------------------- */
static void sensor_power(bool on, unsigned divisor)
{
    gpio_out(CAM_GPIO_PORT, CAM_GPIO_A, on ? 0 : 1);
    gpio_out(CAM_GPIO_PORT, CAM_GPIO_B, on ? 1 : 0);
    if (on) {
        SENSOR_CLK = (SENSOR_CLK & 0xffff) | (((divisor & 15) - 1) << 16);
        udelay(100000);
    }
    else {
        SENSOR_CLK |= 0x80000000;
    }
}

static void camera_gates(bool on)
{
    clockgate_enable(CAMERA_GATE_A, on);
    clockgate_enable(CAMERA_GATE_B, on);
    clockgate_enable(CAMERA_GATE_C, on);
}

/* ---- sensors ----------------------------------------------------------- */
static bool sensor_probe_7692(void)
{
    cam.sensor = 0x7692;
    return sensor_read(0x0a) == 0x76 && sensor_read(0x0b) == 0x92;
}

static bool sensor_probe_7739(void)
{
    cam.sensor = 0x7739;
    return sensor_read(0x300a) == 0x77 && sensor_read(0x300b) == 0x39;
}

static void sensor_reset(void)
{
    if (cam.sensor == 0x7739) {
        sensor_write(0x3008, 0x82);
        sleep(HZ * 30 / 1000 + 1);
    }
    else {
        sensor_write(0x12, 0x80);
        udelay(2000);
    }
}

static void sensor_initialize(void)
{
    unsigned i;
    sensor_reset();
    sensor_reset();
    if (cam.sensor == 0x7739) {
        for (i = 0; i < ARRAYLEN(sensor_7739_init); i++)
            sensor_write(sensor_7739_init[i].reg, sensor_7739_init[i].val);
        sensor_write(0x3818, 0xe0);
    }
    else {
        for (i = 0; i < ARRAYLEN(sensor_7692_init); i++)
            sensor_write(sensor_7692_init[i].reg, sensor_7692_init[i].val);
    }
    udelay(10000);
}

static void sensor_set_size(void)
{
    if (cam.sensor != 0x7692)
        return;
    unsigned hw = sensor_read(0xcc);
    (void)sensor_read(0xcd);
    unsigned hh = sensor_read(0xce);
    (void)sensor_read(0xcf);
    sensor_write(0xcc, (hw & 0xfc) | (CAM_WIDTH >> 8));
    sensor_write(0xcd, CAM_WIDTH & 0xff);
    sensor_write(0xce, (hh & 0xfe) | (CAM_HEIGHT >> 8));
    sensor_write(0xcf, CAM_HEIGHT & 0xff);
}

static void sensor_stream_on(void)
{
    if (cam.sensor == 0x7739) {
        sensor_write(0x3212, 0x00);
        sensor_write(0x4805, 0x10);
        sensor_write(0x3212, 0x10);
        sensor_write(0x3212, 0xa0);
        sensor_write(0x3008, 0x02);
    }
    else {
        unsigned v = sensor_read(0x0e);
        sensor_write(0x0e, v & ~8u);
    }
}

/* ---- capture interface ------------------------------------------------- */
static int camif_reset(void)
{
    CAMIF_CON |= CAMIF_RESET;
    udelay(100000);
    long timeout = current_tick + HZ;
    while (CAMIF_CON & CAMIF_RESET_BUSY)
        if (TIME_AFTER(current_tick, timeout))
            return CAMERA_ERR_HW;
    return CAMERA_OK;
}

static void camif_program(const struct frame_buf *b)
{
    CAMIF_OUTFMT = (CAMIF_OUTFMT & ~3u);          /* format 1 */
    CAMIF_OUTFMT &= ~0x300u;
    CAMIF_SIZE = (CAMIF_SIZE & 0xc000ffff) | ((CAM_HEIGHT & 0x3fff) << 16);
    CAMIF_SIZE = (CAMIF_SIZE & 0xffffc000) | (CAM_WIDTH & 0x3fff);
    CAMIF_PITCH = (CAMIF_PITCH & 0xffffc000) | ((CAM_WIDTH + 7) & ~7u);
    CAMIF_PLANE0 = (uint32_t)b->y & 0x7fffffff;
    CAMIF_PLANE1 = (uint32_t)b->cbcr & 0x7fffffff;
}

static int camif_configure(void)
{
    camera_gates(true);
    int rc = camif_reset();
    if (rc)
        return rc;
    CAMIF_INMODE = (CAMIF_INMODE & ~31u) | 0x1e;  /* input mode 2 */
    CAMIF_OUTFMT = (CAMIF_OUTFMT & ~3u);          /* format 1 */
    CAMIF_OUTFMT &= ~0x300u;
    CAMIF_SIZE = (CAMIF_SIZE & 0xc000ffff) | ((CAM_HEIGHT & 0x3fff) << 16);
    CAMIF_SIZE = (CAMIF_SIZE & 0xffffc000) | (CAM_WIDTH & 0x3fff);
    CAMIF_PITCH = (CAMIF_PITCH & 0xffffc000) | CAM_WIDTH;
    /* auxiliary block reset pulse */
    CAMAUX(0) |= 0x10;
    udelay(2000);
    CAMAUX(0) &= ~0x10u;
    udelay(2000);
    CAMIF_CON |= 0x10;
    CAMIF_CON |= 0x80;
    CAMIF_CON |= 0x40;
    CAMIF_CON |= 0x20;
    CAMIF_CON |= 0x02;
    return CAMERA_OK;
}

static void camaux_start(void)
{
    CAMAUX(0) |= 2;
    CAMAUX(0) |= 1;
    udelay(1000);
    CAMAUX(4) |= 1;
    CAMAUX(8) &= ~1u;
    CAMAUX(0x14) = 0xffffffff;
    CAMAUX(0x10) = 0xffffffff;
}

static void camaux_stop(void)
{
    CAMAUX(0x10) = 0;
    CAMAUX(4) &= ~1u;
    CAMAUX(0) &= ~1u;
}

/* ---- public API -------------------------------------------------------- */
size_t camera_buffer_size(int width, int height)
{
    (void)width; (void)height;
    return CAM_BUFFERS * CAM_FRAME_ALLOC + 0x800;
}

int camera_open(void *buf, size_t size)
{
    if (cam.state != ST_CLOSED)
        return CAMERA_ERR_STATE;
    if (!buf || size < camera_buffer_size(CAM_WIDTH, CAM_HEIGHT))
        return CAMERA_ERR_BUFFER;

    memset(&cam, 0, sizeof(cam));
    cam.held = -1;
    uintptr_t base = (uintptr_t)buf;
    for (int i = 0; i < CAM_BUFFERS; i++) {
        uintptr_t alloc = base + i * CAM_FRAME_ALLOC;
        /* same plane placement as the iPod OS: 1 KiB aligned planes */
        uintptr_t y = (alloc + 2047) & ~1023u;
        cam.buf[i].y = (uint8_t *)y;
        cam.buf[i].cbcr = (uint8_t *)((y + CAM_WIDTH * CAM_HEIGHT + 1023) & ~1023u);
    }
    cam.info.width = CAM_WIDTH;
    cam.info.height = CAM_HEIGHT;

    /* Probe order as the iPod OS: first sensor at divisor 1, the second
     * after a power cycle at divisor 4. */
    cam.divisor = 1;
    sensor_power(true, 1);
    if (!sensor_probe_7692()) {
        sensor_power(false, 0);
        sleep(HZ * 20 / 1000 + 1);
        cam.divisor = 4;
        sensor_power(true, 4);
        if (!sensor_probe_7739()) {
            sensor_power(false, 0);
            cam.sensor = 0;
            return CAMERA_ERR_NOSENSOR;
        }
    }
    cam.state = ST_OPEN;
    return CAMERA_OK;
}

int camera_start(void)
{
    if (cam.state != ST_OPEN)
        return CAMERA_ERR_STATE;
    int rc = camif_configure();
    if (rc) {
        camera_gates(false);
        return rc;
    }
    sensor_power(true, cam.divisor);
    sensor_initialize();
    sensor_set_size();
    camaux_start();
    sensor_stream_on();

    /* The frame buffers are written by the interface's DMA: no dirty
     * lines of ours may land there later. */
    for (int i = 0; i < CAM_BUFFERS; i++) {
        commit_dcache_range(cam.buf[i].y, CAM_FRAME_ALLOC - 0x800);
        discard_dcache_range(cam.buf[i].y, CAM_FRAME_ALLOC - 0x800);
    }
    cam.produced=cam.consumed=cam.occupied=0;
    cam.active = 0;
    cam.held = -1;
    cam.info.frames = 0;
    camif_program(&cam.buf[0]);

    CAMIF_STATUS &= ~ST_PENDING;
    CAMIF_HANDSHAKE &= ~1u;
    CAMIF_HANDSHAKE &= ~2u;
    cam.state = ST_RUNNING;
    VIC1INTENABLE=CAM_IRQ_MASK;
    CAMIF_CON |= CAMIF_RUN;
    return CAMERA_OK;
}

/* Completion IRQ advances DMA independently of display, encoder and storage.
 * A ready/held buffer stays occupied until the consumer releases it. */
void INT_IRQ57(void)
{
    uint32_t st=CAMIF_STATUS;
    if (!(st & ST_PENDING)) return;
    bool overflow=(st & ST_OVERFLOW) && (st & ST_OVERFLOW_SRC);
    if (st & ST_RELEASE) CAMIF_HANDSHAKE &= ~1u;
    if ((st & ST_FRAME) && cam.state==ST_RUNNING) {
        int next=-1;
        for (int i=0;i<CAM_BUFFERS;i++)
            if (i!=cam.active && !(cam.occupied & (1u<<i))) { next=i; break; }
        if (overflow || next<0) {
            camif_program(&cam.buf[cam.active]);
        } else {
            int done=cam.active;
            cam.stamp[done]=USEC_TIMER;
            cam.sequence[done]=++cam.info.frames;
            cam.occupied |= 1u<<done;
            cam.ready[cam.produced % CAM_BUFFERS]=done;
            camif_program(&cam.buf[next]);
            cam.active=next;
            asm volatile("" ::: "memory");
            cam.produced++;
        }
    }
    CAMIF_STATUS &= ~ST_PENDING;
}

int camera_wait_frame(struct camera_frame *frame, int timeout_ticks)
{
    if (cam.state != ST_RUNNING)
        return CAMERA_ERR_STATE;
    if (cam.held >= 0)
        return CAMERA_ERR_STATE;
    long timeout = current_tick + timeout_ticks;
    for (;;) {
        int oldlevel=disable_irq_save();
        int done=-1;
        if (cam.consumed!=cam.produced) {
            done=cam.ready[cam.consumed++ % CAM_BUFFERS];
            cam.held=done;
        }
        restore_irq(oldlevel);
        if (done >= 0) {
            const struct frame_buf *b = &cam.buf[done];
            discard_dcache_range(b->y, CAM_WIDTH * CAM_HEIGHT);
            discard_dcache_range(b->cbcr, CAM_WIDTH * CAM_HEIGHT / 2);
            cam.held = done;
            frame->y = b->y;
            frame->cbcr = b->cbcr;
            frame->width = CAM_WIDTH;
            frame->height = CAM_HEIGHT;
            frame->stride = CAM_WIDTH;
            frame->sequence = cam.sequence[done];
            frame->timestamp = cam.stamp[done];
            return CAMERA_OK;
        }
        if (timeout_ticks <= 0 || TIME_AFTER(current_tick, timeout))
            return CAMERA_ERR_TIMEOUT;
        /* No frame is ready. Sleep until the next tick so the CPU can
         * enter idle and PCM/USB workers keep their normal scheduling. */
        sleep(0);
    }
}

void camera_release_frame(void)
{
    int oldlevel=disable_irq_save();
    if (cam.held>=0) cam.occupied &= ~(1u<<cam.held);
    cam.held = -1;
    restore_irq(oldlevel);
}

int camera_stop(void)
{
    if (cam.state != ST_RUNNING)
        return CAMERA_ERR_STATE;
    VIC1INTENCLEAR=CAM_IRQ_MASK;
    int rc = CAMERA_OK;
    if (CAMIF_CON & CAMIF_RUN) {
        CAMIF_CON &= ~CAMIF_RUN;
        if (!(CAMIF_HANDSHAKE & 1)) {
            long timeout = current_tick + 3 * HZ;
            while (!(CAMIF_HANDSHAKE & 2)) {
                if (TIME_AFTER(current_tick, timeout)) {
                    rc = CAMERA_ERR_TIMEOUT;
                    break;
                }
                sleep(HZ / 10);
            }
        }
    }
    CAMIF_STATUS &= ~ST_PENDING;
    CAMIF_HANDSHAKE &= ~2u;
    CAMIF_HANDSHAKE &= ~1u;
    camaux_stop();
    sensor_power(false, 0);
    camera_gates(false);
    cam.held = -1;
    cam.state = ST_OPEN;
    return rc;
}

void camera_close(void)
{
    if (cam.state == ST_RUNNING)
        camera_stop();
    if (cam.state == ST_OPEN)
        sensor_power(false, 0);
    cam.state = ST_CLOSED;
}

const struct camera_info *camera_get_info(void)
{
    return &cam.info;
}

const struct camera_api target_camera_api =
{
    camera_buffer_size,
    camera_open,
    camera_start,
    camera_wait_frame,
    camera_release_frame,
    camera_stop,
    camera_close,
    camera_get_info,
    camera_frame_to_rgb565,
    camera_frame_row_bgr24,
    camera_encoder_open,
    camera_encoder_frame,
    camera_encoder_close,
};
