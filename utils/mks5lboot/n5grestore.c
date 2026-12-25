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
/* iPod Nano 5G restore: the two recovery images are downloaded from
 * Apple, then a firmware .ipsw is written the way iTunes does it.
 * The disk mode SCSI commands follow ipodscsi from the freemyipod project
 * (Copyright 2011 TheSeven (Michael Sparmann), 2012 njsg (Nuno J. Silva)). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "mks5lboot.h"

#ifndef __linux__
int n5g_restore(char *ipsw, char *wtf, char *fwdfu, char *mse,
                char *bootloader, char *rbdir, char *device,
                int from_step, char *errstr, int errstrsize)
{
    (void)ipsw; (void)wtf; (void)fwdfu; (void)mse; (void)bootloader;
    (void)rbdir; (void)device; (void)from_step;
    snprintf(errstr, errstrsize, "[ERR] Nano 5G restore needs Linux");
    return 0;
}

int n5g_download(char *dir, char *errstr, int errstrsize)
{
    (void)dir;
    snprintf(errstr, errstrsize, "[ERR] Nano 5G download needs Linux");
    return 0;
}
#else
#include <stdarg.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <ctype.h>
#include <glob.h>
#include <dirent.h>
#include <limits.h>
#include <netdb.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <scsi/sg.h>
#include <zlib.h>

/*
 * The restore runs in three steps:
 *
 *  1. DFU mode (05ac:1231): the BootROM receives WTF.x1231.RELEASE.dfu and
 *     starts it; the iPod reconnects in WTF mode.
 *  2. WTF mode (05ac:1246): WTF receives FIRMWARE.x1246.RELEASE.dfu, Apple's
 *     restore firmware, which shows the flash as a disk (05ac:1265).
 *  3. Disk mode: the restore firmware repartitions the flash (C6 94),
 *     receives Firmware.MSE into the hidden firmware partition (C6 90/91/92
 *     type 0) and N33.bootloader.release.rb3 into the NAND boot area (type
 *     1); the data partition is formatted FAT32 and the eject reboots the
 *     iPod into the new firmware.
 *
 * Apple keeps the two recovery .ipsw next to the last Nano 5G firmware
 * (1.0.2), served over plain HTTP only, so each download must match the
 * SHA-256 of Apple's file before it is used. Files given on the command
 * line (a recovery .ipsw or the .dfu itself) are used as they are.
 */
#define RECOVERY_URL    "http://appldnld.apple.com/iPod/SBML/osx/bundles/" \
                        "061-7408.20091109.Kef5t/"
#define WTF_IPSW        "x12310000_Recovery.ipsw"
#define WTF_FILE        "Firmware/dfu/WTF.x1231.RELEASE.dfu"
#define WTF_SHA256      "8fb265e0f8ae8ddeee29334525d5c3ee" \
                        "23c6954b378299a90df108c9ba7947c1"
#define FIRMWARE_IPSW   "x12460000_Recovery.ipsw"
#define FIRMWARE_FILE   "Firmware/dfu/FIRMWARE.x1246.RELEASE.dfu"
#define FIRMWARE_SHA256 "d4998981f620a18216d6a06c848f170a" \
                        "ea37fa27f65b70b3b2c05e1602483a4e"
#define MSE_FILE        "Firmware.MSE"
#define BOOTLOADER_FILE "N33.bootloader.release.rb3"

#define APPLE_VID       0x05ac
#define PID_DFU         0x1231
#define PID_WTF         0x1246
#define PID_DISK        0x1265

#define SECTOR          4096    /* disk mode sector = one flash page */
#define STREAM_BLOCKS   16      /* sectors per C6 91 command */
#define MBR_TYPE_FAT32  0x0c

/* FAT32 layout of the data partition */
#define FAT_RSVD        32      /* boot sector, FSInfo, backups at 6 and 7 */
#define FAT_NFATS       2
#define FAT_MIN_CLUSTERS 65525

struct fat32 {
    uint32_t start, sectors;    /* partition, in sectors */
    uint32_t spc, fatsz, clusters, data_start;
};

static char *errbuf;
static int errsize;

static int fail(const char *fmt, ...)
{
    va_list ap;
    int n = snprintf(errbuf, errsize, "[ERR] ");
    va_start(ap, fmt);
    vsnprintf(errbuf + n, errsize - n, fmt, ap);
    va_end(ap);
    return 0;
}

static void sleep_ms(unsigned int ms)
{
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000;
    nanosleep(&req, NULL);
}

static uint16_t get16le(const unsigned char *p)
{
    return p[0] | p[1] << 8;
}

static uint32_t get32le(const unsigned char *p)
{
    return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put16le(unsigned char *p, uint16_t x)
{
    p[0] = x;
    p[1] = x >> 8;
}

static void put32le(unsigned char *p, uint32_t x)
{
    p[0] = x;
    p[1] = x >> 8;
    p[2] = x >> 16;
    p[3] = x >> 24;
}

static void put32be(unsigned char *p, uint32_t x)
{
    p[0] = x >> 24;
    p[1] = x >> 16;
    p[2] = x >> 8;
    p[3] = x;
}

/*
 * SHA-256 (FIPS 180-4)
 */
static const uint32_t sha256_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

#define ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))

static void sha256_block(uint32_t h[8], const unsigned char *p)
{
    uint32_t w[64], a, b, c, d, e, f, g, k, t1, t2;
    int i;

    for (i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4*i] << 24 | p[4*i+1] << 16 | p[4*i+2] << 8
               | p[4*i+3];
    for (; i < 64; i++)
        w[i] = w[i-16] + (ROR(w[i-15], 7) ^ ROR(w[i-15], 18) ^ w[i-15] >> 3)
               + w[i-7] + (ROR(w[i-2], 17) ^ ROR(w[i-2], 19) ^ w[i-2] >> 10);
    a = h[0]; b = h[1]; c = h[2]; d = h[3];
    e = h[4]; f = h[5]; g = h[6]; k = h[7];
    for (i = 0; i < 64; i++) {
        t1 = k + (ROR(e, 6) ^ ROR(e, 11) ^ ROR(e, 25)) + ((e & f) ^ (~e & g))
             + sha256_k[i] + w[i];
        t2 = (ROR(a, 2) ^ ROR(a, 13) ^ ROR(a, 22))
             + ((a & b) ^ (a & c) ^ (b & c));
        k = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

/* lower-case hex digest of data, into hex[65] */
static void sha256_hex(const unsigned char *data, size_t len, char *hex)
{
    uint32_t h[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                      0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };
    unsigned char tail[128] = { 0 };
    uint64_t bits = (uint64_t)len * 8;
    size_t i, rest = len % 64, n = rest < 56 ? 64 : 128;

    for (i = 0; i + 64 <= len; i += 64)
        sha256_block(h, data + i);
    memcpy(tail, data + i, rest);
    tail[rest] = 0x80;
    for (i = 0; i < 8; i++)
        tail[n - 1 - i] = bits >> (8 * i);
    sha256_block(h, tail);
    if (n == 128)
        sha256_block(h, tail + 64);
    for (i = 0; i < 8; i++)
        sprintf(hex + 8 * i, "%08x", (unsigned)h[i]);
}

/*
 * HTTP
 */

/* value of header <name> in the CRLF-separated header block, or NULL */
static const char *http_header(const char *hdrs, const char *name)
{
    size_t n = strlen(name);
    const char *p;

    for (p = strstr(hdrs, "\r\n"); p; p = strstr(p + 2, "\r\n")) {
        if (!strncasecmp(p + 2, name, n) && p[2 + n] == ':') {
            p += 3 + n;
            while (*p == ' ' || *p == '\t')
                p++;
            return p;
        }
    }
    return NULL;
}

static unsigned char *http_get(const char *url, size_t *size)
{
    char host[256], port[8], req[1100], loc[1024];
    unsigned char *buf = NULL;
    int redirects;

    snprintf(loc, sizeof(loc), "%s", url);
    for (redirects = 0; redirects < 5; redirects++) {
        struct addrinfo hints, *ai, *a;
        const char *h, *path, *colon, *v;
        char *body;
        size_t len = 0, cap = 0, n;
        int s = -1, status;

        if (strncmp(loc, "http://", 7))
            return fail("%s: only http:// downloads are supported", loc),
                   NULL;
        h = loc + 7;
        path = strchr(h, '/');
        n = path ? (size_t)(path - h) : strlen(h);
        if (!path)
            path = "/";
        if (n >= sizeof(host))
            return fail("%s: host name too long", loc), NULL;
        memcpy(host, h, n);
        host[n] = 0;
        snprintf(port, sizeof(port), "80");
        colon = strchr(host, ':');
        if (colon) {
            snprintf(port, sizeof(port), "%s", colon + 1);
            host[colon - host] = 0;
        }

        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        if (getaddrinfo(host, port, &hints, &ai))
            return fail("%s: host not found", host), NULL;
        for (a = ai; a; a = a->ai_next) {
            s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
            if (s < 0)
                continue;
            if (!connect(s, a->ai_addr, a->ai_addrlen))
                break;
            close(s);
            s = -1;
        }
        freeaddrinfo(ai);
        if (s < 0)
            return fail("%s: could not connect", host), NULL;

        /* HTTP/1.0: the body ends when the server closes, never chunked */
        n = snprintf(req, sizeof(req), "GET %s HTTP/1.0\r\nHost: %s\r\n"
                     "User-Agent: mks5lboot\r\nConnection: close\r\n\r\n",
                     path, host);
        if (write(s, req, n) != (ssize_t)n) {
            close(s);
            return fail("%s: could not send the request", host), NULL;
        }
        for (;;) {
            ssize_t r;
            if (cap - len < 65536) {
                unsigned char *nb = realloc(buf, cap + (1 << 20) + 1);
                if (!nb) {
                    close(s);
                    free(buf);
                    return fail("out of memory"), NULL;
                }
                buf = nb;
                cap += 1 << 20;
            }
            r = read(s, buf + len, cap - len);
            if (r < 0) {
                close(s);
                free(buf);
                return fail("%s: read error", host), NULL;
            }
            if (r == 0)
                break;
            len += r;
        }
        close(s);
        buf[len] = 0;

        body = strstr((char *)buf, "\r\n\r\n");
        if (!body || sscanf((char *)buf, "HTTP/%*s %d", &status) != 1) {
            free(buf);
            return fail("%s: malformed HTTP reply", host), NULL;
        }
        body[2] = 0;            /* headers end with their last CRLF */
        body += 4;

        if (status == 301 || status == 302 || status == 303 ||
                status == 307 || status == 308) {
            v = http_header((char *)buf, "Location");
            n = v ? strcspn(v, "\r\n") : 0;
            if (!n || n >= sizeof(loc)) {
                free(buf);
                return fail("%s: bad redirect", host), NULL;
            }
            memmove(loc, v, n);
            loc[n] = 0;
            free(buf);
            buf = NULL;
            continue;
        }
        if (status != 200) {
            free(buf);
            return fail("%s: HTTP status %d", loc, status), NULL;
        }
        len -= (unsigned char *)body - buf;
        v = http_header((char *)buf, "Content-Length");
        if (v && strtoul(v, NULL, 10) != len) {
            free(buf);
            return fail("%s: download incomplete", loc), NULL;
        }
        memmove(buf, body, len);
        *size = len;
        return buf;
    }
    free(buf);
    return fail("%s: too many redirects", url), NULL;
}

/*
 * ZIP (.ipsw)
 */
static unsigned char *zip_extract(const unsigned char *zip, size_t zsize,
                                  const char *name, int *outsize)
{
    size_t i, nlen = strlen(name);
    const unsigned char *eocd = NULL, *cd, *end, *data;
    unsigned char *out;

    if (zsize < 22)
        goto bad;
    for (i = zsize - 22; ; i--) {
        if (get32le(zip + i) == 0x06054b50) {
            eocd = zip + i;
            break;
        }
        if (i == 0 || zsize - i > 22 + 0xffff)
            break;
    }
    if (!eocd || (size_t)get32le(eocd + 16) + get32le(eocd + 12) > zsize)
        goto bad;

    cd = zip + get32le(eocd + 16);
    end = cd + get32le(eocd + 12);
    while (cd + 46 <= end && get32le(cd) == 0x02014b50) {
        uint16_t method = get16le(cd + 10);
        uint32_t crc = get32le(cd + 16);
        uint32_t csize = get32le(cd + 20), usize = get32le(cd + 24);
        uint16_t fnlen = get16le(cd + 28);
        size_t off = get32le(cd + 42);

        if (fnlen != nlen || cd + 46 + fnlen > end ||
                memcmp(cd + 46, name, nlen)) {
            cd += 46 + fnlen + get16le(cd + 30) + get16le(cd + 32);
            continue;
        }
        if (off + 30 > zsize || get32le(zip + off) != 0x04034b50)
            goto bad;
        data = zip + off + 30 + get16le(zip + off + 26)
                              + get16le(zip + off + 28);
        if ((size_t)(data - zip) + csize > zsize || usize > INT_MAX)
            goto bad;
        out = malloc(usize ? usize : 1);
        if (!out)
            return fail("out of memory for %s", name), NULL;
        if (method == 0 && csize == usize) {
            memcpy(out, data, usize);
        }
        else if (method == 8) {
            z_stream z;
            int rc;
            memset(&z, 0, sizeof(z));
            if (inflateInit2(&z, -MAX_WBITS) != Z_OK) {
                free(out);
                goto bad;
            }
            z.next_in = (unsigned char *)data;
            z.avail_in = csize;
            z.next_out = out;
            z.avail_out = usize;
            rc = inflate(&z, Z_FINISH);
            inflateEnd(&z);
            if (rc != Z_STREAM_END || z.total_out != usize) {
                free(out);
                goto bad;
            }
        }
        else {
            free(out);
            goto bad;
        }
        if (crc32(0, out, usize) != crc) {
            free(out);
            return fail("%s: CRC error", name), NULL;
        }
        *outsize = usize;
        return out;
    }
    return fail("%s is not in the .ipsw", name), NULL;

bad:
    return fail("damaged .ipsw (reading %s)", name), NULL;
}

static unsigned char *read_file(const char *path, size_t *size)
{
    unsigned char *buf;
    struct stat st;
    size_t done = 0;
    int fd = open(path, O_RDONLY);

    if (fd < 0 || fstat(fd, &st) < 0) {
        if (fd >= 0)
            close(fd);
        return fail("could not open %s", path), NULL;
    }
    buf = malloc(st.st_size ? st.st_size : 1);
    if (!buf) {
        close(fd);
        return fail("out of memory for %s", path), NULL;
    }
    while (done < (size_t)st.st_size) {
        ssize_t r = read(fd, buf + done, st.st_size - done);
        if (r <= 0) {
            close(fd);
            free(buf);
            return fail("could not read %s", path), NULL;
        }
        done += r;
    }
    close(fd);
    *size = done;
    return buf;
}

/* a recovery .ipsw from Apple's server, checked against its SHA-256 */
static unsigned char *download_recovery(const char *ipsw, const char *sha256,
                                        size_t *zsize)
{
    unsigned char *zip;
    char url[256], hex[65];

    snprintf(url, sizeof(url), "%s%s", RECOVERY_URL, ipsw);
    printf("[INFO] Downloading %s\n", url);
    fflush(stdout);
    zip = http_get(url, zsize);
    if (!zip)
        return NULL;
    sha256_hex(zip, *zsize, hex);
    if (strcmp(hex, sha256)) {
        free(zip);
        return fail("%s: SHA-256 %s, Apple's file has %s", ipsw, hex, sha256),
               NULL;
    }
    printf("[INFO] %s: SHA-256 matches\n", ipsw);
    return zip;
}

/* one file of a recovery .ipsw on Apple's server */
static unsigned char *fetch_recovery(const char *ipsw, const char *sha256,
                                     const char *file, int *size)
{
    unsigned char *zip, *out;
    size_t zsize;

    zip = download_recovery(ipsw, sha256, &zsize);
    if (!zip)
        return NULL;
    out = zip_extract(zip, zsize, file, size);
    free(zip);
    if (out)
        printf("[INFO] %s: %d bytes\n", file, *size);
    return out;
}

/* a recovery file given on the command line: the .ipsw that holds it, or
   the .dfu itself; not hash-checked */
static unsigned char *load_given(const char *path, const char *file,
                                 int *size)
{
    unsigned char *buf, *out;
    size_t n;

    buf = read_file(path, &n);
    if (!buf)
        return NULL;
    if (n >= 4 && !memcmp(buf, "PK\3\4", 4)) {
        out = zip_extract(buf, n, file, size);
        free(buf);
    }
    else if (n > INT_MAX) {
        free(buf);
        return fail("%s is too large", path), NULL;
    }
    else {
        out = buf;
        *size = n;
    }
    if (out)
        printf("[INFO] %s: %d bytes (given, not hash-checked)\n",
               path, *size);
    return out;
}

/* a recovery file: the one given, else Apple's download */
static unsigned char *recovery(const char *given, const char *ipsw,
                               const char *sha256, const char *file,
                               int *size)
{
    return given ? load_given(given, file, size)
                 : fetch_recovery(ipsw, sha256, file, size);
}

static int save_file(const char *dir, const char *name,
                     const unsigned char *data, size_t size)
{
    char path[PATH_MAX];
    const char *base = strrchr(name, '/') ? strrchr(name, '/') + 1 : name;
    size_t done = 0;
    int fd;

    snprintf(path, sizeof(path), "%s/%s", dir, base);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0)
        return fail("could not create %s", path);
    while (done < size) {
        ssize_t r = write(fd, data + done, size - done);
        if (r <= 0) {
            close(fd);
            return fail("could not write %s", path);
        }
        done += r;
    }
    close(fd);
    printf("[INFO] Saved %s (%zu bytes)\n", path, size);
    return 1;
}

/*
 * DFU (steps 1 and 2)
 */
static int dfu_stage(int pid, unsigned char *img, int size, const char *what)
{
    char e[200];
    int i;

    printf("[INFO] Waiting for the iPod in %s mode (05ac:%04x)...\n",
           what, pid);
    fflush(stdout);
    for (i = 0; !ipoddfu_scan(pid, NULL, 0, e, sizeof(e)); i++) {
        if (i == 120)
            return fail("no iPod in %s mode (05ac:%04x)", what, pid);
        sleep_ms(500);
    }
    if (!ipoddfu_send(pid, img, size, errbuf, errsize))
        return 0;
    printf("[INFO] %s image sent (%d bytes)\n", what, size);
    return 1;
}

/*
 * Disk mode (step 3)
 */

/* USB ids of the device behind /sys/block/<name> */
static int sysfs_usb_ids(const char *name, int *vid, int *pid)
{
    char path[PATH_MAX], real[PATH_MAX], file[PATH_MAX + 16];
    char *slash;
    FILE *f;

    snprintf(path, sizeof(path), "/sys/block/%s/device", name);
    if (!realpath(path, real))
        return 0;
    while ((slash = strrchr(real, '/')) && slash != real) {
        int ok;
        snprintf(file, sizeof(file), "%s/idVendor", real);
        f = fopen(file, "r");
        if (f) {
            ok = fscanf(f, "%x", vid) == 1;
            fclose(f);
            snprintf(file, sizeof(file), "%s/idProduct", real);
            f = fopen(file, "r");
            if (!f)
                return 0;
            ok &= fscanf(f, "%x", pid) == 1;
            fclose(f);
            return ok;
        }
        *slash = 0;
    }
    return 0;
}

static int wait_for_disk(char *dev, size_t devsize)
{
    int t;

    printf("[INFO] Waiting for the iPod's disk (05ac:%04x)...\n", PID_DISK);
    fflush(stdout);
    for (t = 0; t < 120; t++) {
        glob_t g;
        size_t i;
        int found = 0;

        if (!glob("/sys/block/sd*", 0, NULL, &g)) {
            for (i = 0; i < g.gl_pathc; i++) {
                const char *name = strrchr(g.gl_pathv[i], '/') + 1;
                int vid, pid;
                if (sysfs_usb_ids(name, &vid, &pid) &&
                        vid == APPLE_VID && pid == PID_DISK) {
                    snprintf(dev, devsize, "/dev/%s", name);
                    found++;
                }
            }
            globfree(&g);
        }
        if (found > 1)
            return fail("more than one iPod disk; connect only one");
        if (found) {
            printf("[INFO] Found %s\n", dev);
            sleep_ms(2000);     /* let udev finish */
            return 1;
        }
        sleep_ms(1000);
    }
    return fail("the iPod's disk did not appear");
}

static int scsi(int fd, const unsigned char *cdb, int cdblen, int dir,
                void *data, unsigned int len, unsigned int timeout_ms)
{
    unsigned char sense[32];
    sg_io_hdr_t h;

    memset(&h, 0, sizeof(h));
    h.interface_id = 'S';
    h.cmd_len = cdblen;
    h.cmdp = (unsigned char *)cdb;
    h.mx_sb_len = sizeof(sense);
    h.sbp = sense;
    h.dxfer_direction = len ? dir : SG_DXFER_NONE;
    h.dxfer_len = len;
    h.dxferp = data;
    h.timeout = timeout_ms;
    if (ioctl(fd, SG_IO, &h) < 0)
        return fail("SCSI %02x %02x: ioctl failed", cdb[0], cdb[1]);
    if (h.status || h.host_status || (h.driver_status & 0xf)) {
        if (h.sb_len_wr >= 14)
            return fail("SCSI %02x %02x failed: status %#x sense %x/%02x/%02x",
                        cdb[0], cdb[1], h.status, sense[2] & 0xf,
                        sense[12], sense[13]);
        return fail("SCSI %02x %02x failed: status %#x host %#x driver %#x",
                    cdb[0], cdb[1], h.status, h.host_status,
                    h.driver_status);
    }
    if (h.resid)
        return fail("SCSI %02x %02x: short transfer", cdb[0], cdb[1]);
    return 1;
}

static uint64_t disk_sectors(int fd)
{
    uint64_t bytes = 0;
    ioctl(fd, BLKGETSIZE64, &bytes);
    return bytes / SECTOR;
}

/* the FAT32 entry of the MBR the host sees at LBA 0, and its slot */
static int host_fat32(int fd, uint32_t *start, uint32_t *size, int *slot)
{
    unsigned char mbr[SECTOR];
    int i;

    ioctl(fd, BLKFLSBUF);       /* read what the device has now */
    if (pread(fd, mbr, SECTOR, 0) != SECTOR)
        return fail("could not read LBA 0");
    if (mbr[510] != 0x55 || mbr[511] != 0xaa)
        return fail("no MBR on LBA 0");
    for (i = 0; i < 4; i++) {
        unsigned char *e = mbr + 0x1be + 16 * i;
        if (e[4] == MBR_TYPE_FAT32) {
            *start = get32le(e + 8);
            *size = get32le(e + 12);
            if (slot)
                *slot = i;
            return 1;
        }
    }
    return fail("no FAT32 partition in the MBR");
}

static int step_partition(int fd)
{
    /* firmware partition size in KiB, 0 = the restore firmware's default */
    static const unsigned char cdb[6] = { 0xc6, 0x94, 0, 0, 0, 0 };
    uint32_t start, size;

    printf("[INFO] Repartitioning\n");
    fflush(stdout);
    if (!scsi(fd, cdb, 6, SG_DXFER_NONE, NULL, 0, 60000))
        return 0;
    ioctl(fd, BLKRRPART);       /* the visible size follows the new layout */
    if (!host_fat32(fd, &start, &size, NULL))
        return 0;
    printf("[INFO] Data partition: LBA %u, %u sectors\n", start, size);
    return 1;
}

/* C6 90 type, C6 91 blocks, C6 92: 0 = Firmware.MSE into the firmware
   partition, 1 = boot loader into the NAND boot area */
static int stream(int fd, int type, unsigned char *data, int size)
{
    unsigned char init[10] = { 0xc6, 0x90, type };
    unsigned char send[6] = { 0xc6, 0x91 };
    static const unsigned char commit[6] = { 0xc6, 0x92 };
    int padded = (size + SECTOR - 1) / SECTOR * SECTOR;
    unsigned char *buf = calloc(padded ? padded : 1, 1);
    int off, i;

    if (!buf)
        return fail("out of memory");
    memcpy(buf, data, size);
    put32be(init + 3, size);
    if (!scsi(fd, init, 10, SG_DXFER_NONE, NULL, 0, type ? 1000 : 10000))
        goto error;
    for (off = 0, i = 0; off < padded; off += STREAM_BLOCKS * SECTOR, i++) {
        int n = padded - off < STREAM_BLOCKS * SECTOR
                ? padded - off : STREAM_BLOCKS * SECTOR;
        send[2] = (n / SECTOR) >> 8;
        send[3] = n / SECTOR;
        if (!scsi(fd, send, 6, SG_DXFER_TO_DEV, buf + off, n,
                  type ? 5000 : 10000))
            goto error;
        if (i % 32 == 0) {
            putchar('.');
            fflush(stdout);
        }
    }
    if (!scsi(fd, commit, 6, SG_DXFER_NONE, NULL, 0, 60000))
        goto error;
    printf(" done\n");
    free(buf);
    return 1;
error:
    free(buf);
    return 0;
}

static int fat32_fat(struct fat32 *f, uint32_t spc)
{
    int64_t fatsz = 1, clusters, need;

    for (;;) {
        clusters = ((int64_t)f->sectors - FAT_RSVD - FAT_NFATS * fatsz) / spc;
        need = (4 * (clusters + 2) + SECTOR - 1) / SECTOR;
        if (need <= fatsz)
            break;
        fatsz = need;
    }
    if (clusters < FAT_MIN_CLUSTERS || clusters > 0x0ffffff5)
        return 0;
    f->spc = spc;
    f->fatsz = fatsz;
    f->clusters = clusters;
    f->data_start = FAT_RSVD + FAT_NFATS * fatsz;
    return 1;
}

/* clusters of 32 KiB, or the largest legal size below, else the smallest
   legal one above */
static int fat32_layout(struct fat32 *f, uint32_t start, uint32_t sectors)
{
    struct fat32 t;
    uint32_t spc, best = 0, above = 0;

    f->start = t.start = start;
    f->sectors = t.sectors = sectors;
    for (spc = 1; spc * SECTOR <= 128 * 1024; spc <<= 1) {
        if (!fat32_fat(&t, spc))
            continue;
        if (spc <= 8)
            best = spc;
        else if (!above)
            above = spc;
    }
    if (!best)
        best = above;
    if (!best)
        return fail("no FAT32 layout for %u sectors", sectors);
    return fat32_fat(f, best);
}

static int step_format(int fd)
{
    unsigned char *bs, *fi, *fat, *root, *zero;
    static const char label[11] = "IPOD       ";
    struct fat32 f;
    uint32_t start, size, rel;
    int ok = 0, i = 0;

    if (!host_fat32(fd, &start, &size, NULL))
        return 0;
    if (start + (uint64_t)size > disk_sectors(fd))
        return fail("the data partition exceeds the disk");
    if (!fat32_layout(&f, start, size))
        return 0;
    printf("[INFO] Formatting FAT32: %u sectors, %u KiB clusters",
           size, f.spc * 4);
    fflush(stdout);

    bs = calloc(5, SECTOR);
    if (!bs)
        return fail("out of memory");
    fi = bs + SECTOR;
    fat = fi + SECTOR;
    root = fat + SECTOR;
    zero = root + SECTOR;

    memcpy(bs, "\xeb\x58\x90MSWIN4.1", 11);
    put16le(bs + 11, SECTOR);
    bs[13] = f.spc;
    put16le(bs + 14, FAT_RSVD);
    bs[16] = FAT_NFATS;
    bs[21] = 0xf8;
    put16le(bs + 24, 63);
    put16le(bs + 26, 255);
    put32le(bs + 28, f.start);
    put32le(bs + 32, f.sectors);
    put32le(bs + 36, f.fatsz);
    put32le(bs + 44, 2);        /* root directory cluster */
    put16le(bs + 48, 1);        /* FSInfo sector */
    put16le(bs + 50, 6);        /* backup boot sector */
    bs[64] = 0x80;
    bs[66] = 0x29;
    put32le(bs + 67, time(NULL));
    memcpy(bs + 71, label, 11);
    memcpy(bs + 82, "FAT32   ", 8);
    bs[90] = 0xeb;
    bs[91] = 0xfe;
    bs[510] = 0x55;
    bs[511] = 0xaa;

    put32le(fi, 0x41615252);
    put32le(fi + 484, 0x61417272);
    put32le(fi + 488, f.clusters - 1);
    put32le(fi + 492, 3);
    put32le(fi + 508, 0xaa550000);

    put32le(fat, 0x0ffffff8);
    put32le(fat + 4, 0x0fffffff);
    put32le(fat + 8, 0x0fffffff);   /* root directory */

    memcpy(root, label, 11);
    root[11] = 0x08;                /* volume label */

    /* the metadata area and the last sector, then the boot sector last */
    for (rel = 1; rel <= f.data_start + f.spc; rel++) {
        uint32_t lba = rel;
        const unsigned char *s = zero;
        if (rel == f.data_start + f.spc)
            lba = f.sectors - 1;
        else if (rel == 1 || rel == 7)
            s = fi;
        else if (rel == 6)
            s = bs;
        else if (rel == FAT_RSVD || rel == FAT_RSVD + f.fatsz)
            s = fat;
        else if (rel == f.data_start)
            s = root;
        if (pwrite(fd, s, SECTOR, (off_t)(f.start + lba) * SECTOR) != SECTOR)
            goto error;
        if (i++ % 64 == 0) {
            putchar('.');
            fflush(stdout);
        }
    }
    if (pwrite(fd, bs, SECTOR, (off_t)f.start * SECTOR) != SECTOR ||
            fsync(fd))
        goto error;
    printf(" done\n");
    ioctl(fd, BLKRRPART);
    ok = 1;
error:
    if (!ok)
        fail("write error while formatting");
    free(bs);
    return ok;
}

static int step_reboot(int fd)
{
    static const unsigned char sync[10] = { 0x35 };
    static const unsigned char allow[6] = { 0x1e };     /* allow removal */
    static const unsigned char eject[6] = { 0x1b, 0, 0, 0, 0x02, 0 };

    printf("[INFO] Rebooting the iPod\n");
    scsi(fd, sync, 10, SG_DXFER_NONE, NULL, 0, 60000);  /* best effort */
    /* Linux locks the medium while the disk is open; the restore
       firmware refuses the eject until removal is allowed */
    return scsi(fd, allow, 6, SG_DXFER_NONE, NULL, 0, 10000) &&
           scsi(fd, eject, 6, SG_DXFER_NONE, NULL, 0, 10000);
}

/* copy the tree src into the existing directory dst; counts files and
   bytes */
static int copy_tree(const char *src, const char *dst, int *files,
                     uint64_t *bytes)
{
    char from[PATH_MAX], to[PATH_MAX];
    static unsigned char buf[65536];
    struct dirent *de;
    struct stat st;
    DIR *d = opendir(src);
    int ok = 1;

    if (!d)
        return fail("could not read %s", src);
    while (ok && (de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        snprintf(from, sizeof(from), "%s/%s", src, de->d_name);
        snprintf(to, sizeof(to), "%s/%s", dst, de->d_name);
        if (stat(from, &st) < 0) {
            ok = fail("could not read %s", from);
        }
        else if (S_ISDIR(st.st_mode)) {
            if (mkdir(to, 0755) < 0)
                ok = fail("could not create %s on the iPod", de->d_name);
            else
                ok = copy_tree(from, to, files, bytes);
        }
        else if (S_ISREG(st.st_mode)) {
            int in = open(from, O_RDONLY);
            int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            ssize_t n = 0;
            while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof(buf))) > 0)
                if (write(out, buf, n) != n) {
                    n = -1;
                    break;
                }
            if (in < 0 || out < 0 || n < 0)
                ok = fail("could not copy %s to the iPod", from);
            else {
                (*files)++;
                *bytes += st.st_size;
            }
            if (in >= 0)
                close(in);
            if (out >= 0 && close(out) < 0)
                ok = fail("could not copy %s to the iPod", from);
        }
    }
    closedir(d);
    return ok;
}

/* the contents of dir into /.rockbox on the new FAT32 partition, through
   the kernel's vfat driver */
static int step_rockbox(int fd, const char *dev, const char *dir)
{
    char part[PATH_MAX], mnt[] = "/tmp/mks5lboot-XXXXXX", rb[PATH_MAX];
    uint32_t start, size;
    uint64_t bytes = 0;
    int slot, files = 0, ok, t;
    size_t n = strlen(dev);

    if (!host_fat32(fd, &start, &size, &slot))
        return 0;
    /* partition node: sdb -> sdb1, mmcblk0 -> mmcblk0p1 */
    snprintf(part, sizeof(part), "%s%s%d", dev,
             n && dev[n - 1] >= '0' && dev[n - 1] <= '9' ? "p" : "", slot + 1);
    for (t = 0; access(part, F_OK) < 0; t++) {
        if (t == 20)
            return fail("%s did not appear", part);
        ioctl(fd, BLKRRPART);
        sleep_ms(500);
    }
    if (!mkdtemp(mnt))
        return fail("could not create a mount point");
    if (mount(part, mnt, "vfat", 0, NULL) < 0) {
        rmdir(mnt);
        return fail("could not mount %s", part);
    }
    printf("[INFO] Copying %s to .rockbox\n", dir);
    fflush(stdout);
    snprintf(rb, sizeof(rb), "%s/.rockbox", mnt);
    ok = mkdir(rb, 0755) == 0 || fail("could not create .rockbox on the iPod");
    ok = ok && copy_tree(dir, rb, &files, &bytes);
    sync();
    if (umount(mnt) < 0)
        ok = fail("could not unmount %s", part);
    else
        rmdir(mnt);
    if (ok)
        printf("[INFO] .rockbox: %d files, %llu bytes\n", files,
               (unsigned long long)bytes);
    return ok;
}

static int restore_disk(const char *dev, unsigned char *mse, int msesize,
                        unsigned char *bl, int blsize, const char *rbdir)
{
    int fd, ssz = 0, ok;

    fd = open(dev, O_RDWR);
    if (fd < 0)
        return fail("could not open %s (run as root)", dev);
    if (ioctl(fd, BLKSSZGET, &ssz) < 0 || ssz != SECTOR) {
        close(fd);
        return fail("%s: %d-byte sectors, the Nano 5G disk mode has %d",
                    dev, ssz, SECTOR);
    }
    ok = step_partition(fd) &&
         (printf("[INFO] Firmware.MSE (%d bytes)", msesize),
          stream(fd, 0, mse, msesize)) &&
         (printf("[INFO] Boot loader (%d bytes)", blsize),
          stream(fd, 1, bl, blsize)) &&
         step_format(fd) &&
         (!rbdir || step_rockbox(fd, dev, rbdir)) &&
         step_reboot(fd);
    close(fd);
    return ok;
}

int n5g_download(char *dir, char *errstr, int errstrsize)
{
    static const char *const sets[2][3] = {
        { WTF_IPSW, WTF_SHA256, WTF_FILE },
        { FIRMWARE_IPSW, FIRMWARE_SHA256, FIRMWARE_FILE },
    };
    int i;

    errbuf = errstr;
    errsize = errstrsize;
    for (i = 0; i < 2; i++) {
        unsigned char *zip, *dfu;
        size_t zsize;
        int size, ok;

        zip = download_recovery(sets[i][0], sets[i][1], &zsize);
        if (!zip)
            return 0;
        dfu = zip_extract(zip, zsize, sets[i][2], &size);
        ok = dfu && save_file(dir, sets[i][0], zip, zsize) &&
             save_file(dir, sets[i][2], dfu, size);
        free(zip);
        free(dfu);
        if (!ok)
            return 0;
    }
    return 1;
}

int n5g_restore(char *ipsw, char *wtfpath, char *fwpath, char *msepath,
                char *blpath, char *rbdir, char *device, int from_step,
                char *errstr, int errstrsize)
{
    unsigned char *zip = NULL, *mse = NULL, *bl = NULL;
    unsigned char *wtf = NULL, *fw = NULL;
    int msesize = 0, blsize = 0, wtfsize, fwsize, ok = 0;
    char dev[64];
    size_t zsize;

    errbuf = errstr;
    errsize = errstrsize;

    /* Firmware.MSE and the boot loader: the files given (plain or inside
       an .ipsw), else those of <firmware.ipsw> */
    if (ipsw) {
        zip = read_file(ipsw, &zsize);
        if (!zip)
            goto out;
        if (!msepath)
            mse = zip_extract(zip, zsize, MSE_FILE, &msesize);
        if (!blpath && (msepath || mse))
            bl = zip_extract(zip, zsize, BOOTLOADER_FILE, &blsize);
        free(zip);
        zip = NULL;
    }
    else if (!msepath || !blpath) {
        fail("give <firmware.ipsw>, or --firmware and --bootloader");
        goto out;
    }
    if (msepath && !(mse = load_given(msepath, MSE_FILE, &msesize)))
        goto out;
    if (blpath && !(bl = load_given(blpath, BOOTLOADER_FILE, &blsize)))
        goto out;
    if (!mse || !bl)
        goto out;
    if (rbdir) {
        struct stat st;
        if (stat(rbdir, &st) < 0 || !S_ISDIR(st.st_mode)) {
            fail("%s is not a directory", rbdir);
            goto out;
        }
    }
    printf("[INFO] Firmware.MSE %d bytes, boot loader %d bytes\n",
           msesize, blsize);

    /* only the files of the steps that run */
    if (from_step <= 1 && !(wtf = recovery(wtfpath, WTF_IPSW, WTF_SHA256,
                                           WTF_FILE, &wtfsize)))
        goto out;
    if (from_step <= 2 && !(fw = recovery(fwpath, FIRMWARE_IPSW,
                                          FIRMWARE_SHA256, FIRMWARE_FILE,
                                          &fwsize)))
        goto out;

    if (from_step <= 1 && !dfu_stage(PID_DFU, wtf, wtfsize, "DFU"))
        goto out;
    if (from_step <= 2 && !dfu_stage(PID_WTF, fw, fwsize, "WTF"))
        goto out;

    if (device)
        snprintf(dev, sizeof(dev), "%s", device);
    else if (!wait_for_disk(dev, sizeof(dev)))
        goto out;
    ok = restore_disk(dev, mse, msesize, bl, blsize, rbdir);
    if (ok)
        printf("[INFO] Restore complete, the iPod restarts with the new "
               "firmware\n");
out:
    free(mse);
    free(bl);
    free(wtf);
    free(fw);
    return ok;
}
#endif /* __linux__ */
