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

/* Video-layer compositor for NV12 sources of any supported size, from
 * the iPod OS display configuration and register sequence and its fit/scale
 * routine (fit mode 2, rotated layer, 240x376 panel). The LCD driver owns transfer scheduling
 * and the panel mutex. */
#include "config.h"
#include "system.h"
#include "clocking-s5l8702.h"
#include "nano5g-video.h"
#include "video-display-nano5g.h"
#include "video-display-tables.h"
#include "video-display-filters.h"
#define REG(a) (*(volatile uint32_t *)(a))
#define C(o) REG(0x38900000u+(o))
#define E(o) REG(0x38901b00u+(o))
#define L(o) REG(0x38300000u+(o))
static bool calibrated;
static unsigned calibrated_panel;
static uint32_t saved_gate, saved_lcd[4], saved_priority[9];
static const uint8_t lcd_offsets[]={0x70,0x74,0x78,0x80};
static const uint8_t priority_offsets[] = {0,4,8,12,16,20,24,28,60};

void n5video_invalidate(void) { calibrated=false; }
static void calibrate(unsigned panel)
{
    uint32_t base=C(0x408)&~0x1f0ffu;
    for(unsigned i=0;i<225;i++) {
        C(0x408)=base|i|0x17000;C(0x40c)=gamma_initial[i];
    }
    for(unsigned i=0;i<256;i++) for(unsigned bank=0x11;bank<=0x13;bank++) {
        C(0x408)=base|i|(bank<<12);C(0x40c)=gamma_common[i];
    }
    const uint32_t *r,*g,*b;
    if(panel==0xc4) {r=gamma_c4_0;g=gamma_c4_1;b=gamma_c4_2;}
    else if(panel==0xb3) {r=gamma_b3_0;g=gamma_b3_1;b=gamma_b3_2;}
    else {r=gamma_other_0;g=gamma_other_1;b=gamma_other_2;}
    for(unsigned i=0;i<256;i++) {
        C(0x408)=base|i|0x14000;C(0x40c)=r[i];
        C(0x408)=base|i|0x15000;C(0x40c)=g[i];
        C(0x408)=base|i|0x16000;C(0x40c)=b[i];
    }
    calibrated_panel=panel;calibrated=true;
}
/* Phase-filter set from a 16.16 sample step. The
 * unsigned range tests keep the original wraparound; x and y differ only in
 * their maximum step. */
static unsigned filter_set(uint32_t step,bool horizontal,unsigned *chroma)
{
    if((int32_t)step>(horizontal ? 0x80000 : 0x40000) ||
       (horizontal && step+0xfffbffffu<=0x3ffffu) || step+0xfffd5555u<=0x15555u) {
        *chroma=3;return 1;
    }
    if(step+0xfffdffffu<=0xaaa9u) {*chroma=5;return 2;}
    *chroma=7;
    if(step+0xfffe6666u<=0x6666u) return 3;
    if(step+~0x15555u<=0x4443u) return 4;
    if(step+0xfffedb6du<=0x30c2u) return 5;
    if(step+0xfffeffffu<=0x2491u) return 6;
    return 7;
}
/* The iPod OS fit for a rotated layer fitted (mode 2, square pixels) into the
 * 240x376 panel: steps, output size and centring. 640x480 gives steps
 * 0x20000, output 240x320 at y 28, the camera configuration. Non-square
 * pixels run the same fit on the display width w*sar (16.16), then the
 * horizontal step is divided by the aspect ratio; square pixels give the
 * original arithmetic exactly. */
static bool square_pixels(unsigned sn,unsigned sd) { return !sn || !sd || sn==sd; }
static void geometry(unsigned w,unsigned h,unsigned sn,unsigned sd,uint32_t *sx,uint32_t *sy,
                     uint32_t *aw,uint32_t *ah,uint32_t *ox,uint32_t *oy)
{
    bool square=square_pixels(sn,sd);
    uint32_t ew=square ? w<<16 : (uint32_t)(((uint64_t)w*sn<<16)/sd);
    uint32_t x=ew/LCD_HEIGHT,y=(h<<16)/LCD_WIDTH;
    if(!x) x=0x10000;
    if(!y) y=0x10000;
    *aw=LCD_WIDTH;*ah=LCD_HEIGHT;
    if(x==y) {*sx=x;*sy=y;}
    else if((int32_t)x<(int32_t)y) {*ah=ew/y;*sx=y;*sy=y;}
    else {*aw=(h<<16)/x;*sx=x;*sy=x;}
    if(!square) *sx=(uint32_t)((uint64_t)*sx*sd/sn);
    *ox=(int32_t)*aw<LCD_WIDTH ? (LCD_WIDTH-*aw)/2 : 0;
    *oy=(int32_t)*ah<LCD_HEIGHT ? (LCD_HEIGHT-*ah)/2 : 0;
}
bool n5video_supported(unsigned w,unsigned h,unsigned sn,unsigned sd)
{
    if(!w || !h || (w&7) || (h&1) || w>N5VIDEO_MAX_WIDTH || h>N5VIDEO_MAX_HEIGHT) return false;
    if(!square_pixels(sn,sd) && (sn>4u*sd || sd>4u*sn || sn>0xffff || sd>0xffff)) return false;
    uint32_t sx,sy,aw,ah,ox,oy;
    geometry(w,h,sn,sd,&sx,&sy,&aw,&ah,&ox,&oy);
    /* the step limits of the original fit routine */
    return sx<=0x80000 && sy<=0x40000;
}
static bool sdram_plane(uintptr_t address,unsigned bytes)
{
    return address>=0x08000000u && address<=0x0c000000u-bytes;
}
/* Lines the layer scans for a placed picture: a vertical step beyond the
 * filter tables (4:1) is reached by reading every second line (twice the
 * pitch, half the lines), which both planes allow alike. */
static unsigned placed_lines(unsigned vh,const struct n5video_placement *pl)
{
    return pl->w && (vh<<16)/pl->w>0x40000 ? vh>>1 : vh;
}
/* Steps and output rectangle for a caller-chosen panel rectangle: the
 * visible picture of vw x vl lines is scaled to exactly the rectangle,
 * whatever its aspect. Same arithmetic as geometry(), whose centred fit is
 * one such rectangle. */
static bool placed_geometry(unsigned vw,unsigned vl,const struct n5video_placement *pl,
                            uint32_t *sx,uint32_t *sy,uint32_t *aw,uint32_t *ah,
                            uint32_t *ox,uint32_t *oy)
{
    if(!pl->w || !pl->h || (pl->w&1) || (pl->h&1) || pl->x>LCD_WIDTH ||
       pl->w>LCD_WIDTH-pl->x || pl->y>LCD_HEIGHT || pl->h>LCD_HEIGHT-pl->y) return false;
    *aw=pl->w;*ah=pl->h;*ox=pl->x;*oy=pl->y;
    *sx=(vw<<16)/pl->h;*sy=(vl<<16)/pl->w;
    if(!*sx) *sx=0x10000;
    if(!*sy) *sy=0x10000;
    return *sx<=0x80000 && *sy<=0x40000;
}
bool n5video_placed_supported(unsigned vw,unsigned vh,const struct n5video_placement *pl)
{
    uint32_t sx,sy,aw,ah,ox,oy;
    return vw && vh && vw<=8191 && vh<=8191 &&
           placed_geometry(vw,placed_lines(vh,pl),pl,&sx,&sy,&aw,&ah,&ox,&oy);
}
static bool prepare_planes(const uint8_t *luma,const uint8_t *chroma,unsigned pitch,
                           unsigned w,unsigned h,unsigned sn,unsigned sd,unsigned panel,
                           const struct n5video_placement *pl)
{
    uintptr_t address=(uintptr_t)luma&0x7fffffffu,caddress=(uintptr_t)chroma&0x7fffffffu;
    /* A placed picture is the visible part of a coded one, its planes
     * starting at the visible corner. The layer starts its lines on 16
     * (luma) and 8 (chroma) byte boundaries and scans whole groups of 8
     * columns and line pairs; it starts at the aligned address, skips the
     * first columns by its source origin and shows only the visible
     * rectangle. Planes may also sit at the cached alias. */
    unsigned vw=w,vh=h,shift=0,rpitch=pitch;
    if(pl) {
        if(address>=0x48000000u && address<0x4c000000u) address-=0x40000000u;
        if(caddress>=0x48000000u && caddress<0x4c000000u) caddress-=0x40000000u;
        if(!pl->surface_only) {
            shift=address&15;
            /* chroma pairs: the same columns, whole pairs only */
            if((shift&1) || ((caddress-shift)&7)) return false;
            address-=shift;caddress-=shift;
            h=placed_lines(vh,pl);
            if(h!=vh) rpitch=2*pitch;
            w=(shift+vw+7)&~7u;h=(h+1)&~1u;
        } else {
            /* no picture is read: planes and steps stand in at the rectangle's size */
            address=caddress=(uintptr_t)pl->surface&0x7fffffffu;
            vw=pl->h;vh=pl->w;w=8;h=2;
        }
    }
    /* The layer takes the line pitch separately from the source size: it
     * reads w bytes of every pitch-byte line of both planes. */
    if(!(pl ? n5video_placed_supported(vw,vh,pl) : n5video_supported(w,h,sn,sd)) || rpitch<(pl && !pl->surface_only ? shift+vw : w) ||
       rpitch>8191 || (rpitch&7)) return false;
    const unsigned ybytes=rpitch*(h-1)+w,cbytes=rpitch*(h/2-1)+w;
    /* luma 32-byte aligned as before; chroma follows packed luma at any
     * supported size, so only its line alignment is required */
    if((address&(pl ? 15 : 31)) || (caddress&7) || !sdram_plane(address,ybytes) || !sdram_plane(caddress,cbytes))
        return false;
    /* Publish the owned source before enabling or programming a DMA reader,
     * including any compositor prefetch before the LCD transfer trigger. */
    if(pl && pl->surface_only) {}
    else if(rpitch==pitch && caddress==address+pitch*h) commit_dcache_range(luma,pitch*h+cbytes); /* packed */
    else {commit_dcache_range((uint8_t *)luma-shift,ybytes);commit_dcache_range((uint8_t *)chroma-shift,cbytes);}
    saved_gate=REG(0x3c500068)&0x200;
    for(unsigned i=0;i<4;i++) saved_lcd[i]=L(lcd_offsets[i]);
    static const uint32_t priority[]={0,0x200000,0x200000,0x200000,0x100000,0,0,0,0x200000};
    C(0x3c)=(C(0x3c)&0xfffff000u)|0x120;
    C(0x5c)=(C(0x5c)&0xfffff000u)|0x120;
    for(unsigned i=0;i<9;i++) {
        uint32_t a=0x3d700080u+priority_offsets[i];
        saved_priority[i]=REG(a)&0x300000;
        REG(a)=(REG(a)&~0x300000u)|priority[i];
    }
    /* Clock gate: PWRCON(3) bit 9, gate 105. */
    clockgate_enable(105,true);
    (void)E(0x10);E(0x10)&=~1u;C(0)&=~1u;
    if(!calibrated || calibrated_panel!=panel) calibrate(panel);
    C(0x400)|=1;
    C(0x300)=(C(0x300)&~0x33330001u)|0x81110001u;
    C(0x304)=0x080808;C(0)|=0x80;
    C(4)&=~2u;C(4)&=~0x100u;
    E(0x10)|=0x10080;E(0x14)=2;E(0x1c)=2;
    E(0x20)=0x10110;E(0x24)=(239u<<16)|375;E(0x18)=0;
    C(0)|=1;
    L(0x78)=0x000a000a;
    C(0x114)=(((C(0x114)&0xf000ffffu)+0x200000)&0xfffff000u)|0x20;
    /* rotation select: 3 for the fitted picture, a placed one 1 or 3 by side */
    const unsigned rotation=pl && !pl->mirrored ? 1 : 3;
    C(0x118)=(C(0x118)&~4u)|rotation;
    L(0x74)=(240u<<16)|376;L(0x70)=1;
    /* The iPod OS display config: format ff, orientation 1, luma and interleaved
     * chroma with paired-line addresses (line and line + pitch). Preserve queued
     * frames in caller-owned RAM; never keep their pointers. */
    C(4)&=~0x10u;C(4)&=~0x20u;
    C(0x11c)=address;C(0x124)=address+rpitch;
    C(0x120)=caddress;C(0x128)=caddress+rpitch;
    C(4)|=8;
    C(0x2e0)=(rpitch<<17)|(C(0x2e0)&0xc000ffffu);
    C(0x2e4)=(rpitch<<17)|(C(0x2e4)&0xc000ffffu);
    C(0x118)=(C(0x118)&~3u)|rotation;
    C(0x14)=(C(0x14)&0xfffeff00u)|0xff;
    C(0x130)=shift<<16;C(0x134)=(w<<16)|h;
    uint32_t sx,sy,aw,ah,ox,oy;
    if(pl) placed_geometry(vw,placed_lines(vh,pl),pl,&sx,&sy,&aw,&ah,&ox,&oy);
    else geometry(w,h,sn,sd,&sx,&sy,&aw,&ah,&ox,&oy);
    /* 118 bit 2 is clear: wide bank for x, narrow banks for y and chroma */
    unsigned xc,yc,xf=filter_set(sx,true,&xc),yf=filter_set(sy,false,&yc);
    /* sets 1..7 (see video-display-filters.h) */
    for(unsigned i=0;i<36;i++) C(0x140+4*i)=filter_wide[36*(xf-1)+i];
    for(unsigned i=0;i<18;i++) C(0x220+4*i)=filter_narrow[18*(xc-1)+i];
    for(unsigned i=0;i<18;i++) C(0x1d0+4*i)=filter_narrow[18*(yf-1)+i];
    for(unsigned i=0;i<18;i++) C(0x270+4*i)=filter_narrow[18*(yc-1)+i];
    C(0x2c0)=sx&0xfffffu;C(0x2c4)=sy&0xfffffu;
    C(0x13c)=((aw&0xfffu)<<16)|(ah&0xfffu);C(0x138)=(ox<<16)|oy;
    C(0x10)=0x231;C(0x64)=0;C(0x68)=0;C(0x6c)=0;
    if(pl && pl->surface) {
        /* RGB window 0 above the picture: a landscape ARGB8888 surface, turned
         * with the picture (bit 22) and mirrored with its flip (bit 23), with
         * per-pixel alpha and global alpha 255, stride in pixels. A surface
         * only (the picture already scaled into it) shows the window alone. */
        C(0x20)=0x00600000u|(pl->surface_only ? 0 : 1u<<16)|(pl->mirrored ? 1u<<23 : 0)|(7u<<8)|255;
        C(0x24)=(uintptr_t)pl->surface&0x7fffffffu;
        C(0x28)=LCD_HEIGHT;C(0x2c)=0;
        C(0x30)=((uint32_t)LCD_HEIGHT<<16)|LCD_WIDTH;C(0x34)=0;
        C(4)=(C(4)&~0x8u)|(pl->surface_only ? 0 : 8)|0x10;
    }
    return true;
}
bool n5video_prepare_planes(const uint8_t *luma,const uint8_t *chroma,unsigned pitch,
                            unsigned w,unsigned h,unsigned sn,unsigned sd,unsigned panel)
{
    return prepare_planes(luma,chroma,pitch,w,h,sn,sd,panel,NULL);
}
bool n5video_prepare_placed(const uint8_t *luma,const uint8_t *chroma,unsigned pitch,
                            unsigned w,unsigned h,const struct n5video_placement *pl,unsigned panel)
{
    return prepare_planes(luma,chroma,pitch,w,h,1,1,panel,pl);
}
void n5video_finish(bool complete)
{
    /* Relinquish the composed LCD input before ordinary framebuffer DMA,
     * sleep or plugin unload. Preserve other clients' SDRAM priority bits. */
    C(4)&=~0x38u;C(0)&=~1u;
    for(unsigned i=0;i<4;i++) L(lcd_offsets[i])=saved_lcd[i];
    for(unsigned i=0;i<9;i++) {
        uint32_t a=0x3d700080u+priority_offsets[i];
        REG(a)=(REG(a)&~0x300000u)|saved_priority[i];
    }
    clockgate_enable(105,!saved_gate);
    if(!complete) n5video_invalidate();
}
