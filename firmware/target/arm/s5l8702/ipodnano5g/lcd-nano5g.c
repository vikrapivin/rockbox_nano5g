/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 Viktor Krapivin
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
#include <stddef.h>
#include "config.h"

#include "lcd-s5l8702.h"

/* Panel initialisation and power-down sequences of the five panels found in
 * this model. A panel is identified by bytes 1 and 2 of the answer to the
 * "read display id" command (0x04): 38b3, 38c4, 38e6, 38f7 and 48c4.
 *
 * Each sequence is a function that sends commands to the panel controller
 * over the LCD bus, waits, and paints the panel memory white, in the order
 * the iPod OS and bootloader tables use. The command bytes and parameters
 * are those of the original tables; the shared driver only provides the
 * three steps (s5l_lcd_seq_cmd/sleep/fill).
 *
 * The panel is woken from sleep by running its whole init sequence again,
 * which starts with "exit sleep mode". */

/* Standard display command set (DCS) commands */
enum {
    DCS_ENTER_SLEEP_MODE    = 0x10,
    DCS_EXIT_SLEEP_MODE     = 0x11,
    DCS_ENTER_NORMAL_MODE   = 0x13,
    DCS_SET_DISPLAY_OFF     = 0x28,
    DCS_SET_DISPLAY_ON      = 0x29,
    DCS_SET_COLUMN_ADDRESS  = 0x2a,     /* start and end column, 16 bit each */
    DCS_SET_PAGE_ADDRESS    = 0x2b,     /* start and end row, 16 bit each */
    DCS_SET_TEAR_ON         = 0x35,     /* tearing-effect output on */
    DCS_SET_ADDRESS_MODE    = 0x36,     /* scan direction / RGB order */
    DCS_SET_PIXEL_FORMAT    = 0x3a,
};

/* Vendor registers of the 38xx panels. The roles follow the parameter
 * layout these registers have on common panel controllers of this kind;
 * the panel data sheets are not available, so treat the names as labels. */
enum {
    P38_FRAME_RATE_NORMAL   = 0xb1,
    P38_FRAME_RATE_IDLE     = 0xb2,
    P38_FRAME_RATE_PARTIAL  = 0xb3,
    P38_INVERSION           = 0xb4,
    P38_DISPLAY_FUNCTION    = 0xb6,
    P38_POWER_1             = 0xc0,
    P38_POWER_2             = 0xc1,
    P38_POWER_3             = 0xc2,
    P38_POWER_4             = 0xc3,
    P38_POWER_5             = 0xc4,
    P38_VCOM                = 0xc5,
    P38_GAMMA_E0            = 0xe0,     /* six 15-byte gamma tables */
    P38_GAMMA_E1            = 0xe1,
    P38_GAMMA_E2            = 0xe2,
    P38_GAMMA_E3            = 0xe3,
    P38_GAMMA_E4            = 0xe4,
    P38_GAMMA_E5            = 0xe5,
    P38_REG_EA              = 0xea,     /* vendor, meaning unknown */
    P38_REG_EB              = 0xeb,
    P38_REG_F0              = 0xf0,
    P38_REG_F6              = 0xf6,
};

/* Vendor registers of the 48c4 panel. 0xf0 and 0xf1 are written 0x5a
 * before the vendor registers and 0xa5 after them (an access key). */
enum {
    P48_ACCESS_KEY_F0       = 0xf0,
    P48_ACCESS_KEY_F1       = 0xf1,
    P48_REG_B0              = 0xb0,     /* vendor, meaning unknown */
    P48_REG_B1              = 0xb1,
    P48_REG_B2              = 0xb2,
    P48_REG_B8              = 0xb8,
    P48_GAMMA_C0            = 0xc0,     /* six 13-byte gamma tables */
    P48_GAMMA_C1            = 0xc1,
    P48_GAMMA_C2            = 0xc2,
    P48_GAMMA_C3            = 0xc3,
    P48_GAMMA_C4            = 0xc4,
    P48_GAMMA_C5            = 0xc5,
    P48_REG_D0              = 0xd0,
};

/* One command with its parameter bytes; LCD_CMD0 for a command without. */
#define LCD_CMD(cmd, ...) do { \
        static const uint8_t _p[] = { __VA_ARGS__ }; \
        s5l_lcd_seq_cmd((cmd), sizeof(_p), _p); \
    } while (0)
#define LCD_CMD0(cmd)           s5l_lcd_seq_cmd((cmd), 0, NULL)
#define LCD_SLEEP_TICKS(t)      s5l_lcd_seq_sleep(t)    /* ticks of 10 ms */
#define LCD_FILL_WHITE()        s5l_lcd_seq_fill()

/* panel 38b3 init sequence */
static void lcd_38b3_init(void)
{
    LCD_CMD0(DCS_EXIT_SLEEP_MODE);
    LCD_SLEEP_TICKS(12);  /* 120 ms */
    LCD_CMD(DCS_SET_TEAR_ON, 0x00);
    LCD_CMD(DCS_SET_ADDRESS_MODE, 0x00);
    LCD_CMD(DCS_SET_PIXEL_FORMAT, 0x66);  /* 18-bit pixels */
    LCD_CMD(DCS_SET_COLUMN_ADDRESS, 0x00, 0x00, 0x00, 0xef);  /* 0..239 */
    LCD_CMD(DCS_SET_PAGE_ADDRESS, 0x00, 0x00, 0x01, 0x8f);  /* 0..399 */
    LCD_CMD(P38_FRAME_RATE_NORMAL, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_IDLE, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_PARTIAL, 0x11, 0x1b);
    LCD_CMD(P38_INVERSION, 0x02);
    LCD_CMD(P38_DISPLAY_FUNCTION, 0x21, 0x00);
    LCD_CMD(P38_POWER_1, 0x20);
    LCD_CMD(P38_POWER_2, 0x01, 0x0b);
    LCD_CMD(P38_POWER_3, 0x04, 0x03);
    LCD_CMD(P38_POWER_4, 0x04, 0x03);
    LCD_CMD(P38_POWER_5, 0x04, 0x03);
    LCD_CMD(P38_VCOM, 0x33, 0x36);
    LCD_CMD(P38_REG_EA, 0x01);
    LCD_CMD(P38_REG_EB, 0x00);
    LCD_CMD(P38_GAMMA_E0,
            0x0b, 0x13, 0x16, 0x07, 0x0d, 0x10, 0x19, 0x88,
            0x2a, 0x0e, 0x21, 0x28, 0x1d, 0x1f, 0x21);
    LCD_CMD(P38_GAMMA_E1,
            0x1e, 0x20, 0x22, 0x07, 0x0e, 0x11, 0x15, 0x77,
            0x26, 0x0f, 0x22, 0x28, 0x29, 0x2c, 0x34);
    LCD_CMD(P38_GAMMA_E2,
            0x0b, 0x18, 0x1c, 0x06, 0x0c, 0x0f, 0x19, 0x79,
            0x29, 0x0e, 0x22, 0x2a, 0x1c, 0x1f, 0x21);
    LCD_CMD(P38_GAMMA_E3,
            0x1e, 0x20, 0x23, 0x05, 0x0d, 0x11, 0x16, 0x68,
            0x26, 0x10, 0x23, 0x29, 0x23, 0x27, 0x34);
    LCD_CMD(P38_GAMMA_E4,
            0x0b, 0x14, 0x17, 0x06, 0x0c, 0x10, 0x15, 0x78,
            0x25, 0x0b, 0x1d, 0x25, 0x1a, 0x1c, 0x21);
    LCD_CMD(P38_GAMMA_E5,
            0x1e, 0x23, 0x25, 0x0a, 0x12, 0x14, 0x1a, 0x78,
            0x2a, 0x0f, 0x23, 0x29, 0x28, 0x2b, 0x34);
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_ENTER_NORMAL_MODE);
    LCD_CMD0(DCS_SET_DISPLAY_ON);
}

/* panel 38b3 sleep sequence: the iPod OS's runtime table (28, 10, 50 ms). The bootloader's shutdown table
 * (28, 50 ms, 10, 120 ms) is the longer variant; Rockbox sleeps and wakes
 * the panel at runtime like the OS does. The 38e6 panel shares it. */
static void lcd_38b3_sleep(void)
{
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_SET_DISPLAY_OFF);
    LCD_CMD0(DCS_ENTER_SLEEP_MODE);
    LCD_SLEEP_TICKS(5);  /* 50 ms */
}

/* panel 38c4 init sequence */
static void lcd_38c4_init(void)
{
    LCD_CMD0(DCS_EXIT_SLEEP_MODE);
    LCD_SLEEP_TICKS(12);  /* 120 ms */
    LCD_CMD(DCS_SET_ADDRESS_MODE, 0x00);
    LCD_CMD(DCS_SET_PIXEL_FORMAT, 0x66);  /* 18-bit pixels */
    LCD_CMD(DCS_SET_COLUMN_ADDRESS, 0x00, 0x00, 0x00, 0xef);  /* 0..239 */
    LCD_CMD(DCS_SET_PAGE_ADDRESS, 0x00, 0x00, 0x01, 0x8f);  /* 0..399 */
    LCD_CMD(DCS_SET_TEAR_ON, 0x00);
    LCD_CMD(P38_FRAME_RATE_NORMAL, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_IDLE, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_PARTIAL, 0x11, 0x1b);
    LCD_CMD(P38_INVERSION, 0x02);
    LCD_CMD(P38_DISPLAY_FUNCTION, 0x01, 0x02);
    LCD_CMD(P38_POWER_1, 0x00);
    LCD_CMD(P38_POWER_2, 0x04, 0x0b);
    LCD_CMD(P38_POWER_3, 0x04, 0x03);
    LCD_CMD(P38_POWER_4, 0x02, 0x05);
    LCD_CMD(P38_POWER_5, 0x02, 0x04);
    LCD_CMD(P38_VCOM, 0x24, 0x24);
    LCD_CMD(P38_REG_EA, 0x01);
    LCD_CMD(P38_GAMMA_E0,
            0x1d, 0x2b, 0x2e, 0x08, 0x12, 0x13, 0x2b, 0x9b,
            0x35, 0x0c, 0x1c, 0x25, 0x24, 0x25, 0x2a);
    LCD_CMD(P38_GAMMA_E1,
            0x00, 0x1f, 0x23, 0x09, 0x12, 0x13, 0x1c, 0x7a,
            0x2d, 0x0d, 0x1f, 0x29, 0x2c, 0x2d, 0x33);
    LCD_CMD(P38_GAMMA_E2,
            0x1d, 0x2b, 0x2f, 0x08, 0x12, 0x12, 0x2a, 0xab,
            0x34, 0x0e, 0x20, 0x25, 0x22, 0x23, 0x2a);
    LCD_CMD(P38_GAMMA_E3,
            0x00, 0x21, 0x25, 0x09, 0x0e, 0x11, 0x1d, 0x79,
            0x2e, 0x0e, 0x1f, 0x29, 0x2c, 0x2d, 0x33);
    LCD_CMD(P38_GAMMA_E4,
            0x23, 0x2f, 0x31, 0x09, 0x13, 0x14, 0x2b, 0x9b,
            0x33, 0x0b, 0x1c, 0x24, 0x24, 0x25, 0x2a);
    LCD_CMD(P38_GAMMA_E5,
            0x00, 0x1f, 0x23, 0x0a, 0x11, 0x13, 0x1e, 0x79,
            0x2d, 0x11, 0x22, 0x2c, 0x24, 0x25, 0x25);
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_ENTER_NORMAL_MODE);
    LCD_CMD0(DCS_SET_DISPLAY_ON);
}

/* panel 38c4 sleep sequence */
static void lcd_38c4_sleep(void)
{
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_SET_DISPLAY_OFF);
    LCD_CMD0(DCS_ENTER_SLEEP_MODE);
    LCD_SLEEP_TICKS(12);  /* 120 ms */
}

/* panel 38e6 init sequence */
static void lcd_38e6_init(void)
{
    LCD_CMD0(DCS_EXIT_SLEEP_MODE);
    LCD_SLEEP_TICKS(12);  /* 120 ms */
    LCD_CMD(DCS_SET_TEAR_ON, 0x00);
    LCD_CMD(DCS_SET_ADDRESS_MODE, 0x00);
    LCD_CMD(DCS_SET_PIXEL_FORMAT, 0x66);  /* 18-bit pixels */
    LCD_CMD(DCS_SET_COLUMN_ADDRESS, 0x00, 0x00, 0x00, 0xef);  /* 0..239 */
    LCD_CMD(DCS_SET_PAGE_ADDRESS, 0x00, 0x00, 0x01, 0x8f);  /* 0..399 */
    LCD_CMD(P38_FRAME_RATE_NORMAL, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_IDLE, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_PARTIAL, 0x11, 0x1b);
    LCD_CMD(P38_INVERSION, 0x02);
    LCD_CMD(P38_DISPLAY_FUNCTION, 0x21, 0x00);
    LCD_CMD(P38_POWER_1, 0x20);
    LCD_CMD(P38_POWER_2, 0x01, 0x0b);
    LCD_CMD(P38_POWER_3, 0x04, 0x03);
    LCD_CMD(P38_POWER_4, 0x04, 0x03);
    LCD_CMD(P38_POWER_5, 0x04, 0x03);
    LCD_CMD(P38_VCOM, 0x33, 0x36);
    LCD_CMD(P38_REG_EA, 0x01);
    LCD_CMD(P38_REG_EB, 0x00);
    LCD_CMD(P38_GAMMA_E0,
            0x0e, 0x14, 0x19, 0x06, 0x0d, 0x11, 0x1a, 0x8a,
            0x2b, 0x0e, 0x22, 0x27, 0x1e, 0x20, 0x22);
    LCD_CMD(P38_GAMMA_E1,
            0x1d, 0x1f, 0x21, 0x08, 0x0d, 0x11, 0x14, 0x57,
            0x25, 0x0e, 0x22, 0x29, 0x26, 0x2b, 0x31);
    LCD_CMD(P38_GAMMA_E2,
            0x0e, 0x1b, 0x1f, 0x05, 0x0c, 0x10, 0x1b, 0x89,
            0x2a, 0x0e, 0x21, 0x27, 0x1e, 0x20, 0x22);
    LCD_CMD(P38_GAMMA_E3,
            0x1d, 0x1f, 0x21, 0x08, 0x0e, 0x11, 0x15, 0x67,
            0x24, 0x0f, 0x23, 0x2a, 0x20, 0x24, 0x31);
    LCD_CMD(P38_GAMMA_E4,
            0x0e, 0x18, 0x1b, 0x05, 0x0c, 0x10, 0x17, 0x89,
            0x26, 0x0d, 0x21, 0x27, 0x1a, 0x1d, 0x22);
    LCD_CMD(P38_GAMMA_E5,
            0x1d, 0x22, 0x25, 0x08, 0x0e, 0x12, 0x19, 0x67,
            0x28, 0x0f, 0x23, 0x2a, 0x24, 0x27, 0x31);
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_ENTER_NORMAL_MODE);
    LCD_CMD0(DCS_SET_DISPLAY_ON);
}

/* panel 38e6 sleep sequence: the OS has none of its own and runs the 38b3
 * table (it reuses the bytes after the 38b3 init table) */
#define lcd_38e6_sleep lcd_38b3_sleep

/* panel 38f7 init sequence */
static void lcd_38f7_init(void)
{
    LCD_CMD0(DCS_EXIT_SLEEP_MODE);
    LCD_SLEEP_TICKS(12);  /* 120 ms */
    LCD_CMD(DCS_SET_TEAR_ON, 0x00);
    LCD_CMD(DCS_SET_ADDRESS_MODE, 0x00);
    LCD_CMD(DCS_SET_PIXEL_FORMAT, 0x66);  /* 18-bit pixels */
    LCD_CMD(DCS_SET_COLUMN_ADDRESS, 0x00, 0x00, 0x00, 0xef);  /* 0..239 */
    LCD_CMD(DCS_SET_PAGE_ADDRESS, 0x00, 0x00, 0x01, 0x77);  /* 0..375 */
    LCD_CMD(P38_FRAME_RATE_NORMAL, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_IDLE, 0x11, 0x1b);
    LCD_CMD(P38_FRAME_RATE_PARTIAL, 0x11, 0x1b);
    LCD_CMD(P38_INVERSION, 0x02);
    LCD_CMD(P38_DISPLAY_FUNCTION, 0x01, 0x02);
    LCD_CMD(P38_POWER_1, 0x24);
    LCD_CMD(P38_POWER_2, 0x02, 0x00);
    LCD_CMD(P38_POWER_3, 0x05, 0x01);
    LCD_CMD(P38_POWER_4, 0x02, 0x05);
    LCD_CMD(P38_POWER_5, 0x02, 0x04);
    LCD_CMD(P38_VCOM, 0x14, 0x2e);
    LCD_CMD(P38_REG_EA, 0x01);
    LCD_CMD(P38_GAMMA_E0,
            0x27, 0x2b, 0x2e, 0x06, 0x0d, 0x11, 0x28, 0x7b,
            0x35, 0x0c, 0x20, 0x26, 0x25, 0x28, 0x3c);
    LCD_CMD(P38_GAMMA_E1,
            0x08, 0x21, 0x26, 0x09, 0x0f, 0x12, 0x1f, 0x38,
            0x31, 0x0d, 0x23, 0x29, 0x2c, 0x2f, 0x33);
    LCD_CMD(P38_GAMMA_E2,
            0x27, 0x2c, 0x2f, 0x07, 0x0e, 0x11, 0x29, 0x7a,
            0x35, 0x0c, 0x20, 0x26, 0x24, 0x29, 0x3c);
    LCD_CMD(P38_GAMMA_E3,
            0x08, 0x20, 0x26, 0x09, 0x0f, 0x12, 0x1f, 0x48,
            0x30, 0x0d, 0x22, 0x28, 0x2b, 0x2e, 0x33);
    LCD_CMD(P38_GAMMA_E4,
            0x1f, 0x24, 0x27, 0x08, 0x0f, 0x12, 0x25, 0x7b,
            0x32, 0x0c, 0x20, 0x26, 0x20, 0x25, 0x3c);
    LCD_CMD(P38_GAMMA_E5,
            0x08, 0x24, 0x2b, 0x09, 0x0f, 0x12, 0x22, 0x38,
            0x35, 0x0c, 0x21, 0x27, 0x33, 0x36, 0x3b);
    LCD_CMD(P38_REG_F0, 0xaa, 0x55, 0x25);
    LCD_CMD(P38_REG_F6, 0x7f, 0x8a, 0x34, 0x00, 0x04, 0x26, 0x07);
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_ENTER_NORMAL_MODE);
    LCD_CMD0(DCS_SET_DISPLAY_ON);
}

/* panel 38f7 sleep sequence */
static void lcd_38f7_sleep(void)
{
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_SET_DISPLAY_OFF);
    LCD_CMD(P38_REG_F6, 0x7f, 0x8a, 0x34, 0x00, 0x04, 0x26, 0x00);
    LCD_CMD0(DCS_ENTER_SLEEP_MODE);
}

/* panel 48c4 init sequence */
static void lcd_48c4_init(void)
{
    LCD_CMD0(DCS_EXIT_SLEEP_MODE);
    LCD_SLEEP_TICKS(12);  /* 120 ms */
    LCD_CMD(P48_ACCESS_KEY_F0, 0x5a);
    LCD_CMD(P48_ACCESS_KEY_F1, 0x5a);
    LCD_CMD(P48_REG_B0,
            0x2a, 0x2a, 0x21, 0x21, 0x0a, 0x0a, 0x0a, 0x0a,
            0x0a, 0x0a, 0x0a, 0x0a, 0xaf, 0x30, 0x00, 0x01,
            0x02);
    LCD_CMD(P48_REG_B1, 0xa0, 0x81, 0x18, 0x2a, 0x7f, 0x1a, 0x33, 0x5e);
    LCD_CMD(P48_REG_B2, 0x00, 0x01, 0x03, 0x03, 0x0a, 0x0a);
    LCD_CMD(P48_REG_B8, 0x48, 0x00, 0x00);
    LCD_CMD(P48_GAMMA_C0,
            0x19, 0x11, 0x17, 0x21, 0x30, 0x39, 0x40, 0x4a,
            0x4e, 0x4a, 0x4b, 0x51, 0x36);
    LCD_CMD(P48_GAMMA_C1,
            0x08, 0x00, 0x03, 0x06, 0x0f, 0x15, 0x17, 0x1f,
            0x26, 0x24, 0x26, 0x2d, 0x15);
    LCD_CMD(P48_GAMMA_C2,
            0x17, 0x11, 0x1b, 0x27, 0x33, 0x3b, 0x40, 0x4a,
            0x4e, 0x4a, 0x4b, 0x4f, 0x33);
    LCD_CMD(P48_GAMMA_C3,
            0x07, 0x00, 0x06, 0x09, 0x11, 0x16, 0x18, 0x1f,
            0x26, 0x25, 0x28, 0x2c, 0x13);
    LCD_CMD(P48_GAMMA_C4,
            0x1c, 0x12, 0x19, 0x22, 0x30, 0x37, 0x3c, 0x45,
            0x4a, 0x47, 0x4a, 0x51, 0x36);
    LCD_CMD(P48_GAMMA_C5,
            0x0e, 0x00, 0x01, 0x02, 0x08, 0x0b, 0x0c, 0x14,
            0x1c, 0x1c, 0x21, 0x29, 0x12);
    LCD_CMD(DCS_SET_PIXEL_FORMAT, 0x06);  /* 18-bit pixels */
    LCD_CMD(P48_REG_D0, 0x12);
    LCD_CMD(DCS_SET_COLUMN_ADDRESS, 0x00, 0x00, 0x00, 0xef);  /* 0..239 */
    LCD_CMD(DCS_SET_PAGE_ADDRESS, 0x00, 0x00, 0x01, 0x77);  /* 0..375 */
    LCD_CMD(DCS_SET_TEAR_ON, 0x00);
    LCD_CMD(P48_ACCESS_KEY_F0, 0xa5);
    LCD_CMD(P48_ACCESS_KEY_F1, 0xa5);
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_ENTER_NORMAL_MODE);
    LCD_CMD0(DCS_SET_DISPLAY_ON);
}

/* panel 48c4 sleep sequence */
static void lcd_48c4_sleep(void)
{
    LCD_FILL_WHITE();
    LCD_CMD0(DCS_SET_DISPLAY_OFF);
    LCD_CMD0(DCS_ENTER_SLEEP_MODE);
    LCD_SLEEP_TICKS(12);  /* 120 ms */
}

/* An unidentified panel is left alone */
static void lcd_unknown_seq(void)
{
    /* nothing to send */
}

/* Supported LCD types */
enum {
    LCD_TYPE_UNKNOWN = -1,
    LCD_TYPE_38B3 = 0,
    LCD_TYPE_38C4,
    LCD_TYPE_38E6,
    LCD_TYPE_38F7,
    LCD_TYPE_48C4,
    LCD_TYPE_NONE,          /* identification failed */
    N_LCD_TYPES
};

#if defined(HAVE_LCD_SLEEP) || defined(HAVE_LCD_SHUTDOWN)
#define SEQ_SLEEP(s)    .seq_sleep = (void*) (s),
#else
#define SEQ_SLEEP(s)
#endif
#ifdef HAVE_LCD_SLEEP
#define SEQ_AWAKE(s)    .seq_awake = (void*) (s),
#else
#define SEQ_AWAKE(s)
#endif
#ifdef BOOTLOADER
#define SEQ_INIT(s)     .seq_init = (void*) (s),
#else
#define SEQ_INIT(s)
#endif

#define LCD_INFO(type, init, sleep)     [type] = {         .lcd_type  = type,         .mpuiface  = LCD_MPUIFACE_SERIAL,         SEQ_SLEEP(sleep) SEQ_AWAKE(init) SEQ_INIT(init)     }

static struct lcd_info_rec lcd_info_list[] =
{
    LCD_INFO(LCD_TYPE_38B3, lcd_38b3_init, lcd_38b3_sleep),
    LCD_INFO(LCD_TYPE_38C4, lcd_38c4_init, lcd_38c4_sleep),
    LCD_INFO(LCD_TYPE_38E6, lcd_38e6_init, lcd_38e6_sleep),
    LCD_INFO(LCD_TYPE_38F7, lcd_38f7_init, lcd_38f7_sleep),
    LCD_INFO(LCD_TYPE_48C4, lcd_48c4_init, lcd_48c4_sleep),
    LCD_INFO(LCD_TYPE_NONE, lcd_unknown_seq, lcd_unknown_seq),
};

uint8_t lcd_id[4];

/* iPod OS panel descriptors backlight
 * calibration {0 %, 40 %, 100 %}: 38c4 and 48c4 {0x93, 0xb4, 0xe3}, the
 * others {0x93, 0xc0, 0xed}. An unidentified panel gets the latter. */
void lcd_target_backlight_points(unsigned char points[3])
{
    extern int lcd_type;
    bool c4 = lcd_type == LCD_TYPE_38C4 || lcd_type == LCD_TYPE_48C4;
    points[0] = 0x93;
    points[1] = c4 ? 0xb4 : 0xc0;
    points[2] = c4 ? 0xe3 : 0xed;
}

struct lcd_info_rec* lcd_target_get_info(void)
{
    int type = LCD_TYPE_UNKNOWN;
    int retry = 5;

    while (retry-- && type == LCD_TYPE_UNKNOWN)
    {
        lcd_read_display_id(LCD_MPUIFACE_SERIAL, &lcd_id[0]);

        if (lcd_id[1] == 0x38) {
            if      (lcd_id[2] == 0xb3) type = LCD_TYPE_38B3;
            else if (lcd_id[2] == 0xc4) type = LCD_TYPE_38C4;
            else if (lcd_id[2] == 0xe6) type = LCD_TYPE_38E6;
            else if (lcd_id[2] == 0xf7) type = LCD_TYPE_38F7;
        }
        else if (lcd_id[1] == 0x48 && lcd_id[2] == 0xc4)
            type = LCD_TYPE_48C4;
    }

    return type == LCD_TYPE_UNKNOWN ? NULL : &lcd_info_list[type];
}
