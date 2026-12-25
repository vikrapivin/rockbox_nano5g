/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Still-image camera interface (targets defining HAVE_CAMERA)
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
#ifndef CAMERA_H
#define CAMERA_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "lcd.h"

/* Frames are delivered as 8-bit luma rows followed by a half-height plane
 * of interleaved chroma pairs (one Cb/Cr pair per 2x2 luma block). */
#define CAMERA_FORMAT_NV12 1

struct camera_frame
{
    const uint8_t *y;       /* luma plane, 'stride' bytes per row          */
    const uint8_t *cbcr;    /* chroma plane, 'stride' bytes per chroma row */
    int width, height;      /* luma dimensions                              */
    int stride;
    unsigned sequence;      /* count of frames delivered so far             */
    uint32_t timestamp;     /* microsecond timer at completion              */
};

struct camera_info
{
    int width, height;      /* capture size                                 */
    unsigned frames;        /* completed frames since start                 */
};

enum
{
    CAMERA_OK = 0,
    CAMERA_ERR_STATE = -1,    /* call order                                  */
    CAMERA_ERR_BUFFER = -2,   /* buffer too small                            */
    CAMERA_ERR_NOSENSOR = -3, /* neither sensor answered its id              */
    CAMERA_ERR_TIMEOUT = -4,  /* no frame / no hardware acknowledgement      */
    CAMERA_ERR_FIRMWARE = -6, /* missing or incompatible encoder program      */
    CAMERA_ERR_HW = -5,       /* controller did not leave reset              */
};

/* Byte count the caller must hand to camera_open() for width x height. */
size_t camera_buffer_size(int width, int height);
/* Power the sensor, identify it and prepare the capture frame pool inside buf.
 * The buffer must be ordinary (cached) RAM; the driver manages the cache. */
int camera_open(void *buf, size_t size);
/* Start streaming at the capture size (640x480). */
int camera_start(void);
/* Poll for the next completed frame for at most timeout_ticks. On success
 * the frame stays owned by the caller until camera_release_frame(). */
int camera_wait_frame(struct camera_frame *frame, int timeout_ticks);
void camera_release_frame(void);
/* Stop streaming; the sensor stays powered until camera_close(). */
int camera_stop(void);
/* Stop if needed, power the sensor down, gate the clocks. */
void camera_close(void);
const struct camera_info *camera_get_info(void);

/* Pure software helper: nearest-neighbour scale of an NV12 frame into an
 * RGB565 (LCD native) buffer of dst_w x dst_h pixels, dst_stride pixels per
 * row. Works for any size ratio; no cache or hardware access. */
void camera_frame_to_rgb565(const struct camera_frame *frame, fb_data *dst,
                            int dst_w, int dst_h, int dst_stride);
/* One frame row as 24-bit BGR (bottom-up BMP order is the caller's job). */
void camera_frame_row_bgr24(const struct camera_frame *frame, int row,
                            uint8_t *dst);

/* Hardware H.264, the iPod OS normal VGA/30 preset. Caller owns buffers until close.
 * NULL frame repeats the previous image. Output is Annex B, including SPS/PPS
 * in the first access unit; copy/consume it before reusing destination. */
#define CAMERA_ENCODER_BUFFER_SIZE (0x300000u)
#define CAMERA_ENCODER_PACKET_SIZE (0x5e400u + 512u)
int camera_encoder_open(void *memory, size_t bytes);
int camera_encoder_frame(const struct camera_frame *, void *, size_t, size_t *, bool *);
int camera_encoder_close(void);

/* Table exported to plugins (apps/plugin.h) */
struct camera_api
{
    size_t (*buffer_size)(int width, int height);
    int (*open)(void *buf, size_t size);
    int (*start)(void);
    int (*wait_frame)(struct camera_frame *frame, int timeout_ticks);
    void (*release_frame)(void);
    int (*stop)(void);
    void (*close)(void);
    const struct camera_info *(*get_info)(void);
    void (*frame_to_rgb565)(const struct camera_frame *frame, fb_data *dst,
                            int dst_w, int dst_h, int dst_stride);
    void (*frame_row_bgr24)(const struct camera_frame *frame, int row,
                            uint8_t *dst);
    int (*encoder_open)(void *memory, size_t bytes);
    int (*encoder_frame)(const struct camera_frame *, void *, size_t, size_t *, bool *);
    int (*encoder_close)(void);
};

extern const struct camera_api target_camera_api;

#endif /* CAMERA_H */
