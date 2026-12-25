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
#include "lib/configfile.h"
#include "lib/simple_viewer.h"
#include "lib/media_clock.h"
#include "nv.h"
#include "port.h"
#include "display.h"

#define MAX_FRAMES 12
/* One additional slot keeps the currently displayed source out of the full
 * decode queue. Otherwise freeing a queue entry immediately fences its DMA. */
#define MAX_FRAME_SLOTS (MAX_FRAMES + 1)
#define FRAME_SLOTS (player.slots)
#define FRAMES (player.slots - 1)
#define FRAME_QUEUE_BYTES (12u << 20)
#define QUEUE_SLOTS FRAME_SLOTS
/* With zero-copy display, hardware pictures are shown from the decoder's
 * own pool; copy buffers serve only the other pictures and are allocated
 * when the first one needs one. */
#define ZERO_COPY_QUEUE_BYTES (4u << 20)
#define FRAME_PIXELS (player.frame_words)
#define PCM_FRAMES (NV_RATE * 2)
#define STACK_BYTES (256 * 1024)
#define CHAN PCM_MIXER_CHAN_PLAYBACK
#define CONFIG_PATH VIEWERS_DIR "/nanovideo.cfg"
#define RESUME_PATH VIEWERS_DIR "/nanovideo.resume"
static uint32_t timer_us(void)
{
    return media_clock_now();
}
static bool hardware_decode=true, hardware_display=true, show_status=true, repeat_video, resume_videos=true;
static bool audio_recovery=true, audio_concealment=true;
static bool zero_copy=true;        /* show hardware pictures in place, default on */
static int seek_seconds=10, frame_limit, video_mode;
static const struct configdata settings[] = {
    {TYPE_BOOL,0,1,{.bool_p=&audio_recovery},"audio on video failure",NULL},
    {TYPE_BOOL,0,1,{.bool_p=&audio_concealment},"skip damaged audio",NULL},
    {TYPE_BOOL,0,1,{.bool_p=&hardware_decode},"hardware decoder",NULL},
    {TYPE_BOOL,0,1,{.bool_p=&hardware_display},"hardware display",NULL},
    {TYPE_BOOL,0,1,{.bool_p=&show_status},"show status",NULL},
    {TYPE_BOOL,0,1,{.bool_p=&repeat_video},"repeat",NULL},
    {TYPE_INT,0,30,{.int_p=&frame_limit},"frame rate limit",NULL},
    {TYPE_INT,0,2,{.int_p=&video_mode},"video mode",NULL},
    {TYPE_INT,1,60,{.int_p=&seek_seconds},"seek seconds",NULL},
    {TYPE_BOOL,0,1,{.bool_p=&resume_videos},"resume",NULL},
    {TYPE_BOOL,0,1,{.bool_p=&zero_copy},"zero-copy display",NULL},
};
static bool settings_menu(void)
{
    int selected=0;
    bool done=false,usb=false;
    MENUITEM_STRINGLIST(menu,"Video settings",NULL,
        "Hardware decoder (next video)",
        "Seek interval (seconds)","Show playback status","Repeat video",
        "Frame rate limit (next video)","Video mode (next video)",
        "Hardware display (next video)","Resume where stopped",
        "Keep audio if video fails",
        "Skip damaged audio (next video)","Zero-copy display (next video)","Back");
    while(!done && !usb) switch(rb->do_menu(&menu,&selected,NULL,false)) {
    case 0:usb=rb->set_bool("Hardware decoder (next video)",&hardware_decode);break;
    case 8:usb=rb->set_bool("Keep audio if video fails",&audio_recovery);break;
    case 9:usb=rb->set_bool("Skip damaged audio (next video)",&audio_concealment);break;
    case 10:usb=rb->set_bool("Zero-copy display (next video)",&zero_copy);break;
    case 1:usb=rb->set_int("Seek interval","s",UNIT_SEC,&seek_seconds,NULL,1,1,60,NULL);break;
    case 2:usb=rb->set_bool("Show playback status",&show_status);break;
    case 3:usb=rb->set_bool("Repeat video",&repeat_video);break;
    case 4:usb=rb->set_int("Frame limit (0 = source)","fps",UNIT_INT,&frame_limit,NULL,1,0,30,NULL);break;
    case 5: {
        static const struct opt_items modes[] = {
            {"Full video",-1},{"Keyframes only",-1},{"Audio only",-1}
        };
        usb=rb->set_option("Video mode (next video)",&video_mode,RB_INT,modes,3,NULL);
        break;
    }
    case 6:usb=rb->set_bool("Hardware display (next video)",&hardware_display);break;
    case 7:usb=rb->set_bool("Resume where stopped",&resume_videos);break;
    case MENU_ATTACHED_USB:usb=true;break;
    default:done=true;break;
    }
    if(configfile_save(CONFIG_PATH,settings,ARRAYLEN(settings),1)<0 && !usb)
        rb->splash(HZ,"Cannot save video settings");
    return usb;
}

/* Resume positions: one file of fixed records, a video identified by the CRC
 * of its path and its size. Read once when a video opens and written only on
 * stop, pause and the menu, never while frames are being presented. The
 * least recently stopped record is replaced when the file is full. */
#define RESUME_RECORDS 64
#define RESUME_MAGIC 0x4e565231u          /* "NVR1" */
struct resume_record { uint32_t magic, path_crc, bytes, stamp; int64_t position_us; };
static struct resume_record resume_table[RESUME_RECORDS];
static void resume_load_table(void)
{
    rb->memset(resume_table,0,sizeof(resume_table));
    int fd=rb->open(RESUME_PATH,O_RDONLY);
    if(fd<0) return;
    if(rb->read(fd,resume_table,sizeof(resume_table))!=(ssize_t)sizeof(resume_table))
        rb->memset(resume_table,0,sizeof(resume_table));
    rb->close(fd);
}
static struct resume_record *resume_find(uint32_t crc,uint32_t bytes)
{
    for(unsigned i=0;i<RESUME_RECORDS;i++)
        if(resume_table[i].magic==RESUME_MAGIC && resume_table[i].path_crc==crc &&
           resume_table[i].bytes==bytes) return &resume_table[i];
    return NULL;
}
/* position < 0 forgets the video */
static void resume_store(const char *path,uint32_t bytes,int64_t position)
{
    uint32_t crc=rb->crc_32(path,rb->strlen(path),0xffffffff),newest=0;
    resume_load_table();
    struct resume_record *r=resume_find(crc,bytes),*oldest=NULL;
    for(unsigned i=0;i<RESUME_RECORDS;i++) {
        struct resume_record *t=&resume_table[i];
        if(t->magic!=RESUME_MAGIC) { if(!oldest || oldest->magic==RESUME_MAGIC) oldest=t; continue; }
        if(t->stamp>newest) newest=t->stamp;
        if(!oldest || (oldest->magic==RESUME_MAGIC && t->stamp<oldest->stamp)) oldest=t;
    }
    if(position<0) {
        if(!r) return;
        rb->memset(r,0,sizeof(*r));
    } else {
        if(!r) r=oldest;
        r->magic=RESUME_MAGIC;r->path_crc=crc;r->bytes=bytes;
        r->stamp=newest+1;r->position_us=position;
    }
    int fd=rb->open(RESUME_PATH,O_WRONLY|O_CREAT|O_TRUNC,0666);
    if(fd<0) return;
    rb->write(fd,resume_table,sizeof(resume_table));
    rb->close(fd);
}
static int64_t resume_position(const char *path,uint32_t bytes)
{
    resume_load_table();
    struct resume_record *r=resume_find(rb->crc_32(path,rb->strlen(path),0xffffffff),bytes);
    return r ? r->position_us : -1;
}

/* A single decoder worker owns FFmpeg and the heap. The interrupt callback
 * only reads a fixed PCM ring. Main waits for the worker before unloading. */
static struct {
    const char *path;
    const char *error, *video_failure;
    int fd, event, quit, mode, fps, screen_second, audio_rate, audio_request;
    bool paused, started, pcm_started, eof, menu_requested;
    unsigned displayed, dropped, composed_frames, direct_rgb_frames, display_errors;
    unsigned render_skips, audio_priority_skips, display_deferrals;
    int catchup;                       /* NV_CATCHUP_* currently requested */
    unsigned catchup_entries, keyframe_jumps, catchup_underruns;
    /* why each keyframe jump was requested, and jumps refused because the
     * index has no key packet near enough; state at the first catch-up */
    unsigned keyframe_lag, keyframe_audio, keyframe_underruns, keyframe_refused;
    uint32_t first_catchup_lag_us, first_catchup_lead_us, first_catchup_budget_us;
    uint32_t next_max_us;              /* longest nv_next since the clock started */
    unsigned seek_steps, seek_failures, seek_restores, seek_call_max_us;
    bool use_display, direct_rgb_off, camera_frame[MAX_FRAME_SLOTS];
    uint16_t nv12_w[MAX_FRAME_SLOTS], nv12_h[MAX_FRAME_SLOTS];   /* size of an NV12 slot */
    uint16_t nv12_sn[MAX_FRAME_SLOTS], nv12_sd[MAX_FRAME_SLOTS]; /* its sample aspect ratio */
    struct media_clock clock;
    uint32_t osd_until;
    int64_t base_us, seek_us, audio_end, drain_until_us, prebuffer_until_us;
    uint32_t file_bytes;
    bool finished;                     /* reached the end: nothing to resume */
    struct nv_decoder *decoder;
    struct nv_info info;
    unsigned frame_words;
    unsigned slots;               /* frame queue slots, MAX_FRAME_SLOTS or fewer for large pictures */
    uint16_t *frames, *fallback;
    const uint16_t *display_source;
    unsigned buffers;             /* copy buffers in frames: slots, or fewer with zero-copy */
    bool zero_copy;               /* this video: hardware pictures shown in place */
    int display_hold;             /* zero-copy picture the display owns, -1 none */
    int8_t buffer[MAX_FRAME_SLOTS];             /* copy buffer of a slot, -1 in place */
    struct nv_picture picture[MAX_FRAME_SLOTS]; /* in-place picture (buffer -1) */
    unsigned zero_copy_frames, copied_frames, hold_waits;
    /* the last picture shown in place and the last display copy */
    uintptr_t zc_luma, zc_chroma, copy_address;
    unsigned zc_pitch, zc_width, zc_height;
    uint64_t copied_bytes;
    int64_t pts[MAX_FRAME_SLOTS];
    unsigned produced, consumed;
    int16_t *pcm;
    volatile uint32_t pcm_read, pcm_write;
    unsigned pcm_inflight;
    volatile uint32_t pcm_stamp;
    unsigned underruns;
    int16_t silence[MIX_FRAME_SAMPLES * 2];
    void *stack;
} player;

static int64_t clock_us(void)
{
    if (!player.started) return player.base_us;
    uint32_t now=timer_us(), read, stamp, pending;
    do {
        read=player.pcm_read;stamp=player.pcm_stamp;pending=player.pcm_inflight;
    } while(read!=player.pcm_read);
    if(player.eof && read==player.pcm_write) pending=UINT32_MAX;
    return player.base_us + media_clock_position(&player.clock,now,read,stamp,pending);
}
static int64_t sample_time(int64_t us)
{
    /* Microsecond PTS have already been rounded once by the demuxer. Round
     * back to the nearest sample instead of trimming one sample at packet
     * boundaries whose exact time lies between microseconds. */
    return (us / 1000000) * player.audio_rate +
        ((us % 1000000) * player.audio_rate + (us < 0 ? -500000 : 500000)) / 1000000;
}
static void pcm_more(const void **start, size_t *bytes)
{
    uint32_t now=timer_us();
    /* Keep the last pointer reserved until the mixer has consumed it. */
    if (player.pcm_inflight) player.pcm_stamp = now;
    player.pcm_read += player.pcm_inflight;
    player.pcm_inflight = 0;
    unsigned used = player.pcm_write - player.pcm_read;
    if (used) {
        player.pcm_stamp = now;
        unsigned pos = player.pcm_read % PCM_FRAMES;
        unsigned n = MIN(used, MIN(PCM_FRAMES - pos, MIX_FRAME_SAMPLES));
        *start = player.pcm + pos * 2;
        *bytes = n * 4;
        player.pcm_inflight = n;
    } else {
        if (!player.eof) player.underruns++;
        *start = player.silence;
        *bytes = sizeof(player.silence);
    }
}
static void audio_start(void)
{
    if (player.info.audio == 1 && !player.pcm_started) {
        static const struct mixer_play_cbs cbs = {.get_more = pcm_more};
        player.pcm_started = true;
        player.pcm_stamp = timer_us();
        rb->mixer_channel_play_data(CHAN, &cbs, NULL, 0);
    }
}
static void start_clock(void)
{
    if (player.started || player.paused) return;
    media_clock_init(&player.clock,timer_us(),player.info.audio==1 ? player.audio_rate : 0);
    player.started = true;
    player.next_max_us = 0;
    audio_start();
}
/* Buffer about 125 ms of presentation and audio, with six pictures as the
 * queue bound. Sparse/capped video can cover that interval with one picture. */
static bool startup_ready(void)
{
    if (player.started || player.paused) return false;
    if (player.info.audio == 1 &&
        player.pcm_write - player.pcm_read < (unsigned)player.audio_rate / 8)
        return false;
    unsigned queued = player.produced - player.consumed;
    return player.mode == NV_AUDIO_ONLY || (queued && (queued >= 6 ||
        (player.prebuffer_until_us >= player.base_us &&
         (uint64_t)player.prebuffer_until_us - (uint64_t)player.base_us >= 125000)));
}
/* The display gave up its preceding source: release a picture shown in place. */
static void display_drained(void)
{
    player.display_source=NULL;
    if(player.display_hold>=0) nv_release_picture(player.decoder,player.display_hold);
    player.display_hold=-1;
}
static uint16_t *slot_buffer(unsigned slot)
{
    return player.buffer[slot]<0 ? NULL : player.frames+player.buffer[slot]*FRAME_PIXELS;
}
/* Queue slots from consumed-1 (the picture shown last, which menus and
 * pause show again) to produced keep their pictures. */
static void release_slot(unsigned slot)
{
    if(player.buffer[slot]<0 && player.picture[slot].handle>=0) {
        nv_release_picture(player.decoder,player.picture[slot].handle);
        player.picture[slot].handle=-1;
    }
}
static void consume_slot(void)
{
    if(player.consumed) release_slot((player.consumed-1)%QUEUE_SLOTS);
    player.consumed++;
}
static void release_queue(void)
{
    for(unsigned i=player.consumed ? player.consumed-1 : 0;i!=player.produced;i++)
        release_slot(i%QUEUE_SLOTS);
}
/* The picture shown last is still there to show again (menus, pause). */
static bool can_reshow(void)
{
    if(!player.consumed) return false;
    unsigned slot=(player.consumed-1)%QUEUE_SLOTS;
    return player.buffer[slot]<0 ? player.picture[slot].handle>=0 : player.frames!=NULL;
}
static void finish_display(void)
{
    if(!player.display_source && player.display_hold<0) return;
    if(nv_display_finish()<0) {
        player.display_errors++;player.use_display=false;
    }
    display_drained();
}
/* Ordinary playback can salvage audio. */
static bool continue_audio(const char *reason)
{
    if (!audio_recovery || player.quit || player.info.audio != 1)
        return false;
    finish_display();
    /* before the video decoder (and its held pictures) may go away */
    release_queue();
    if (!nv_continue_audio(player.decoder)) return false;
    player.dropped += player.produced - player.consumed;
    player.consumed = player.produced;
    __wrap_free(player.frames);
    player.frames = NULL;
    player.mode = NV_AUDIO_ONLY;
    player.use_display = false;
    player.catchup = NV_CATCHUP_NONE;
    player.screen_second = -1;
    player.video_failure = reason;
    player.error = NULL;
    return true;
}
/* Preserve a small audio lead while decoding toward the next audio packet.
 * This is a queue budget, not a second media clock or a rate adjustment. */
static bool audio_needs_data(void)
{
    return player.started && !player.eof && player.info.audio==1 &&
           player.pcm_write-player.pcm_read < (unsigned)player.audio_rate/10;
}
/* Positive: submitted; zero: busy, keep newest due frame; negative: skipped. */
static int show_frame(unsigned slot)
{
    bool composed=false;
    bool osd=player.paused || (show_status && (int32_t)(timer_us()-player.osd_until)<0);
    const uint16_t *frame=slot_buffer(slot);
    if(NV_DISPLAY_RGB565 && !player.camera_frame[slot] && !osd &&
       (NV_DISPLAY_RGB565_ALWAYS ? !player.direct_rgb_off : player.use_display)) {
        int result=nv_display_present_rgb565(frame);
        if(result==NV_DISPLAY_BUSY) {
            player.display_deferrals++;return 0;
        }
        display_drained(); /* present drained the preceding source */
        if(result==NV_DISPLAY_ASLEEP) {return -1;}
        if(result==0) {
            player.direct_rgb_frames++;player.display_source=frame;
            return true;
        }
        player.display_errors++;
        if(NV_DISPLAY_RGB565_ALWAYS) player.direct_rgb_off=true;
        else player.use_display=false;
    }
    if(player.camera_frame[slot]) {
        const struct nv_picture *p=&player.picture[slot];
        if(player.use_display) {
            int result=frame ? nv_display_present_nv12((const uint8_t *)frame,
                                                       player.nv12_w[slot],player.nv12_h[slot],
                                                       player.nv12_sn[slot],player.nv12_sd[slot]) :
                nv_display_present_nv12_planes(p->luma,p->chroma,p->pitch,
                                               player.nv12_w[slot],player.nv12_h[slot],
                                               player.nv12_sn[slot],player.nv12_sd[slot]);
            if(result==NV_DISPLAY_BUSY) {
                player.display_deferrals++;return 0;
            }
            /* present drained the preceding source; a picture shown in place
             * gains a reference until the display drains it in turn */
            if(!frame && result==0) nv_retain_picture(player.decoder,p->handle);
            display_drained();
            if(result==NV_DISPLAY_ASLEEP) {return -1;}
            if(result==0) {
                composed=true;player.composed_frames++;
                if(frame) player.display_source=frame;
                else player.display_hold=p->handle;
            } else {
                player.display_errors++;player.use_display=false;
            }
        }
        if(!composed && !frame) {
            /* in place, but the display failed: the software fallback needs a
             * copy, which this picture does not have */
            return -1;
        }
        if(!composed) {
            if(nv_render_nv12(player.decoder,(const uint8_t *)frame,
                              player.nv12_w[slot],player.nv12_h[slot],
                              player.nv12_sn[slot],player.nv12_sd[slot],player.fallback)<0) {
                return -1;
            }
            frame=player.fallback;
        }
    }
    if(!composed) rb->lcd_bitmap(frame, 0, 0, LCD_WIDTH, LCD_HEIGHT);
    if (osd) {
        int seconds = clock_us() / 1000000;
        rb->lcd_set_foreground(LCD_BLACK);
        rb->lcd_fillrect(0, 0, LCD_WIDTH, 48);
        rb->lcd_set_foreground(LCD_WHITE);
        rb->lcd_putsxyf(3, 2, "%s %d:%02d", player.paused ? "Paused" : "Playing",
                        seconds / 60, seconds % 60);
        if (player.info.audio_track.total > 1)
            rb->lcd_putsxyf(3, 24, "Audio %d/%d (%s)", player.info.audio_track.number,
                            player.info.audio_track.total, player.info.audio_track.language);
        else
            rb->lcd_putsxyf(3, 24, "Vol %d  %s", rb->global_status->volume, nv_backend(player.decoder));
    }
    /* Only the status strip needs framebuffer DMA after hardware composition.
     * The normal LCD API serializes it against the next composed transfer. */
    if(!composed) {
        rb->lcd_update();
        display_drained(); /* ordinary DMA owns its framebuffer copy */
    }
    else if(osd) rb->lcd_update_rect(0,0,LCD_WIDTH,48);
    return true;
}
static void present(void)
{
    if (!player.started) return;
    if (player.mode == NV_AUDIO_ONLY) {
        int seconds = clock_us() / 1000000;
        if (seconds != player.screen_second) {
            player.screen_second = seconds;
            rb->lcd_clear_display();
            rb->lcd_set_foreground(LCD_WHITE);
            rb->lcd_putsxy(3, 2, "Audio only");
            rb->lcd_putsxyf(3, 26, "%s %d:%02d", player.paused ? "Paused" : "Playing",
                            seconds / 60, seconds % 60);
            rb->lcd_putsxy(3, 50, "MENU: playback options");
            if (player.video_failure) rb->lcd_putsxy(3, 74, "Video unavailable");
            if (player.info.audio_track.total > 1)
                rb->lcd_putsxyf(3, 98, "Audio %d/%d (%s)", player.info.audio_track.number,
                                player.info.audio_track.total, player.info.audio_track.language);
            rb->lcd_update();
        }
    }
    /* A low audio queue must not suppress an already prepared picture: slow
     * decoding may never reach the audio watermark. The PCM clock still
     * decides which picture is due, and BUSY display submission defers it. */
    if (player.paused) return;
    /* Plugin mixer playback is not core audio_status(): keep long videos
     * from hitting the music player's idle poweroff timer. */
    rb->reset_poweroff_timer();
    int64_t now = clock_us();
    /* Retain the newest due picture when the LCD is busy. Older due pictures
     * can be discarded immediately without ever waiting for the display. */
    while (player.produced-player.consumed > 1 &&
           player.pts[(player.consumed+1) % QUEUE_SLOTS] <= now) {
        player.dropped++;consume_slot();
    }
    if (player.consumed != player.produced &&
        player.pts[player.consumed % QUEUE_SLOTS] <= now) {
        int shown=show_frame(player.consumed%QUEUE_SLOTS);
        if(shown) {
            consume_slot();
            if(shown>0) player.displayed++;
            else player.dropped++;
        }
    }
}
static void pause_playback(bool paused)
{
    if(player.paused==paused) return;
    if(paused && player.pcm_started) rb->mixer_channel_play_pause(CHAN,false);
    player.pcm_stamp+=media_clock_pause(&player.clock,paused,timer_us());
    player.paused=paused;
    player.screen_second=-1;
    if(!paused && player.pcm_started) rb->mixer_channel_play_pause(CHAN,true);
    present();
}
static void report_text(char *out,size_t size)
{
    char hardware[512];nv_report(player.decoder,hardware,sizeof(hardware));
    nv_display_report(hardware,sizeof(hardware));
    unsigned long wall_ms=player.started ? media_clock_elapsed(&player.clock,timer_us())/1000 : 0;
    unsigned long media_ms=player.started ? (clock_us()-player.base_us)/1000 : 0;
    rb->snprintf(out,size,"Nano video player\nFirmware: %s\nFile: %s\n"
        "%d x %d\nMode: %d  FPS limit: %d (0 = source)\nDisplayed: %u  Skipped: %u\n"
        "Audio: %d  Samples consumed: %lu  Underruns: %u\n"
        "Audio Hz: source %d / output %d  CPU: %ld MHz\n"
        "Queues: video %u  PCM %lu  In flight %u\n"
        "Started: %d  PCM started: %d  EOF: %d\n"
        "Catch-up: now %d  entered %u  keyframe jumps %u\n"
        "Display: %s  Composed: %u  Failures: %u\n"
        "Timeline ms: media %lu / active wall %lu\n"
        "Seek: steps %u failures %u restores %u max call us %u\n"
        "Audio recovery: %s\n%s",
        rb->rbversion,player.path,player.info.width,player.info.height,
        player.mode,player.fps,player.displayed,player.dropped,
        player.info.audio,(unsigned long)player.pcm_read,player.underruns,
        player.info.audio_rate,player.audio_rate,*rb->cpu_frequency/1000000,
        player.produced-player.consumed,
        (unsigned long)(player.pcm_write-player.pcm_read),player.pcm_inflight,
        player.started,player.pcm_started,player.eof,
        player.catchup,player.catchup_entries,player.keyframe_jumps,
        player.use_display ? "Hardware when eligible" : "Software",
        player.composed_frames,player.display_errors,media_ms,wall_ms,
        player.seek_steps,player.seek_failures,player.seek_restores,
        player.seek_call_max_us,player.video_failure ? player.video_failure : "none",hardware);
}
static const char *audio_track_name(int selected, void *data, char *buffer, size_t size)
{
    (void)data;
    struct nv_audio_option track;
    if (!nv_audio_option(player.decoder, selected + 1, &track)) return "Unavailable";
    rb->snprintf(buffer, size, "%s%d: %s / %s%s%s%s",
                 track.selected ? "* " : "", track.number, track.language, track.codec,
                 track.title[0] ? " / " : "", track.title,
                 track.supported ? "" : " (unavailable)");
    return buffer;
}
static bool audio_track_menu(void)
{
    if (!player.info.audio_track.total) {
        rb->splash(HZ, "No audio tracks");
        return false;
    }
    struct simplelist_info list;
    rb->simplelist_info_init(&list, "Audio track", player.info.audio_track.total, NULL);
    list.selection = MAX(0, player.info.audio_track.number - 1);
    list.get_name = audio_track_name;
    if (rb->simplelist_show_list(&list)) return true;
    struct nv_audio_option track;
    if (list.selection >= 0 && nv_audio_option(player.decoder, list.selection + 1, &track)
        && !track.selected) {
        if (!track.supported) rb->splash(HZ, "Audio track unavailable");
        else {
            /* A menu may interrupt queue_audio while its PCM still belongs
             * to FFmpeg. Defer decoder changes until that call has unwound. */
            player.audio_request = track.number;
            player.seek_us = clock_us();
        }
    }
    return false;
}
/* Remembers where this video stopped; the start and the last 5% (or 10 s)
 * are not worth resuming. */
static void resume_save(void)
{
    if(!resume_videos || !player.decoder) return;
    int64_t at=player.started ? clock_us() : player.base_us, end=player.info.duration_us;
    bool tail=end>0 && (at>=end-MAX(end/20,10000000LL));
    resume_store(player.path,player.file_bytes,
                 player.finished || at<5000000 || tail ? -1 : at);
}
static void playback_menu(void)
{
    bool paused=player.paused,done=false;
    player.menu_requested=false;
    pause_playback(true);
    resume_save();
    int selected=0;
    MENUITEM_STRINGLIST(menu,"Nano video player",NULL,"Resume","Restart video",
        "Settings","Playback information","Audio track","Quit");
    while(!done && !player.quit) switch(rb->do_menu(&menu,&selected,NULL,false)) {
    case 0:done=true;break;
    case 1:player.seek_us=0;done=true;break;
    case 2:if(settings_menu()) {player.event=SYS_USB_CONNECTED;player.quit=1;}break;
    case 3: {
        char text[2048];report_text(text,sizeof(text));
        if(view_text("Playback information",text)==PLUGIN_USB_CONNECTED) {
            player.event=SYS_USB_CONNECTED;player.quit=1;
        }
        break;
    }
    case 4:
        if(audio_track_menu()) {player.event=SYS_USB_CONNECTED;player.quit=1;}
        if(player.audio_request) done=true;
        break;
    case 5:player.quit=1;break;
    case MENU_ATTACHED_USB:player.event=SYS_USB_CONNECTED;player.quit=1;break;
    default:done=true;break;
    }
    pause_playback(paused);
    player.osd_until=timer_us()+2000000;
    rb->lcd_set_backdrop(NULL);rb->lcd_set_background(LCD_BLACK);
    rb->lcd_clear_display();
    /* Audio recovery frees the queue but keeps its counters. */
    if(can_reshow())
        show_frame((player.consumed-1)%QUEUE_SLOTS);
    else {player.screen_second=-1;rb->lcd_update();}
}
static int controls(void)
{
    int button = rb->button_get(false);
    if (button == SYS_USB_CONNECTED || button == SYS_POWEROFF) {
        player.event = button;
        player.quit = 1;
    } else if (button == BUTTON_MENU) {
        player.menu_requested = true;
    } else if (button == BUTTON_PLAY || button == BUTTON_SELECT) {
        pause_playback(!player.paused);
        if (player.paused) resume_save();
        if (can_reshow())
            show_frame((player.consumed - 1) % QUEUE_SLOTS);
    } else if (button == BUTTON_LEFT || button == BUTTON_RIGHT) {
        int64_t target = (player.seek_us >= 0 ? player.seek_us : clock_us()) +
                         (button == BUTTON_LEFT ? -1LL : 1LL) * seek_seconds * 1000000;
        if (target < 0) target = 0;
        if (player.info.duration_us > 0 && target >= player.info.duration_us)
            target = MAX(0, player.info.duration_us - 1000000);
        player.seek_us = target;
    } else if ((button & ~BUTTON_REPEAT) == BUTTON_SCROLL_FWD ||
               (button & ~BUTTON_REPEAT) == BUTTON_SCROLL_BACK) {
        int volume = rb->global_status->volume +
            ((button & ~BUTTON_REPEAT) == BUTTON_SCROLL_FWD ? 1 : -1);
        volume = MAX(rb->sound_min(SOUND_VOLUME), MIN(rb->sound_max(SOUND_VOLUME), volume));
        rb->global_status->volume = volume;
        rb->sound_set(SOUND_VOLUME, volume);
        player.osd_until = timer_us() + 2000000;
    }
    if (button) rb->reset_poweroff_timer();
    return player.quit;
}
static int read_data(void *opaque, uint8_t *buf, int bytes)
{
    (void)opaque;
    int n=rb->read(player.fd, buf, bytes);
    return n;
}
static int64_t seek_data(void *opaque, int64_t offset, int whence)
{
    (void)opaque;
    if (whence == NV_SEEK_SIZE) return rb->ffilesize(player.fd);
    /* Rockbox uses signed 32-bit file offsets on this target. Never truncate
     * a container's 64-bit chunk offset to a different position. */
    int64_t base = whence == SEEK_CUR ? rb->lseek(player.fd, 0, SEEK_CUR) :
                   whence == SEEK_END ? rb->ffilesize(player.fd) : 0;
    if (whence < SEEK_SET || whence > SEEK_END || base < 0 ||
        offset < -base || offset > INT32_MAX - base) return -1;
    int64_t result=rb->lseek(player.fd, base + offset, SEEK_SET);
    return result;
}
static int interrupt_io(void *opaque)
{
    (void)opaque;
    rb->yield();
    /* During probing, still allow exit/USB. Seek/pause take effect between
     * decoder batches; FFmpeg callbacks must not reenter the decoder. */
    return controls();
}
static int wait_ready(bool full)
{
    do {
        if (controls()) return -1;
        if (player.menu_requested) playback_menu();
        if (player.quit || player.seek_us >= 0) return -1;
        if (!player.paused) present();
        if (!player.paused && !full) return 0;
        rb->sleep(0); /* next tick: sleep(1) adds a second tick of display jitter */
        full = false;
    } while (player.paused);
    return 0;
}
static int queue_audio(const struct nv_event *e)
{
    int64_t first = sample_time(e->pts_us);
    int64_t end = first + e->samples;
    while (player.audio_end < end) {
        unsigned used = player.pcm_write - player.pcm_read;
        if (used == PCM_FRAMES) {
            start_clock();
            if (wait_ready(true) < 0) return -1;
            continue;
        }
        unsigned pos = player.pcm_write % PCM_FRAMES;
        unsigned n = MIN(PCM_FRAMES - used, PCM_FRAMES - pos);
        int16_t *dst = player.pcm + pos * 2;
        if (player.audio_end < first) {
            n = MIN((int64_t)n, first - player.audio_end);
            rb->memset(dst, 0, n * 4);
        } else {
            n = MIN((int64_t)n, end - player.audio_end);
            rb->memcpy(dst, e->pcm + (player.audio_end - first) * 2, n * 4);
        }
        player.audio_end += n;
        asm volatile ("" ::: "memory");
        player.pcm_write += n;
    }
    return 0;
}
/* Decoding slower than real time shows up two ways. With audio interleaved
 * in the file, the demuxer cannot reach the next audio packet in time: the
 * audio lead runs out, PCM underruns and the media clock stalls. Otherwise
 * video falls behind the clock. Dropping pictures after decoding recovers
 * neither. Reserve one measured decoder batch plus 50 ms, bounded to 250 ms.
 * If that reserve or video timing falls behind, skip non-reference pictures.
 * If less than one batch remains even with skipping, or video is two seconds
 * late, jump to the next key packet before waiting for audible starvation.
 * Full decoding resumes with 300 ms of audio lead and video within 100 ms.
 * The observed maximum is a predictor, not a bound on the next codec call. */
#define CATCHUP_ENTER_US    500000
#define CATCHUP_KEYFRAME_US 2000000
#define CATCHUP_LEAVE_US    100000
/* A keyframe jump drops video up to the next key packet: only take it when
 * the index shows one this close. Streams with one key picture would
 * otherwise freeze to their end. */
#define CATCHUP_KEY_WINDOW_US 3000000
static uint32_t decode_budget_us(void)
{
    /* Opening the decoders and the first pictures before the clock starts
     * cost far more than a steady batch (435 ms on the device for 720x480
     * hardware H.264) and are not part of the playback budget. */
    return MIN(player.next_max_us, 200000u);
}
static bool audio_lead_short(void)
{
    return player.started && !player.eof && player.info.audio == 1 &&
           player.pcm_write - player.pcm_read <
               (uint64_t)(unsigned)player.audio_rate * (decode_budget_us() + 50000) / 1000000;
}
static bool audio_lead_critical(void)
{
    return audio_lead_short() && player.pcm_write - player.pcm_read <
        (uint64_t)(unsigned)player.audio_rate * MAX(decode_budget_us(), 20000u) / 1000000;
}
static bool audio_lead_healthy(void)
{
    return player.info.audio != 1 || player.eof ||
           player.pcm_write - player.pcm_read >= (unsigned)player.audio_rate * 3 / 10;
}
static void update_catchup(int64_t lag)
{
    int level = player.catchup;
    unsigned *reason = NULL;
    if (!player.started || player.paused || player.info.audio != 1) level = NV_CATCHUP_NONE;
    else if (lag > CATCHUP_KEYFRAME_US) {level = NV_CATCHUP_KEYFRAME;reason = &player.keyframe_lag;}
    /* Non-reference skipping did not retain a full batch's audio reserve.
     * Keep the underrun fallback for costs above the bounded predictor. */
    else if (level == NV_CATCHUP_NONREF && audio_lead_critical())
        {level = NV_CATCHUP_KEYFRAME;reason = &player.keyframe_audio;}
    else if (level == NV_CATCHUP_NONREF && player.underruns - player.catchup_underruns > 8)
        {level = NV_CATCHUP_KEYFRAME;reason = &player.keyframe_underruns;}
    else if (level == NV_CATCHUP_NONE && (lag > CATCHUP_ENTER_US || audio_lead_short()))
        level = NV_CATCHUP_NONREF;
    else if (lag < CATCHUP_LEAVE_US && audio_lead_healthy()) level = NV_CATCHUP_NONE;
    else if (level == NV_CATCHUP_KEYFRAME) level = NV_CATCHUP_NONREF;
    if (level == NV_CATCHUP_KEYFRAME && !nv_key_within(player.decoder, CATCHUP_KEY_WINDOW_US)) {
        player.keyframe_refused++;
        level = NV_CATCHUP_NONREF;
    }
    if (level == player.catchup && level != NV_CATCHUP_KEYFRAME) return;
    player.catchup_underruns = player.underruns;
    if (level != NV_CATCHUP_NONE && player.catchup == NV_CATCHUP_NONE &&
        !player.catchup_entries && !player.keyframe_jumps) {
        player.first_catchup_lag_us = MIN(lag, (int64_t)UINT32_MAX);
        player.first_catchup_lead_us = player.info.audio == 1 ? (uint64_t)(player.pcm_write - player.pcm_read) *
                                       1000000 / (unsigned)player.audio_rate : 0;
        player.first_catchup_budget_us = decode_budget_us();
    }
    if (level == NV_CATCHUP_NONREF && player.catchup == NV_CATCHUP_NONE) player.catchup_entries++;
    if (level == NV_CATCHUP_KEYFRAME) {player.keyframe_jumps++;if (reason) (*reason)++;}
    nv_set_catchup(player.decoder, level);
    /* the keyframe jump is one-shot inside the decoder; keep skipping
     * non-reference pictures until the lag is gone */
    player.catchup = level == NV_CATCHUP_KEYFRAME ? NV_CATCHUP_NONREF : level;
}
/* A copy buffer for this slot: the slot's own when every slot has one,
 * else any buffer no queued picture uses. -1: none free yet, -2: no memory. */
static bool buffer_queued(int buffer)
{
    for(unsigned i=player.consumed ? player.consumed-1 : 0;i!=player.produced;i++)
        if(player.buffer[i%QUEUE_SLOTS]==buffer) return true;
    return false;
}
static int copy_buffer(unsigned slot)
{
    if(!player.frames) {
        player.frames=__wrap_malloc(player.buffers*FRAME_PIXELS*2);
        if(!player.frames) {player.error="Not enough frame memory";return -2;}
    }
    int fenced=-1;
    for(unsigned i=0;i<player.buffers;i++) {
        int b=player.buffers==player.slots ? (int)slot : (int)((player.produced+i)%player.buffers);
        if(buffer_queued(b)) continue;
        /* A displayed buffer may wrap around while asynchronous LCD DMA or
         * composition still reads it: fence only that one, and only if no
         * other buffer is free. */
        if(player.display_source==player.frames+b*FRAME_PIXELS) {if(fenced<0) fenced=b;}
        else return b;
        if(player.buffers==player.slots) break;
    }
    if(fenced>=0) finish_display();
    return fenced;
}
static int queue_video(const struct nv_event *e)
{
    if (e->pts_us < player.base_us && (uint64_t)e->duration_us <
        (uint64_t)player.base_us - (uint64_t)e->pts_us) return 0;
    /* Reference pictures still decode, but overdue display frames need no
     * scaling, rotation or queue copy. Leave a little scheduling tolerance. */
    int64_t now = clock_us();
    /* Catch-up only distinguishes the thresholds below. Bound the unsigned
     * distance so malformed/extreme timestamps cannot overflow signed lag. */
    uint64_t lag = now > e->pts_us ? (uint64_t)now - (uint64_t)e->pts_us : 0;
    update_catchup(MIN(lag, (uint64_t)CATCHUP_KEYFRAME_US + 1));
    /* Save work for audio when another picture is already prepared, but keep
     * a sole candidate. An overloaded decoder may never reach the watermark;
     * dropping every new picture in that case would freeze video indefinitely. */
    if(audio_needs_data() && player.produced!=player.consumed) {
        player.audio_priority_skips++;player.render_skips++;player.dropped++;return 0;
    }
    /* Keep a sole candidate so an overloaded decoder still updates the image.
     * With a candidate already queued, discard expired pictures before doing
     * conversion. Their H.264 references have already been decoded. */
    if (player.produced != player.consumed && player.started && !player.paused &&
        e->pts_us < now && (e->duration_us < 0 || (uint64_t)e->duration_us <
                           (uint64_t)now - (uint64_t)e->pts_us)) {
        player.render_skips++;player.dropped++;return 0;
    }
    unsigned slot=player.produced%QUEUE_SLOTS;
    struct nv_picture *p=&player.picture[slot];
    int buffer=-1;
    for(;;) {
        if (player.produced - player.consumed < QUEUE_SLOTS - 1) {
            /* zero-copy: a hardware picture the compositor takes unchanged
             * stays in the decoder's slot until the display has drained it */
            int held=player.zero_copy && player.use_display ? nv_hold_picture(player.decoder,p) : 0;
            if(held>0 && !nv_display_supported(p->width,p->height,p->sar_num,p->sar_den)) {
                nv_release_picture(player.decoder,p->handle);held=0;
            }
            if(held>0) break;
            if(!held) {
                buffer=copy_buffer(slot);
                if(buffer>=0) break;
                if(buffer==-2) return -2;
            } else player.hold_waits++;
        }
        start_clock();
        if(audio_needs_data()) {
            player.audio_priority_skips++;player.render_skips++;player.dropped++;return 0;
        }
        if (wait_ready(true) < 0) return -1;
    }
    player.buffer[slot]=buffer;
    uint16_t *dst=slot_buffer(slot);
    /* Pictures the display compositor can scale (any supported size, not
     * only 640x480) go to it as NV12; others are converted in software. */
    unsigned w=0,h=0,sn=0,sd=0;
    if(!dst) {
        player.camera_frame[slot]=true;w=p->width;h=p->height;sn=p->sar_num;sd=p->sar_den;
        player.zero_copy_frames++;
        player.zc_luma=(uintptr_t)p->luma;player.zc_chroma=(uintptr_t)p->chroma;
        player.zc_pitch=p->pitch;player.zc_width=w;player.zc_height=h;
    } else {
        p->handle=-1;
        player.camera_frame[slot]=player.use_display && nv_nv12_size(player.decoder,&w,&h,&sn,&sd) &&
            sn<=0xffff && sd<=0xffff && nv_display_supported(w,h,sn,sd) && w*h*3/2<=FRAME_PIXELS*2;
        if(player.camera_frame[slot]) {
            nv_copy_nv12(player.decoder,(uint8_t *)dst);
            player.copy_address=(uintptr_t)dst;
            player.copied_frames++;player.copied_bytes+=w*h*3/2;
        }
    }
    if(player.camera_frame[slot]) {
        player.nv12_w[slot]=w;player.nv12_h[slot]=h;
        player.nv12_sn[slot]=sn;player.nv12_sd[slot]=sd;
    }
    int result=player.camera_frame[slot] ? 0 : nv_render_portrait(player.decoder, dst);
    if (result < 0) return -2;
    player.pts[player.produced % QUEUE_SLOTS] = e->pts_us;
    if (!player.started) {
        /* A cap deliberately holds this picture until the next deadline.
         * Source durations also cover uncapped low-rate or variable video. */
        int64_t duration = MAX(e->duration_us, player.fps ? 1000000 / player.fps : 0);
        player.prebuffer_until_us = e->pts_us > INT64_MAX - duration ?
            INT64_MAX : e->pts_us + duration;
    }
    player.produced++;
    if(!player.started && player.produced==1 && show_frame(slot)>0) player.displayed++;
    return 0;
}
static bool playback_drained(void)
{
    if (player.consumed != player.produced ||
        (player.info.audio == 1 && player.pcm_write != player.pcm_read))
        return false;
    int64_t now = clock_us();
    /* The ring empties before the two mixer DMA buffers reach I2S. */
    if (player.info.audio == 1 && !player.drain_until_us)
        player.drain_until_us = now +
            2LL * MIX_FRAME_SAMPLES * 1000000 / player.audio_rate + 1000000 / HZ;
    /* Submitting the last picture is not its presentation end. Also retain
     * the source duration when the final pictures were deliberately skipped.
     * The media clock advances past audio EOF and remains pause-aware. */
    return now >= player.drain_until_us && now >= nv_video_end(player.decoder);
}

/* Own the decoder only between control polls. No menu calls from FFmpeg's
 * interrupt callback, and no PCM underrun churn while scanning a new target. */
static bool seek_to(int64_t target)
{
    int64_t previous = clock_us();
    bool restoring = false;
    finish_display();
    release_queue();
    rb->mixer_channel_stop(CHAN);
    player.pcm_started = false;
    player.pcm_read = player.pcm_write = player.pcm_inflight = 0;
    player.produced = player.consumed = 0;
    player.started = player.eof = false;
    player.drain_until_us = player.prebuffer_until_us = 0;
    for (;;) {
        player.seek_us = -1;
        if (player.audio_request) {
            int track = player.audio_request;
            bool had_audio = player.info.audio == 1;
            player.audio_request = 0;
            if (nv_select_audio_track(player.decoder, track, &player.info) < 0)
                rb->splash(HZ, "Cannot open audio track; keeping previous");
            else if (!had_audio) {
                rb->mixer_set_frequency(player.audio_rate);
                player.audio_rate = rb->mixer_get_frequency();
                nv_set_audio_rate(player.decoder, player.audio_rate);
            }
            /* Keep the sink rate: new source rates use the normal resampler. */
            player.screen_second = -1;
        }
        player.base_us = target;
        player.audio_end = sample_time(target);
        media_clock_init(&player.clock,timer_us(),player.info.audio==1 ? player.audio_rate : 0);
        media_clock_pause(&player.clock,player.paused,timer_us());
        uint32_t start = timer_us();
        int r = nv_seek_begin(player.decoder, target);
        player.seek_call_max_us = MAX(player.seek_call_max_us, timer_us() - start);
        for (;;) {
            if (controls()) return false;
            if (player.menu_requested) playback_menu();
            if (player.quit) return false;
            if (player.seek_us >= 0 || r != NV_SEEK_MORE) break;
            rb->yield();
            start = timer_us();
            r = nv_seek_step(player.decoder);
            player.seek_steps++;
            player.seek_call_max_us = MAX(player.seek_call_max_us, timer_us() - start);
        }
        if (player.seek_us >= 0) {
            target = player.seek_us;
            restoring = false;
            continue;
        }
        if (r < 0) {
            player.seek_failures++;
            /* A demuxer can move before reporting failure. Try one explicit
             * return to the previous media position; never decode scan data. */
            if (!restoring && target != previous) {
                target = previous;
                restoring = true;
                continue;
            }
            player.error = nv_error(player.decoder);
            return false;
        }
        player.catchup = NV_CATCHUP_NONE;
        nv_set_catchup(player.decoder, player.catchup);
        if (restoring) {
            player.seek_restores++;
            rb->splash(HZ, "Seek failed; resumed previous position");
        }
        /* Seeking while paused retains that state, including menu changes. */
        player.osd_until = timer_us() + 2000000;
        return true;
    }
}

static void worker(void)
{
    struct nv_io io = {NULL, read_data, seek_data, interrupt_io};
    player.mode=video_mode;player.fps=frame_limit;player.screen_second=-1;
    player.use_display=hardware_display;player.direct_rgb_off=false;
    nv_use_hardware(hardware_decode && player.mode == NV_FULL_VIDEO);
    nv_use_zero_copy(zero_copy);
    player.error = nv_open_mode(&player.decoder, &io, player.path,
                                LCD_HEIGHT, LCD_WIDTH, player.mode, &player.info);
    if (player.error) continue_audio(player.error);
    if (!player.error && !player.quit) {
        nv_set_audio_concealment(player.decoder, audio_concealment);
        if (player.info.audio == 1 && !player.info.width && !player.info.height)
            player.mode=NV_AUDIO_ONLY;
        else if (player.mode == NV_AUDIO_ONLY && player.info.audio != 1)
            player.mode=NV_FULL_VIDEO;
        /* Reserve the decoder before optional NV12 queue allocations and
         * include that initialization in the existing open measurement. */
        nv_set_playback(player.decoder, player.fps, player.mode);
    }
    if (player.error || player.quit) goto done;
    /* Slots hold an RGB screen or, for sizes the compositor scales, the
     * owned NV12 picture, whichever is larger; audio-only needs no frames. */
    player.frame_words=LCD_WIDTH*LCD_HEIGHT;
    player.slots=MAX_FRAME_SLOTS;
    if(player.use_display && nv_display_supported(player.info.width,player.info.height,0,0)) {
        /* slots stay 32-byte aligned for the compositor and LCD DMA */
        unsigned words=((player.info.width*player.info.height*3/2+31)&~31u)/2;
        if(words>player.frame_words) player.frame_words=words;
    }
    if(player.mode!=NV_AUDIO_ONLY) {
        /* large NV12 pictures (720p: 1.4 MB each) get fewer slots, at most
         * FRAME_QUEUE_BYTES so the decoder's pictures still fit; three keep
         * one shown, one queued, one being written */
        /* zero-copy: hardware pictures need no queue memory; fewer copy
         * buffers, allocated on first use, keep the deep queue for the rest */
        player.zero_copy=zero_copy && player.use_display && hardware_decode &&
            player.mode==NV_FULL_VIDEO && nv_display_present_nv12_planes_available &&
            !rb->strcmp(player.info.video_codec,"h264");
        nv_use_zero_copy(player.zero_copy);
        unsigned slots=MAX_FRAME_SLOTS;
        while(slots>3 && slots*FRAME_PIXELS*2>FRAME_QUEUE_BYTES) slots--;
        player.slots=slots;
        if(player.zero_copy) {
            unsigned buffers=ZERO_COPY_QUEUE_BYTES/(FRAME_PIXELS*2);
            player.slots=MAX_FRAME_SLOTS;
            player.buffers=MAX(3u,MIN(buffers,(unsigned)MAX_FRAME_SLOTS));
        } else {
        player.frames=__wrap_malloc(slots*FRAME_PIXELS*2);
        /* Large owned NV12 queues are optional. A shorter one keeps the
         * hardware display for long files whose index fills the heap
         * (hardware decoding refills it in milliseconds), then the smaller
         * RGB queue preserves playback. */
        while(!player.frames && slots>3 && player.frame_words>LCD_WIDTH*LCD_HEIGHT) {
            slots--;
            player.frames=__wrap_malloc(slots*FRAME_PIXELS*2);
            if(player.frames)player.slots=slots;
        }
        if(!player.frames && player.frame_words>LCD_WIDTH*LCD_HEIGHT) {
            player.use_display=false;
            player.frame_words=LCD_WIDTH*LCD_HEIGHT;
            slots=MAX_FRAME_SLOTS;
            player.slots=MAX_FRAME_SLOTS;
            player.frames=__wrap_malloc(slots*FRAME_PIXELS*2);
        }
        if(!player.frames && !continue_audio("Not enough frame memory")) {
            player.error="Not enough frame memory";goto done;
        }
        player.buffers=player.slots;
        }
    }
    /* Use the source rate when the PCM sink supports it. Reading back the
     * selected rate also handles unsupported rates without changing pitch.
     * In particular, camera PCM at 22050 Hz needs no software rate filter. */
    if (player.info.audio == 1 && player.info.audio_rate >= 8000 &&
        player.info.audio_rate <= 96000) {
        rb->mixer_set_frequency(player.info.audio_rate);
        player.audio_rate = rb->mixer_get_frequency();
    }
    nv_set_audio_rate(player.decoder, player.audio_rate);
    if (player.info.audio < 0) rb->splash(HZ * 2, "Audio unavailable; video only");
    if (resume_videos) {
        int64_t at = resume_position(player.path, player.file_bytes);
        if (at > 0 && (player.info.duration_us <= 0 || at < player.info.duration_us))
            player.seek_us = at;
    }
    for (;;) {
        if (controls()) break;
        if (player.seek_us >= 0 && !seek_to(player.seek_us) &&
            (player.error || player.quit)) break;
        if (wait_ready(false) < 0) continue;
        if (player.eof) {
            start_clock();
            if (playback_drained()) {
                if(repeat_video && seek_to(0)) continue;
                player.finished = true;
                break;
            }
            rb->sleep(0); /* next tick: sleep(1) adds a second tick of display jitter */
            continue;
        }
        /* Caps and decoder discard can yield many batches without a visible
         * picture. React to audio pressure before decoding another batch,
         * rather than waiting for queue_video to observe the shortage. */
        if (audio_lead_short())
            update_catchup(0);
        struct nv_event e;
        uint32_t start=timer_us();
        int r = nv_next(player.decoder, &e);
        if (player.started) player.next_max_us = MAX(player.next_max_us, timer_us() - start);
        if (r < 0) {
            if (continue_audio(nv_error(player.decoder))) continue;
            player.error = nv_error(player.decoder); break;
        }
        if (r == NV_PROGRESS) continue;
        if (r == NV_END) {
            player.eof = true; continue;
        }
        r = r == NV_VIDEO ? queue_video(&e) : queue_audio(&e);
        if (r == -2) {
            if (continue_audio(nv_error(player.decoder))) continue;
            player.error = nv_error(player.decoder); break;
        }
        if (r < 0) continue;
        if (startup_ready()) start_clock();
        present();
        rb->yield();
    }
done:
    finish_display();
    release_queue();
    if (!player.error) resume_save();
    rb->mixer_channel_stop(CHAN);
    nv_close(player.decoder);
    player.decoder = NULL;
}
static enum plugin_status play_file(const void *parameter)
{
    size_t size;
    uint8_t *buffer = rb->plugin_get_audio_buffer(&size);
    if (!parameter || !buffer) return PLUGIN_ERROR;
    /* This overlay lives at the top of the audio buffer. Its image, BSS and
     * libavcodec tables must never be offered to the allocator. */
    if ((uintptr_t)buffer >= (uintptr_t)plugin_start_addr) return PLUGIN_ERROR;
    size = MIN(size, (size_t)(plugin_start_addr - buffer));
    if (size < 16 * 1024 * 1024) {
        rb->splash(HZ * 2, "Not enough video memory");
        return PLUGIN_ERROR;
    }
    rb->memset(&player, 0, sizeof(player));
    player.display_hold = -1;
    player.slots = MAX_FRAME_SLOTS;
    nv_display_reset();
    player.path = parameter; player.seek_us = -1;
    player.audio_rate = NV_RATE;
    player.osd_until=timer_us()+2000000;
    player.fd = rb->open(parameter, O_RDONLY);
    if (player.fd < 0) return PLUGIN_ERROR;
    player.file_bytes = rb->ffilesize(player.fd);
    uintptr_t aligned = ALIGN_UP((uintptr_t)buffer, 32);
    size -= aligned - (uintptr_t)buffer;
    buffer = (uint8_t *)aligned;
    player.stack = buffer; buffer += STACK_BYTES; size -= STACK_BYTES;
    if (nv_heap_init(buffer, size) < 0) { rb->close(player.fd); return PLUGIN_ERROR; }
    player.pcm = __wrap_malloc(PCM_FRAMES * 4);
    player.fallback = __wrap_malloc(LCD_WIDTH * LCD_HEIGHT * 2);
    if (!player.pcm || !player.fallback) {
        __wrap_free(player.frames);__wrap_free(player.pcm);__wrap_free(player.fallback);
        rb->close(player.fd); return PLUGIN_ERROR;
    }
    unsigned old_rate = rb->mixer_get_frequency();
    rb->audio_set_input_source(AUDIO_SRC_PLAYBACK, SRCF_PLAYBACK);
    rb->audio_set_output_source(AUDIO_SRC_PLAYBACK);
    rb->mixer_set_frequency(NV_RATE);
    rb->pcmbuf_fade(false, true);
    rb->mixer_channel_set_amplitude(CHAN, MIX_AMP_UNITY);
    backlight_ignore_timeout();
    rb->cpu_boost(true);
    rb->lcd_set_backdrop(NULL);
    rb->lcd_set_background(LCD_BLACK);
    rb->lcd_clear_display(); rb->lcd_update();
    rb->splash(0,"Opening video...");
    unsigned id = rb->create_thread(worker, player.stack, STACK_BYTES, 0,
                                    "video decoder" IF_PRIO(, PRIORITY_PLAYBACK)
                                    IF_COP(, CPU));
    if (id) rb->thread_wait(id);
    else player.error = "Cannot start video decoder";
    rb->mixer_channel_stop(CHAN);
    rb->mixer_set_frequency(old_rate);
    rb->cpu_boost(false);
    backlight_use_settings();
    rb->close(player.fd);
    __wrap_free(player.frames);__wrap_free(player.pcm);__wrap_free(player.fallback);
    rb->button_clear_queue();
    if (player.event)
        return rb->default_event_handler(player.event) == SYS_USB_CONNECTED ?
            PLUGIN_USB_CONNECTED : player.event==SYS_POWEROFF ? PLUGIN_POWEROFF : PLUGIN_OK;
    if (player.error && !player.quit) {
        rb->splash(HZ * 3, player.error);
        return PLUGIN_ERROR;
    }
    return PLUGIN_OK;
}

enum plugin_status plugin_start(const void *parameter)
{
    configfile_load(CONFIG_PATH,settings,ARRAYLEN(settings),1);
    if(parameter) return play_file(parameter);
    int selected=0;
    MENUITEM_STRINGLIST(menu,"Nano video player",NULL,"Open video","Settings","Quit");
    for(;;) switch(rb->do_menu(&menu,&selected,NULL,false)) {
    case 0: {
        char path[MAX_PATH];
        struct browse_context browse={.dirfilter=SHOW_ALL,
            .flags=BROWSE_SELECTONLY|BROWSE_NO_CONTEXT_MENU,
            .title="Open video",.root="/",.buf=path,.bufsize=sizeof(path)};
        rb->rockbox_browse(&browse);
        if(browse.flags&BROWSE_SELECTED) {
            enum plugin_status status=play_file(path);
            if(status==PLUGIN_USB_CONNECTED || status==PLUGIN_POWEROFF) return status;
        }
        break;
    }
    case 1:if(settings_menu()) return PLUGIN_USB_CONNECTED;break;
    case MENU_ATTACHED_USB:return PLUGIN_USB_CONNECTED;
    default:return PLUGIN_OK;
    }
}
