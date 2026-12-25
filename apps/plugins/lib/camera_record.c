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
#include "camera_record.h"
#include "media_clock.h"

#define W CAMERA_RECORD_WIDTH
#define H CAMERA_RECORD_HEIGHT
#define FPS CAMERA_RECORD_FPS
#define RATE CAMERA_RECORD_RATE
#define RAW_FRAME_BYTES (W * H * 3 / 2)
#ifdef HAVE_CAMERA_ENCODER
#define FRAME_BYTES CAMERA_ENCODER_PACKET_SIZE
#define ENCODER_BYTES CAMERA_ENCODER_BUFFER_SIZE
static bool use_hardware=true;
#else
#define ENCODER_BYTES 0
static bool use_hardware;
#define FRAME_BYTES RAW_FRAME_BYTES
#endif

#define PCM_BYTES 4096
#define PCM_SLOTS 64
#define IO_BYTES (64u * 1024u)
#define WRITE_BUFFER_BYTES (8u * 1024u * 1024u)
#define INDEX_ENTRIES 65536
#define FILE_LIMIT (1024u * 1024u * 1024u)

static struct {
    int fd;
    bool video, audio, input_open, have_frame, hardware, encoder_open;
    unsigned width, height, fps;
    int error;
    unsigned old_rate;
    struct media_clock clock;
    volatile uint32_t pcm_stamp;
    uint32_t end, movi, frames, audio_bytes, entries;
    unsigned avih_frames, video_frames, audio_samples, flags;
    uint8_t *pixels, *pcm, *index, *queue, *io;
    volatile uint32_t queued, drained;
    volatile bool stopping;
    volatile int writer_error;
    unsigned writer_thread, written_frames;
    volatile unsigned produced, consumed;
    volatile bool overrun;
} rec = { .fd = -1 };

static long writer_stack[8192 / sizeof(long)] CACHEALIGN_ATTR;

/* Snapshot the capture callback's sample anchor. Timeline policy and units
 * are shared with playback; callers consume a single microsecond position. */
static uint64_t record_time(uint32_t now)
{
    unsigned blocks, check;
    uint32_t stamp;
    do {
        blocks=rec.produced; stamp=rec.pcm_stamp; check=rec.produced;
    } while (blocks!=check);
    return media_clock_position(&rec.clock,now,(uint64_t)blocks*(PCM_BYTES/4),
                                stamp,PCM_BYTES/4);
}

static void le16(uint8_t *p, unsigned v) { p[0] = v; p[1] = v >> 8; }
static void le32(uint8_t *p, uint32_t v)
{ le16(p, v); le16(p + 2, v >> 16); }

size_t camera_record_buffer_size(void)
{
    return ENCODER_BYTES + FRAME_BYTES + PCM_BYTES * PCM_SLOTS + INDEX_ENTRIES * 16 + WRITE_BUFFER_BYTES + IO_BYTES + CACHEALIGN_SIZE;
}

static int write_all(const void *data, size_t bytes)
{
    const uint8_t *p = data;
    while (bytes) {
        ssize_t n = rb->write(rec.fd, p, bytes);
        if (n <= 0) return -1;
        bytes -= n; p += n;
    }
    return 0;
}

static int patch32(unsigned offset, uint32_t value)
{
    uint8_t b[4]; le32(b, value);
    return rb->lseek(rec.fd, offset, SEEK_SET) < 0 ? -1 : write_all(b, 4);
}

/* The callback runs in DMA interrupt context. It only publishes complete
 * blocks and supplies the next slot; filesystem work stays in the writer thread. */
static void pcm_ready(void **start, size_t *size)
{
    unsigned next = rec.produced + 1;
    rec.pcm_stamp = media_clock_now();
    rec.produced = next;
    if (next - rec.consumed >= PCM_SLOTS) {
        rec.overrun = true;
        *start = NULL; *size = 0;
    } else {
        *start = rec.pcm + (next % PCM_SLOTS) * PCM_BYTES;
        *size = PCM_BYTES;
    }
}

static enum pcm_dma_status pcm_status(enum pcm_dma_status status)
{
    if (status < 0) rec.overrun = true;
    return status;
}

/* Single producer (capture/UI), single consumer (file writer). Publish a
 * complete chunk only after copying its payload. No filesystem operation or
 * wait for free space belongs on the capture thread. */
static void ring_copy(void *data, uint32_t position, unsigned bytes, bool into)
{
    unsigned offset = position % WRITE_BUFFER_BYTES;
    unsigned first = bytes < WRITE_BUFFER_BYTES-offset ? bytes : WRITE_BUFFER_BYTES-offset;
    if (into) {
        rb->memcpy(rec.queue+offset, data, first);
        rb->memcpy(rec.queue, (uint8_t *)data+first, bytes-first);
    } else {
        rb->memcpy(data, rec.queue+offset, first);
        rb->memcpy((uint8_t *)data+first, rec.queue, bytes-first);
    }
}

static int chunk_flags(const char *id, const void *data, unsigned size, unsigned flags)
{
    if (rec.writer_error) return rec.writer_error;
    if (size+12 > WRITE_BUFFER_BYTES-(rec.queued-rec.drained)) return -3;
    uint8_t h[12]; rb->memcpy(h,id,4); le32(h+4,size); le32(h+8,flags);
    uint32_t position=rec.queued;
    ring_copy(h,position,12,true);
    ring_copy((void *)data,position+12,size,true);
    asm volatile("" ::: "memory");
    rec.queued=position+12+size;
    return 0;
}

static int chunk(const char *id, const void *data, unsigned size)
{ return chunk_flags(id,data,size,id[2]=='d'?0x10:0); }

static int write_queued_payload(uint32_t position, unsigned size)
{
    unsigned offset=position%WRITE_BUFFER_BYTES;
    unsigned first=size < WRITE_BUFFER_BYTES-offset ? size : WRITE_BUFFER_BYTES-offset;
    return write_all(rec.queue+offset,first) || write_all(rec.queue,size-first);
}

static void writer_run(void)
{
    for (;;) {
        if (rec.drained==rec.queued) {
            if (rec.stopping) return;
            rb->sleep(1);
            continue;
        }
        uint32_t position=rec.drained, end=rec.end;
        unsigned used=0, entries=rec.entries, frames=0, audio=0;
        bool direct=false;
        int error=0;
        /* Gather complete queued chunks without waiting for more capture.
         * The consumer cursor advances only after the entire batch reaches
         * storage, so the producer cannot overwrite uncommitted bytes. */
        while (position != rec.queued) {
            uint8_t h[12]; ring_copy(h,position,12,false);
            unsigned size=(unsigned)h[4] | (unsigned)h[5]<<8 |
                          (unsigned)h[6]<<16 | (unsigned)h[7]<<24;
            unsigned disk_size=size+(rec.video ? 8+(size&1) : 0);
            if (end+disk_size > FILE_LIMIT || (rec.video && entries==INDEX_ENTRIES)) {
                if (used) break;
                rec.writer_error=1; return;
            }
            if (disk_size > IO_BYTES-used) {
                if (used) break;
                /* Large raw frames already make efficient writes. */
                static const uint8_t zero=0;
                direct=true;
                error=(rec.video && write_all(h,8)) ||
                      write_queued_payload(position+12,size) ||
                      (rec.video && (size&1) && write_all(&zero,1));
            } else {
                if (rec.video) { rb->memcpy(rec.io+used,h,8); used+=8; }
                ring_copy(rec.io+used,position+12,size,false); used+=size;
                if (rec.video && (size&1)) rec.io[used++]=0;
            }
            if (rec.video) {
                uint8_t *entry=rec.index+entries++*16;
                rb->memcpy(entry,h,4); rb->memcpy(entry+4,h+8,4);
                le32(entry+8,end-rec.movi); le32(entry+12,size);
            }
            end+=disk_size;
            if (h[2]=='d') frames++;
            else audio+=size;
            position+=12+size;
            if (direct) break;
        }
        if (error || (!direct && write_all(rec.io,used))) {
            rb->ftruncate(rec.fd,rec.end);
            rb->lseek(rec.fd,rec.end,SEEK_SET);
            rec.writer_error=-1; return;
        }
        rec.end=end; rec.entries=entries;
        rec.written_frames+=frames; rec.audio_bytes+=audio;
        asm volatile("" ::: "memory");
        rec.drained=position;
    }
}

/* Header uses explicit byte layout, independent of compiler packing. */
static int header(void)
{
    uint8_t h[384];
    rb->memset(h, 0, sizeof(h));
    rb->memcpy(h, "RIFF", 4);
    if (!rec.video) {
        rb->memcpy(h + 8, "WAVEfmt ", 8); le32(h + 16, 16);
        le16(h + 20, 1); le16(h + 22, 1);
        le32(h + 24, RATE); le32(h + 28, RATE * 2);
        le16(h + 32, 2); le16(h + 34, 16);
        rb->memcpy(h + 36, "data", 4);
        rec.end = 44;
        return write_all(h, rec.end);
    }
    rb->memcpy(h + 8, "AVI LIST", 8);
    rb->memcpy(h + 20, "hdrlavih", 8); le32(h + 28, 56);
    le32(h + 32, 1000000 / rec.fps);
    le32(h + 36, (rec.hardware ? 2500000/8 : RAW_FRAME_BYTES * FPS) + (rec.audio ? RATE * 2 : 0));
    rec.flags = 44; le32(h + rec.flags, 0x110);
    rec.avih_frames = 48;
    le32(h + 56, rec.audio ? 2 : 1);
    le32(h + 60, FRAME_BYTES); le32(h + 64, rec.width); le32(h + 68, rec.height);
    unsigned p = 88;
    rb->memcpy(h + p, "LIST", 4); le32(h + p + 4, 116);
    rb->memcpy(h + p + 8, "strlstrh", 8); le32(h + p + 16, 56);
    unsigned s = p + 20;
    rb->memcpy(h + s, rec.hardware ? "vidsH264" : "vidsNV12", 8);
    le32(h + s + 20, 1); le32(h + s + 24, rec.fps);
    rec.video_frames = s + 32;
    le32(h + s + 36, FRAME_BYTES); le32(h + s + 40, 0xffffffff);
    le16(h + s + 52, rec.width); le16(h + s + 54, rec.height);
    s += 56;
    rb->memcpy(h + s, "strf", 4); le32(h + s + 4, 40);
    le32(h + s + 8, 40); le32(h + s + 12, rec.width); le32(h + s + 16, rec.height);
    le16(h + s + 20, 1); le16(h + s + 22, 12);
    rb->memcpy(h + s + 24, rec.hardware ? "H264" : "NV12", 4); le32(h + s + 28, rec.hardware ? FRAME_BYTES : RAW_FRAME_BYTES);
    p += 124;
    if (rec.audio) {
        rb->memcpy(h + p, "LIST", 4); le32(h + p + 4, 92);
        rb->memcpy(h + p + 8, "strlstrh", 8); le32(h + p + 16, 56);
        s = p + 20; rb->memcpy(h + s, "auds", 4);
        le32(h + s + 20, 2); le32(h + s + 24, RATE * 2);
        rec.audio_samples = s + 32;
        le32(h + s + 36, PCM_BYTES / 2); le32(h + s + 40, 0xffffffff);
        le32(h + s + 44, 2);
        s += 56;
        rb->memcpy(h + s, "strf", 4); le32(h + s + 4, 16);
        le16(h + s + 8, 1); le16(h + s + 10, 1);
        le32(h + s + 12, RATE); le32(h + s + 16, RATE * 2);
        le16(h + s + 20, 2); le16(h + s + 22, 16);
        p += 100;
    }
    le32(h + 16, p - 20);
    rb->memcpy(h + p, "LIST", 4); le32(h + p + 4, 4);
    rb->memcpy(h + p + 8, "movi", 4);
    rec.movi = p + 8; rec.end = p + 12;
    return write_all(h, rec.end);
}

void camera_record_set_hardware(bool enabled) { use_hardware=enabled; }

bool camera_record_active(void) { return rec.fd >= 0; }
unsigned camera_record_seconds(void)
{ return record_time(media_clock_now()) / 1000000; }

int camera_record_open(void *memory, size_t bytes, bool video, bool audio, bool builtin_mic,
                       char *path, size_t path_bytes)
{
    if (rec.fd >= 0 || bytes < camera_record_buffer_size() || (!video && !audio))
        return -1;
    rb->memset(&rec, 0, sizeof(rec)); rec.fd = -1;
    rec.pixels = (uint8_t *)ALIGN_UP((uintptr_t)memory, CACHEALIGN_SIZE);
    rec.pcm = rec.pixels + FRAME_BYTES;
    rec.index = rec.pcm + PCM_BYTES * PCM_SLOTS;
    rec.io = rec.index + INDEX_ENTRIES * 16;
    rec.queue = rec.io + IO_BYTES;
    rec.video = video; rec.audio = audio;
    rec.hardware=video && use_hardware;
    rec.width=rec.hardware?640:W; rec.height=rec.hardware?480:H;
    rec.fps=rec.hardware?30:FPS;
    const char *dir = video ? "/DCIM" : "/Recordings";
    if (!rb->dir_exists(dir) && rb->mkdir(dir) < 0) return -1;
    for (unsigned i = 1; i <= 9999; i++) {
        rb->snprintf(path, path_bytes, "%s/%s_%04u.%s", dir,
                     video ? "VID" : "REC", i, video ? "AVI" : "WAV");
        rec.fd = rb->open(path, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (rec.fd >= 0) break;
        if (!rb->file_exists(path)) return -1;
    }
    if (rec.fd < 0) return -1;
    if (header()) {
        rb->close(rec.fd); rec.fd = -1; rb->remove(path); return -1;
    }
#ifdef HAVE_CAMERA_ENCODER
    if (rec.hardware) {
        int rc=rb->camera->encoder_open(rec.queue+WRITE_BUFFER_BYTES,ENCODER_BYTES);
        if (rc) { rb->close(rec.fd); rec.fd=-1; rb->remove(path); return rc; }
        rec.encoder_open=true;
    }
#endif
    rec.writer_thread=rb->create_thread(writer_run,writer_stack,sizeof(writer_stack),0,
                         "camera writer" IF_PRIO(, PRIORITY_USER_INTERFACE) IF_COP(, CPU));
    if (!rec.writer_thread) {
#ifdef HAVE_CAMERA_ENCODER
        if (rec.encoder_open) rb->camera->encoder_close();
#endif
        rb->close(rec.fd); rec.fd=-1; rb->remove(path); return -1;
    }
    if (audio) {
        rec.old_rate = rb->mixer_get_frequency();
        rb->pcm_init_recording();
        rb->audio_set_input_source(AUDIO_SRC_MIC, SRCF_RECORDING |
                                  (builtin_mic ? SRCF_BUILTIN_MIC : 0));
        rb->audio_set_recording_gain(rb->global_settings->rec_mic_gain,
                                    rb->global_settings->rec_mic_gain, AUDIO_GAIN_MIC);
        rb->mixer_set_frequency(RATE);
        rec.input_open = true;
    }
    rec.pcm_stamp = media_clock_now();
    media_clock_init(&rec.clock,rec.pcm_stamp,audio ? RATE : 0);
    if (audio)
        rb->pcm_record_data(pcm_ready, pcm_status, rec.pcm, PCM_BYTES);
    return 0;
}

int camera_record_poll(void)
{
    if (rec.fd < 0) return -1;
    record_time(media_clock_now());
    if (rec.error) return rec.error;
    if (rec.writer_error) return rec.error=rec.writer_error;
    if (rec.audio) {
        static int16_t mono[PCM_BYTES / 4];
        while (rec.consumed != rec.produced) {
            const int16_t *source = (int16_t *)(rec.pcm + (rec.consumed % PCM_SLOTS) * PCM_BYTES);
            /* Codec route a01 swaps the microphone ADC into the left slot. */
            for (unsigned i = 0; i < ARRAYLEN(mono); i++) mono[i] = source[i * 2];
            rec.error = chunk("01wb", mono, sizeof(mono));
            if (rec.error) return rec.error;
            rec.consumed++;
            rb->yield();
        }
        if (rec.overrun) return rec.error = -2;
    }
    rb->reset_poweroff_timer();
    return 0;
}

int camera_record_frame(const struct camera_frame *f)
{
    if (camera_record_poll()) return rec.error;
    if (!rec.video || f->width < W || f->height < H) return -1;
    uint32_t now=media_clock_now();
    uint64_t time=record_time(now);
#ifdef IPOD_NANO5G
    /* Timestamp the captured image, not the later encoder invocation. Old
     * frames left behind by a storage/encoder stall must not stretch motion. */
    uint32_t age=now-f->timestamp;
    if (age>time) return 0;
    time-=age;
#endif
    unsigned due = (time * rec.fps + 500000) / 1000000 + 1;
#ifdef HAVE_CAMERA_ENCODER
    if (rec.hardware) {
        if (due<=rec.frames) return 0;
        /* Keep timestamps aligned after short capture gaps without an unbounded
         * catch-up loop. The iPod OS also bounds one repeat request to three frames. */
        unsigned repeats=rec.have_frame && due>rec.frames+1 ? MIN(3u,due-rec.frames-1) : 0;
        /* AVI has a fixed frame clock. Empty chunks hold the previous image
         * without re-encoding it; omitting these slots would shorten the video
         * timeline whenever more than three frames were missed. */
        while (rec.frames+repeats+1<due) {
            rec.error=chunk_flags("00dc",rec.pixels,0,0);
            if (rec.error) return rec.error;
            rec.frames++;
            if (camera_record_poll()) return rec.error;
        }
        for (unsigned i=0;i<=repeats;i++) {
            size_t size=0; bool key;
            rec.error=rb->camera->encoder_frame(i<repeats?NULL:f,rec.pixels,
                                               FRAME_BYTES,&size,&key);
            if (rec.error) return rec.error += CAMERA_RECORD_ENCODER_ERROR_BASE;
            rec.error=chunk_flags("00dc",rec.pixels,size,key?0x10:0);
            if (rec.error) return rec.error;
            rec.frames++; rec.have_frame=true;
            if (camera_record_poll()) return rec.error;
        }
        return 0;
    }
#endif
    if (due <= rec.frames) return 0;
    /* Repeat the last complete image when capture/storage misses a deadline,
     * keeping the video timeline aligned with continuous microphone samples. */
    while (rec.have_frame && rec.frames + 1 < due) {
        if ((rec.error = chunk("00db", rec.pixels, RAW_FRAME_BYTES))) return rec.error;
        rec.frames++;
        if (camera_record_poll()) return rec.error;
    }
    unsigned xstep = ((unsigned)f->width << 16) / W;
    unsigned ystep = ((unsigned)f->height << 16) / H;
    for (unsigned y = 0, sy = 0; y < H; y++, sy += ystep) {
        const uint8_t *s = f->y + (sy >> 16) * f->stride;
        for (unsigned x = 0, sx = 0; x < W; x++, sx += xstep)
            rec.pixels[y * W + x] = s[sx >> 16];
    }
    for (unsigned y = 0, sy = 0; y < H / 2; y++, sy += ystep) {
        const uint8_t *s = f->cbcr + (sy >> 16) * f->stride;
        for (unsigned x = 0, sx = 0; x < W; x += 2, sx += 2 * xstep) {
            unsigned col = (sx >> 16) & ~1u;
            rec.pixels[W * H + y * W + x] = s[col];
            rec.pixels[W * H + y * W + x + 1] = s[col + 1];
        }
    }
    rec.have_frame = true;
    rec.error = chunk("00db", rec.pixels, RAW_FRAME_BYTES);
    if (!rec.error) rec.frames++;
    return rec.error;
}

int camera_record_close(void)
{
    if (rec.fd < 0) return 0;
    media_clock_pause(&rec.clock,true,media_clock_now());
    if (rec.input_open) {
        rb->pcm_stop_recording();
        rb->pcm_close_recording();
        /* Restore clocks before the route releases speaker suppression. */
        rb->mixer_set_frequency(rec.old_rate);
        rb->audio_set_input_source(AUDIO_SRC_PLAYBACK, 0);
        rec.input_open = false;
    }
    camera_record_poll();
#ifdef HAVE_CAMERA_ENCODER
    if (rec.encoder_open) {
        int rc=rb->camera->encoder_close();
        if (rc && !rec.error) rec.error=CAMERA_RECORD_ENCODER_ERROR_BASE+rc;
        rec.encoder_open=false;
    }
#endif
    rec.stopping=true;
    rb->thread_wait(rec.writer_thread);
    rec.writer_thread=0;
    int result = rec.writer_error ? rec.writer_error : rec.error;
    uint32_t end = rec.end;
    if (rec.video) {
        uint8_t h[8]; rb->memcpy(h, "idx1", 4); le32(h + 4, rec.entries * 16);
        bool indexed = !write_all(h, 8) && !write_all(rec.index, rec.entries * 16);
        if (indexed) end += 8 + rec.entries * 16;
        else {
            rb->ftruncate(rec.fd, end);
            result = -1;
        }
        if (patch32(rec.flags, indexed ? 0x110 : 0x100) ||
            patch32(rec.movi - 4, rec.end - rec.movi) ||
            patch32(rec.avih_frames, rec.written_frames) || patch32(rec.video_frames, rec.written_frames) ||
            (rec.audio && patch32(rec.audio_samples, rec.audio_bytes / 2))) result = -1;
    } else if (patch32(40, rec.audio_bytes)) result = -1;
    if (patch32(4, end - 8)) result = -1;
    if (rb->close(rec.fd) < 0) result = -1;
    rec.fd = -1;
    return result;
}

