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
/* Register and rate-control behavior independently reconstructed from the iPod OS. */

/* The iPod OS S5L8730 video encoder register layer at 3e400000.
 * The firmware supports several coding modes. A register name is retained when
 * the field's codec-level meaning has not been established. */
#ifndef N5G_ENCODER_REGS_H
#define N5G_ENCODER_REGS_H
#include <stdint.h>
#include <stddef.h>
typedef struct {
    uint32_t state, width, height, padded_width, padded_height;
    uint32_t mode, coding, reg308, motion_a, motion_b, motion_mode;
    uint32_t field32c_a, field32c_b, field32c_c, field32c_d, field32c_e;
    uint32_t field310_a, field310_b;
    uint32_t reg31c, reg320, reg324, reg810, reg328, reg344;
    uint32_t field330_a, field330_b;
    uint32_t reg904, reg900, reg90c, reg908, reg910, reg914, regc00, regc04;
    uint32_t reference_planes[2][17];
    uint32_t irq_object;
} CameraEncoder;
_Static_assert(offsetof(CameraEncoder, reference_planes) == 0x88, "encoder ABI");
_Static_assert(offsetof(CameraEncoder, irq_object) == 0x110, "encoder ABI");
#define ENC_REG(off) (*(volatile uint32_t *)(uintptr_t)(0x3e400000u + (off)))


void n5g_encoder_dimensions(CameraEncoder *, uint32_t width, uint32_t height);
void n5g_encoder_input_planes(CameraEncoder *, uint32_t plane0, uint32_t plane1);
void n5g_encoder_qp(CameraEncoder *, uint32_t qp);
void n5g_encoder_qp_limits(CameraEncoder *, uint32_t maximum, uint32_t minimum);
void n5g_encoder_reference_read(CameraEncoder *, unsigned slot, unsigned stream);
void n5g_encoder_reference_write(CameraEncoder *, unsigned slot, unsigned stream);
void n5g_encoder_references(CameraEncoder *, unsigned repeat, unsigned stream);
void n5g_encoder_command(CameraEncoder *, unsigned stream, unsigned command);


void n5g_encoder_dma_start(CameraEncoder *, uint32_t address, uint32_t bytes);



void n5g_encoder_output(CameraEncoder *, uint32_t *offset, uint32_t *bytes);
void n5g_encoder_header_lengths(CameraEncoder *, uint32_t *first, uint32_t *second);
void n5g_encoder_partition_counts(CameraEncoder *, uint32_t *first, uint32_t *second);
void n5g_encoder_status(CameraEncoder *, uint32_t *value);
void n5g_encoder_reset(CameraEncoder *);
void n5g_encoder_irq_reset(CameraEncoder *);
void n5g_encoder_restore(CameraEncoder *);
void n5g_encoder_mode(CameraEncoder *, uint32_t mode, uint32_t coding, uint32_t reg308);
void n5g_encoder_motion(CameraEncoder *, uint32_t mode, int32_t a, int32_t b);
void n5g_encoder_options(CameraEncoder *, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e);
void n5g_encoder_field310(CameraEncoder *, uint32_t a, uint32_t b);
void n5g_encoder_buffers(CameraEncoder *, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e);
void n5g_encoder_reg344(CameraEncoder *, uint32_t value);
void n5g_encoder_reg810(CameraEncoder *, uint32_t value);
void n5g_encoder_field330(CameraEncoder *, uint32_t enable, uint32_t value);
void n5g_encoder_matrix(CameraEncoder *, const uint32_t values[32]);
void n5g_encoder_field3cc(CameraEncoder *, uint32_t enable, uint32_t value);
void n5g_encoder_field3d0(CameraEncoder *, uint32_t enable, uint32_t value);
void n5g_encoder_field3d4(CameraEncoder *, uint32_t mode, uint32_t repeat);
void n5g_encoder_slices(CameraEncoder *, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                    uint32_t e, uint32_t f, uint32_t g, uint32_t h);
void n5g_encoder_field914(CameraEncoder *, uint32_t a, uint32_t b, uint32_t c, uint32_t d);
void n5g_encoder_c00_mode(CameraEncoder *, uint32_t value);
void n5g_encoder_c00_bit24(CameraEncoder *, uint32_t value);
void n5g_encoder_c00_bit16(CameraEncoder *, uint32_t value);
void n5g_encoder_c04_byte0(CameraEncoder *, uint8_t value);
void n5g_encoder_c04_byte1(CameraEncoder *, uint32_t value);
void n5g_encoder_c04_byte2(CameraEncoder *, uint32_t value);
void n5g_encoder_c04_byte3(CameraEncoder *, uint32_t value);

void n5g_encoder_bind_references(CameraEncoder *, const uint32_t *planes, unsigned slots, unsigned streams);
void n5g_encoder_scratch(CameraEncoder *, uint32_t address);
void n5g_encoder_metadata(CameraEncoder *, uint32_t address);
void n5g_encoder_output_ring(CameraEncoder *, uint32_t address, uint32_t bytes);
void n5g_encoder_enable(CameraEncoder *);

void n5g_encoder_apply_config(CameraEncoder *e, const uint32_t *config);
#endif
