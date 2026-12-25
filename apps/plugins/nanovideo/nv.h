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

#ifndef NANOVIDEO_NV_H
#define NANOVIDEO_NV_H
#include <stddef.h>
#include <stdint.h>

/* All calls, including close, belong to one decoder thread. Buffers returned
 * by next remain valid only until the next call. No platform headers or
 * FFmpeg structures cross this boundary. IO returns negative on failure,
 * zero on EOF; seek uses 0/1/2, or NV_SEEK_SIZE for a size query. */
#define NV_SEEK_SIZE 0x10000
#define NV_RATE 44100
#define NV_MAX_PIXELS (1280 * 720)
struct nv_io {
    void *opaque;
    int (*read)(void *, uint8_t *, int);
    int64_t (*seek)(void *, int64_t, int);
    int (*interrupted)(void *);
};
struct nv_audio_track {
    int number, total; /* 1-based within related audio tracks; 0 if unselected */
    int fallback; /* selected a different track from the preferred one */
    char language[16];
};
struct nv_info {
    int width, height; /* 0:0 when the file has no video track */
    int audio; /* 1: usable, 0: absent, -1: no usable related audio track */
    int audio_rate; /* source Hz, 0 if absent/unknown */
    int64_t duration_us; /* -1 if unknown */
    int fps_num, fps_den;
    char video_codec[32], audio_codec[32];
    struct nv_audio_track audio_track;
};
/* PROGRESS yields after a discarded picture, a bounded packet/state batch,
 * or a recovered audio error so the caller can service controls/presentation.
 * No output is due. A single demux/decode call's runtime is not bounded. */
enum { NV_END, NV_VIDEO, NV_AUDIO, NV_PROGRESS };
struct nv_event {
    int type;
    int64_t pts_us;
    int64_t duration_us;
    const int16_t *pcm; /* selected output rate, interleaved stereo */
    int samples;
};
struct nv_decoder;
/* Latest observed video presentation end, including filtered pictures. Valid
 * at EOF; reset on seek. Zero for audio-only playback or no observed video.
 * Missing source durations use the nominal cadence. */
int64_t nv_video_end(struct nv_decoder *);
struct nv_audio_option {
    int number, selected, supported, rate, channels;
    char codec[32], language[16], title[64];
};
/* Related tracks only, numbered as in nv_info.audio_track. Listing does not
 * open decoders; supported means known codec/parameter eligibility, not a
 * guarantee that initialization will fit in memory. */
int nv_audio_option(struct nv_decoder *, int number, struct nv_audio_option *);
/* Open the requested track before releasing the old decoder. On failure,
 * return -1 with the old track/state/info intact. On success, update audio
 * info and require a seek before next() (the current track is a no-op).
 * The caller must stop its PCM sink
 * and discard queued sound before switching. Output rate remains unchanged. */
int nv_select_audio_track(struct nv_decoder *, int number, struct nv_info *);
enum { NV_FULL_VIDEO, NV_KEYFRAMES, NV_AUDIO_ONLY };
/* Returns an error string on failure, NULL on success. Always close *out,
 * including after a failed open. Output fits in out_width * out_height.
 * Admission mode; use nv_set_playback to configure presentation before next.
 * Audio selection tries usable alternatives if the preferred track cannot
 * open or exceeds known limits, preserving video/program association.
 * A file containing only supported audio selects audio-only automatically.
 * Audio-only opens supported audio without requiring a usable video decoder.
 * If no audio can be opened, normal video admission and playback apply.
 * An audio-only open cannot switch to video without reopening the file. */
const char *nv_open_mode(struct nv_decoder **out, const struct nv_io *io,
                        const char *filename, int out_width, int out_height,
                        int mode, struct nv_info *info);
/* Set once after open, before next and optional display queue allocation.
 * Selects/reserves the eligible hardware backend after mode/audio are known.
 * 0 fps retains the source rate. Keyframes
 * trade motion detail for less decoding. Audio keeps its original timeline. */
void nv_set_playback(struct nv_decoder *, int fps, int mode);
/* Catch-up when decoding falls behind the media clock (full-video mode only):
 * NV_CATCHUP_NONE decodes everything, NV_CATCHUP_NONREF skips pictures no
 * other picture refers to, NV_CATCHUP_KEYFRAME also drops video packets up
 * to the next key packet (one jump), then behaves like NONREF. */
enum { NV_CATCHUP_NONE, NV_CATCHUP_NONREF, NV_CATCHUP_KEYFRAME };
void nv_set_catchup(struct nv_decoder *, int level);
/* 1: the video index holds a key packet within `us` of media time after the
 * current video position; 0: it holds none (a keyframe jump would drop video
 * at least that long); -1: no video index to tell. */
int nv_key_within(struct nv_decoder *, int64_t us);
/* Set once after open, before next. Defaults to NV_RATE. The caller must
 * configure its PCM sink and playback clock to the same rate. */
void nv_set_audio_rate(struct nv_decoder *, int rate);
/* Set after open. Default is strict. When enabled, skip at most eight
 * consecutive invalid-data audio decoder errors, yielding after each one.
 * Preserve codec/resampler state and timestamps; the PCM sink fills gaps.
 * At EOF, pad a known missing tail by at most one second of packet timing.
 * Unknown durations are not guessed. Allocation/IO/parameter errors stay
 * fatal. Seeking clears pending gaps/budget; report counters are cumulative. */
void nv_set_audio_concealment(struct nv_decoder *, int enabled);
int nv_next(struct nv_decoder *, struct nv_event *); /* event or negative */
/* Convert current video frame to letterboxed, native little-endian RGB565. */
int nv_render(struct nv_decoder *, uint16_t *pixels);
/* Compose the file's rotation and the LCD's clockwise quarter turn in one
 * pass; output dimensions are the open() height by width. */
int nv_render_portrait(struct nv_decoder *, uint16_t *pixels);
#define NV_CAMERA_BYTES (640 * 480 * 3 / 2)
/* Size of the current video frame if it can be shown as NV12 by the display
 * compositor (8-bit or High 10 4:2:0, any matrix and range, rotation by
 * quarter turns: the size is the turned one; the LCD-filling open() size);
 * 0 if it needs nv_render. */
/* sar: sample aspect ratio, 0:0 when unknown or square */
int nv_nv12_size(struct nv_decoder *, unsigned *width, unsigned *height,
                 unsigned *sar_num, unsigned *sar_den);
/* Copy that frame into caller-owned, tightly packed NV12 (Y then UV,
 * width x height x 3/2 bytes). The owned copy remains valid across
 * decoding, seeking and hardware failure. */
void nv_copy_nv12(struct nv_decoder *, uint8_t *nv12);
/* Software display fallback for a normalized, owned NV12 queue slot. */
int nv_render_nv12(struct nv_decoder *, const uint8_t *, unsigned w, unsigned h,
                   unsigned sar_num, unsigned sar_den, uint16_t *pixels);
/* Zero-copy: the current video frame shown in place from the hardware
 * decoder's picture instead of nv_copy_nv12. Only 8-bit BT.601 limited-range
 * hardware pictures without rotation qualify (others need the copy's
 * rewrite). A width that is not a multiple of 8 is shown 1..7 columns
 * narrower with the sample aspect ratio corrected. The returned planes stay
 * valid, also across seeking and hardware fallback, until released; release
 * every held picture before nv_close. Returns 1 held, 0 copy instead, -1 all
 * presentation pictures are held: show or drop one, then retry. */
struct nv_picture {
    const uint8_t *luma, *chroma;
    unsigned pitch, width, height, sar_num, sar_den;
    int handle;
};
int nv_hold_picture(struct nv_decoder *, struct nv_picture *);
void nv_retain_picture(struct nv_decoder *, int handle);   /* one more reference */
void nv_release_picture(struct nv_decoder *, int handle);
/* default on; applies to frames returned from now on */
void nv_use_zero_copy(int enabled);
/* Cooperative seeking: begin/step return 0 when ready, NV_SEEK_MORE when
 * another step is needed, negative on failure. Each step scans at most 16
 * packets and may reposition the demuxer once (its IO cost is not bounded).
 * The caller may service UI between calls; begin can replace a pending seek.
 * Do not call next/render while pending or after failure. Start another seek
 * to recover, or close. No packets from an incomplete scan may be played. */
#define NV_SEEK_MORE 1
int nv_seek_begin(struct nv_decoder *, int64_t relative_us);
int nv_seek_step(struct nv_decoder *);
/* Drop video and release its decoder/render allocations while preserving
 * demux position, audio decoder, resampler and PCM timeline. Returns 1 when
 * audio is available and the transition succeeds, 0 otherwise. Allowed after
 * a video-specific open/decode/render failure or an intentional video stop.
 * Audio/IO errors and incomplete/failed seeks cannot be recovered this way.
 * Finish any display DMA using caller-owned frames before freeing its queue.
 * Video cannot be restored without reopening the file. */
int nv_continue_audio(struct nv_decoder *);
const char *nv_error(struct nv_decoder *);
void nv_close(struct nv_decoder *);
const char *nv_backend(struct nv_decoder *);
void nv_use_hardware(int enabled); /* applies when opening the next video */
void nv_report(struct nv_decoder *, char *, unsigned);
#endif
