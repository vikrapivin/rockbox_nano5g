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
#include "camera_photo.h"

/* Reuse the existing compressor without heap allocations or archive APIs.
 * Rich Geldreich's original notices remain in the included source. */
#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_MALLOC
#define MINIZ_NO_ASSERT
#define MINIZ_USE_UNALIGNED_LOADS_AND_STORES 0
#include "../xrick/3rd_party/miniz/miniz.c"

/* Fixed-point colour conversion avoids nine software floating multiplies
 * per pixel on ARM. Keep fractional precision for the existing JPEG DCT. */
static void jpeg_colour(int r, int g, int b, float *y, float *u, float *v)
{
    *y = (19595*r + 38470*g + 7471*b - 8388608) * (1.0f/65536.0f);
    *u = (-11059*r - 21709*g + 32768*b) * (1.0f/65536.0f);
    *v = (32768*r - 27439*g - 5329*b) * (1.0f/65536.0f);
}
#define STBIW_RGB_TO_YUV(r,g,b,y,u,v) jpeg_colour(r,g,b,&(y),&(u),&(v))

/* Only the JPEG callback entrypoint is used (no allocations). Unused format
 * entrypoints are removed by section GC. Preserve upstream credits/license. */
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#define STBIW_ASSERT(x) ((void)0)
#define STBIW_MALLOC(n) ((void)(n), (void *)0)
#define STBIW_REALLOC(p,n) ((void)(p), (void)(n), (void *)0)
#define STBIW_FREE(p) ((void)(p))
#include "third_party/stb_image_write.h"

#define OUTPUT_BYTES (64u * 1024u)
#define MAX_W 640
#define MAX_H 480
static struct {
    int fd, error;
    unsigned used;
    uint8_t *bytes;
} output;
static uint8_t row[MAX_W * 3 + 4];

static void le16(uint8_t *p, unsigned v) { p[0] = v; p[1] = v >> 8; }
static void le32(uint8_t *p, uint32_t v)
{ le16(p, v); le16(p + 2, v >> 16); }
static void be32(uint8_t *p, uint32_t v)
{ p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

size_t camera_photo_buffer_size(void)
{
    return OUTPUT_BYTES + MAX(sizeof(tdefl_compressor), MAX_W * MAX_H * 3u) + CACHEALIGN_SIZE;
}

static int flush_output(void)
{
    const uint8_t *p = output.bytes;
    unsigned remaining = output.used;
    while (remaining && !output.error) {
        ssize_t n = rb->write(output.fd, p, remaining);
        if (n <= 0) output.error = -1;
        else { p += n; remaining -= n; }
    }
    output.used = 0;
    rb->yield();
    return output.error;
}

static int write_all(const void *data, size_t size)
{
    const uint8_t *p = data;
    while (size && !output.error) {
        unsigned n = MIN(size, OUTPUT_BYTES - output.used);
        rb->memcpy(output.bytes + output.used, p, n);
        output.used += n; p += n; size -= n;
        if (output.used == OUTPUT_BYTES) flush_output();
    }
    return output.error;
}

static void jpeg_bytes(void *context, void *data, int count)
{
    (void)context;
    if (count > 0) write_all(data, count);
}

static int png_chunk(const char *tag, const void *data, unsigned size)
{
    uint8_t h[8], crc[4]; be32(h, size); rb->memcpy(h + 4, tag, 4);
    mz_ulong c = mz_crc32(0, h + 4, 4);
    if (size) c = mz_crc32(c, data, size);
    be32(crc, c);
    return write_all(h, 8) || write_all(data, size) || write_all(crc, 4);
}

static mz_bool png_bytes(const void *data, int size, void *context)
{ (void)context; return !png_chunk("IDAT", data, size); }

static int png_save(const struct camera_frame *f, tdefl_compressor *compressor)
{
    static const uint8_t sig[] = {137,80,78,71,13,10,26,10};
    uint8_t ihdr[13] = {0};
    be32(ihdr, f->width); be32(ihdr + 4, f->height);
    ihdr[8] = 8; ihdr[9] = 2; /* 8-bit RGB, no interlace */
    if (write_all(sig, sizeof(sig)) || png_chunk("IHDR", ihdr, sizeof(ihdr))) return -1;
    if (tdefl_init(compressor, png_bytes, NULL,
                   TDEFL_WRITE_ZLIB_HEADER | TDEFL_GREEDY_PARSING_FLAG | 16) != TDEFL_STATUS_OKAY)
        return -1;
    for (int y = 0; y < f->height; y++) {
        rb->camera->frame_row_bgr24(f, y, row + 1);
        for (int x = 0; x < f->width * 3; x += 3) {
            uint8_t tmp = row[x + 1]; row[x + 1] = row[x + 3]; row[x + 3] = tmp;
        }
        /* Sub filter improves compression without a second scanline buffer. */
        for (int x = f->width * 3; x > 3; x--) row[x] -= row[x - 3];
        row[0] = 1;
        tdefl_status rc = tdefl_compress_buffer(compressor, row, f->width * 3 + 1,
                         y == f->height - 1 ? TDEFL_FINISH : TDEFL_NO_FLUSH);
        if (rc != (y == f->height - 1 ? TDEFL_STATUS_DONE : TDEFL_STATUS_OKAY)) return -1;
        rb->yield();
    }
    return png_chunk("IEND", NULL, 0) ? -1 : 0;
}

static int bmp_save(const struct camera_frame *f)
{
    uint8_t h[54] = {0};
    unsigned stride = (f->width * 3 + 3) & ~3u, bytes = stride * f->height;
    h[0] = 'B'; h[1] = 'M'; le32(h + 2, 54 + bytes); le32(h + 10, 54);
    le32(h + 14, 40); le32(h + 18, f->width); le32(h + 22, f->height);
    le16(h + 26, 1); le16(h + 28, 24); le32(h + 34, bytes);
    le32(h + 38, 2835); le32(h + 42, 2835);
    if (write_all(h, sizeof(h))) return -1;
    rb->memset(row, 0, sizeof(row));
    for (int y = f->height - 1; y >= 0; y--) {
        rb->camera->frame_row_bgr24(f, y, row);
        if (write_all(row, stride)) return -1;
    }
    return 0;
}

int camera_photo_save(int fd, const struct camera_frame *f, int format,
                      int quality, void *memory, size_t bytes)
{
    if (!memory || bytes < camera_photo_buffer_size() || f->width <= 0 ||
        f->height <= 0 || f->width > MAX_W || f->height > MAX_H ||
        format < CAMERA_PHOTO_BMP || format > CAMERA_PHOTO_JPEG) return -1;
    output.fd = fd; output.error = 0; output.used = 0;
    uint8_t *pixels = (void *)ALIGN_UP((uintptr_t)memory, CACHEALIGN_SIZE);
    output.bytes = pixels; pixels += OUTPUT_BYTES;
    if (format != CAMERA_PHOTO_JPEG) {
        int rc = format == CAMERA_PHOTO_BMP ? bmp_save(f) : png_save(f, (void *)pixels);
        return rc ? rc : flush_output();
    }
    for (int y = 0; y < f->height; y++) {
        uint8_t *p = pixels + y * f->width * 3;
        rb->camera->frame_row_bgr24(f, y, p);
        for (int x = 0; x < f->width * 3; x += 3) {
            uint8_t tmp = p[x]; p[x] = p[x + 2]; p[x + 2] = tmp;
        }
        rb->yield();
    }
    if (!stbi_write_jpg_to_func(jpeg_bytes, NULL, f->width, f->height, 3,
                                pixels, MAX(1, MIN(quality, 100)))) return -1;
    return flush_output();
}
