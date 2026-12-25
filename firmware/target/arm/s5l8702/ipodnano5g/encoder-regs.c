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

/* Register-level video encoder layer. Requires clock gate 0x42 and OS events.
 * This layer does not invent a codec configuration: the upper-level iPod OS recorder
 * supplies reference buffers, rate-control decisions, headers and output storage. */
#include "encoder-regs.h"
/* Hardware receives unpadded dimensions. */
void n5g_encoder_dimensions(CameraEncoder *e, uint32_t width, uint32_t height)
{
    e->width = width; e->height = height;
    e->padded_width = (width + 15) & ~15u;
    e->padded_height = (height + 15) & ~15u;
    ENC_REG(0x118) = width; ENC_REG(0x11c) = height;
}
/* The caller masks virtual-address bit 31. */
void n5g_encoder_input_planes(CameraEncoder *e, uint32_t a, uint32_t b)
{ (void)e; ENC_REG(0x800) = a; ENC_REG(0x804) = b; }
/* Apple does not mask qp before ORing it. */
void n5g_encoder_qp(CameraEncoder *e, uint32_t qp)
{ (void)e; ENC_REG(0x900) = (ENC_REG(0x900) & ~63u) | qp; }
/* Invalid bounds use 0x3301. */
void n5g_encoder_qp_limits(CameraEncoder *e, uint32_t maximum, uint32_t minimum)
{
    e->reg90c = minimum <= maximum && maximum < 52 ? (maximum << 8) | minimum : 0x3301;
    ENC_REG(0x90c) = e->reg90c;
}
void n5g_encoder_reference_read(CameraEncoder *e, unsigned slot, unsigned stream)
{
    uint32_t base = e->reference_planes[stream][slot];
    ENC_REG(0x33c) = base;
    ENC_REG(0x340) = base + e->padded_width * e->padded_height;
}
void n5g_encoder_reference_write(CameraEncoder *e, unsigned slot, unsigned stream)
{
    uint32_t base = e->reference_planes[stream][slot];
    ENC_REG(0x334) = base;
    ENC_REG(0x338) = base + e->padded_width * e->padded_height;
}
void n5g_encoder_references(CameraEncoder *e, unsigned repeat, unsigned stream)
{
    n5g_encoder_reference_read(e, repeat & 1, stream);
    n5g_encoder_reference_write(e, (repeat & 1) ^ 1, stream);
}
void n5g_encoder_command(CameraEncoder *e, unsigned stream, unsigned command)
{ (void)e; ENC_REG(0xc0c) = (stream << 8) | command; ENC_REG(0x114) = 1; }

void n5g_encoder_dma_start(CameraEncoder *e, uint32_t address, uint32_t bytes)
{
    (void)e; ENC_REG(0x00c) = bytes >> 2; ENC_REG(0x014) = address;
    ENC_REG(0x020) = 0; ENC_REG(0x000) = 1;
}

/* Installed on interrupt 0x3b.
 * Deliberately signals only the first matching condition, in this priority order. */

void n5g_encoder_output(CameraEncoder *e, uint32_t *offset, uint32_t *bytes)
{
    (void)e;
    if (offset && bytes) {
        uint32_t previous = ENC_REG(0x024), current = ENC_REG(0x034);
        *offset = previous - ENC_REG(0x018);
        if (previous != current) ENC_REG(0x024) = current;
        *bytes = ENC_REG(0xa0c);
    }
}
void n5g_encoder_header_lengths(CameraEncoder *e, uint32_t *a, uint32_t *b)
{ (void)e; uint32_t value = ENC_REG(0xa08); *a = value >> 16; *b = value & 0xffff; }
void n5g_encoder_partition_counts(CameraEncoder *e, uint32_t *a, uint32_t *b)
{ (void)e; uint32_t value = ENC_REG(0xa00); *a = value & 0xffff; *b = value >> 16; }
void n5g_encoder_status(CameraEncoder *e, uint32_t *value)
{ (void)e; *value = ENC_REG(0xa04); }
void n5g_encoder_reset(CameraEncoder *e)
{
    (void)e;
    ENC_REG(0x048) = 1; ENC_REG(0x500) = 0; ENC_REG(0x508) = 1;
    ENC_REG(0x518) = 0x1a2; ENC_REG(0x138) = 0; ENC_REG(0x044) = 1; ENC_REG(0x600) = 0;
}
/* identical bodies. */
void n5g_encoder_irq_reset(CameraEncoder *e)
{ (void)e; ENC_REG(0x500) = 0; ENC_REG(0x518) = 0x1a2; ENC_REG(0x508) = 1; }
void n5g_encoder_mode(CameraEncoder *e, uint32_t mode, uint32_t coding, uint32_t value)
{
    e->mode = mode; e->coding = coding; e->reg308 = value; e->state = 3;
    ENC_REG(0x300) = (coding << 2) | mode; ENC_REG(0x308) = value;
}
/* Preserve Apple's sign conversion (not ordinary truncation). */
void n5g_encoder_motion(CameraEncoder *e, uint32_t mode, int32_t a, int32_t b)
{
    uint32_t ua = a < 0 ? ((~(0u - (uint32_t)a) & 31) + 1) : (uint32_t)a;
    uint32_t ub = b < 0 ? ((~(0u - (uint32_t)b) & 31) + 1) : (uint32_t)b;
    e->motion_a = ua; e->motion_b = ub; e->motion_mode = mode;
    ENC_REG(0x314) = (ua << 7) | (ub << 2) | mode;
}
void n5g_encoder_options(CameraEncoder *e, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t f)
{
    e->field32c_a=a; e->field32c_b=b; e->field32c_c=c; e->field32c_d=d; e->field32c_e=f;
    ENC_REG(0x32c)=(a<<8)|(b<<5)|(c<<4)|(d<<1)|f;
}
void n5g_encoder_field310(CameraEncoder *e, uint32_t a, uint32_t b)
{ e->field310_a=a; e->field310_b=b; ENC_REG(0x310)=(b<<2)|a; }
void n5g_encoder_buffers(CameraEncoder *e, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t f)
{
    e->reg31c=a; e->reg320=b; e->reg324=c; e->reg328=d; e->reg344=f;
    ENC_REG(0x31c)=a; ENC_REG(0x320)=b; ENC_REG(0x324)=c; ENC_REG(0x328)=d; ENC_REG(0x344)=f;
}
void n5g_encoder_reg344(CameraEncoder *e, uint32_t v) { e->reg344=v; ENC_REG(0x344)=v; }
void n5g_encoder_reg810(CameraEncoder *e, uint32_t v) { e->reg810=v; ENC_REG(0x810)=v; }
void n5g_encoder_field330(CameraEncoder *e, uint32_t enable, uint32_t value)
{ e->field330_a=value; e->field330_b=enable; ENC_REG(0x330)=(enable<<31)|(value<<8); }
void n5g_encoder_matrix(CameraEncoder *e, const uint32_t values[32])
{ (void)e; for (unsigned i=0; i<32; ++i) ENC_REG(0x34c+i*4)=values[i]; }
void n5g_encoder_field3cc(CameraEncoder *e, uint32_t enable, uint32_t value)
{ (void)e; ENC_REG(0x3cc)=(enable<<31)|value; }
void n5g_encoder_field3d0(CameraEncoder *e, uint32_t enable, uint32_t value)
{ (void)e; ENC_REG(0x3d0)=(enable<<31)|value; }
void n5g_encoder_field3d4(CameraEncoder *e, uint32_t mode, uint32_t repeat)
{ (void)e; ENC_REG(0x3d4)=(repeat<<1)|mode; }
void n5g_encoder_slices(CameraEncoder *e, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                    uint32_t f, uint32_t g, uint32_t h, uint32_t i)
{
    e->reg904=d; e->reg900=(a<<9)|(b<<8)|c; e->reg90c=(h<<8)|i; e->reg908=f; e->reg910=g;
    ENC_REG(0x904)=d|0x10000; ENC_REG(0x900)=e->reg900; ENC_REG(0x90c)=e->reg90c;
    ENC_REG(0x908)=f; ENC_REG(0x910)=g;
}
void n5g_encoder_field914(CameraEncoder *e, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{ e->reg914=(a<<3)|(b<<2)|(c<<1)|d; ENC_REG(0x914)=e->reg914; }
void n5g_encoder_c00_mode(CameraEncoder *e, uint32_t v)
{ e->regc00=(e->regc00&~3u)|v; ENC_REG(0xc00)=e->regc00; }
void n5g_encoder_c00_bit24(CameraEncoder *e, uint32_t v)
{ e->regc00=(e->regc00&~0x01000000u)|(v<<24); ENC_REG(0xc00)=e->regc00; }
void n5g_encoder_c00_bit16(CameraEncoder *e, uint32_t v)
{ e->regc00=(e->regc00&~0x00010000u)|(v<<16); ENC_REG(0xc00)=e->regc00; }
void n5g_encoder_c04_byte0(CameraEncoder *e, uint8_t v)
{ e->regc04=(e->regc04&~0xffu)|v; ENC_REG(0xc04)=e->regc04; }
void n5g_encoder_c04_byte1(CameraEncoder *e, uint32_t v)
{ e->regc04=(e->regc04&~0xff00u)|((v&255)<<8); ENC_REG(0xc04)=e->regc04; }
void n5g_encoder_c04_byte2(CameraEncoder *e, uint32_t v)
{ e->regc04=(e->regc04&~0xff0000u)|((v&255)<<16); ENC_REG(0xc04)=e->regc04; }
void n5g_encoder_c04_byte3(CameraEncoder *e, uint32_t v)
{ e->regc04=(e->regc04&0xffffff)|(v<<24); ENC_REG(0xc04)=e->regc04; }
/* Restore cached configuration in original write order. */
void n5g_encoder_restore(CameraEncoder *e)
{
    ENC_REG(0x118)=e->width; ENC_REG(0x11c)=e->height;
    ENC_REG(0x300)=(e->coding<<2)|e->mode; ENC_REG(0x308)=e->reg308;
    ENC_REG(0x314)=(e->motion_a<<7)|(e->motion_b<<2)|e->motion_mode;
    ENC_REG(0x32c)=(e->field32c_a<<8)|(e->field32c_b<<5)|(e->field32c_c<<4)|(e->field32c_d<<1)|e->field32c_e;
    ENC_REG(0x310)=(e->field310_b<<2)|e->field310_a;
    ENC_REG(0x31c)=e->reg31c; ENC_REG(0x320)=e->reg320; ENC_REG(0x324)=e->reg324;
    ENC_REG(0x810)=e->reg810; ENC_REG(0x328)=e->reg328; ENC_REG(0x344)=e->reg344;
    ENC_REG(0x330)=(e->field330_b<<31)|(e->field330_a<<8);
    ENC_REG(0x904)=e->reg904|0x10000; ENC_REG(0x900)=e->reg900; ENC_REG(0x90c)=e->reg90c;
    ENC_REG(0x908)=e->reg908; ENC_REG(0x910)=e->reg910; ENC_REG(0x914)=e->reg914;
    ENC_REG(0xc00)=e->regc00; ENC_REG(0xc04)=e->regc04;
}

/* Preserve original source row stride = streams (not slots).
 * The original caller supplies a 2x2 array, so both strides agree there. */
void n5g_encoder_bind_references(CameraEncoder *e, const uint32_t *planes, unsigned slots, unsigned streams)
{
    for (unsigned stream=0; stream<streams; ++stream)
        for (unsigned slot=0; slot<slots; ++slot)
            e->reference_planes[stream][slot] = planes[streams*stream+slot] & 0x7fffffff;
}
void n5g_encoder_scratch(CameraEncoder *e, uint32_t address)
{ (void)e; ENC_REG(0x814)=address; }
/* Bit 31 is an enable flag here, not a virtual mapping bit. */
void n5g_encoder_metadata(CameraEncoder *e, uint32_t address)
{ (void)e; ENC_REG(0x348)=address|0x80000000u; }
void n5g_encoder_output_ring(CameraEncoder *e, uint32_t address, uint32_t bytes)
{ (void)e; ENC_REG(0x018)=address; ENC_REG(0x01c)=address+bytes; ENC_REG(0x024)=address; }
void n5g_encoder_enable(CameraEncoder *e)
{ (void)e; ENC_REG(0x108)=1; ENC_REG(0x134)=1; }

/* Apply the full 0x164-byte configuration generated by
 * the preset builder. Numeric config offsets remain explicit until field meanings are proven.
 * Recorder +0c points to the 0x114-byte encoder register-cache object. */
void n5g_encoder_apply_config(CameraEncoder *e, const uint32_t *config)
{
    if (!e || !config) return;
#define CFG(offset) config[(offset)/4]
    n5g_encoder_dimensions(e, CFG(0x14), CFG(0x18));
    n5g_encoder_buffers(e, CFG(0x30), CFG(0x34), CFG(0x38), CFG(0x3c), CFG(0x40));
    n5g_encoder_matrix(e, config+0x44/4);
    n5g_encoder_mode(e, CFG(0x24), CFG(0x28), CFG(0x2c));
    n5g_encoder_motion(e, CFG(0xcc), (int32_t)CFG(0xd0), (int32_t)CFG(0xd4));
    n5g_encoder_field310(e, CFG(0xe8), CFG(0xec));
    n5g_encoder_options(e, CFG(0xf0), CFG(0xf4), CFG(0xf8), CFG(0xfc), CFG(0x100));
    n5g_encoder_slices(e, CFG(0x110), CFG(0x114), CFG(0x11c), CFG(0x108),
                     CFG(0x10c), CFG(0x118), CFG(0x120), CFG(0x124));
    n5g_encoder_field914(e, CFG(0x128), CFG(0x12c), CFG(0x130), CFG(0x134));
    n5g_encoder_field3cc(e, CFG(0x154), CFG(0x158));
    n5g_encoder_field3d0(e, CFG(0x15c), CFG(0x160));
    n5g_encoder_field330(e, CFG(0xd8), CFG(0xdc));
    n5g_encoder_reg810(e, CFG(0xc8));
    n5g_encoder_c00_bit24(e, CFG(0x138));
    n5g_encoder_c00_bit16(e, CFG(0x13c));
    n5g_encoder_c00_mode(e, CFG(0x140));
    n5g_encoder_c04_byte3(e, CFG(0x144));
    n5g_encoder_c04_byte2(e, CFG(0x148));
    n5g_encoder_c04_byte1(e, CFG(0x14c));
    n5g_encoder_c04_byte0(e, (uint8_t)CFG(0x150));
    n5g_encoder_restore(e);
#undef CFG
}
