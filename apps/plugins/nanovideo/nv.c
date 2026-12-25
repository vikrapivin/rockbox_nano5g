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
/* FFmpeg is a separate LGPL-2.1-or-later dependency; its notices are retained. */

#include "nv.h"
#include "rpza.h"
#include "hardware.h"
#include "halfscale.h"
#include "native420.h"
#include "nv12_matrix.h"
#include "nv12_rotate.h"
#include "../lib/pixel_rotate.h"
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>
#include "libavformat/avformat.h"
#include "libavcodec/avcodec.h"
#include "libavutil/cpu.h"
#include "libavutil/opt.h"
#include "libavutil/mathematics.h"
#include "libavutil/display.h"
#include "libavutil/intfloat.h"
#include "libswscale/swscale.h"
#include "libavutil/crc.h"
#include "libavutil/pixdesc.h"
#include "libavutil/imgutils.h"
#include "libswresample/swresample.h"

#define IO_BYTES 32768
#define PCM_SAMPLES 16384
#define AUDIO_ERROR_LIMIT 8
#define DECODE_STEPS 16
#define MAX_CODED_PIXELS (3840 * 2160)
struct nv_decoder {
    struct nv_io io;
    AVFormatContext *format;
    AVIOContext *avio;
    AVCodecContext *codec[2];
    AVPacket *packet;
    AVFrame *frame;
    struct SwsContext *scale;
    struct SwrContext *resample;
    AVChannelLayout input_layout;
    int input_rate, input_format, output_rate;
    int stream[2], active, packet_ready, drain;
    int width, height;
    int rotation;
    int source_width, source_height, source_format, aspect_num, aspect_den;
    int scaled_width, scaled_height, colorspace, full_range;
    uint16_t *rotated;
    int64_t origin, next_pts[2], video_step, video_end;
    int64_t audio_next_sample;
    int audio_timeline_valid;
    bool audio_pending; /* Retain a new-format frame while draining old PCM. */
    int fps, video_mode;
    bool untimed_video, hardware_considered, video_error;
    int catchup, key_wait, seek_key_wait;
    int64_t resume_pts;           /* stream time of the key packet a jump resumed at */
    bool palette_pending;
    uint8_t catchup_palette[AVPALETTE_SIZE];
    unsigned seek_recover[2];
    int seek_state; /* 0: ready, 1: position scan, 2: scan packets, -1: failed */
    int64_t seek_us, seek_target, seek_window, seek_start, seek_end, seek_key;
    struct nv12_matrix nv12m;
    uint8_t *nv12tmp[2];          /* 10-bit reduction, pre-rotation copy */
    size_t nv12tmp_bytes[2];
    int64_t display_after;
    int16_t pcm[PCM_SAMPLES * 2];
    const char *error;
    struct nv_audio_track audio_track;
    bool conceal_audio;
    bool manual_audio;
    unsigned audio_errors, audio_skipped, audio_error_run, audio_untimed;
    uint64_t audio_tail_silence;
    int64_t audio_packet_end, audio_gap_end;
};

static int read_data(void *opaque, uint8_t *buf, int size)
{
    struct nv_decoder *d = opaque;
    int n = d->io.read(d->io.opaque, buf, size);
    return n > 0 ? n : n == 0 ? AVERROR_EOF : AVERROR(EIO);
}
static int64_t seek_data(void *opaque, int64_t offset, int whence)
{
    struct nv_decoder *d = opaque;
    int64_t n = d->io.seek(d->io.opaque, offset, whence & ~AVSEEK_FORCE);
    return n < 0 ? AVERROR(EIO) : n;
}
static int interrupted(void *opaque)
{
    struct nv_decoder *d = opaque;
    return d->io.interrupted && d->io.interrupted(d->io.opaque);
}
static int fail(struct nv_decoder *d, const char *error)
{
    d->error = error;
    d->video_error = false;
    return -1;
}
static int fail_kind(struct nv_decoder *d, int kind, const char *error)
{
    fail(d, error);
    d->video_error = kind == 0;
    return -1;
}
static const char *open_video_failed(struct nv_decoder *d, const char *error)
{
    fail_kind(d, 0, error);
    return error;
}
/* The demuxer, audio decoder, resampler and sample timeline stay alive. A
 * video failure must not restart, duplicate or discard already decoded PCM. */
int nv_continue_audio(struct nv_decoder *d)
{
    if (!d || !d->codec[1] || d->seek_state ||
        (d->error && !d->video_error)) return 0;
    if (d->stream[0] >= 0) {
        d->format->streams[d->stream[0]]->discard = AVDISCARD_ALL;
        if (d->packet->stream_index == d->stream[0]) {
            av_packet_unref(d->packet);
            d->packet_ready = 0;
        }
    }
    if (d->active == 0) d->active = -1;
    if (!d->audio_pending) av_frame_unref(d->frame);
    nv_hardware_close(d->codec[0]);
    avcodec_free_context(&d->codec[0]);
    sws_freeContext(d->scale);
    d->scale = NULL;
    av_freep(&d->rotated);
    for (int i = 0; i < 2; ++i) {
        av_freep(&d->nv12tmp[i]);
        d->nv12tmp_bytes[i] = 0;
    }
    d->video_mode = NV_AUDIO_ONLY;
    d->catchup = d->key_wait = d->seek_key_wait = 0;
    d->video_error = false;
    d->error = NULL;
    return 1;
}
const char *nv_error(struct nv_decoder *d)
{
    return d && d->error ? d->error : "Video decoder failed";
}
void nv_close(struct nv_decoder *d)
{
    if (!d) return;
    sws_freeContext(d->scale);
    swr_free(&d->resample);
    av_channel_layout_uninit(&d->input_layout);
    av_packet_free(&d->packet);
    av_frame_free(&d->frame);
    nv_hardware_close(d->codec[0]);
    avcodec_free_context(&d->codec[0]);
    avcodec_free_context(&d->codec[1]);
    avformat_close_input(&d->format);
    if (d->avio) av_freep(&d->avio->buffer);
    avio_context_free(&d->avio);
    av_free(d->rotated);
    av_free(d->nv12tmp[0]);
    av_free(d->nv12tmp[1]);
    av_free(d);
}
/* Large originals can use a decoder's reduced IDCT/reference pictures.
 * Retain full quality inside the ordinary limit; otherwise choose the least
 * reduction that fits it. This does not make unsupported codecs scalable. */
static int video_lowres(const AVCodecParameters *p, const AVCodec *codec)
{
    if (p->width <= 0 || p->height <= 0 ||
        (int64_t)p->width * p->height > MAX_CODED_PIXELS)
        return -1;
    for (int shift = 0; shift <= FFMIN(codec->max_lowres, 3); shift++) {
        int w = AV_CEIL_RSHIFT(p->width, shift);
        int h = AV_CEIL_RSHIFT(p->height, shift);
        if ((int64_t)w * h <= NV_MAX_PIXELS) return shift;
    }
    return -1;
}

static int open_codec(struct nv_decoder *d, int kind)
{
    AVCodecParameters *p = d->format->streams[d->stream[kind]]->codecpar;
    const AVCodec *codec = avcodec_find_decoder(p->codec_id);
    if (p->codec_id == AV_CODEC_ID_AAC)
        codec = avcodec_find_decoder_by_name("aac_fixed");
    if (p->codec_id == AV_CODEC_ID_AC3)
        codec = avcodec_find_decoder_by_name("ac3_fixed");
    if (!codec) return -1;
    AVCodecContext *c = d->codec[kind] = avcodec_alloc_context3(codec);
    if (!c || avcodec_parameters_to_context(c, p) < 0) return -1;
    /* The LATM wrapper shares AAC's integer engine. Request it for profiles
     * known to use that engine; unknown/other profiles keep the float path. */
    if (p->codec_id == AV_CODEC_ID_AAC_LATM &&
        (p->profile == AV_PROFILE_AAC_LOW || p->profile == AV_PROFILE_AAC_HE ||
         p->profile == AV_PROFILE_AAC_HE_V2))
        c->request_sample_fmt = AV_SAMPLE_FMT_S32P;
    /* DTS core's bitexact path uses fixed-point synthesis. The default
     * floating-point filter is costly on this soft-float ARM target. */
    if (p->codec_id == AV_CODEC_ID_DTS) c->flags |= AV_CODEC_FLAG_BITEXACT;
    /* The RGB565 player has no alpha compositing. VP6A can omit the
     * independent alpha decode while retaining the same opaque pixels. */
    if (p->codec_id == AV_CODEC_ID_VP6A) c->skip_alpha = 1;
    c->thread_count = 1;
    c->thread_type = 0;
    c->max_pixels = NV_MAX_PIXELS;
    if (kind == 0) {
        c->lowres = video_lowres(p, codec);
        if (c->lowres < 0) return -1;
        /* FFmpeg checks coded dimensions before reducing them. Keep that
         * bound separate from the unchanged decoded-frame/render limit. */
        c->max_pixels = FFMIN((int64_t)NV_MAX_PIXELS << (2 * c->lowres),
                             MAX_CODED_PIXELS);
    }
    c->max_samples = PCM_SAMPLES * 8;
    c->pkt_timebase = d->format->streams[d->stream[kind]]->time_base;
    /* pictures decoded from missing references (black and green blocks after
     * a keyframe jump) are withheld, not shown */
    c->flags &= ~AV_CODEC_FLAG_OUTPUT_CORRUPT;
    AVDictionary *options = NULL;
    /* Use the authored stereo substream when present. This can skip later
     * surround substreams; files without one still use the normal mixer. */
    if (p->codec_id == AV_CODEC_ID_TRUEHD || p->codec_id == AV_CODEC_ID_MLP)
        av_dict_set(&options, "downmix", "stereo", 0);
    int result = avcodec_open2(c, codec, &options);
    av_dict_free(&options);
    return result;
}
/* Never attach audio from a different transport program to this video.
 * Files without program associations may use any of their audio tracks. */
static bool related_audio(struct nv_decoder *d, unsigned stream)
{
    if (d->stream[0] < 0) return true;
    AVProgram *program = NULL;
    bool associated = false;
    while ((program = av_find_program_from_stream(d->format, program,
                                                  d->stream[0]))) {
        associated = true;
        for (unsigned i = 0; i < program->nb_stream_indexes; ++i)
            if (program->stream_index[i] == stream) return true;
    }
    return !associated;
}
static bool audio_limits(int rate, int channels)
{
    /* Unknown parameters may become available with the first decoded frame;
     * audio_frame enforces the limits again before producing PCM. */
    return (!rate || (rate >= 8000 && rate <= 96000)) &&
           channels >= 0 && channels <= 8;
}
static int audio_index(struct nv_decoder *d, int number)
{
    if (!d || !d->format || number < 1) return -1;
    for (unsigned i = 0; i < d->format->nb_streams; ++i)
        if (d->format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO &&
            related_audio(d, i) && !--number) return i;
    return -1;
}
int nv_audio_option(struct nv_decoder *d, int number, struct nv_audio_option *out)
{
    int index = audio_index(d, number);
    if (index < 0 || !out) return 0;
    AVStream *s = d->format->streams[index];
    AVCodecParameters *p = s->codecpar;
    memset(out, 0, sizeof(*out));
    out->number = number;
    out->selected = index == d->stream[1];
    out->rate = p->sample_rate;
    out->channels = p->ch_layout.nb_channels;
    out->supported = avcodec_find_decoder(p->codec_id) &&
                     audio_limits(out->rate, out->channels);
    snprintf(out->codec, sizeof(out->codec), "%s", avcodec_get_name(p->codec_id));
    const AVDictionaryEntry *language = av_dict_get(s->metadata, "language", NULL, 0);
    const AVDictionaryEntry *title = av_dict_get(s->metadata, "title", NULL, 0);
    snprintf(out->language, sizeof(out->language), "%s", language ? language->value : "und");
    snprintf(out->title, sizeof(out->title), "%s", title ? title->value : "");
    return 1;
}
int nv_select_audio_track(struct nv_decoder *d, int number, struct nv_info *info)
{
    struct nv_audio_option option;
    if (!info || !nv_audio_option(d, number, &option) || !option.supported) return -1;
    int index = audio_index(d, number);
    if (index == d->stream[1]) return 0;
    AVCodecContext *previous = d->codec[1];
    int previous_index = d->stream[1];
    d->codec[1] = NULL;
    d->stream[1] = index;
    if (open_codec(d, 1) < 0 ||
        !audio_limits(d->codec[1]->sample_rate, d->codec[1]->ch_layout.nb_channels)) {
        avcodec_free_context(&d->codec[1]);
        d->codec[1] = previous;
        d->stream[1] = previous_index;
        return -1;
    }
    avcodec_free_context(&previous);
    if (previous_index >= 0) d->format->streams[previous_index]->discard = AVDISCARD_ALL;
    d->format->streams[index]->discard = AVDISCARD_DEFAULT;
    info->audio = 1;
    info->audio_rate = d->codec[1]->sample_rate;
    info->audio_track.number = number;
    info->audio_track.total = d->audio_track.total;
    info->audio_track.fallback = 0;
    snprintf(info->audio_track.language, sizeof(info->audio_track.language), "%s", option.language);
    snprintf(info->audio_codec, sizeof(info->audio_codec), "%s", option.codec);
    d->audio_track = info->audio_track;
    d->manual_audio = true;
    /* Queued packets, PCM and references belong to the old selection. The
     * ordinary seek path flushes them before decoding the new stream. */
    d->seek_state = -1;
    return 0;
}
static void select_audio(struct nv_decoder *d, struct nv_info *info)
{
    int preferred = av_find_best_stream(d->format, AVMEDIA_TYPE_AUDIO,
                                        -1, d->stream[0], NULL, 0);
    const AVCodec *decoder = NULL;
    int supported = av_find_best_stream(d->format, AVMEDIA_TYPE_AUDIO,
                                        -1, d->stream[0], &decoder, 0);
    info->audio = info->audio_rate = 0;
    memset(&info->audio_track, 0, sizeof(info->audio_track));
    unsigned count = d->format->nb_streams;
    for (unsigned i = 0; i < count; ++i) {
        AVCodecParameters *p = d->format->streams[i]->codecpar;
        if (p->codec_type != AVMEDIA_TYPE_AUDIO || !related_audio(d, i)) continue;
        info->audio_track.total++;
        if (info->audio == 0 || (int)i == preferred)
            snprintf(info->audio_codec, sizeof(info->audio_codec), "%s",
                     avcodec_get_name(p->codec_id));
        info->audio = -1;
    }
    /* Preserve the normal preference first, then FFmpeg's best supported
     * track. If initialization fails, try the remaining tracks in file order.
     * max_streams bounds both the attempts and this visited mask to 32. */
    uint32_t tried = 0;
    d->stream[1] = -1;
    for (unsigned attempt = 0; attempt < count + 2; ++attempt) {
        int index = attempt == 0 ? preferred : attempt == 1 ? supported :
                    (int)attempt - 2;
        if (index < 0 || (unsigned)index >= count || index >= 32 ||
            (tried & (1u << index))) continue;
        tried |= 1u << index;
        AVStream *stream = d->format->streams[index];
        AVCodecParameters *p = stream->codecpar;
        if (p->codec_type != AVMEDIA_TYPE_AUDIO || !related_audio(d, index) ||
            !audio_limits(p->sample_rate, p->ch_layout.nb_channels)) continue;
        d->stream[1] = index;
        if (open_codec(d, 1) < 0 ||
            !audio_limits(d->codec[1]->sample_rate,
                          d->codec[1]->ch_layout.nb_channels)) {
            avcodec_free_context(&d->codec[1]);
            d->stream[1] = -1;
            continue;
        }
        info->audio = 1;
        info->audio_rate = d->codec[1]->sample_rate;
        snprintf(info->audio_codec, sizeof(info->audio_codec), "%s",
                 avcodec_get_name(p->codec_id));
        for (int i = 0; i <= index; ++i)
            if (d->format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO &&
                related_audio(d, i)) info->audio_track.number++;
        info->audio_track.fallback = index != preferred;
        const AVDictionaryEntry *language = av_dict_get(stream->metadata, "language", NULL, 0);
        snprintf(info->audio_track.language, sizeof(info->audio_track.language), "%s",
                 language ? language->value : "und");
        break;
    }
    d->audio_track = info->audio_track;
    /* Unselected audio need not be parsed/queued by demuxers that honor
     * discard. Already probed packets are still filtered by nv_next. */
    for (unsigned i = 0; i < count; ++i)
        if ((int)i != d->stream[1] &&
            d->format->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO)
            d->format->streams[i]->discard = AVDISCARD_ALL;
}
const char *nv_open_mode(struct nv_decoder **out, const struct nv_io *io,
                        const char *filename, int width, int height, int mode,
                        struct nv_info *info)
{
    *out = NULL;
    if (width < 2 || height < 2 || width > 1024 || height > 1024)
        return "Invalid display dimensions";
    av_log_set_level(AV_LOG_QUIET);
    av_max_alloc(16 * 1024 * 1024);
    struct nv_decoder *d = av_mallocz(sizeof(*d));
    if (!d) return "Not enough video memory";
    d->resume_pts = AV_NOPTS_VALUE;
    *out = d;
    d->io = *io;
    d->width = width;
    d->height = height;
    d->output_rate = NV_RATE;
    d->active = -1;
    d->display_after = INT64_MIN;
    d->audio_packet_end = d->audio_gap_end = AV_NOPTS_VALUE;
    d->stream[0] = d->stream[1] = -1;
    d->format = avformat_alloc_context();
    uint8_t *buffer = av_malloc(IO_BYTES);
    if (buffer)
        d->avio = avio_alloc_context(buffer, IO_BYTES, 0, d,
                                     read_data, NULL, seek_data);
    if (!d->avio) av_free(buffer);
    d->packet = av_packet_alloc();
    d->frame = av_frame_alloc();
    if (!d->format || !d->avio || !d->packet || !d->frame)
        return "Not enough video memory";
    d->format->pb = d->avio;
    d->format->flags |= AVFMT_FLAG_CUSTOM_IO;
    d->format->interrupt_callback = (AVIOInterruptCB){interrupted, d};
    d->format->probesize = 1024 * 1024;
    d->format->max_analyze_duration = 2 * AV_TIME_BASE;
    d->format->max_streams = 32;
    /* Only caller-owned IO is allowed. MOV external data references and
     * Matroska external tracks cannot open additional files or URLs. */
    AVDictionary *options = NULL;
    av_dict_set(&options, "protocol_whitelist", "", 0);
    /* MPEG-TS gives every unbounded video PES a 200 KiB pooled buffer, and
     * probing queues packets until audio parameters are known: on 32 MiB
     * that exhausts the heap. Smaller packets are reassembled by parsers. */
    av_dict_set(&options, "max_packet_size", "16384", 0);
    /* Applying an MP4 edit list rebuilds the whole sample index. For a
     * 46-minute file that is 4.5 MiB held twice, which leaves no block for
     * the hardware frame stores. Long files apply a single edit as a start
     * offset instead; short clips keep exact multiple-edit handling. */
    if (d->io.seek && d->io.seek(d->io.opaque, 0, NV_SEEK_SIZE) > 32 * 1024 * 1024)
        av_dict_set(&options, "advanced_editlist", "0", 0);
    int ret = avformat_open_input(&d->format, filename, NULL, &options);
    av_dict_free(&options);
    if (ret < 0) return "Cannot read video container";
    d->untimed_video = !strcmp(d->format->iformat->name, "h264") ||
                       !strcmp(d->format->iformat->name, "hevc");
    /* H.264/HEVC discovery needs parameter sets and timestamps, not reconstructed
     * pictures. Avoid pixel decoding during probing; the playback decoder
     * still receives every buffered packet. */
    unsigned probe_streams=d->format->nb_streams;
    AVDictionary **probe=av_calloc(probe_streams,sizeof(*probe));
    if(!probe && probe_streams) return "Not enough video memory";
    for(unsigned i=0;i<probe_streams;i++) {
        if(d->format->streams[i]->codecpar->codec_id==AV_CODEC_ID_H264 ||
           d->format->streams[i]->codecpar->codec_id==AV_CODEC_ID_HEVC ||
           (mode==NV_AUDIO_ONLY &&
            d->format->streams[i]->codecpar->codec_type==AVMEDIA_TYPE_VIDEO))
            av_dict_set(&probe[i],"skip_frame","all",0);
        if(d->format->streams[i]->codecpar->codec_id==AV_CODEC_ID_VP6A)
            av_dict_set(&probe[i],"skip_alpha","1",0);
        else if(d->format->streams[i]->codecpar->codec_id==AV_CODEC_ID_TRUEHD ||
                d->format->streams[i]->codecpar->codec_id==AV_CODEC_ID_MLP)
            av_dict_set(&probe[i],"downmix","stereo",0);
    }
    ret=avformat_find_stream_info(d->format,probe);
    for(unsigned i=0;i<probe_streams;i++) av_dict_free(&probe[i]);
    av_free(probe);
    if(ret<0) return "Cannot read video container";
    d->stream[0] = av_find_best_stream(d->format, AVMEDIA_TYPE_VIDEO,
                                      -1, -1, NULL, 0);
    if (d->stream[0] < 0) d->stream[0] = -1;
    AVStream *v = d->stream[0] >= 0 ? d->format->streams[d->stream[0]] : NULL;
    info->width = v ? v->codecpar->width : 0;
    info->height = v ? v->codecpar->height : 0;
    d->origin = d->format->start_time == AV_NOPTS_VALUE ? 0 : d->format->start_time;
    info->duration_us = d->format->duration == AV_NOPTS_VALUE ? -1 : d->format->duration;
    /* IVF stores a frame count, not a duration in timestamp ticks. FFmpeg's
     * compatibility estimate assumes one tick per frame, which can make a
     * variable-rate file look milliseconds long and clamp player seeks. Keep
     * its packet timestamps; determining the true end would require a scan. */
    if (!strcmp(d->format->iformat->name, "ivf")) info->duration_us = -1;
    AVRational rate = v ? av_guess_frame_rate(d->format, v, NULL) : (AVRational){0, 1};
    info->fps_num=rate.num;info->fps_den=rate.den;
    snprintf(info->video_codec,sizeof(info->video_codec),"%s",v ? avcodec_get_name(v->codecpar->codec_id) : "none");
    snprintf(info->audio_codec,sizeof(info->audio_codec),"none");
    d->video_step = rate.num > 0 && rate.den > 0 ?
        av_rescale_q(1, av_inv_q(rate), AV_TIME_BASE_Q) : 40000;
    if (d->video_step <= 0) d->video_step = 40000;
    select_audio(d, info);
    if ((mode == NV_AUDIO_ONLY || !v) && info->audio == 1) {
        /* Keep video metadata for reports, but do not open or allocate a
         * video decoder. Demuxers may skip its payload where supported. */
        d->video_mode = NV_AUDIO_ONLY;
        if (v) v->discard = AVDISCARD_ALL;
        return NULL;
    }
    if (!v) return "No supported audio or video track";
    const AVPacketSideData *matrix = av_packet_side_data_get(
        v->codecpar->coded_side_data, v->codecpar->nb_coded_side_data,
        AV_PKT_DATA_DISPLAYMATRIX);
    if (matrix && matrix->size >= 9 * sizeof(int32_t)) {
        double angle = -av_display_rotation_get((const int32_t *)matrix->data);
        if (isfinite(angle)) d->rotation = ((int)lrint(angle / 90) * 90 % 360 + 360) % 360;
        if (d->rotation) {
            d->rotated = av_malloc(width * height * sizeof(uint16_t));
            if (!d->rotated) return open_video_failed(d, "Not enough video memory");
        }
    }
    const AVCodec *video_codec = avcodec_find_decoder(v->codecpar->codec_id);
    if (!video_codec)
        return open_video_failed(d, "Video codec unsupported");
    if (video_lowres(v->codecpar, video_codec) < 0)
        return open_video_failed(d, "Video exceeds decoder resolution limits");
    if (open_codec(d, 0) < 0) return open_video_failed(d, "Cannot open video decoder");
    return NULL;
}
static void audio_timing(struct nv_decoder *d, struct nv_event *e)
{
    if (!e->samples) return;
    /* Container timestamps can be coarser than one audio sample (Matroska
     * commonly uses milliseconds). Keep continuous decoded PCM on a sample
     * timeline; otherwise the player inserts/trims samples at every rounded
     * packet boundary. Preserve discontinuities larger than one source tick.
     * This is media timestamp normalization, not a second playback clock. */
    AVRational sample_timebase = {1, d->output_rate};
    int64_t first = av_rescale_q(e->pts_us, AV_TIME_BASE_Q, sample_timebase);
    int64_t quantum = av_rescale_q_rnd(1,
        d->format->streams[d->stream[1]]->time_base, sample_timebase, AV_ROUND_UP);
    int64_t tolerance = quantum > 1 ? quantum : 0;
    int64_t delta = av_sat_sub64(first, d->audio_next_sample);
    if (d->audio_timeline_valid && delta >= -tolerance && delta <= tolerance)
        first = d->audio_next_sample;
    e->pts_us = av_rescale_q(first, sample_timebase, AV_TIME_BASE_Q);
    d->audio_next_sample = av_sat_add64(first, e->samples);
    d->audio_timeline_valid = 1;
}

/* IEEE binary32 to signed PCM, nearest/even like the default converter.
 * Scaling by 2^15 only moves the exponent. Avoid soft-float multiplication
 * and lrintf on ARM1176. Exceptional/huge inputs retain the library path,
 * whose float-to-long overflow behavior is platform dependent. */
static int float_s16(float input)
{
    uint32_t bits = av_float2int(input);
    uint32_t magnitude = bits & 0x7fffffff;
    if (magnitude >= 0x47000000) return INT_MAX;
    if (magnitude >= 0x3f800000) return bits >> 31 ? -32768 : 32767;
    if (magnitude <= 0x37800000) return 0; /* Includes +/-0.5 PCM ties. */
    unsigned shift = 135 - (magnitude >> 23);
    unsigned mantissa = (magnitude & 0x7fffff) | 0x800000;
    unsigned whole = mantissa >> shift;
    unsigned fraction = mantissa & ((1u << shift) - 1);
    unsigned half = 1u << (shift - 1);
    whole += fraction > half || (fraction == half && (whole & 1));
    return bits >> 31 ? -(int)whole : (int)FFMIN(whole, 32767);
}
static int resample_tail(struct nv_decoder *d, struct nv_event *e)
{
    uint8_t *output = (uint8_t *)d->pcm;
    int n = swr_convert(d->resample, &output, PCM_SAMPLES, NULL, 0);
    if (n < 0) return fail(d, "Cannot drain audio");
    if (!n) return NV_END;
    e->type = NV_AUDIO; e->pcm = d->pcm; e->samples = n;
    e->pts_us = d->next_pts[1];
    e->duration_us = av_rescale(n, AV_TIME_BASE, d->output_rate);
    audio_timing(d, e);
    d->next_pts[1] = av_sat_add64(e->pts_us, e->duration_us);
    return NV_AUDIO;
}
static int audio_frame(struct nv_decoder *d, struct nv_event *e)
{
    AVFrame *f = d->frame;
    if (f->sample_rate < 8000 || f->sample_rate > 96000 ||
        f->ch_layout.nb_channels < 1 || f->ch_layout.nb_channels > 8)
        return fail(d, "Unsupported audio rate or channel count");
    /* Same-rate stereo needs no resampling or matrix. Keep an
     * existing resampler once opened: it may still own delayed samples.
     * The frame remains valid until next(), including while PCM is queued. */
    if (!d->resample && f->sample_rate == d->output_rate &&
        f->ch_layout.nb_channels == 2 &&
        (f->ch_layout.order == AV_CHANNEL_ORDER_UNSPEC ||
         (f->ch_layout.order == AV_CHANNEL_ORDER_NATIVE &&
          f->ch_layout.u.mask == AV_CH_LAYOUT_STEREO)) &&
        f->nb_samples >= 0 && f->nb_samples <= PCM_SAMPLES) {
        const int16_t *pcm = d->pcm;
        int n = f->nb_samples;
        if (f->format == AV_SAMPLE_FMT_S16)
            pcm = (const int16_t *)f->extended_data[0];
        else if (f->format == AV_SAMPLE_FMT_S16P) {
            const int16_t *left = (const int16_t *)f->extended_data[0];
            const int16_t *right = (const int16_t *)f->extended_data[1];
            for (int i = 0; i < n; i++) {
                d->pcm[2*i] = left[i];
                d->pcm[2*i+1] = right[i];
            }
        } else if (f->format == AV_SAMPLE_FMT_S32) {
            const int32_t *input = (const int32_t *)f->extended_data[0];
            for (int i = 0; i < 2*n; i++) d->pcm[i] = input[i] >> 16;
        } else if (f->format == AV_SAMPLE_FMT_S32P) {
            const int32_t *left = (const int32_t *)f->extended_data[0];
            const int32_t *right = (const int32_t *)f->extended_data[1];
            for (int i = 0; i < n; i++) {
                d->pcm[2*i] = left[i] >> 16;
                d->pcm[2*i+1] = right[i] >> 16;
            }
        } else if (f->format == AV_SAMPLE_FMT_FLT || f->format == AV_SAMPLE_FMT_FLTP) {
            bool planar = f->format == AV_SAMPLE_FMT_FLTP;
            const float *left = (const float *)f->extended_data[0];
            const float *right = planar ? (const float *)f->extended_data[1] : left + 1;
            unsigned stride = planar ? 1 : 2;
            for (int i = 0; i < n; i++) {
                int l = float_s16(left[i*stride]), r = float_s16(right[i*stride]);
                if (l == INT_MAX || r == INT_MAX) { pcm = NULL; break; }
                d->pcm[2*i] = l;
                d->pcm[2*i+1] = r;
            }
        } else pcm = NULL;
        if (pcm) {
            e->pcm = pcm;
            e->samples = n;
            e->duration_us = av_rescale(n, AV_TIME_BASE, d->output_rate);
            audio_timing(d, e);
            return NV_AUDIO;
        }
    }
    if (!d->resample || d->input_rate != f->sample_rate ||
        d->input_format != f->format ||
        av_channel_layout_compare(&d->input_layout, &f->ch_layout)) {
        /* A format change must not discard the old filter's delayed PCM.
         * Return it in bounded events, retaining this decoded frame until
         * the next call can submit it to the new resampler. */
        if (d->resample) {
            int r = resample_tail(d, e);
            if (r != NV_END) {
                d->audio_pending = r == NV_AUDIO;
                return r;
            }
        }
        d->audio_pending = false;
        swr_free(&d->resample);
        av_channel_layout_uninit(&d->input_layout);
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (av_channel_layout_copy(&d->input_layout, &f->ch_layout) < 0 ||
            swr_alloc_set_opts2(&d->resample, &stereo, AV_SAMPLE_FMT_S16,
                               d->output_rate, &f->ch_layout, f->format,
                               f->sample_rate, 0, NULL) < 0 ||
            /* The default resampler chooses float even for integer AAC/PCM.
             * ARM1176 has no usable FPU here; preserve 32-bit precision using
             * the fixed-point resampler and mixer instead. */
            av_opt_set_sample_fmt(d->resample, "internal_sample_fmt", AV_SAMPLE_FMT_S32P, 0) < 0 ||
            swr_init(d->resample) < 0)
            return fail(d, "Cannot convert audio");
        d->input_rate = f->sample_rate;
        d->input_format = f->format;
    }
    uint8_t *output = (uint8_t *)d->pcm;
    /* The filter delay can be a fractional output sample. Rounding it to
     * whole samples here can make continuous PCM look one sample early/late,
     * causing the queue to insert silence or trim audio. A common multiple
     * of both rates retains that fraction until timestamp conversion. */
    int64_t delay_base = (int64_t)f->sample_rate * d->output_rate;
    int64_t delay = swr_get_delay(d->resample, delay_base);
    int samples = swr_convert(d->resample, &output, PCM_SAMPLES,
                              (const uint8_t **)f->extended_data, f->nb_samples);
    if (samples < 0) return fail(d, "Cannot resample audio");
    e->pts_us = av_sat_sub64(e->pts_us, av_rescale(delay, AV_TIME_BASE, delay_base));
    e->pcm = d->pcm;
    e->samples = samples;
    e->duration_us = av_rescale(samples, AV_TIME_BASE, d->output_rate);
    audio_timing(d, e);
    return NV_AUDIO;
}
/* Packet timing can locate missing audio, but damaged/unbounded durations
 * must not generate arbitrarily long silence. A later valid frame's actual
 * PTS remains authoritative; queue_audio fills those gaps in the PCM sink. */
static int64_t audio_packet_end(struct nv_decoder *d)
{
    AVStream *stream = d->format->streams[d->stream[1]];
    AVRational timebase = stream->time_base;
    int64_t duration = av_rescale_q(d->packet->duration, timebase, AV_TIME_BASE_Q);
    if (duration <= 0 || duration > AV_TIME_BASE) return AV_NOPTS_VALUE;
    int64_t first = d->packet->pts;
    if (first == AV_NOPTS_VALUE)
        first = FFMAX(d->next_pts[1], d->audio_gap_end);
    else
        first = av_sat_sub64(av_rescale_q(first, timebase, AV_TIME_BASE_Q), d->origin);
    int64_t end = av_sat_add64(first, duration);
    /* A damaged short final frame can inherit a full nominal frame duration.
     * Only synthetic silence is capped; valid decoded PCM is never trimmed. */
    if (d->format->duration > 0) end = FFMIN(end, d->format->duration);
    if (stream->duration > 0 && stream->start_time != AV_NOPTS_VALUE) {
        int64_t stream_end = av_sat_sub64(av_rescale_q(
            av_sat_add64(stream->start_time, stream->duration), timebase, AV_TIME_BASE_Q), d->origin);
        end = FFMIN(end, stream_end);
    }
    return end;
}
static bool skip_damaged_audio(struct nv_decoder *d)
{
    if (d->audio_errors < UINT_MAX) d->audio_errors++;
    if (!d->conceal_audio || d->audio_error_run >= AUDIO_ERROR_LIMIT) return false;
    d->audio_error_run++;
    if (d->audio_skipped < UINT_MAX) d->audio_skipped++;
    int64_t gap = av_sat_sub64(d->audio_packet_end, d->next_pts[1]);
    if (d->audio_packet_end != AV_NOPTS_VALUE && gap > 0 && gap <= AV_TIME_BASE)
        d->audio_gap_end = FFMAX(d->audio_gap_end, d->audio_packet_end);
    else if (d->audio_packet_end == AV_NOPTS_VALUE || gap > AV_TIME_BASE)
        if (d->audio_untimed < UINT_MAX) d->audio_untimed++;
    /* FFmpeg consumes invalid compressed data. Keep overlap/reservoir state
     * and resampler history; flushing on every error damages the next frame.
     * Retry receive before submitting another packet, bounded by this budget. */
    d->active = 1;
    return true;
}
static int audio_tail(struct nv_decoder *d, struct nv_event *e)
{
    if (d->audio_gap_end == AV_NOPTS_VALUE) return NV_END;
    AVRational samples = {1, d->output_rate};
    int64_t first = d->audio_timeline_valid ? d->audio_next_sample :
        av_rescale_q(d->next_pts[1], AV_TIME_BASE_Q, samples);
    int64_t last = av_rescale_q(d->audio_gap_end, AV_TIME_BASE_Q, samples);
    if (last <= first) { d->audio_gap_end = AV_NOPTS_VALUE; return NV_END; }
    int n = FFMIN(last - first, PCM_SAMPLES);
    memset(d->pcm, 0, n * 2 * sizeof(*d->pcm));
    e->type = NV_AUDIO; e->pcm = d->pcm; e->samples = n;
    e->pts_us = av_rescale_q(first, samples, AV_TIME_BASE_Q);
    e->duration_us = av_rescale_q(n, samples, AV_TIME_BASE_Q);
    audio_timing(d, e);
    d->next_pts[1] = av_sat_add64(e->pts_us, e->duration_us);
    d->audio_tail_silence += n;
    return NV_AUDIO;
}
/* Decide after audio availability and the requested presentation mode are
 * known, before the player allocates its optional display queue. Default
 * callers that omit nv_set_playback are initialized by their first next(). */
static void prepare_hardware(struct nv_decoder *d)
{
    if (d->hardware_considered) return;
    d->hardware_considered = true;
    /* Hardware adapters consume the original coded geometry. A reduced
     * software context must never send them full-resolution packets. */
    if (d->codec[0] && d->codec[0]->lowres) return;
    if (d->video_mode == NV_FULL_VIDEO ||
        (d->video_mode == NV_KEYFRAMES && d->untimed_video))
        nv_hardware_attach(d->codec[0]);
}
static bool skip_capped_packet(struct nv_decoder *d)
{
    AVPacket *p = d->packet;
    if (!d->fps || p->pts == AV_NOPTS_VALUE ||
        (p->dts != AV_NOPTS_VALUE && p->dts != p->pts) ||
        !(p->flags & AV_PKT_FLAG_KEY) || p->side_data_elems)
        return false;
    /* These decoders reconstruct each packet independently, including any
     * per-frame Huffman tables. Intra coding alone is insufficient: FFV1
     * retains entropy state, and MJPEG may retain tables from earlier JPEGs.
     * Keep side-data packets so parameter/configuration changes take effect. */
    enum AVCodecID id = d->codec[0]->codec_id;
    if (id != AV_CODEC_ID_HUFFYUV && id != AV_CODEC_ID_FFVHUFF &&
        id != AV_CODEC_ID_UTVIDEO)
        return false;
    AVRational time_base = d->format->streams[d->stream[0]]->time_base;
    int64_t pts = av_sat_sub64(av_rescale_q(p->pts, time_base, AV_TIME_BASE_Q),
                              d->origin);
    if (pts >= d->display_after) return false;
    int64_t duration = av_rescale_q(p->duration, time_base, AV_TIME_BASE_Q);
    if (duration <= 0) duration = d->video_step;
    /* A following packet without timestamps must still start after this
     * omitted picture. The observed EOF bound was recorded at demux time. */
    d->next_pts[0] = av_sat_add64(pts, duration);
    return true;
}

/* Container key flags are insufficient for RPZA files with skipped blocks. */
static bool packet_key(struct nv_decoder *d, const AVPacket *p)
{
    if (d->codec[0] && d->codec[0]->codec_id == AV_CODEC_ID_RPZA)
        return nv_rpza_keyframe(p->data, p->size, d->codec[0]->width,
                               d->codec[0]->height);
    return (p->flags & AV_PKT_FLAG_KEY) != 0;
}

int nv_next(struct nv_decoder *d, struct nv_event *e)
{
    if (d->seek_state) return fail(d, "Seek has not completed");
    prepare_hardware(d);
    memset(e, 0, sizeof(*e));
    /* Discarded packets/pictures can otherwise keep this call busy until a
     * distant keyframe or display deadline. Preserve decoder state across
     * short batches so the caller can apply pause/seek and present its queue. */
    for (unsigned step = 0; step < DECODE_STEPS; step++) {
        if (interrupted(d)) return fail(d, "Playback interrupted");
        if (d->active >= 0) {
            int kind = d->active;
            int r = 0;
            bool fresh = !(kind == 1 && d->audio_pending);
            if (fresh) {
                av_frame_unref(d->frame);
                r = kind == 0 ? nv_hardware_receive(d->codec[kind], d->frame) :
                                avcodec_receive_frame(d->codec[kind], d->frame);
            }
            if (r == 0) {
                d->seek_recover[kind] = 0;
                int64_t pts = d->frame->best_effort_timestamp;
                /* After a keyframe jump: leading pictures of an open GOP
                 * (before the key picture) and pictures with decode errors
                 * reference what the jump skipped. */
                if (kind == 0 && ((d->frame->flags & AV_FRAME_FLAG_CORRUPT) || d->frame->decode_error_flags ||
                    (d->resume_pts != AV_NOPTS_VALUE && pts != AV_NOPTS_VALUE && pts < d->resume_pts)))
                    continue;
                /* Elementary streams have no container PTS. Once the codec
                 * parses timing (for example SPS VUI), use its source rate
                 * instead of retaining the initial 25 fps fallback. */
                if (kind == 0 && pts == AV_NOPTS_VALUE) {
                    AVRational rate = d->codec[0]->framerate;
                    if (rate.num > 0 && rate.den > 0) {
                        int64_t step = av_rescale_q(1, av_inv_q(rate), AV_TIME_BASE_Q);
                        if (step > 0) d->video_step = step;
                    }
                }
                e->pts_us = pts == AV_NOPTS_VALUE ? d->next_pts[kind] :
                    av_sat_sub64(av_rescale_q(pts,
                        d->format->streams[d->stream[kind]]->time_base,
                        AV_TIME_BASE_Q), d->origin);
                if (kind == 1 && pts == AV_NOPTS_VALUE)
                    e->pts_us = FFMAX(e->pts_us, d->audio_gap_end);
                e->duration_us = d->video_step;
                if (kind == 0 && d->frame->duration > 0) {
                    int64_t duration = av_rescale_q(d->frame->duration,
                        d->format->streams[d->stream[0]]->time_base, AV_TIME_BASE_Q);
                    if (duration > 0) e->duration_us = duration;
                }
                e->type = kind == 0 ? NV_VIDEO : audio_frame(d, e);
                if (e->type < 0) return -1;
                d->next_pts[kind] = av_sat_add64(e->pts_us, e->duration_us);
                if (kind == 0)
                    d->video_end = FFMAX(d->video_end, d->next_pts[0]);
                if (kind == 1 && e->samples) {
                    d->audio_error_run = 0;
                    if (d->next_pts[1] >= d->audio_gap_end)
                        d->audio_gap_end = AV_NOPTS_VALUE;
                }
                if (kind == 0 && ((d->video_mode == NV_KEYFRAMES &&
                    !(d->frame->flags & AV_FRAME_FLAG_KEY)) || e->pts_us < d->display_after)) {
                    e->type = NV_PROGRESS;
                    return NV_PROGRESS;
                }
                if (kind == 0) {
                    /* Keep media timestamps and every audio sample. This cap
                     * avoids scaling/copying; reference decoding is unchanged. */
                    if (d->fps) d->display_after = av_sat_add64(e->pts_us, 1000000 / d->fps);
                }
                return e->type;
            }
            if (r == AVERROR_INVALIDDATA && d->seek_recover[kind]) {
                d->seek_recover[kind]--;
                avcodec_flush_buffers(d->codec[kind]);
            } else if (kind == 1 && r == AVERROR_INVALIDDATA && skip_damaged_audio(d)) {
                e->type = NV_PROGRESS;
                return NV_PROGRESS;
            } else if (r != AVERROR(EAGAIN) && r != AVERROR_EOF)
                return fail_kind(d, kind, "Damaged media or insufficient memory");
            d->active = -1;
        }
        if (d->packet_ready) {
            int kind = d->packet->stream_index == d->stream[0] ? 0 : 1;
            /* Ogg Theora (and some AVI writers) store a repeated picture as an
             * empty packet; libavcodec rejects a zero-size packet with data. */
            if (!d->packet->size && !d->packet->side_data_elems) {
                av_packet_unref(d->packet);
                d->packet_ready = 0;
                continue;
            }
            /* VP6/FFV1 ignore frame discard; VP9 and the AV1 wrapper do not
             * update NONKEY discard at runtime. Container key packets are
             * independent refresh points; drop other packets
             * in this explicitly sparse playback mode. */
            if (kind == 0 && (d->key_wait || d->seek_key_wait)) {
                if (packet_key(d, d->packet)) {
                    if (d->key_wait) {
                        /* start clean: no references from before the jump in
                         * the software decoder or the hardware slots */
                        nv_hardware_reset(d->codec[0]);
                        avcodec_flush_buffers(d->codec[0]);
                        d->resume_pts = d->packet->pts;
                    }
                    d->key_wait = d->seek_key_wait = 0;
                } else {
                    /* A discarded delta picture can carry the next palette.
                     * Demuxers provide the full map, so retaining the latest
                     * one is sufficient without retaining skipped pictures. */
                    size_t size;
                    const uint8_t *pal = av_packet_get_side_data(d->packet,
                        AV_PKT_DATA_PALETTE, &size);
                    if (pal && size == AVPALETTE_SIZE) {
                        memcpy(d->catchup_palette, pal, size);
                        d->palette_pending = true;
                    }
                    av_packet_unref(d->packet);
                    d->packet_ready = 0;
                    continue;
                }
            }
            if (kind == 0 && (d->video_mode == NV_AUDIO_ONLY ||
                (d->video_mode == NV_KEYFRAMES &&
                 (d->codec[0]->codec_id == AV_CODEC_ID_VP9 ||
                  d->codec[0]->codec_id == AV_CODEC_ID_AV1 ||
                  d->codec[0]->codec_id == AV_CODEC_ID_FFV1 ||
                  d->codec[0]->codec_id == AV_CODEC_ID_VP6 ||
                  d->codec[0]->codec_id == AV_CODEC_ID_VP6F ||
                  d->codec[0]->codec_id == AV_CODEC_ID_VP6A) &&
                 !(d->packet->flags & AV_PKT_FLAG_KEY)))) {
                av_packet_unref(d->packet);
                d->packet_ready = 0;
                continue;
            }
            if (kind == 0 && skip_capped_packet(d)) {
                av_packet_unref(d->packet);
                d->packet_ready = 0;
                continue;
            }
            if (kind == 0 && d->palette_pending) {
                size_t size;
                const uint8_t *pal = av_packet_get_side_data(d->packet,
                    AV_PKT_DATA_PALETTE, &size);
                /* This packet's own palette is newer than the retained map. */
                if (!pal) {
                    uint8_t *dst = av_packet_new_side_data(d->packet,
                        AV_PKT_DATA_PALETTE, AVPALETTE_SIZE);
                    if (!dst) return fail_kind(d, 0, "Cannot retain video palette");
                    memcpy(dst, d->catchup_palette, AVPALETTE_SIZE);
                }
                /* The packet retains side data if send returns EAGAIN. */
                d->palette_pending = false;
            }
            int r = kind == 0 ? nv_hardware_send(d->codec[kind], d->packet) :
                               avcodec_send_packet(d->codec[kind], d->packet);
            if (kind == 1 && r != AVERROR(EAGAIN))
                d->audio_packet_end = audio_packet_end(d);
            /* Seek preroll can start in an incomplete frame. Its separate
             * bounded resync retains the existing flush behavior. Normal
             * audio damage below instead preserves codec overlap/history. */
            if (r == AVERROR_INVALIDDATA && d->seek_recover[kind]) {
                d->seek_recover[kind]--;
                av_packet_unref(d->packet);
                d->packet_ready = 0;
                avcodec_flush_buffers(d->codec[kind]);
                continue;
            }
            if (kind == 1 && r == AVERROR_INVALIDDATA && skip_damaged_audio(d)) {
                av_packet_unref(d->packet);
                d->packet_ready = 0;
                e->type = NV_PROGRESS;
                return NV_PROGRESS;
            }
            if (r < 0 && r != AVERROR(EAGAIN))
                return fail_kind(d, kind, "Damaged media or insufficient memory");
            if (r == 0) {
                av_packet_unref(d->packet);
                d->packet_ready = 0;
            }
            d->active = kind;
            continue;
        }
        if (d->drain) {
            /* EOF must drain both decoders (including reordered B frames),
             * then the resampler's delayed samples. */
            if (d->drain <= 2) {
                int kind = d->drain++ - 1;
                if (!d->codec[kind]) continue;
                int r = kind == 0 ? nv_hardware_send(d->codec[kind], NULL) :
                                   avcodec_send_packet(d->codec[kind], NULL);
                if (kind == 1 && r == AVERROR_INVALIDDATA && skip_damaged_audio(d)) {
                    e->type = NV_PROGRESS;
                    return NV_PROGRESS;
                }
                if (r < 0 && r != AVERROR_EOF)
                    return fail_kind(d, kind, "Cannot drain decoder");
                d->active = kind;
                continue;
            }
            if (d->resample) {
                int r = resample_tail(d, e);
                if (r != NV_END) return r;
            }
            return audio_tail(d, e);
        }
        int r = av_read_frame(d->format, d->packet);
        if (r == AVERROR_EOF) { d->drain = 1; continue; }
        if (r < 0) return fail(d, "Cannot read video packet");
        if ((d->packet->stream_index != d->stream[0] &&
             d->packet->stream_index != d->stream[1]) ||
            (d->video_mode == NV_AUDIO_ONLY &&
             d->packet->stream_index == d->stream[0])) {
            av_packet_unref(d->packet);
            continue;
        }
        if (d->packet->size > 4 * 1024 * 1024)
            return fail_kind(d, d->packet->stream_index == d->stream[0] ? 0 : 1,
                             "Media packet is too large");
        /* Retain the source end even when keyframe/catch-up filtering avoids
         * decoding the final pictures. DTS is not a presentation timestamp. */
        if (d->packet->stream_index == d->stream[0] &&
            d->packet->pts != AV_NOPTS_VALUE) {
            AVRational time_base = d->format->streams[d->stream[0]]->time_base;
            int64_t pts = av_sat_sub64(av_rescale_q(d->packet->pts,
                                      time_base, AV_TIME_BASE_Q), d->origin);
            int64_t duration = av_rescale_q(d->packet->duration,
                                            time_base, AV_TIME_BASE_Q);
            if (duration <= 0) duration = d->video_step;
            d->video_end = FFMAX(d->video_end, av_sat_add64(pts, duration));
        }
        d->packet_ready = 1;
    }
    e->type = NV_PROGRESS;
    return NV_PROGRESS;
}
int64_t nv_video_end(struct nv_decoder *d)
{
    return d->codec[0] && d->video_mode != NV_AUDIO_ONLY ? d->video_end : 0;
}
static bool nv12_scratch(struct nv_decoder *d,int i,size_t bytes)
{
    if(d->nv12tmp_bytes[i]>=bytes) return true;
    av_freep(&d->nv12tmp[i]);
    d->nv12tmp_bytes[i]=0;
    d->nv12tmp[i]=av_malloc(bytes);
    if(!d->nv12tmp[i]) return false;
    d->nv12tmp_bytes[i]=bytes;
    return true;
}
int nv_nv12_size(struct nv_decoder *d,unsigned *width,unsigned *height,
                 unsigned *sar_num,unsigned *sar_den)
{
    AVFrame *f=d->frame;
    AVRational sar=f->sample_aspect_ratio;
    bool ten=f->format==AV_PIX_FMT_YUV420P10;
    if(f->width<=0 || f->height<=0 || (f->width|f->height)&1 || (d->width!=376 && d->width!=320) || d->height!=240 ||
       (f->colorspace!=AVCOL_SPC_UNSPECIFIED && f->colorspace!=AVCOL_SPC_BT470BG &&
        f->colorspace!=AVCOL_SPC_SMPTE170M && f->colorspace!=AVCOL_SPC_BT709) ||
       (f->format!=AV_PIX_FMT_YUV420P && f->format!=AV_PIX_FMT_YUVJ420P &&
        f->format!=AV_PIX_FMT_NV12 && !ten)) return 0;
    size_t bytes=(size_t)f->width*f->height*3/2;
    if((ten && !nv12_scratch(d,0,bytes)) || (d->rotation && !nv12_scratch(d,1,bytes))) return 0;
    bool known=sar.num>0 && sar.den>0 && sar.num!=sar.den;
    bool sideways=d->rotation==90 || d->rotation==270;
    *width=sideways ? f->height : f->width;*height=sideways ? f->width : f->height;
    *sar_num=known ? (unsigned)(sideways ? sar.den : sar.num) : 0;
    *sar_den=known ? (unsigned)(sideways ? sar.num : sar.den) : 0;
    return 1;
}
/* High 10 4:2:0 -> 8-bit NV12, rounded */
static void nv12_from10(uint8_t *dst,const AVFrame *f,int w,int h)
{
    for(int y=0;y<h;y++) {
        const uint16_t *s=(const uint16_t *)(const void *)(f->data[0]+y*f->linesize[0]);
        uint8_t *o=dst+y*w;
        for(int x=0;x<w;x++) {unsigned v=(s[x]+2)>>2;o[x]=v>255?255:v;}
    }
    dst+=w*h;
    for(int y=0;y<h/2;y++) {
        const uint16_t *u=(const uint16_t *)(const void *)(f->data[1]+y*f->linesize[1]);
        const uint16_t *v=(const uint16_t *)(const void *)(f->data[2]+y*f->linesize[2]);
        uint8_t *o=dst+y*w;
        for(int x=0;x<w/2;x++) {
            unsigned a=(u[x]+2)>>2,b=(v[x]+2)>>2;
            o[2*x]=a>255?255:a;o[2*x+1]=b>255?255:b;
        }
    }
}
void nv_copy_nv12(struct nv_decoder *d,uint8_t *out)
{
    AVFrame *f=d->frame;
    const int w=f->width,h=f->height;
    const uint8_t *p[3]={f->data[0],f->data[1],f->data[2]};
    int stride[3]={f->linesize[0],f->linesize[1],f->linesize[2]};
    bool interleaved=nv_hardware_image(d->codec[0],f,p,stride) || f->format==AV_PIX_FMT_NV12;
    if(f->format==AV_PIX_FMT_YUV420P10) {
        nv12_from10(d->nv12tmp[0],f,w,h);
        p[0]=d->nv12tmp[0];p[1]=p[0]+w*h;stride[0]=stride[1]=w;interleaved=true;
    }
    /* rotated pictures are built upright first, then turned into the slot */
    uint8_t *dst=d->rotation ? d->nv12tmp[1] : out;
    /* BT.709 / full range: rewritten for the compositor's BT.601 matrix */
    if(nv12_matrix_init(&d->nv12m,f->colorspace==AVCOL_SPC_BT709,
                        f->color_range==AVCOL_RANGE_JPEG || f->format==AV_PIX_FMT_YUVJ420P)) {
        if(interleaved) nv12_matrix_convert(&d->nv12m,dst,p[0],stride[0],p[1],p[1]+1,stride[1],2,w,h);
        else nv12_matrix_convert(&d->nv12m,dst,p[0],stride[0],p[1],p[2],stride[1],1,w,h);
    } else {
        uint8_t *c=dst;
        if(stride[0]==w) memcpy(c,p[0],w*h);
        else for(int y=0;y<h;y++) memcpy(c+y*w,p[0]+y*stride[0],w);
        c+=w*h;
        if(interleaved) {
            if(stride[1]==w) memcpy(c,p[1],w*h/2);
            else for(int y=0;y<h/2;y++) memcpy(c+y*w,p[1]+y*stride[1],w);
        } else for(int y=0;y<h/2;y++) {
            const uint8_t *u=p[1]+y*stride[1],*v=p[2]+y*stride[2];
            for(int x=0;x<w/2;x++) {c[y*w+2*x]=u[x];c[y*w+2*x+1]=v[x];}
        }
    }
    if(d->rotation) nv12_rotate(out,dst,w,h,d->rotation);
}
static int zero_copy=1;
void nv_use_zero_copy(int enabled) { zero_copy=enabled!=0;nv_hardware_zero_copy(enabled); }
static int picture_planes(struct nv_decoder *d,struct nv_picture *p,int hold)
{
    AVFrame *f=d->frame;
    if(!zero_copy || d->rotation || d->width!=376 || d->height!=240 ||
       f->width<8 || f->height<2 || (f->height&1) || f->format!=AV_PIX_FMT_YUV420P ||
       f->color_range==AVCOL_RANGE_JPEG ||
       (f->colorspace!=AVCOL_SPC_UNSPECIFIED && f->colorspace!=AVCOL_SPC_BT470BG &&
        f->colorspace!=AVCOL_SPC_SMPTE170M)) return 0;
    struct nv_hw_picture hw;
    int r=nv_hardware_hold(d->codec[0],f,&hw,hold);
    if(r<=0) return r;
    AVRational sar=f->sample_aspect_ratio;
    if(sar.num<=0 || sar.den<=0) sar=(AVRational){1,1};
    unsigned w=f->width&~7u;
    int sn=sar.num,sd=sar.den;
    if(w!=(unsigned)f->width) av_reduce(&sn,&sd,(int64_t)sar.num*f->width,(int64_t)sar.den*w,0xffff);
    *p=(struct nv_picture){hw.luma,hw.chroma,hw.pitch,w,f->height,
                           sn==sd ? 0 : sn,sn==sd ? 0 : sd,hw.handle};
    return 1;
}
int nv_hold_picture(struct nv_decoder *d,struct nv_picture *p) { return picture_planes(d,p,1); }
void nv_retain_picture(struct nv_decoder *d,int handle) { if(d) nv_hardware_retain(d->codec[0],handle); }
void nv_release_picture(struct nv_decoder *d,int handle) { if(d) nv_hardware_release(d->codec[0],handle); }
static int render(struct nv_decoder *d, uint16_t *pixels, bool portrait)
{
    AVFrame *f = d->frame;
    if (f->width <= 0 || f->height <= 0 ||
        (int64_t)f->width * f->height > NV_MAX_PIXELS)
        return fail_kind(d, 0, "Video exceeds the 720p memory limit");
    AVRational sar = f->sample_aspect_ratio;
    if (sar.num <= 0 || sar.den <= 0) sar = (AVRational){1, 1};
    bool sideways = d->rotation == 90 || d->rotation == 270;
    int viewport_w = sideways ? d->height : d->width;
    int viewport_h = sideways ? d->width : d->height;
    int rotation = (d->rotation + (portrait ? 90 : 0)) % 360;
    const uint8_t *image[3]={f->data[0],f->data[1],f->data[2]};
    int image_strides[3]={f->linesize[0],f->linesize[1],f->linesize[2]};
    int chroma_step=nv_hardware_image(d->codec[0],f,image,image_strides) ? 2 : 1;
    if (f->format == AV_PIX_FMT_NV12) {
        chroma_step = 2;
        image[2] = image[1] + 1;
        image_strides[2] = image_strides[1];
    }
    if (f->width==320 && f->height==240 && sar.num==sar.den &&
        viewport_h==240 && viewport_w>=320 &&
        (f->format==AV_PIX_FMT_YUV420P || f->format==AV_PIX_FMT_YUVJ420P ||
         f->format==AV_PIX_FMT_NV12)) {
        int matrix=f->colorspace==AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_DEFAULT;
        int full=f->color_range==AVCOL_RANGE_JPEG || f->format==AV_PIX_FMT_YUVJ420P;
        if (chroma_step==2)
            nv_native420(pixels,image,image_strides,viewport_w,rotation,
                         sws_getCoefficients(matrix),full,2);
        else
            nv_native420(pixels,image,image_strides,viewport_w,rotation,
                         sws_getCoefficients(matrix),full,1);
        return 0;
    }
    if (f->width==640 && f->height==480 && sar.num==sar.den &&
        viewport_h==240 && viewport_w>=320 &&
        !(((uintptr_t)image[0]|(unsigned)image_strides[0])&1) &&
        (f->format==AV_PIX_FMT_YUV420P || f->format==AV_PIX_FMT_YUVJ420P ||
         f->format==AV_PIX_FMT_NV12)) {
        int matrix=f->colorspace==AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_DEFAULT;
        /* Constant chroma steps let the compiler specialize both hot loops
         * without carrying another stride register through every pixel. */
        if(chroma_step==2)
        nv_halfscale(pixels,image,image_strides,
                     viewport_w,rotation,sws_getCoefficients(matrix),
                     f->color_range==AVCOL_RANGE_JPEG || f->format==AV_PIX_FMT_YUVJ420P,
                     2);
        else
        nv_halfscale(pixels,image,image_strides,
                     viewport_w,rotation,sws_getCoefficients(matrix),
                     f->color_range==AVCOL_RANGE_JPEG || f->format==AV_PIX_FMT_YUVJ420P,
                     1);
        return 0;
    }
    nv_hardware_materialize(d->codec[0],f);
    if (rotation && !d->rotated) {
        d->rotated = av_malloc(d->width*d->height*sizeof(*pixels));
        if (!d->rotated) return fail_kind(d, 0, "Not enough video memory");
    }
    uint16_t *target = rotation ? d->rotated : pixels;
    if (!d->scale || d->source_width != f->width || d->source_height != f->height ||
        d->source_format != f->format || d->aspect_num != sar.num || d->aspect_den != sar.den) {
        int w = viewport_w;
        int64_t h64 = av_rescale((int64_t)w * f->height, sar.den,
                                 (int64_t)f->width * sar.num);
        int h = h64 > viewport_h ? viewport_h : h64 < 1 ? 1 : (int)h64;
        if (h64 > viewport_h)
            w = av_rescale((int64_t)h * f->width, sar.num,
                           (int64_t)f->height * sar.den);
        if (w < 1) w = 1;
        d->scale = sws_getCachedContext(d->scale, f->width, f->height, f->format,
                                       w, h, AV_PIX_FMT_RGB565LE, SWS_FAST_BILINEAR,
                                       NULL, NULL, NULL);
        if (!d->scale) return fail_kind(d, 0, "Cannot scale video");
        d->source_width=f->width;d->source_height=f->height;d->source_format=f->format;
        d->aspect_num=sar.num;d->aspect_den=sar.den;
        d->scaled_width=w;d->scaled_height=h;d->colorspace=-1;
    }
    int w=d->scaled_width, h=d->scaled_height;
    int colorspace = f->colorspace == AVCOL_SPC_BT709 ? SWS_CS_ITU709 : SWS_CS_DEFAULT;
    int full_range = f->color_range == AVCOL_RANGE_JPEG;
    if (d->colorspace != colorspace || d->full_range != full_range) {
        const int *coeff = sws_getCoefficients(colorspace);
        sws_setColorspaceDetails(d->scale, coeff, full_range,
                                 coeff, 1, 0, 1 << 16, 1 << 16);
        d->colorspace=colorspace;d->full_range=full_range;
    }
    /* Only clear letterboxing: sws_scale overwrites every image pixel. */
    int top=(viewport_h-h)/2,left=(viewport_w-w)/2;
    memset(target,0,top*viewport_w*sizeof(*pixels));
    memset(target+(top+h)*viewport_w,0,(viewport_h-top-h)*viewport_w*sizeof(*pixels));
    if (w<viewport_w) for (int y=top;y<top+h;y++) {
        memset(target+y*viewport_w,0,left*sizeof(*pixels));
        memset(target+y*viewport_w+left+w,0,(viewport_w-left-w)*sizeof(*pixels));
    }
    uint8_t *planes[4] = {(uint8_t *)(target +
        (viewport_h - h) / 2 * viewport_w + (viewport_w - w) / 2), NULL, NULL, NULL};
    int strides[4] = {viewport_w * 2, 0, 0, 0};
    int result = sws_scale(d->scale, (const uint8_t *const *)f->data, f->linesize,
                           0, f->height, planes, strides);
    if (result != h) return fail_kind(d, 0, "Cannot scale video frame");
    if (rotation) pixel_rotate16(pixels,target,viewport_w,viewport_h,rotation);
    return 0;
}
int nv_render(struct nv_decoder *d, uint16_t *pixels) { return render(d,pixels,false); }
int nv_render_portrait(struct nv_decoder *d, uint16_t *pixels) { return render(d,pixels,true); }
/* Owned slots have already had file rotation, matrix and range applied. */
int nv_render_nv12(struct nv_decoder *d, const uint8_t *p, unsigned w, unsigned h,
                   unsigned sn, unsigned sd, uint16_t *pixels)
{
    if (!p || !w || !h || (w|h)&1 || (uint64_t)w*h>NV_MAX_PIXELS) return -1;
    AVFrame frame={0};
    frame.format=AV_PIX_FMT_NV12; frame.width=w; frame.height=h;
    frame.data[0]=(uint8_t *)p; frame.data[1]=(uint8_t *)p+w*h;
    frame.linesize[0]=frame.linesize[1]=w;
    frame.sample_aspect_ratio=(AVRational){sn?sn:1,sd?sd:1};
    frame.colorspace=AVCOL_SPC_SMPTE170M; frame.color_range=AVCOL_RANGE_MPEG;
    AVFrame *saved=d->frame; int rotation=d->rotation;
    d->frame=&frame; d->rotation=0;
    int r=render(d,pixels,true);
    d->frame=saved; d->rotation=rotation;
    return r;
}

static int seek_complete(struct nv_decoder *d)
{
    if (d->codec[0]) {
        nv_hardware_reset(d->codec[0]);
        avcodec_flush_buffers(d->codec[0]);
    }
    if (d->codec[1]) {
        if (!d->seek_us && d->codec[1]->codec_id == AV_CODEC_ID_AAC) {
            /* AAC flush retains noise, window and SBR history. At media zero
             * there is no preceding audio to reconstruct that state: restart
             * with the same clean decoder used when opening the file. Keep
             * the old context if allocation/open fails so seek recovery can
             * still restore the previous position. */
            AVCodecContext *previous = d->codec[1];
            d->codec[1] = NULL;
            if (open_codec(d, 1) < 0) {
                avcodec_free_context(&d->codec[1]);
                d->codec[1] = previous;
                d->seek_state = -1;
                return fail(d, "Cannot restart audio decoder");
            }
            avcodec_free_context(&previous);
        } else avcodec_flush_buffers(d->codec[1]);
    }
    d->resume_pts = AV_NOPTS_VALUE;
    swr_free(&d->resample);
    av_packet_unref(d->packet);
    av_frame_unref(d->frame);
    d->packet_ready = d->drain = 0;
    d->palette_pending = false;
    d->active = -1;
    d->next_pts[0] = d->next_pts[1] = d->untimed_video ? 0 : d->seek_us;
    d->video_end = 0;
    d->audio_timeline_valid = 0;
    d->audio_pending = false;
    d->audio_error_run = 0;
    d->audio_packet_end = d->audio_gap_end = AV_NOPTS_VALUE;
    d->display_after = d->untimed_video ? d->seek_us : INT64_MIN;
    /* Some demuxers seek by timestamps without finding a key picture.
     * Keep audio flowing while video waits for a usable reference point.
     * This wait must survive the player's catch-up reset after a seek. */
    d->seek_key_wait = 1;
    d->seek_recover[0] = d->seek_recover[1] = 8;
    d->seek_state = 0;
    d->error = NULL;
    d->video_error = false;
    return 0;
}

static int seek_failed(struct nv_decoder *d)
{
    av_packet_unref(d->packet);
    d->seek_state = -1;
    return fail(d, "Cannot seek in this file");
}

int nv_seek_begin(struct nv_decoder *d, int64_t us)
{
    if (us < 0) us = 0;
    if (d->origin > 0 && us > INT64_MAX - d->origin) return seek_failed(d);
    d->seek_us = us;
    d->seek_target = us + d->origin;
    d->seek_state = -1;
    av_packet_unref(d->packet);
    /* AVIO keeps read errors even after a successful reposition. A new seek
     * is an explicit recovery attempt; let its IO establish a fresh result. */
    d->avio->error = 0;
    d->avio->eof_reached = 0;
    /* At media zero, include preroll before the format's first presentation. */
    int64_t target = d->seek_target;
    int64_t seek_target = us == 0 && target > 0 ? 0 : target;
    if (d->untimed_video) {
        /* No index/PTS: decode and discard from the beginning in nv_next,
         * yielding NV_PROGRESS between pictures. */
        if (avio_seek(d->format->pb, 0, SEEK_SET) < 0) return seek_failed(d);
        avformat_flush(d->format);
    } else if (us && d->video_mode != NV_AUDIO_ONLY &&
               (!strcmp(d->format->iformat->name, "mpegts") ||
                (d->codec[0] && (d->codec[0]->codec_id == AV_CODEC_ID_VC1 ||
                                 d->codec[0]->codec_id == AV_CODEC_ID_RPZA)))) {
        AVStream *v = d->format->streams[d->stream[0]];
        d->seek_end = av_rescale_q(target, AV_TIME_BASE_Q, v->time_base);
        d->seek_window = AV_TIME_BASE;
        d->seek_state = 1;
        return NV_SEEK_MORE;
    } else {
        int r = -1;
        /* A successful video-index seek can still omit AAC priming before
         * the first picture (or a negative MP4 edit-list timestamp). Prefer
         * the earliest indexed audio packet when restarting this codec. */
        if (!us && d->codec[1] && d->codec[1]->codec_id == AV_CODEC_ID_AAC) {
            AVStream *a = d->format->streams[d->stream[1]];
            const AVIndexEntry *first = avformat_index_get_entry(a, 0);
            int64_t end = av_rescale_q(target, AV_TIME_BASE_Q, a->time_base);
            if (first && first->timestamp <= end)
                r = avformat_seek_file(d->format, d->stream[1], INT64_MIN,
                                      first->timestamp, end, 0);
        }
        if (r < 0)
            r = avformat_seek_file(d->format, -1, INT64_MIN, seek_target, target, 0);
        /* FLV can begin with audio before its first indexed video keyframe.
         * A default-stream seek to zero then has no preceding video entry.
         * Try the audio index without advancing past the requested origin,
         * so restart retains the leading sound and first video keyframe. */
        if (r < 0 && !us && d->codec[1]) {
            AVRational tb = d->format->streams[d->stream[1]]->time_base;
            r = avformat_seek_file(d->format, d->stream[1], INT64_MIN,
                                  av_rescale_q(seek_target, AV_TIME_BASE_Q, tb),
                                  av_rescale_q(target, AV_TIME_BASE_Q, tb), 0);
        }
        if (r < 0) return seek_failed(d);
    }
    return seek_complete(d);
}

/* Transport timestamps and some VC-1/RPZA indices point at non-key pictures.
 * Search progressively earlier windows for a real random-access packet.
 * Return to the caller after each reposition or at most 16 packets so it
 * can service menus or replace the target outside FFmpeg callbacks. */
int nv_seek_step(struct nv_decoder *d)
{
    if (d->seek_state <= 0) return d->seek_state;
    if (interrupted(d)) return seek_failed(d);
    AVStream *v = d->format->streams[d->stream[0]];
    if (d->seek_state == 1) {
        d->seek_start = d->seek_target > d->seek_window ?
                        d->seek_target - d->seek_window : 0;
        int64_t at = av_rescale_q(d->seek_start, AV_TIME_BASE_Q, v->time_base);
        if (avformat_seek_file(d->format, d->stream[0], INT64_MIN, at, at, 0) < 0)
            return seek_failed(d);
        d->seek_key = AV_NOPTS_VALUE;
        d->seek_state = 2;
        return NV_SEEK_MORE;
    }
    for (int packets = 0; packets < 16; ++packets) {
        if (interrupted(d)) return seek_failed(d);
        AVPacket *p = d->packet;
        int r = av_read_frame(d->format, p);
        if (r < 0 && (r != AVERROR_EOF || d->avio->error)) return seek_failed(d);
        bool past = r == AVERROR_EOF;
        if (!past && p->stream_index == d->stream[0]) {
            int64_t pts = p->pts == AV_NOPTS_VALUE ? p->dts : p->pts;
            if (packet_key(d, p) && pts != AV_NOPTS_VALUE && pts <= d->seek_end)
                d->seek_key = p->dts == AV_NOPTS_VALUE ? pts : p->dts;
            past = p->dts != AV_NOPTS_VALUE && p->dts > d->seek_end;
        }
        av_packet_unref(p);
        if (!past) continue;
        if (d->seek_key != AV_NOPTS_VALUE || !d->seek_start) {
            int64_t key = d->seek_key == AV_NOPTS_VALUE ? 0 : d->seek_key;
            if (avformat_seek_file(d->format, d->stream[0], INT64_MIN, key, key, 0) < 0)
                return seek_failed(d);
            return seek_complete(d);
        }
        d->seek_window = d->seek_window > INT64_MAX / 2 ? INT64_MAX : d->seek_window * 2;
        d->seek_state = 1;
        return NV_SEEK_MORE;
    }
    return NV_SEEK_MORE;
}


const char *nv_backend(struct nv_decoder *d) { return nv_hardware_name(d?d->codec[0]:NULL); }
void nv_use_hardware(int enabled) { nv_hardware_enable(enabled); }
void nv_report(struct nv_decoder *d,char *out,unsigned size)
{
    nv_hardware_report(d?d->codec[0]:NULL,out,size);
    if (d && size) {
        size_t used = strlen(out);
        if (d->codec[0] && d->codec[0]->lowres) {
            snprintf(out + used, size - used, "; video_lowres=%d decoded=%dx%d",
                     d->codec[0]->lowres, d->codec[0]->width, d->codec[0]->height);
            used = strlen(out);
        }
        snprintf(out + used, size - used, "%saudio_track=%d/%d language=%s fallback=%d"
                 "; audio_conceal=%d errors=%u skipped=%u untimed=%u tail_silence=%llu",
                 used ? "; " : "", d->audio_track.number, d->audio_track.total,
                 d->audio_track.language[0] ? d->audio_track.language : "und",
                 d->audio_track.fallback, d->conceal_audio, d->audio_errors,
                 d->audio_skipped, d->audio_untimed, (unsigned long long)d->audio_tail_silence);
        if (d->manual_audio) {
            used = strlen(out);
            snprintf(out + used, size - used, "; audio_selection=manual");
        }
    }
}

void nv_set_catchup(struct nv_decoder *d, int level)
{
    if (!d || d->untimed_video || d->video_mode != NV_FULL_VIDEO || level == d->catchup) return;
    if (level == NV_CATCHUP_KEYFRAME) d->key_wait = 1;
    if (level == NV_CATCHUP_NONE) d->key_wait = 0;
    d->catchup = level == NV_CATCHUP_KEYFRAME ? NV_CATCHUP_NONREF : level;
    /* Only switch between DEFAULT and NONREF: NONKEY belongs to the keyframe
     * playback mode and to the hardware path's resynchronisation. */
    AVCodecContext *c = d->codec[0];
    if (d->catchup && c->skip_frame == AVDISCARD_DEFAULT) c->skip_frame = AVDISCARD_NONREF;
    if (!d->catchup && c->skip_frame == AVDISCARD_NONREF) c->skip_frame = AVDISCARD_DEFAULT;
}

int nv_key_within(struct nv_decoder *d, int64_t us)
{
    if (!d || !d->format || d->stream[0] < 0) return -1;
    AVStream *v = d->format->streams[d->stream[0]];
    if (avformat_index_get_entries_count(v) <= 0) return -1;
    int64_t at = av_sat_add64(d->next_pts[0], d->origin);
    int64_t from = av_rescale_q(at, AV_TIME_BASE_Q, v->time_base);
    int64_t to = av_rescale_q(av_sat_add64(at, us), AV_TIME_BASE_Q, v->time_base);
    /* without AVSEEK_FLAG_ANY: the first key entry at or after `from` */
    int i = av_index_search_timestamp(v, from, 0);
    return i >= 0 && avformat_index_get_entry(v, i)->timestamp <= to;
}

void nv_set_audio_rate(struct nv_decoder *d, int rate)
{
    if (d && rate >= 8000 && rate <= 96000 && !d->resample && !d->audio_timeline_valid)
        d->output_rate = rate;
}
void nv_set_audio_concealment(struct nv_decoder *d, int enabled)
{
    if (d) d->conceal_audio = enabled != 0;
}

void nv_set_playback(struct nv_decoder *d, int fps, int mode)
{
    if (!d) return;
    d->fps = fps > 0 && fps <= 60 ? fps : 0;
    /* A silent video must remain visible, even if audio-only was selected. */
    d->video_mode = !d->codec[0] ? NV_AUDIO_ONLY :
        mode == NV_AUDIO_ONLY && !d->codec[1] ? NV_FULL_VIDEO : mode;
    /* Without container timestamps every decoded picture advances time.
     * Decode references/non-key pictures too, then skip their presentation. */
    if (d->codec[0])
        d->codec[0]->skip_frame = d->video_mode == NV_KEYFRAMES && !d->untimed_video ?
            AVDISCARD_NONKEY : AVDISCARD_DEFAULT;
    d->catchup = d->key_wait = 0;
    d->display_after = INT64_MIN;
    prepare_hardware(d);
}
