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

/*
 * Build the complete nano 5G rsrc image from a user-supplied stock
 * Firmware.MSE: the exploit font is derived from the stock CinecavXMono and the stock
 * Helvetica name table inside the MSE, the "star" Type 2 charstring is
 * built from the entry stub and the payload, and only the fixed-size
 * Helvetica slot inside the rsrc entry is replaced.
 *
 * Usage:
 *   mkrsrc --mse Firmware.MSE --stub stub.bin --payload bootloader.bin
 *          [--timestamp HI LO]
 *          [--out Firmware.patched.MSE] [--rsrc-out rsrc.bin]
 *          [--font-out FONT]
 */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MSE_SIZE       136785920u
#define MSE_SHA1       "910222822725573d8c0b7c7e399aedef17c118b8"
#define MSE_SECTOR     4096u
#define MSE_ENTRY      40u
#define CINE_OFF       0x915A00u
#define CINE_LEN       0x1382Au
#define HELV_OFF       0x93FA00u
#define HELV_LEN       0x28628u
#define LOAD_ADDR      0x22060000u
#define SCRATCH_ADDR   0x22050000u
#define STUB_MAX       808u
#define PAYLOAD_MAX    27872u
#define CHECKSUM_ADJ   0x17C0CBA6u

/* ------------------------------------------------------------------ */
/* small helpers                                                       */

static void *xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) {
        fprintf(stderr, "mkrsrc: out of memory\n");
        exit(1);
    }
    return p;
}

static void *xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) {
        fprintf(stderr, "mkrsrc: out of memory\n");
        exit(1);
    }
    return p;
}

struct buf {
    unsigned char *p;
    size_t n, cap;
};

static void buf_reserve(struct buf *b, size_t extra)
{
    if (b->n + extra > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < b->n + extra)
            cap <<= 1;
        b->p = xrealloc(b->p, cap);
        b->cap = cap;
    }
}

static void buf_put(struct buf *b, const void *p, size_t n)
{
    buf_reserve(b, n);
    memcpy(b->p + b->n, p, n);
    b->n += n;
}

static void buf_u8(struct buf *b, unsigned v)
{
    unsigned char c = (unsigned char)v;
    buf_put(b, &c, 1);
}

static void buf_be16(struct buf *b, unsigned v)
{
    unsigned char c[2] = { (unsigned char)(v >> 8), (unsigned char)v };
    buf_put(b, c, 2);
}

static void buf_be32(struct buf *b, uint32_t v)
{
    unsigned char c[4] = { (unsigned char)(v >> 24), (unsigned char)(v >> 16),
                           (unsigned char)(v >> 8), (unsigned char)v };
    buf_put(b, c, 4);
}

static void buf_zeros(struct buf *b, size_t n)
{
    buf_reserve(b, n);
    memset(b->p + b->n, 0, n);
    b->n += n;
}

static uint16_t rd_be16(const unsigned char *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static uint32_t rd_be32(const unsigned char *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static uint32_t rd_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rd_be(const unsigned char *p, unsigned n)
{
    uint32_t v = 0;
    while (n--)
        v = (v << 8) | *p++;
    return v;
}

static void wr_be32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

static unsigned char *read_file(const char *path, size_t *len, long limit)
{
    FILE *f = fopen(path, "rb");
    unsigned char *data;
    long n;

    if (!f) {
        fprintf(stderr, "mkrsrc: cannot open %s: %s\n", path, strerror(errno));
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
        fprintf(stderr, "mkrsrc: cannot size %s\n", path);
        fclose(f);
        return NULL;
    }
    if (limit >= 0 && n > limit) {
        fprintf(stderr, "mkrsrc: %s is too large (%ld bytes)\n", path, n);
        fclose(f);
        return NULL;
    }
    data = xmalloc((size_t)n);
    if (n && fread(data, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "mkrsrc: cannot read %s\n", path);
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return data;
}

static int write_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "mkrsrc: cannot create %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (len && fwrite(data, 1, len, f) != len) {
        fprintf(stderr, "mkrsrc: cannot write %s: %s\n", path, strerror(errno));
        fclose(f);
        return -1;
    }
    if (fclose(f)) {
        fprintf(stderr, "mkrsrc: cannot close %s: %s\n", path, strerror(errno));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* SHA-1 (MSE identity check)                                          */

struct sha1 {
    uint32_t h[5];
    uint64_t bytes;
    unsigned char block[64];
    unsigned used;
};

static uint32_t rol32(uint32_t v, unsigned n)
{
    return (v << n) | (v >> (32 - n));
}

static void sha1_block(struct sha1 *s, const unsigned char *p)
{
    uint32_t w[80], a, b, c, d, e;
    unsigned i;

    for (i = 0; i < 16; i++)
        w[i] = rd_be32(p + 4 * i);
    for (; i < 80; i++)
        w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3]; e = s->h[4];
    for (i = 0; i < 80; i++) {
        uint32_t f, k, t;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e;
}

static void sha1_init(struct sha1 *s)
{
    s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE;
    s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
    s->bytes = 0;
    s->used = 0;
}

static void sha1_update(struct sha1 *s, const void *data, size_t len)
{
    const unsigned char *p = data;

    s->bytes += len;
    while (len) {
        size_t n = 64 - s->used;
        if (n > len)
            n = len;
        memcpy(s->block + s->used, p, n);
        s->used += (unsigned)n;
        p += n;
        len -= n;
        if (s->used == 64) {
            sha1_block(s, s->block);
            s->used = 0;
        }
    }
}

static void sha1_final(struct sha1 *s, unsigned char out[20])
{
    uint64_t bits = s->bytes * 8;
    unsigned char pad[72];
    size_t padlen = (s->used < 56) ? 56 - s->used : 120 - s->used;
    unsigned i;

    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80;
    for (i = 0; i < 8; i++)
        pad[padlen + i] = (unsigned char)(bits >> (56 - 8 * i));
    sha1_update(s, pad, padlen + 8);
    for (i = 0; i < 5; i++)
        wr_be32(out + 4 * i, s->h[i]);
}

static void sha1_hex(const void *data, size_t len, char out[41])
{
    static const char hex[] = "0123456789abcdef";
    unsigned char md[20];
    struct sha1 s;
    unsigned i;

    sha1_init(&s);
    sha1_update(&s, data, len);
    sha1_final(&s, md);
    for (i = 0; i < 20; i++) {
        out[2 * i] = hex[md[i] >> 4];
        out[2 * i + 1] = hex[md[i] & 15];
    }
    out[40] = 0;
}

/* ------------------------------------------------------------------ */
/* Type 2 charstring: the "star" used by the nano5g font exploit        */

static void t2_push(struct buf *b, uint32_t v)
{
    buf_u8(b, 0xFF);
    buf_be32(b, v);
}

static void t2_index_write(struct buf *b, unsigned idx, uint32_t value)
{
    t2_push(b, value);
    t2_push(b, (uint32_t)(idx & 0xFFFF) << 16);
    buf_u8(b, 12);
    buf_u8(b, 20);              /* put */
}

/* A payload word: push the little-endian 32-bit value read from the
 * blob, exactly like struct.unpack('<I', chunk) did in the host tool. */
static void t2_index_write_word(struct buf *b, unsigned idx,
                                const unsigned char *chunk, size_t n)
{
    uint32_t v = 0;
    size_t i;
    for (i = 0; i < n; i++)
        v |= (uint32_t)chunk[i] << (8 * i);
    t2_push(b, v);
    t2_push(b, (uint32_t)(idx & 0xFFFF) << 16);
    buf_u8(b, 12);
    buf_u8(b, 20);              /* put */
}

static void t2_blob(struct buf *b, unsigned base_idx,
                    const unsigned char *data, size_t len)
{
    size_t k;
    for (k = 0; k < len; k += 4) {
        size_t n = len - k < 4 ? len - k : 4;
        t2_index_write_word(b, base_idx + (unsigned)(k / 4), data + k, n);
    }
}

static void build_star(struct buf *ops, const unsigned char *stub, size_t stub_len,
                       const unsigned char *payload, size_t payload_len)
{
    unsigned i;
    uint32_t idx_off;

    for (i = 0; i < 43; i++)
        t2_push(ops, 1);
    for (i = 0; i < 128; i++) {
        buf_u8(ops, 12); buf_u8(ops, 23);    /* random */
        buf_u8(ops, 12); buf_u8(ops, 28);    /* exch */
    }
    buf_u8(ops, 12); buf_u8(ops, 23);        /* random */
    for (i = 0; i < 128 + 17; i++) {
        buf_u8(ops, 12); buf_u8(ops, 18);    /* drop */
    }

    t2_index_write(ops, 120, 0x7FFFFFFFu);   /* len_buildchar */
    t2_index_write(ops, 143, SCRATCH_ADDR | 1);  /* saved LR -> stub */
    t2_index_write(ops, 119, SCRATCH_ADDR);  /* buildchar -> scratch */

    t2_blob(ops, 0, stub, stub_len);

    idx_off = (LOAD_ADDR - SCRATCH_ADDR) / 4;
    t2_blob(ops, idx_off, payload, payload_len);

    buf_u8(ops, 14);                         /* endchar */
}

/* ------------------------------------------------------------------ */
/* CFF surgery: replace the 'space' charstring                          */

struct cff_index {
    size_t start;
    unsigned count;
    unsigned offsize;
    size_t offpos;
    size_t data;
    size_t end;
};

static int cff_index_parse(const unsigned char *d, size_t len, size_t p,
                           struct cff_index *ix)
{
    unsigned count, offsize;
    size_t after, last;

    if (p + 2 > len)
        return -1;
    count = rd_be16(d + p);
    ix->start = p;
    ix->count = count;
    if (count == 0) {
        ix->offsize = 0;
        ix->offpos = p + 2;
        ix->data = p + 2;
        ix->end = p + 2;
        return 0;
    }
    if (p + 3 > len)
        return -1;
    offsize = d[p + 2];
    if (offsize < 1 || offsize > 4)
        return -1;
    ix->offsize = offsize;
    ix->offpos = p + 3;
    after = ix->offpos + (size_t)(count + 1) * offsize;
    if (after > len)
        return -1;
    ix->data = after - 1;
    last = rd_be(d + after - offsize, offsize);
    if (last == 0)
        return -1;
    ix->end = ix->data + last;
    return ix->end <= len ? 0 : -1;
}

static uint32_t cff_index_off(const unsigned char *d, const struct cff_index *ix,
                              unsigned i)
{
    return rd_be(d + ix->offpos + (size_t)i * ix->offsize, ix->offsize);
}

static int dict_parse(const unsigned char *d, size_t len, uint32_t *charset,
                      uint32_t *charstrings, uint32_t *priv_size,
                      uint32_t *priv_off, size_t *prefix_len)
{
    size_t i = 0, operand_start = 0;
    long operands[16];
    int noperands = 0;

    *charset = *charstrings = *priv_size = *priv_off = 0;
    *prefix_len = 0;

    while (i < len) {
        unsigned x = d[i];
        if (x <= 21) {
            unsigned op = x;
            size_t oplen = 1;
            if (x == 12) {
                if (i + 1 >= len)
                    return -1;
                op = 0x0C00 | d[i + 1];
                oplen = 2;
            }
            if (op == 15 && noperands >= 1) {         /* charset */
                *charset = (uint32_t)operands[noperands - 1];
                *prefix_len = operand_start;
            } else if (op == 17 && noperands >= 1) {  /* CharStrings */
                *charstrings = (uint32_t)operands[noperands - 1];
            } else if (op == 18 && noperands >= 2) {  /* Private size, offset */
                *priv_size = (uint32_t)operands[noperands - 2];
                *priv_off = (uint32_t)operands[noperands - 1];
            }
            i += oplen;
            operand_start = i;
            noperands = 0;
        } else if (x == 28) {
            if (i + 2 >= len)
                return -1;
            if (noperands < 16)
                operands[noperands++] = (int16_t)rd_be16(d + i + 1);
            i += 3;
        } else if (x == 29) {
            if (i + 4 >= len)
                return -1;
            if (noperands < 16)
                operands[noperands++] = (int32_t)rd_be32(d + i + 1);
            i += 5;
        } else if (x == 30) {
            i++;
            for (;;) {
                unsigned char v;
                if (i >= len)
                    return -1;
                v = d[i++];
                if ((v >> 4) == 15 || (v & 15) == 15)
                    break;
            }
            if (noperands < 16)
                operands[noperands++] = 0;
        } else if (x >= 32 && x <= 246) {
            if (noperands < 16)
                operands[noperands++] = (long)x - 139;
            i++;
        } else if (x >= 247 && x <= 250) {
            if (i + 1 >= len)
                return -1;
            if (noperands < 16)
                operands[noperands++] = (long)(x - 247) * 256 + d[i + 1] + 108;
            i += 2;
        } else if (x >= 251 && x <= 254) {
            if (i + 1 >= len)
                return -1;
            if (noperands < 16)
                operands[noperands++] = -(long)(x - 251) * 256 - d[i + 1] - 108;
            i += 2;
        } else {
            return -1;
        }
    }
    return (*charset && *charstrings && *priv_size && *priv_off) ? 0 : -1;
}

static void dict_int(struct buf *b, int32_t v)
{
    if (v >= -107 && v <= 107) {
        buf_u8(b, (unsigned)(v + 139));
    } else if (v >= 108 && v <= 1131) {
        buf_u8(b, (unsigned)(247 + (v - 108) / 256));
        buf_u8(b, (unsigned)((v - 108) % 256));
    } else if (v >= -1131 && v <= -108) {
        buf_u8(b, (unsigned)(251 + (-v - 108) / 256));
        buf_u8(b, (unsigned)((-v - 108) % 256));
    } else if (v >= -32768 && v <= 32767) {
        buf_u8(b, 28);
        buf_be16(b, (uint16_t)v);
    } else {
        buf_u8(b, 29);
        buf_be32(b, (uint32_t)v);
    }
}

static unsigned dict_int_size(int32_t v)
{
    if (v >= -107 && v <= 107)
        return 1;
    if ((v >= 108 && v <= 1131) || (v >= -1131 && v <= -108))
        return 2;
    if (v >= -32768 && v <= 32767)
        return 3;
    return 5;
}

/* Re-encode a CFF real operand in the shortest nibble form. */
static void dict_real(struct buf *b, double f)
{
    char s[128], t[256];
    size_t n;

    if (f == 0.0) {
        buf_u8(b, 30);
        buf_u8(b, 0x0F);
        return;
    }
    snprintf(s, sizeof(s), "%.8G", f);
    if (!strncmp(s, "0.", 2)) {
        memmove(s, s + 1, strlen(s + 1) + 1);
    } else if (!strncmp(s, "-0.", 3)) {
        memmove(s + 1, s + 2, strlen(s + 2) + 1);
    } else if ((n = strlen(s)) >= 3 && !strcmp(s + n - 3, "000")) {
        size_t k = n;
        while (k && s[k - 1] == '0')
            k--;
        s[k] = 0;
        snprintf(t, sizeof(t), "%sE%zu", s, n - k);
        strcpy(s, t);
    } else {
        char *dot = strchr(s, '.');
        char *e = strchr(s, 'E');
        if (dot && e) {
            int ip = (int)(dot - s);
            int fp = (int)(e - dot - 1);
            int exp = atoi(e + 1);
            int ne = exp - fp;
            if (ne == 1)
                snprintf(t, sizeof(t), "%.*s%.*s0", ip, s, fp, dot + 1);
            else
                snprintf(t, sizeof(t), "%.*s%.*sE%d", ip, s, fp, dot + 1, ne);
            strcpy(s, t);
        }
    }
    if (!strncmp(s, ".0", 2) || !strncmp(s, "-.0", 3)) {
        char *dot = strchr(s, '.');
        char *frac = dot + 1;
        size_t flen = strlen(frac);
        while (*frac == '0')
            frac++;
        if (s[0] == '-')
            snprintf(t, sizeof(t), "-%sE-%zu", frac, flen);
        else
            snprintf(t, sizeof(t), "%sE-%zu", frac, flen);
        strcpy(s, t);
    }
    {
        unsigned nib[192];
        size_t nn = 0, i;
        buf_u8(b, 30);
        for (i = 0; s[i]; i++) {
            char c = s[i];
            if (c >= '0' && c <= '9') {
                nib[nn++] = (unsigned)(c - '0');
            } else if (c == '.') {
                nib[nn++] = 10;
            } else if (c == 'E') {
                if (s[i + 1] == '-') {
                    nib[nn++] = 12;
                    i++;
                } else {
                    nib[nn++] = 11;
                    if (s[i + 1] == '+')
                        i++;
                }
                if (s[i + 1] == '0')
                    i++;
            } else if (c == '-') {
                nib[nn++] = 14;
            }
        }
        nib[nn++] = 15;
        if (nn & 1)
            nib[nn++] = 15;
        for (i = 0; i < nn; i += 2)
            buf_u8(b, (nib[i] << 4) | nib[i + 1]);
    }
}

/* Read one DICT real operand (starting at d[p] == 30). */
static int dict_real_read(const unsigned char *d, size_t len, size_t *p, double *out)
{
    char s[128];
    size_t n = 0, i = *p + 1;

    for (;;) {
        unsigned v, k;
        if (i >= len)
            return -1;
        v = d[i++];
        for (k = 0; k < 2; k++) {
            unsigned nib = k ? (v & 15) : (v >> 4);
            if (nib == 15) {
                s[n] = 0;
                *out = strtod(s, NULL);
                *p = i;
                return 0;
            } else if (nib <= 9) {
                s[n++] = (char)('0' + nib);
            } else if (nib == 10) {
                s[n++] = '.';
            } else if (nib == 11) {
                s[n++] = 'E';
            } else if (nib == 12) {
                s[n++] = 'E';
                s[n++] = '-';
            } else if (nib == 14) {
                s[n++] = '-';
            }
            if (n + 1 >= sizeof(s))
                return -1;
        }
    }
}

static int reencode_private(const unsigned char *d, size_t len, struct buf *out)
{
    size_t i = 0;

    while (i < len) {
        unsigned x = d[i];
        if (x <= 21) {
            buf_u8(out, x);
            i++;
            if (x == 12) {
                if (i >= len)
                    return -1;
                buf_u8(out, d[i++]);
            }
        } else if (x == 28) {
            if (i + 2 >= len)
                return -1;
            dict_int(out, (int16_t)rd_be16(d + i + 1));
            i += 3;
        } else if (x == 29) {
            if (i + 4 >= len)
                return -1;
            dict_int(out, (int32_t)rd_be32(d + i + 1));
            i += 5;
        } else if (x == 30) {
            double v;
            if (dict_real_read(d, len, &i, &v))
                return -1;
            dict_real(out, v);
        } else if (x >= 32 && x <= 246) {
            dict_int(out, (long)x - 139);
            i++;
        } else if (x >= 247 && x <= 250) {
            if (i + 1 >= len)
                return -1;
            dict_int(out, (long)(x - 247) * 256 + d[i + 1] + 108);
            i += 2;
        } else if (x >= 251 && x <= 254) {
            if (i + 1 >= len)
                return -1;
            dict_int(out, -(long)(x - 251) * 256 - d[i + 1] - 108);
            i += 2;
        } else {
            return -1;
        }
    }
    return 0;
}

static unsigned calc_offsize(size_t last)
{
    if (last < 0x100)
        return 1;
    if (last < 0x10000)
        return 2;
    if (last < 0x1000000)
        return 3;
    return 4;
}

static void put_off(struct buf *b, size_t v, unsigned offsize)
{
    while (offsize--)
        buf_u8(b, (unsigned)(v >> (8 * offsize)));
}

static int patch_cff(const unsigned char *cff, size_t cff_len,
                     const unsigned char *star, size_t star_len,
                     struct buf *out)
{
    struct cff_index name, top, string, gsubr, cs;
    unsigned char *td = NULL;
    uint32_t charset, charstrings, priv_size, priv_off;
    size_t prefix = 0, td_len, i, delta;
    struct buf nt, csidx, csdata, priv;
    size_t new_last = 1, new_td_index_size, old_td_index_size;
    unsigned cs_offsize;
    int rc = -1;

    memset(&nt, 0, sizeof(nt));
    memset(&csidx, 0, sizeof(csidx));
    memset(&csdata, 0, sizeof(csdata));
    memset(&priv, 0, sizeof(priv));

    if (cff_len < 4 || cff[0] != 1)
        return -1;
    if (cff_index_parse(cff, cff_len, cff[2], &name))
        return -1;
    if (cff_index_parse(cff, cff_len, name.end, &top) || top.count != 1)
        return -1;
    td_len = cff_index_off(cff, &top, 1) - cff_index_off(cff, &top, 0);
    if (td_len == 0 || td_len > 0x10000)
        return -1;
    td = xmalloc(td_len);
    memcpy(td, cff + top.data + cff_index_off(cff, &top, 0), td_len);

    if (dict_parse(td, td_len, &charset, &charstrings, &priv_size, &priv_off,
                   &prefix))
        goto out;
    if (cff_index_parse(cff, cff_len, top.end, &string))
        goto out;
    if (cff_index_parse(cff, cff_len, string.end, &gsubr))
        goto out;
    if (cff_index_parse(cff, cff_len, charstrings, &cs) || cs.count < 2)
        goto out;
    if (priv_off > cff_len || priv_size > cff_len - priv_off)
        goto out;
    if (charset < gsubr.end || charset > charstrings)
        goto out;
    if (reencode_private(cff + priv_off, priv_size, &priv))
        goto out;

    /* The new character string data. */
    for (i = 0; i < cs.count; i++) {
        uint32_t a = cff_index_off(cff, &cs, i);
        uint32_t b = cff_index_off(cff, &cs, i + 1);
        if (b < a || cs.data + b > cff_len)
            goto out;
        if (i == 1)
            buf_put(&csdata, star, star_len);
        else
            buf_put(&csdata, cff + cs.data + a, b - a);
        new_last += (i == 1) ? star_len : (b - a);
    }
    cs_offsize = calc_offsize(new_last);
    buf_be16(&csidx, cs.count);
    buf_u8(&csidx, cs_offsize);
    {
        size_t off = 1;
        put_off(&csidx, off, cs_offsize);
        for (i = 0; i < cs.count; i++) {
            uint32_t a = cff_index_off(cff, &cs, i);
            uint32_t b = cff_index_off(cff, &cs, i + 1);
            off += (i == 1) ? star_len : (b - a);
            put_off(&csidx, off, cs_offsize);
        }
    }
    buf_put(&csidx, csdata.p, csdata.n);

    /* New Top DICT.  The leading entries are unchanged; the three
     * absolute offsets are re-encoded after the DICT grows. */
    old_td_index_size = top.end - top.start;
    delta = 0;
    for (i = 0; i < 4; i++) {
        size_t tdlen = prefix + dict_int_size((int32_t)(charset + delta)) + 1
                     + dict_int_size((int32_t)priv.n)
                     + dict_int_size((int32_t)(charstrings + delta + csidx.n))
                     + 1
                     + dict_int_size((int32_t)(charstrings + delta)) + 1;
        unsigned os = calc_offsize(tdlen + 1);
        size_t tdsize = 2 + 1 + (size_t)2 * os + tdlen;
        size_t nd = tdsize - old_td_index_size;
        if (nd == delta)
            break;
        delta = nd;
    }
    new_td_index_size = old_td_index_size + delta;
    buf_put(&nt, td, prefix);
    {
        uint32_t new_charset = charset + (uint32_t)delta;
        uint32_t new_charstrings = charstrings + (uint32_t)delta;
        uint32_t new_priv = new_charstrings + (uint32_t)csidx.n;
        dict_int(&nt, (int32_t)new_charset); buf_u8(&nt, 15);
        dict_int(&nt, (int32_t)priv.n);
        dict_int(&nt, (int32_t)new_priv);    buf_u8(&nt, 18);
        dict_int(&nt, (int32_t)new_charstrings); buf_u8(&nt, 17);
    }
    if (2 + 1 + (size_t)2 * calc_offsize(nt.n + 1) + nt.n != new_td_index_size)
        goto out;

    buf_put(out, cff, top.start);
    buf_be16(out, 1);
    {
        unsigned os = calc_offsize(nt.n + 1);
        buf_u8(out, os);
        put_off(out, 1, os);
        put_off(out, nt.n + 1, os);
    }
    buf_put(out, nt.p, nt.n);
    buf_put(out, cff + top.end, gsubr.end - top.end);
    buf_put(out, cff + gsubr.end, charstrings - gsubr.end);
    buf_put(out, csidx.p, csidx.n);
    buf_put(out, priv.p, priv.n);
    rc = 0;

out:
    free(td);
    free(nt.p);
    free(csidx.p);
    free(csdata.p);
    free(priv.p);
    return rc;
}

/* ------------------------------------------------------------------ */
/* OpenType container                                                   */

struct sfnt_font {
    const unsigned char *data;
    size_t len;
    unsigned num;
    char tags[64][5];
    const unsigned char *tab[64];
    size_t tlen[64];
};

static int sfnt_parse(struct sfnt_font *f, const unsigned char *d, size_t len)
{
    unsigned i;

    if (len < 12)
        return -1;
    f->data = d;
    f->len = len;
    f->num = rd_be16(d + 4);
    if (f->num > 64 || 12 + (size_t)f->num * 16 > len)
        return -1;
    for (i = 0; i < f->num; i++) {
        const unsigned char *e = d + 12 + 16 * i;
        uint32_t off = rd_be32(e + 8), l = rd_be32(e + 12);
        if (off > len || l > len - off)
            return -1;
        memcpy(f->tags[i], e, 4);
        f->tags[i][4] = 0;
        f->tab[i] = d + off;
        f->tlen[i] = l;
    }
    return 0;
}

static int sfnt_find(const struct sfnt_font *f, const char *tag)
{
    unsigned i;
    for (i = 0; i < f->num; i++)
        if (!memcmp(f->tags[i], tag, 4))
            return (int)i;
    return -1;
}

struct name_rec {
    uint16_t pid, eid, lid, nid, nlen;
    uint32_t noff;              /* original string offset */
    uint32_t placed;            /* output string offset */
    uint16_t outlen;
};

static int name_rec_cmp(const unsigned char *src, size_t string_off,
                        const struct name_rec *a, const struct name_rec *b)
{
    const unsigned char *as = src + string_off + a->noff;
    const unsigned char *bs = src + string_off + b->noff;
    size_t ml = a->nlen < b->nlen ? a->nlen : b->nlen;
    int c;

    if (a->pid != b->pid) return a->pid < b->pid ? -1 : 1;
    if (a->eid != b->eid) return a->eid < b->eid ? -1 : 1;
    if (a->lid != b->lid) return a->lid < b->lid ? -1 : 1;
    if (a->nid != b->nid) return a->nid < b->nid ? -1 : 1;
    c = memcmp(as, bs, ml);
    if (c)
        return c < 0 ? -1 : 1;
    return a->nlen < b->nlen ? -1 : (a->nlen > b->nlen ? 1 : 0);
}

/* Compile the name table exactly as the font compiler does: sort the
 * records, deduplicate the strings, emit format 0. */
static int build_name(const unsigned char *src, size_t len, struct buf *out)
{
    unsigned count, string_off, i;
    struct name_rec *recs;

    if (len < 6 || rd_be16(src) != 0)
        return -1;
    count = rd_be16(src + 2);
    string_off = rd_be16(src + 4);
    if (6 + (size_t)count * 12 > len || string_off > len)
        return -1;
    recs = xmalloc(sizeof(*recs) * (count ? count : 1));
    for (i = 0; i < count; i++) {
        const unsigned char *r = src + 6 + 12 * i;
        recs[i].pid = rd_be16(r);
        recs[i].eid = rd_be16(r + 2);
        recs[i].lid = rd_be16(r + 4);
        recs[i].nid = rd_be16(r + 6);
        recs[i].nlen = rd_be16(r + 8);
        recs[i].noff = rd_be16(r + 10);
        recs[i].placed = 0;
        recs[i].outlen = 0;
        if ((size_t)string_off + recs[i].noff + recs[i].nlen > len) {
            free(recs);
            return -1;
        }
    }
    for (i = 1; i < count; i++) {
        struct name_rec key = recs[i];
        unsigned j = i;
        while (j && name_rec_cmp(src, string_off, &key, &recs[j - 1]) < 0) {
            recs[j] = recs[j - 1];
            j--;
        }
        recs[j] = key;
    }

    buf_be16(out, 0);
    buf_be16(out, count);
    buf_be16(out, 6 + count * 12);
    {
        struct buf strings;
        memset(&strings, 0, sizeof(strings));
        for (i = 0; i < count; i++) {
            const unsigned char *s = src + string_off + recs[i].noff;
            unsigned j;
            for (j = 0; j < i; j++) {
                const unsigned char *t = src + string_off + recs[j].noff;
                if (recs[j].outlen == recs[i].nlen &&
                    !memcmp(t, s, recs[i].nlen))
                    break;
            }
            if (j < i) {
                recs[i].placed = recs[j].placed;
                recs[i].outlen = recs[j].outlen;
            } else {
                recs[i].placed = (uint32_t)strings.n;
                recs[i].outlen = recs[i].nlen;
                buf_put(&strings, s, recs[i].nlen);
            }
        }
        for (i = 0; i < count; i++) {
            buf_be16(out, recs[i].pid);
            buf_be16(out, recs[i].eid);
            buf_be16(out, recs[i].lid);
            buf_be16(out, recs[i].nid);
            buf_be16(out, recs[i].outlen);
            buf_be16(out, recs[i].placed);
        }
        buf_put(out, strings.p, strings.n);
        free(strings.p);
    }
    free(recs);
    return 0;
}

static uint32_t table_checksum(const unsigned char *p, size_t len, int head)
{
    uint32_t sum = 0;
    size_t i;
    for (i = 0; i < len; i += 4) {
        uint32_t v = 0;
        unsigned j;
        for (j = 0; j < 4; j++) {
            unsigned char c = 0;
            if (i + j < len)
                c = (head && i + j >= 8 && i + j < 12) ? 0 : p[i + j];
            v = (v << 8) | c;
        }
        sum += v;
    }
    return sum;
}

static int build_font(const unsigned char *cine, size_t cine_len,
                      const unsigned char *helv, size_t helv_len,
                      const unsigned char *star, size_t star_len,
                      uint32_t ts_hi, uint32_t ts_lo, struct buf *out)
{
    static const char *otf_order[] = { "head", "hhea", "maxp", "OS/2",
                                       "name", "cmap", "post", "CFF " };
    struct sfnt_font cf, hf;
    struct buf cff, name, head;
    char tags[64][5];
    const unsigned char *tdata[64];
    size_t tlen[64];
    unsigned ntab = 0, i, j;
    int rc = -1;

    memset(&cff, 0, sizeof(cff));
    memset(&name, 0, sizeof(name));
    memset(&head, 0, sizeof(head));

    if (sfnt_parse(&cf, cine, cine_len) || sfnt_parse(&hf, helv, helv_len))
        return -1;
    if (sfnt_find(&cf, "CFF ") < 0 || sfnt_find(&cf, "head") < 0 ||
        sfnt_find(&cf, "name") < 0)
        return -1;

    {
        int hn = sfnt_find(&hf, "name");
        int ci = sfnt_find(&cf, "CFF ");
        if (hn < 0)
            return -1;
        if (build_name(hf.tab[hn], hf.tlen[hn], &name))
            return -1;
        if (patch_cff(cf.tab[ci], cf.tlen[ci], star, star_len, &cff))
            return -1;
    }

    /* The stock font's table set with our two replacements. */
    for (i = 0; i < cf.num; i++) {
        const unsigned char *data = cf.tab[i];
        size_t len = cf.tlen[i];
        unsigned k;
        for (k = 0; k < ntab; k++)
            if (!memcmp(tags[k], cf.tags[i], 4))
                break;
        if (k != ntab)
            continue;
        if (!memcmp(cf.tags[i], "CFF ", 4)) {
            data = cff.p; len = cff.n;
        } else if (!memcmp(cf.tags[i], "name", 4)) {
            data = name.p; len = name.n;
        } else if (!memcmp(cf.tags[i], "head", 4)) {
            buf_put(&head, cf.tab[i], cf.tlen[i]);
            if (head.n < 36)
                goto out;
            wr_be32(head.p + 28, ts_hi);
            wr_be32(head.p + 32, ts_lo);
            wr_be32(head.p + 8, 0);
            data = head.p; len = head.n;
        }
        memcpy(tags[ntab], cf.tags[i], 5);
        tdata[ntab] = data;
        tlen[ntab] = len;
        ntab++;
    }

    {
        char phys[64][5];
        const unsigned char *pdata[64];
        size_t plen[64];
        unsigned order[64];
        unsigned np = 0, used[64] = { 0 };
        uint32_t offs[64], sums[64];

        for (i = 0; i < sizeof(otf_order) / sizeof(otf_order[0]); i++) {
            for (j = 0; j < ntab; j++) {
                if (!used[j] && !memcmp(tags[j], otf_order[i], 4)) {
                    order[np++] = j;
                    used[j] = 1;
                }
            }
        }
        /* Remaining tags, alphabetically, as the font compiler appends. */
        for (;;) {
            int best = -1;
            for (j = 0; j < ntab; j++) {
                if (used[j])
                    continue;
                if (best < 0 || memcmp(tags[j], tags[best], 4) < 0)
                    best = (int)j;
            }
            if (best < 0)
                break;
            used[best] = 1;
            order[np++] = (unsigned)best;
        }
        for (i = 0; i < np; i++) {
            unsigned t = order[i];
            memcpy(phys[i], tags[t], 5);
            pdata[i] = tdata[t];
            plen[i] = tlen[t];
        }

        buf_be32(out, 0x4F54544Fu);           /* OTTO */
        buf_be16(out, np);
        {
            unsigned x = 1, es = 0;
            while (x * 2 <= np) { x *= 2; es++; }
            buf_be16(out, x * 16);
            buf_be16(out, es);
            buf_be16(out, np * 16 - x * 16);
        }
        buf_zeros(out, (size_t)np * 16);

        for (i = 0; i < np; i++) {
            if (out->n & 3)
                buf_zeros(out, 4 - (out->n & 3));
            offs[i] = (uint32_t)out->n;
            sums[i] = table_checksum(pdata[i], plen[i],
                                     !memcmp(phys[i], "head", 4));
            buf_put(out, pdata[i], plen[i]);
        }
        if (out->n & 3)
            buf_zeros(out, 4 - (out->n & 3));

        {
            unsigned idx[64];
            for (i = 0; i < np; i++)
                idx[i] = i;
            for (i = 1; i < np; i++) {
                unsigned key = idx[i], k = i;
                while (k && memcmp(phys[idx[k - 1]], phys[key], 4) > 0) {
                    idx[k] = idx[k - 1];
                    k--;
                }
                idx[k] = key;
            }
            for (i = 0; i < np; i++) {
                unsigned t = idx[i];
                unsigned char *e = out->p + 12 + 16 * i;
                memcpy(e, phys[t], 4);
                wr_be32(e + 4, sums[t]);
                wr_be32(e + 8, offs[t]);
                wr_be32(e + 12, (uint32_t)plen[t]);
            }
        }
        for (i = 0; i < np; i++) {
            if (!memcmp(phys[i], "head", 4)) {
                wr_be32(out->p + offs[i] + 8, CHECKSUM_ADJ);
                break;
            }
        }
    }
    rc = 0;

out:
    free(head.p);
    free(cff.p);
    free(name.p);
    return rc;
}

/* ------------------------------------------------------------------ */
/* MSE / rsrc                                                          */

static void parse_hex32(const char *s, uint32_t *v)
{
    char *end;
    unsigned long x = strtoul(s, &end, 0);
    if (*end) {
        fprintf(stderr, "mkrsrc: bad number '%s'\n", s);
        exit(2);
    }
    *v = (uint32_t)x;
}

static int resource_extent(const unsigned char *mse, size_t len,
                           size_t *roff, size_t *rlen)
{
    static const unsigned char magic[4] = { ']', 'i', 'h', '[' };
    uint32_t directory;
    size_t pos;
    int found = 0;

    if (len < MSE_SECTOR || memcmp(mse + 0x100, magic, 4)) {
        fprintf(stderr, "mkrsrc: invalid MSE header\n");
        return -1;
    }
    directory = rd_le32(mse + 0x104) + MSE_SECTOR;
    if (directory < MSE_SECTOR || (size_t)directory + MSE_SECTOR > len) {
        fprintf(stderr, "mkrsrc: MSE directory outside image\n");
        return -1;
    }
    for (pos = directory;
         pos + MSE_ENTRY <= (size_t)directory + MSE_SECTOR; pos += MSE_ENTRY) {
        const unsigned char *e = mse + pos;
        uint32_t off, l;
        if (memcmp(e, "DNAN", 4))
            break;
        if (memcmp(e + 4, "crsr", 4))
            continue;
        off = rd_le32(e + 12);
        l = rd_le32(e + 16);
        if (found) {
            fprintf(stderr, "mkrsrc: expected exactly one rsrc directory entry\n");
            return -1;
        }
        *roff = (size_t)off + MSE_SECTOR;
        *rlen = (size_t)l;
        found = 1;
    }
    if (!found) {
        fprintf(stderr, "mkrsrc: expected exactly one rsrc directory entry\n");
        return -1;
    }
    if (*roff < (size_t)directory + MSE_SECTOR || *rlen < 0x600 ||
        *roff + *rlen > len) {
        fprintf(stderr, "mkrsrc: rsrc extent outside MSE\n");
        return -1;
    }
    if (memcmp(mse + *roff, "87302.0\x04", 8)) {
        fprintf(stderr, "mkrsrc: expected plaintext S5L8730 rsrc IMG1 header\n");
        return -1;
    }
    if (*roff + 0x600 > CINE_OFF || CINE_OFF + CINE_LEN > *roff + *rlen ||
        *roff + 0x600 > HELV_OFF || HELV_OFF + HELV_LEN > *roff + *rlen) {
        fprintf(stderr, "mkrsrc: font slot outside rsrc\n");
        return -1;
    }
    return 0;
}

/* Swap the osos and disk labels in the MSE directory. The labels are
 * stored as reversed four-character strings ("soso" is osos, "ksid" is
 * disk). The data offsets and lengths stay with their entries, so the
 * disk image is presented to the OS as osos and the osos image as disk. */
static int swap_osos_disk(unsigned char *mse, size_t len)
{
    static const unsigned char osos[4] = { 's', 'o', 's', 'o' };
    static const unsigned char disk[4] = { 'k', 's', 'i', 'd' };
    size_t dir, pos, disk_pos = 0, osos_pos = 0;
    unsigned ndisk = 0, nosos = 0;

    if (len < MSE_SECTOR || memcmp(mse + 0x100, "]ih[", 4)) {
        fprintf(stderr, "mkrsrc: invalid MSE header\n");
        return -1;
    }
    dir = rd_le32(mse + 0x104) + MSE_SECTOR;
    if (dir < MSE_SECTOR || dir + MSE_SECTOR > len) {
        fprintf(stderr, "mkrsrc: MSE directory outside image\n");
        return -1;
    }
    for (pos = dir; pos + MSE_ENTRY <= dir + MSE_SECTOR; pos += MSE_ENTRY) {
        const unsigned char *e = mse + pos;
        if (memcmp(e, "DNAN", 4))
            break;
        if (!memcmp(e + 4, disk, 4)) {
            ndisk++;
            disk_pos = pos + 4;
        } else if (!memcmp(e + 4, osos, 4)) {
            nosos++;
            osos_pos = pos + 4;
        }
    }
    if (ndisk != 1 || nosos != 1) {
        fprintf(stderr, "mkrsrc: expected one osos and one disk directory entry\n");
        return -1;
    }
    memcpy(mse + disk_pos, osos, 4);
    memcpy(mse + osos_pos, disk, 4);
    return 0;
}

int main(int argc, char **argv)
{
    const char *mse_path = NULL, *stub_path = NULL, *payload_path = NULL;
    const char *out_path = "Firmware.patched.MSE";
    const char *rsrc_out = NULL, *font_out = NULL;
    uint32_t ts_hi = 0, ts_lo = 0xE701AD14u;
    unsigned char *mse = NULL, *stub = NULL, *payload = NULL;
    size_t mse_len, stub_len, payload_len;
    struct buf star, font, resource;
    size_t roff = 0, rlen = 0;
    char sha[41];
    int i, rc = 1;

    memset(&star, 0, sizeof(star));
    memset(&font, 0, sizeof(font));
    memset(&resource, 0, sizeof(resource));

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--mse") && i + 1 < argc)
            mse_path = argv[++i];
        else if (!strcmp(argv[i], "--stub") && i + 1 < argc)
            stub_path = argv[++i];
        else if (!strcmp(argv[i], "--payload") && i + 1 < argc)
            payload_path = argv[++i];
        else if (!strcmp(argv[i], "--timestamp") && i + 2 < argc) {
            parse_hex32(argv[++i], &ts_hi);
            parse_hex32(argv[++i], &ts_lo);
        } else if (!strcmp(argv[i], "--out") && i + 1 < argc)
            out_path = argv[++i];
        else if (!strcmp(argv[i], "--rsrc-out") && i + 1 < argc)
            rsrc_out = argv[++i];
        else if (!strcmp(argv[i], "--font-out") && i + 1 < argc)
            font_out = argv[++i];
        else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            printf("usage: %s --mse Firmware.MSE --stub stub.bin "
                   "--payload bootloader.bin [options]\n", argv[0]);
            return 0;
        } else {
            fprintf(stderr, "mkrsrc: unknown argument '%s'\n", argv[i]);
            return 2;
        }
    }
    if (!mse_path || !stub_path || !payload_path) {
        fprintf(stderr, "mkrsrc: --mse, --stub and --payload are required\n");
        return 2;
    }
    stub = read_file(stub_path, &stub_len, STUB_MAX);
    payload = read_file(payload_path, &payload_len, PAYLOAD_MAX);
    if (!stub || !payload)
        goto done;
    if (!stub_len || (stub_len & 3)) {
        fprintf(stderr, "mkrsrc: stub must be nonempty and word-aligned\n");
        goto done;
    }
    if (!payload_len || (payload_len & 3)) {
        fprintf(stderr, "mkrsrc: payload must be nonempty and word-aligned\n");
        goto done;
    }
    mse = read_file(mse_path, &mse_len, -1);
    if (!mse)
        goto done;
    if (mse_len != MSE_SIZE) {
        fprintf(stderr, "mkrsrc: expected stock Firmware.MSE from "
                "iPod_1.0.2_34A20020.ipsw\n");
        goto done;
    }
    sha1_hex(mse, mse_len, sha);
    if (strcmp(sha, MSE_SHA1)) {
        fprintf(stderr, "mkrsrc: expected stock Firmware.MSE from "
                "iPod_1.0.2_34A20020.ipsw\n");
        goto done;
    }
    if (resource_extent(mse, mse_len, &roff, &rlen))
        goto done;

    build_star(&star, stub, stub_len, payload, payload_len);

    if (build_font(mse + CINE_OFF, CINE_LEN, mse + HELV_OFF, HELV_LEN,
                   star.p, star.n, ts_hi, ts_lo, &font)) {
        fprintf(stderr, "mkrsrc: cannot build exploit font\n");
        goto done;
    }
    if (font.n > HELV_LEN) {
        fprintf(stderr, "mkrsrc: font too big: %zu > %u\n", font.n, HELV_LEN);
        goto done;
    }

    /* The complete rsrc entry, changing only the fixed-size font slot. */
    buf_put(&resource, mse + roff, rlen);
    {
        size_t font_off = HELV_OFF - roff;
        if (font_off + HELV_LEN > resource.n) {
            fprintf(stderr, "mkrsrc: font slot outside resource\n");
            goto done;
        }
        memset(resource.p + font_off, 0, HELV_LEN);
        memcpy(resource.p + font_off, font.p, font.n);
    }

    /* Primary output: the complete firmware image with the rsrc entry
     * replaced. The rsrc entry and the embedded font are also available. */
    {
        unsigned char *m = xmalloc(mse_len);
        memcpy(m, mse, mse_len);
        memcpy(m + roff, resource.p, resource.n);
        if (swap_osos_disk(m, mse_len)) {
            free(m);
            goto done;
        }
        if (write_file(out_path, m, mse_len)) {
            free(m);
            goto done;
        }
        free(m);
    }
    printf("%s: patched MSE, %zu B, rsrc region %#zx..%#zx, "
           "osos/disk labels swapped\n",
           out_path, mse_len, roff, roff + rlen);
    printf("embedded font: %zu B (slot capacity %u)\n", font.n, HELV_LEN);

    if (rsrc_out) {
        if (write_file(rsrc_out, resource.p, resource.n))
            goto done;
        printf("%s: complete rsrc, %zu B (unchanged), MSE offset %#zx\n",
               rsrc_out, rlen, roff);
    }
    if (font_out && write_file(font_out, font.p, font.n))
        goto done;

    rc = 0;
done:
    free(mse);
    free(stub);
    free(payload);
    free(star.p);
    free(font.p);
    free(resource.p);
    return rc;
}
