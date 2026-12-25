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

#include "plugin.h"
#include "lib/helper.h"
#include "lib/media_clock.h"

/* Viewer for the Photo recorder's NV12 320x240/10fps AVI, with optional
 * mono 22050 Hz PCM. Other AVI codecs/layouts are explicitly rejected.
 * Separate cursors keep audio prefetched without buffering a whole clip. */
#define W 320
#define H 240
#define FPS 10
#define RATE 22050
#define FRAME_BYTES (W * H * 3 / 2)
#define SLOTS 16
#define SLOT_BYTES 4096
#define CHAN PCM_MIXER_CHAN_PLAYBACK

static struct {
    int video_fd, audio_fd;
    uint32_t end, video_pos, audio_pos;
    uint8_t *frame, *u, *v, *pcm;
    unsigned sizes[SLOTS];
    volatile unsigned produced, consumed;
    volatile bool in_flight, eof, underrun;
    volatile uint32_t pcm_samples, pcm_stamp, pcm_pending;
    struct media_clock clock;
    bool audio;
} player;

static uint32_t le32(const uint8_t *p)
{ return p[0] | (uint32_t)p[1]<<8 | (uint32_t)p[2]<<16 | (uint32_t)p[3]<<24; }
static unsigned le16(const uint8_t *p) { return p[0] | (unsigned)p[1]<<8; }

static bool read_all(int fd, void *buffer, size_t bytes)
{
    uint8_t *p = buffer;
    while (bytes) {
        ssize_t n = rb->read(fd, p, bytes);
        if (n <= 0) return false;
        p += n; bytes -= n;
    }
    return true;
}

static bool read_header(void)
{
    uint8_t h[324];
    int fd = player.video_fd;
    off_t size = rb->ffilesize(fd);
    if (size < 224 || !read_all(fd, h, 224)) return false;
    if (rb->memcmp(h, "RIFF", 4) || rb->memcmp(h+8, "AVI LIST", 8) ||
        rb->memcmp(h+20, "hdrlavih", 8) || le32(h+28)!=56 ||
        le32(h+32)!=1000000/FPS || le32(h+64)!=W || le32(h+68)!=H ||
        rb->memcmp(h+88, "LIST", 4) || le32(h+92)!=116 ||
        rb->memcmp(h+96, "strlstrh", 8) || le32(h+104)!=56 ||
        rb->memcmp(h+108, "vidsNV12", 8) || le32(h+128)!=1 || le32(h+132)!=FPS ||
        rb->memcmp(h+164, "strf", 4) || le32(h+168)!=40 ||
        le32(h+176)!=W || le32(h+180)!=H || le16(h+186)!=12 ||
        rb->memcmp(h+188, "NV12", 4)) return false;
    unsigned streams = le32(h+56);
    if (streams != 1 && streams != 2) return false;
    player.audio = streams == 2;
    unsigned p = 212;
    if (player.audio) {
        if (!read_all(fd, h+224, 100)) return false;
        if (rb->memcmp(h+p, "LIST", 4) || le32(h+p+4)!=92 ||
            rb->memcmp(h+p+8, "strlstrh", 8) || le32(h+p+16)!=56 ||
            rb->memcmp(h+p+20, "auds", 4) ||
            rb->memcmp(h+p+76, "strf", 4) || le32(h+p+80)!=16 ||
            le16(h+p+84)!=1 || le16(h+p+86)!=1 || le32(h+p+88)!=RATE ||
            le16(h+p+96)!=2 || le16(h+p+98)!=16) return false;
        p += 100;
    }
    uint32_t riff = le32(h+4), movi = le32(h+p+4);
    if (rb->memcmp(h+p, "LIST", 4) || rb->memcmp(h+p+8, "movi", 4) ||
        le32(h+16)!=p-20 || riff > (uint64_t)size-8 || movi < 4 ||
        (uint64_t)p+8+movi > (uint64_t)riff+8) return false;
    player.video_pos = player.audio_pos = p+12;
    player.end = p+8+movi;
    return true;
}

/* Return payload size, zero at end, -1 for a truncated/invalid chunk. */
static int next_chunk(int fd, uint32_t *position, const char *tag,
                      void *buffer, unsigned limit)
{
    uint8_t h[8];
    while (*position < player.end) {
        if (player.end-*position < 8 || rb->lseek(fd,*position,SEEK_SET)<0 ||
            !read_all(fd,h,8)) return -1;
        uint32_t n=le32(h+4);
        if (n > player.end-*position-8 ||
            (n&1) > player.end-*position-8-n) return -1;
        *position += 8+n+(n&1);
        if (!rb->memcmp(h,tag,4)) {
            if (!n || n>limit || !read_all(fd,buffer,n)) return -1;
            return n;
        }
    }
    return 0;
}

static void pcm_more(const void **data, size_t *size)
{
    uint32_t now=media_clock_now();
    if (player.in_flight) {
        player.pcm_samples+=player.pcm_pending;
        player.consumed++;
    }
    player.pcm_stamp=now;
    player.pcm_pending=0;
    player.in_flight = player.consumed != player.produced;
    if (player.in_flight) {
        unsigned slot=player.consumed%SLOTS;
        *data=player.pcm+slot*SLOT_BYTES; *size=player.sizes[slot];
        player.pcm_pending=*size/4;
    } else {
        *data=NULL; *size=0;
        if (!player.eof) player.underrun=true;
    }
}

static bool fill_audio(void)
{
    while (!player.eof && player.produced-player.consumed<SLOTS) {
        unsigned slot=player.produced%SLOTS;
        int16_t *pcm=(int16_t *)(player.pcm+slot*SLOT_BYTES);
        int n=next_chunk(player.audio_fd,&player.audio_pos,"01wb",pcm,SLOT_BYTES/2);
        if (n<0 || (n&1)) return false;
        if (!n) { player.eof=true; break; }
        /* Expand mono in place, backwards so unread samples survive. */
        for (int i=n/2-1;i>=0;i--) pcm[2*i]=pcm[2*i+1]=pcm[i];
        player.sizes[slot]=n*2;
        asm volatile("" ::: "memory");
        player.produced++;
    }
    return true;
}

static void show_frame(void)
{
    const uint8_t *uv=player.frame+W*H;
    for (unsigned i=0;i<W*H/4;i++) { player.u[i]=uv[i*2]; player.v[i]=uv[i*2+1]; }
    uint8_t *planes[3]={player.frame,player.u,player.v};
    rb->lcd_blit_yuv(planes,0,0,W,(LCD_HEIGHT-W)/2,(LCD_WIDTH-H)/2,W,H);
}

enum plugin_status plugin_start(const void *parameter)
{
    if (!parameter) { rb->splash(HZ,"Open a camera AVI from Files"); return PLUGIN_OK; }
    rb->memset(&player,0,sizeof(player));
    player.audio_fd=-1;
    player.video_fd=rb->open(parameter,O_RDONLY);
    if (player.video_fd<0) return PLUGIN_ERROR;
    if (!read_header()) {
        rb->close(player.video_fd);
        rb->splash(HZ*2,"Unsupported or damaged camera AVI");
        return PLUGIN_ERROR;
    }
    if (player.audio) player.audio_fd=rb->open(parameter,O_RDONLY);
    size_t bytes;
    uint8_t *memory=rb->plugin_get_audio_buffer(&bytes);
    const size_t needed=FRAME_BYTES+W*H/2+SLOTS*SLOT_BYTES+CACHEALIGN_SIZE;
    if (!memory || bytes<needed || (player.audio && player.audio_fd<0)) {
        if (player.audio_fd>=0) rb->close(player.audio_fd);
        rb->close(player.video_fd); return PLUGIN_ERROR;
    }
    player.frame=(void *)ALIGN_UP((uintptr_t)memory,CACHEALIGN_SIZE);
    player.u=player.frame+FRAME_BYTES; player.v=player.u+W*H/4;
    player.pcm=player.v+W*H/4;
    unsigned old_rate=rb->mixer_get_frequency();
    int event=0;
    bool ok=true, paused=false;
    backlight_ignore_timeout();
    rb->lcd_clear_display(); rb->lcd_update();
    media_clock_init(&player.clock,media_clock_now(),player.audio ? RATE : 0);
    if (player.audio) {
        ok=fill_audio();
        rb->audio_set_input_source(AUDIO_SRC_PLAYBACK,SRCF_PLAYBACK);
        rb->audio_set_output_source(AUDIO_SRC_PLAYBACK);
        rb->mixer_set_frequency(RATE);
        rb->pcmbuf_fade(false,true);
        rb->mixer_channel_set_amplitude(CHAN,MIX_AMP_UNITY);
        static const struct mixer_play_cbs callbacks={.get_more=pcm_more};
        if (ok && player.produced) rb->mixer_channel_play_data(CHAN,&callbacks,NULL,0);
    }
    unsigned frame=0;
    bool video_end=false;
    while (ok) {
        int button=rb->button_get(false);
        if (button==BUTTON_MENU || button==BUTTON_PLAY) break;
        if (button==SYS_USB_CONNECTED || button==SYS_POWEROFF) { event=button; break; }
        if (button==BUTTON_SELECT) {
            paused=!paused;
            if (paused && player.audio) rb->mixer_channel_play_pause(CHAN,false);
            player.pcm_stamp+=media_clock_pause(&player.clock,paused,media_clock_now());
            if (!paused && player.audio) rb->mixer_channel_play_pause(CHAN,true);
        }
        if (paused) { rb->sleep(1); continue; }
        if (player.audio && (!fill_audio() || player.underrun)) { ok=false; break; }
        uint32_t now=media_clock_now(),samples,stamp,pending;
        do {
            samples=player.pcm_samples;stamp=player.pcm_stamp;pending=player.pcm_pending;
        } while(samples!=player.pcm_samples);
        if(player.eof && !pending)pending=UINT32_MAX;
        uint64_t position=media_clock_position(&player.clock,now,samples,stamp,pending);
        if (!video_end && position>=(uint64_t)frame*1000000/FPS) {
            int n=next_chunk(player.video_fd,&player.video_pos,"00db",player.frame,FRAME_BYTES);
            if (n==0) video_end=true;
            else if (n!=FRAME_BYTES) { ok=false; break; }
            else { show_frame(); frame++; }
        }
        if (video_end && (!player.audio || (player.eof &&
            rb->mixer_channel_status(CHAN)==CHANNEL_STOPPED))) break;
        rb->sleep(1);
    }
    if (player.audio) {
        rb->mixer_channel_stop(CHAN);
        rb->mixer_set_frequency(old_rate);
        rb->close(player.audio_fd);
    }
    rb->close(player.video_fd);
    backlight_use_settings();
    if (event) return rb->default_event_handler(event)==SYS_USB_CONNECTED ? PLUGIN_USB_CONNECTED : PLUGIN_OK;
    if (!ok) rb->splash(HZ*2,player.underrun ? "Storage too slow for video" : "Damaged camera AVI");
    return ok ? PLUGIN_OK : PLUGIN_ERROR;
}
