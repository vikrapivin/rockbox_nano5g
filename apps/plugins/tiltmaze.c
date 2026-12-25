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

/* Tilt Maze: roll a ball through a wooden labyrinth by tilting the iPod.
 * Levels are Tiled maps in /.rockbox/rocks/games/tiltmaze/levels/. The
 * simulation (tm_phys), the map loader (tm_level, tm_json) and the axis
 * calibration (tm_calib) are plain C shared with the host tests. */
#include "tiltmaze/tm_json.c"
#include "tiltmaze/tm_level.c"
#include "tiltmaze/tm_phys.c"
#include "tiltmaze/tm_calib.c"

#define DATA_DIR   "/.rockbox/rocks/games/tiltmaze"
#define LEVEL_DIR  DATA_DIR "/levels"
#define CFG_FILE   DATA_DIR "/tiltmaze.cfg"
#define MAX_LEVELS 128
#define NAME_LEN   24
#define FILE_MAX   16384

#define HUD_H      40
#define PLAY_H     (LCD_HEIGHT - HUD_H)
#define SPR        14               /* ball sprite size */
#define SPR_C      6                /* sprite centre offset */
#define SCRATCH    48
#define FRAME_US   16667
#define STEP_US    8333
#define MAX_CATCHUP 8

#define RGB(r, g, b) LCD_RGBPACK(r, g, b)

/* ---- state ------------------------------------------------------------ */
struct config
{
    int axmap;
    int rest[3];
    int control;                    /* 0 auto, 1 wheel only */
    uint32_t best[MAX_LEVELS];      /* ms, 0 = none */
};

static struct
{
    char name[MAX_LEVELS][NAME_LEN];
    char title[MAX_LEVELS][24];     /* read on first use */
    uint8_t info[MAX_LEVELS];       /* INFO_* */
    int count;
    int cur;
} lvls;

enum { INFO_UNKNOWN, INFO_OK, INFO_BAD };

static struct config cfg;
static bool have_accel;
static struct tm_level lv;
static struct tm_level probe;         /* level list: titles without touching lv */
static struct tm_world world;
static char fbuf[FILE_MAX + 1];
static fb_data bg[LCD_WIDTH * LCD_HEIGHT];
static fb_data scratch[SCRATCH * SCRATCH];
static int ox, oy;                    /* maze origin on screen */
static char errmsg[96];

struct sprite
{
    fb_data col[SPR * SPR];
    uint8_t alpha[SPR * SPR];
};
static struct sprite spr[TM_BALL_R + 1];

/* ---- tiny helpers ------------------------------------------------------ */
static uint32_t hash2(int x, int y)
{
    uint32_t h = (uint32_t)x * 374761393u + (uint32_t)y * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* smooth value noise, lattice cells sx by sy pixels, result 0..255 */
static int vnoise(int x, int y, int sx, int sy)
{
    int ix = x / sx, iy = y / sy, fx = (x % sx) * 256 / sx, fy = (y % sy) * 256 / sy;
    int a = hash2(ix, iy) & 255, b = hash2(ix + 1, iy) & 255;
    int c = hash2(ix, iy + 1) & 255, d = hash2(ix + 1, iy + 1) & 255;
    int top = a + ((b - a) * fx >> 8), bot = c + ((d - c) * fx >> 8);
    return top + ((bot - top) * fy >> 8);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static fb_data shade(int r, int g, int b, int d)
{
    return RGB(clampi(r + d, 0, 255), clampi(g + d * 3 / 4, 0, 255), clampi(b + d / 2, 0, 255));
}

static fb_data blend565(fb_data d, fb_data s, unsigned a)
{
    uint32_t dd = (d | ((uint32_t)d << 16)) & 0x07e0f81f;
    uint32_t ss = (s | ((uint32_t)s << 16)) & 0x07e0f81f;
    uint32_t a5 = a >> 3;
    uint32_t r = (dd + (((ss - dd) * a5) >> 5)) & 0x07e0f81f;
    return (fb_data)(r | (r >> 16));
}

/* ---- wood ---------------------------------------------------------------- */
/* grain streaks along one axis: u across the grain, v along it */
static int grain(int u, int v, int seed)
{
    int wob = vnoise(u + seed, v, 5, 40);
    int ring = (u * 3 + wob / 5 + seed) & 31;
    int tri = ring < 16 ? ring : 31 - ring;
    return tri - 8 + ((int)(hash2(u, v + seed) & 7) - 3);
}

static fb_data floor_px(int x, int y)
{
    int plank = (y / 48) * 17;
    int d = grain(x, y, plank) + (vnoise(x, y / 48 * 48 + 3, 31, 48) - 128) / 12;
    if (y % 48 == 0) d -= 22;                       /* plank seam */
    return shade(205, 156, 98, d);
}

static fb_data wall_px(int x, int y)
{
    int d = grain(y, x, 91 + (x / 60) * 13);
    return shade(112, 70, 38, d);
}

static fb_data frame_px(int x, int y)
{
    int d = grain(x, y, 7);
    return shade(70, 42, 22, d);
}

/* slope tile chevrons: they point the way the slope accelerates the ball (tm_phys.c) */
static bool slope_mark(int id, int u, int v)
{
    int a, b;
    switch (id)
    {
    case TM_SLOPE_R: a = 11 - u; b = v; break;
    case TM_SLOPE_L: a = u; b = v; break;
    case TM_SLOPE_D: a = 11 - v; b = u; break;
    default:         a = v; b = u; break;
    }
    b -= 6; if (b < 0) b = -b;
    return ((a - b + 12) % 6) < 2 && b < 5;
}

static int dist2c(int dx, int dy) { return dx * dx + dy * dy; }

static __attribute__((noinline)) void render_background(void)
{
    const int T = lv.tile;
    const int mw = lv.w * T, mh = lv.h * T;
    const int hr = (lv.hole_r >> 15) > 13 ? (lv.hole_r >> 15) : 13;   /* half pixels */
    int x, y;
    ox = (LCD_WIDTH - mw) / 2;
    oy = HUD_H + (PLAY_H - mh) / 2;

    for (y = 0; y < LCD_HEIGHT; y++)
        for (x = 0; x < LCD_WIDTH; x++)
            bg[y * LCD_WIDTH + x] = frame_px(x, y);
    /* HUD band */
    for (y = 0; y < HUD_H; y++)
        for (x = 0; x < LCD_WIDTH; x++)
        {
            int e = y > HUD_H - 3 ? -30 : y < 2 ? 18 : 0;
            bg[y * LCD_WIDTH + x] = shade(52, 31, 17, grain(x, y, 3) / 2 + e);
        }

    for (y = 0; y < mh; y++)
    {
        for (x = 0; x < mw; x++)
        {
            int tx = x / T, ty = y / T, u = x % T, v = y % T;
            int id = lv.cell[ty * lv.w + tx];
            fb_data c;
            if (id == TM_WALL)
            {
                int d = 0;
                c = wall_px(x, y);
                /* bevel: light from the top left */
                if (v < 2 && (ty == 0 || lv.cell[(ty - 1) * lv.w + tx] != TM_WALL)) d += 38;
                if (u < 2 && (tx == 0 || lv.cell[ty * lv.w + tx - 1] != TM_WALL)) d += 26;
                if (v >= T - 2 && (ty == lv.h - 1 || lv.cell[(ty + 1) * lv.w + tx] != TM_WALL)) d -= 40;
                if (u >= T - 2 && (tx == lv.w - 1 || lv.cell[ty * lv.w + tx + 1] != TM_WALL)) d -= 30;
                if (d) c = shade(112, 70, 38, grain(y, x, 91 + (x / 60) * 13) + d);
            }
            else
            {
                int sh = 0;
                c = floor_px(x, y);
                /* shadow thrown by walls on the left and above */
                {
                    int k;
                    for (k = 1; k <= 3; k++)
                    {
                        int px = x - k, py = y - k;
                        if (px < 0 || lv.cell[ty * lv.w + px / T] == TM_WALL) sh += 14 - 3 * k;
                        if (py < 0 || lv.cell[(py / T) * lv.w + tx] == TM_WALL) sh += 12 - 3 * k;
                    }
                }
                if (sh) c = shade(205, 156, 98, grain(x, y, (y / 48) * 17) - sh * 2);
                if (id >= TM_SLOPE_R && id <= TM_SLOPE_U)
                {
                    if (slope_mark(id, u, v))
                        c = shade(205, 156, 98, 34);
                    else
                        c = shade(205, 156, 98, grain(x, y, (y / 48) * 17) - 12);
                }
                /* holes: a disc of the capture radius (6.5 px at least); a wider
                 * capture reaches into the tiles around the hole */
                {
                    int i, j, best = hr * hr, bdx = 0, bdy = 0;
                    for (j = -1; j <= 1; j++)
                        for (i = -1; i <= 1; i++)
                        {
                            int hx = tx + i, hy = ty + j, dx, dy, d2;
                            if ((i || j) && hr <= 13) continue;
                            if (hx < 0 || hy < 0 || hx >= lv.w || hy >= lv.h ||
                                lv.cell[hy * lv.w + hx] != TM_HOLE) continue;
                            dx = u - i * T - T / 2; dy = v - j * T - T / 2;
                            d2 = dist2c(2 * dx + 1, 2 * dy + 1);      /* half pixels */
                            if (d2 < best) { best = d2; bdx = dx; bdy = dy; }
                        }
                    if (best < hr * hr)
                    {
                        int d = (int)tm_isqrt64(best);
                        int depth = d * 255 / hr;
                        int rim = d > hr - 3 ? (d - hr + 3) * 25 : 0;
                        int lit = (bdx + bdy < 0) ? 1 : 0;
                        int r = 10 + depth / 14 + rim + (d > hr - 3 && lit ? 24 : 0);
                        int g = 6 + depth / 20 + rim / 2;
                        int b = 3 + depth / 30 + rim / 4;
                        c = RGB(clampi(r, 0, 255), clampi(g, 0, 255), clampi(b, 0, 255));
                    }
                }
            }
            bg[(y + oy) * LCD_WIDTH + x + ox] = c;
        }
    }
    /* goal cup and start marker */
    {
        int gx = ox + (lv.goal_x >> 16), gy = oy + (lv.goal_y >> 16);
        int sx = ox + (lv.start_x >> 16), sy = oy + (lv.start_y >> 16);
        for (y = -8; y <= 8; y++)
            for (x = -8; x <= 8; x++)
            {
                int d2 = dist2c(x * 2, y * 2);
                if (d2 <= 16 * 16)
                {
                    int d = (int)tm_isqrt64(d2);
                    fb_data c;
                    if (d >= 12) c = RGB(224, 186, 70);
                    else if (d >= 10) c = RGB(120, 90, 30);
                    else c = RGB(26 + d * 2, 92 + d * 4, 52 + d);
                    bg[(gy + y) * LCD_WIDTH + gx + x] = c;
                }
                d2 = dist2c(x * 2, y * 2);
                if (d2 <= 14 * 14 && d2 >= 11 * 11)
                {
                    fb_data *p = &bg[(sy + y) * LCD_WIDTH + sx + x];
                    *p = blend565(*p, RGB(255, 235, 190), 110);
                }
            }
    }
}

/* ---- ball sprites ---------------------------------------------------------- */
static void make_sprites(void)
{
    int r;
    for (r = 0; r <= TM_BALL_R; r++)
    {
        int sx, sy;
        int R2 = 2 * r;              /* radius in half pixels */
        for (sy = 0; sy < SPR; sy++)
            for (sx = 0; sx < SPR; sx++)
            {
                int dx = 2 * sx + 1 - 2 * SPR_C - 1, dy = 2 * sy + 1 - 2 * SPR_C - 1;
                int d2 = dist2c(dx, dy);
                int i = sy * SPR + sx;
                int sdx = dx - 5, sdy = dy - 5;         /* shadow offset */
                spr[r].alpha[i] = 0;
                spr[r].col[i] = 0;
                if (r == 0) continue;
                if (dist2c(sdx, sdy) <= (R2 + 1) * (R2 + 1))
                {
                    int sd = (int)tm_isqrt64(dist2c(sdx, sdy));
                    spr[r].alpha[i] = clampi(130 - sd * 130 / (R2 + 2) + 40, 0, 120);
                }
                if (d2 <= (R2 + 1) * (R2 + 1))
                {
                    int d = (int)tm_isqrt64(d2);
                    int nz2 = R2 * R2 - d2;
                    int nz = nz2 > 0 ? (int)tm_isqrt64(nz2) : 0;
                    int dif = (-5 * dx - 6 * dy + 7 * nz) * 256 / (10 * R2);
                    int spec, v, a;
                    dif = clampi(dif, 0, 256);
                    spec = dif * dif >> 8; spec = spec * spec >> 8; spec = spec * spec >> 8;
                    v = 30 + dif * 150 / 256 + spec * 90 / 256;
                    a = d <= R2 - 1 ? 255 : clampi((R2 + 1 - d) * 128, 0, 255);
                    spr[r].col[i] = RGB(clampi(v - 8, 0, 255), clampi(v, 0, 255), clampi(v + 22, 0, 255));
                    if (a > 0)
                        spr[r].alpha[i] = a;
                    else
                        spr[r].col[i] = RGB(0, 0, 0);
                }
                else if (spr[r].alpha[i])
                    spr[r].col[i] = RGB(0, 0, 0);
            }
    }
}

/* ---- file helpers -------------------------------------------------------- */
static int read_file(const char *path, char *buf, int max)
{
    int fd = rb->open(path, O_RDONLY);
    int n, total = 0;
    if (fd < 0) return -1;
    while (total < max && (n = rb->read(fd, buf + total, max - total)) > 0)
        total += n;
    if (total == max)
    {
        char extra;
        if (rb->read(fd, &extra, 1) > 0) total = -2;    /* too large */
    }
    rb->close(fd);
    if (total >= 0) buf[total] = 0;
    return total;
}

static bool load_level(int idx, struct tm_level *dst)
{
    char path[80];
    int n;
    rb->snprintf(path, sizeof path, LEVEL_DIR "/%s", lvls.name[idx]);
    n = read_file(path, fbuf, FILE_MAX);
    if (n == -2)
    {
        rb->snprintf(errmsg, sizeof errmsg, "%s: file larger than %d bytes", lvls.name[idx], FILE_MAX);
        return false;
    }
    if (n < 0)
    {
        rb->snprintf(errmsg, sizeof errmsg, "%s: cannot open", lvls.name[idx]);
        return false;
    }
    {
        char e[64];
        if (tm_level_parse(dst, fbuf, n, e, sizeof e) < 0)
        {
            rb->snprintf(errmsg, sizeof errmsg, "%s: %s", lvls.name[idx], e);
            return false;
        }
    }
    return true;
}

/* ---- level list and config ------------------------------------------------ */
static bool is_tmj(const char *n)
{
    int l = rb->strlen(n);
    return l > 4 && rb->strcasecmp(n + l - 4, ".tmj") == 0;
}

/* file name order with digit runs compared as numbers: level9 < level10 < level100 */
static int name_cmp(const char *a, const char *b)
{
    while (*a && *b)
    {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9')
        {
            const char *ea, *eb;
            while (*a == '0' && a[1] >= '0' && a[1] <= '9') a++;
            while (*b == '0' && b[1] >= '0' && b[1] <= '9') b++;
            for (ea = a; *ea >= '0' && *ea <= '9'; ea++) ;
            for (eb = b; *eb >= '0' && *eb <= '9'; eb++) ;
            if (ea - a != eb - b) return (int)(ea - a) - (int)(eb - b);
            for (; a < ea; a++, b++)
                if (*a != *b) return *a - *b;
            continue;
        }
        {
            int ca = *a >= 'A' && *a <= 'Z' ? *a + 32 : *a;
            int cb = *b >= 'A' && *b <= 'Z' ? *b + 32 : *b;
            if (ca != cb) return ca - cb;
        }
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

/* title and validity of a level, read when first needed (the list only
 * opens the files it shows, so start-up stays a directory scan) */
static void level_info(int i)
{
    if (lvls.info[i] != INFO_UNKNOWN) return;
    if (load_level(i, &probe))
    {
        lvls.info[i] = INFO_OK;
        rb->strlcpy(lvls.title[i], probe.title[0] ? probe.title : lvls.name[i], 24);
    }
    else
    {
        lvls.info[i] = INFO_BAD;
        rb->strlcpy(lvls.title[i], "(invalid)", 24);
    }
}

static void scan_levels(void)
{
    DIR *d = rb->opendir(LEVEL_DIR);
    struct dirent *e;
    int i, j;
    lvls.count = 0;
    if (!d) return;
    while ((e = rb->readdir(d)) && lvls.count < MAX_LEVELS)
    {
        if (e->d_name[0] == '.' || !is_tmj(e->d_name) || rb->strlen(e->d_name) >= NAME_LEN)
            continue;
        rb->strlcpy(lvls.name[lvls.count++], e->d_name, NAME_LEN);
    }
    rb->closedir(d);
    for (i = 1; i < lvls.count; i++)      /* sorted order */
    {
        char t[NAME_LEN];
        rb->strlcpy(t, lvls.name[i], NAME_LEN);
        for (j = i - 1; j >= 0 && name_cmp(lvls.name[j], t) > 0; j--)
            rb->strlcpy(lvls.name[j + 1], lvls.name[j], NAME_LEN);
        rb->strlcpy(lvls.name[j + 1], t, NAME_LEN);
    }
    for (i = 0; i < lvls.count; i++)
        lvls.info[i] = INFO_UNKNOWN;
}

static void config_defaults(void)
{
    rb->memset(&cfg, 0, sizeof cfg);
    cfg.axmap = TM_AXMAP_DEFAULT;
}

static int level_by_name(const char *n)
{
    int i;
    for (i = 0; i < lvls.count; i++)
        if (rb->strcmp(lvls.name[i], n) == 0) return i;
    return -1;
}

static void config_load(void)
{
    char *p;
    int n;
    config_defaults();
    n = read_file(CFG_FILE, fbuf, FILE_MAX);
    if (n <= 0) return;
    for (p = fbuf; *p;)
    {
        char *eol = p;
        while (*eol && *eol != '\n') eol++;
        if (*eol) *eol++ = 0;
        if (!rb->strncmp(p, "axmap:", 6)) cfg.axmap = clampi(rb->atoi(p + 6), 0, TM_AXMAP_COUNT - 1);
        else if (!rb->strncmp(p, "rest:", 5))
        {
            char *q = p + 5;
            int i;
            for (i = 0; i < 3; i++)
            {
                while (*q == ' ') q++;
                cfg.rest[i] = rb->atoi(q);
                while (*q && *q != ' ') q++;
            }
        }
        else if (!rb->strncmp(p, "control:", 8)) cfg.control = rb->atoi(p + 8) ? 1 : 0;
        else if (!rb->strncmp(p, "best ", 5))
        {
            char *c = p + 5;
            while (*c && *c != ':') c++;
            if (*c == ':')
            {
                int i;
                *c++ = 0;
                i = level_by_name(p + 5);
                if (i >= 0) cfg.best[i] = (uint32_t)rb->atoi(c);
            }
        }
        p = eol;
    }
}

static void config_save(void)
{
    int fd, i;
    char line[64];
    rb->mkdir(DATA_DIR);
    fd = rb->open(CFG_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    rb->fdprintf(fd, "# tilt maze settings\naxmap: %d\nrest: %d %d %d\ncontrol: %d\n",
                 cfg.axmap, cfg.rest[0], cfg.rest[1], cfg.rest[2], cfg.control);
    for (i = 0; i < lvls.count; i++)
        if (cfg.best[i])
        {
            int n = rb->snprintf(line, sizeof line, "best %s: %u\n", lvls.name[i], (unsigned)cfg.best[i]);
            rb->write(fd, line, n);
        }
    rb->close(fd);
}

/* ---- input ------------------------------------------------------------------ */
static struct
{
    int wheel;            /* mg, decays */
    int sx, sy;           /* smoothed tilt */
    int raw[3];
    bool raw_ok;
} in;

static void poll_accel(void)
{
    int x, y, z;
    if (have_accel && rb->nano5g_accel->read(&x, &y, &z) == 0)
    {
        in.raw[0] = x; in.raw[1] = y; in.raw[2] = z;
        in.raw_ok = true;
    }
}

/* screen tilt in mg from sensor, wheel and buttons */
static void tilt_now(int *tx, int *ty)
{
    int x = 0, y = 0, b = rb->button_status();
    if (have_accel && cfg.control == 0 && in.raw_ok)
        tm_calib_apply(cfg.axmap, cfg.rest, in.raw, &x, &y);
    if (x > -30 && x < 30) x = 0;
    if (y > -30 && y < 30) y = 0;
    x += in.wheel;
    if (b & BUTTON_LEFT) x -= 500;
    if (b & BUTTON_RIGHT) x += 500;
    if (b & BUTTON_MENU) y -= 500;
    if (b & BUTTON_PLAY) y += 500;
    in.sx += (x - in.sx) / 2;
    in.sy += (y - in.sy) / 2;
    *tx = clampi(in.sx, -800, 800);
    *ty = clampi(in.sy, -800, 800);
    in.wheel = in.wheel * 7 / 8;
}

/* ---- drawing -------------------------------------------------------------- */
static void blit_bg(int x, int y, int w, int h)
{
    rb->lcd_bitmap_part(bg, x, y, LCD_WIDTH, x, y, w, h);
}

static __attribute__((noinline)) void compose_ball(int cx, int cy, int radius16, int x0, int y0, int w, int h)
{
    int r = (radius16 + 8) / 16, i, j;
    const struct sprite *s;
    r = clampi(r, 0, TM_BALL_R);
    s = &spr[r];
    for (j = 0; j < h; j++)
        rb->memcpy(&scratch[j * SCRATCH], &bg[(y0 + j) * LCD_WIDTH + x0], w * sizeof(fb_data));
    for (j = 0; j < SPR; j++)
    {
        int py = cy - SPR_C + j - y0;
        if (py < 0 || py >= h) continue;
        for (i = 0; i < SPR; i++)
        {
            int px = cx - SPR_C + i - x0, k = j * SPR + i;
            if (px < 0 || px >= w || !s->alpha[k]) continue;
            scratch[py * SCRATCH + px] = blend565(scratch[py * SCRATCH + px], s->col[k], s->alpha[k]);
        }
    }
    rb->lcd_bitmap_part(scratch, 0, 0, SCRATCH, x0, y0, w, h);
}

static void fmt_ms(char *buf, int n, uint32_t ms)
{
    rb->snprintf(buf, n, "%u:%02u.%u", (unsigned)(ms / 60000), (unsigned)(ms / 1000 % 60),
                 (unsigned)(ms / 100 % 10));
}

static uint32_t world_ms(void) { return (uint32_t)((uint64_t)world.steps * 1000 / TM_STEP_HZ); }

static void draw_hud(void)
{
    char a[40], t[16], bt[16];
    blit_bg(0, 0, LCD_WIDTH, HUD_H);
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(RGB(250, 232, 190));
    rb->snprintf(a, sizeof a, "%d. %s", lvls.cur + 1, lvls.title[lvls.cur]);
    rb->lcd_putsxy(6, 3, a);
    fmt_ms(t, sizeof t, world_ms());
    if (cfg.best[lvls.cur]) fmt_ms(bt, sizeof bt, cfg.best[lvls.cur]); else rb->strlcpy(bt, "--", sizeof bt);
    if (lv.time_limit)
        rb->snprintf(a, sizeof a, "%s/%ds  best %s  falls %d", t, lv.time_limit, bt, world.falls);
    else
        rb->snprintf(a, sizeof a, "%s  best %s  falls %d", t, bt, world.falls);
    rb->lcd_putsxy(6, 21, a);
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_update_rect(0, 0, LCD_WIDTH, HUD_H);
}

static void full_redraw(void)
{
    rb->lcd_bitmap(bg, 0, 0, LCD_WIDTH, LCD_HEIGHT);
    rb->lcd_update();
}

/* ---- screens -------------------------------------------------------------------- */
static void message(const char *l1, const char *l2, const char *l3)
{
    int w, h, y = 120;
    const char *lines[3];
    int i;
    lines[0] = l1; lines[1] = l2; lines[2] = l3;
    rb->lcd_bitmap(bg, 0, 0, LCD_WIDTH, LCD_HEIGHT);
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(RGB(40, 24, 12));
    rb->lcd_fillrect(10, y - 8, LCD_WIDTH - 20, 92);
    rb->lcd_set_foreground(RGB(250, 232, 190));
    for (i = 0; i < 3; i++)
    {
        if (!lines[i]) continue;
        rb->lcd_getstringsize(lines[i], &w, &h);
        rb->lcd_putsxy((LCD_WIDTH - w) / 2, y + i * 26, lines[i]);
    }
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_update();
}

static void clear_bg_plain(void)
{
    int i;
    for (i = 0; i < LCD_WIDTH * LCD_HEIGHT; i++)
        bg[i] = frame_px(i % LCD_WIDTH, i / LCD_WIDTH);
}

static long wait_button(void)
{
    long b;
    do {
        b = rb->button_get_w_tmo(HZ / 10);
        if (b == BUTTON_NONE) continue;
        if (rb->default_event_handler(b) == SYS_USB_CONNECTED) return SYS_USB_CONNECTED;
    } while (b == BUTTON_NONE || (b & BUTTON_REL) || (b & BUTTON_REPEAT));
    return b;
}

static void show_error(const char *what)
{
    clear_bg_plain();
    message("Level error", what, "press any button");
    wait_button();
}

static void draw_text_screen(const char *title, const char *l[], int n, bool live)
{
    int i, y = 8, w, h;
    (void)live;
    rb->lcd_clear_display();
    rb->lcd_set_foreground(RGB(250, 232, 190));
    rb->lcd_set_background(RGB(52, 31, 17));
    rb->lcd_clear_display();
    rb->lcd_getstringsize(title, &w, &h);
    rb->lcd_putsxy((LCD_WIDTH - w) / 2, y, title);
    for (i = 0; i < n; i++)
        if (l[i]) rb->lcd_putsxy(8, 40 + i * 22, l[i]);
}

/* Calibrate: rest, right edge down, top edge down. Returns true when saved. */
static bool calibrate(void)
{
    int phase = 0, rest[3] = {0}, right[3] = {0}, fwd[3] = {0};
    static const char *prompts[3] = {
        "1. Hold the iPod level and still",
        "2. Tilt the RIGHT edge down",
        "3. Tilt the TOP edge down"
    };
    int acc[3] = {0}, na = 0;
    long b;

    if (!have_accel)
    {
        clear_bg_plain();
        message("No accelerometer", "wheel and buttons steer", "press any button");
        wait_button();
        return false;
    }
    while (phase < 3)
    {
        char l[7][48];
        const char *p[7];
        int i;
        poll_accel();
        for (i = 0; i < 3; i++) acc[i] = in.raw[i];
        rb->snprintf(l[0], 48, "%s", prompts[phase]);
        rb->snprintf(l[1], 48, "then press SELECT");
        rb->snprintf(l[2], 48, "raw x %5d mg", in.raw[0]);
        rb->snprintf(l[3], 48, "raw y %5d mg", in.raw[1]);
        rb->snprintf(l[4], 48, "raw z %5d mg", in.raw[2]);
        rb->snprintf(l[5], 48, "MENU cancels");
        for (i = 0; i < 6; i++) p[i] = l[i];
        draw_text_screen("Calibrate tilt", p, 6, true);
        rb->lcd_update();
        b = rb->button_get_w_tmo(HZ / 20);
        if (rb->default_event_handler(b) == SYS_USB_CONNECTED) return false;
        if (b == BUTTON_MENU) return false;
        if (b == BUTTON_SELECT)
        {
            /* average the next 20 readings */
            acc[0] = acc[1] = acc[2] = 0;
            for (na = 0; na < 20; na++)
            {
                rb->sleep(HZ / 40 + 1);
                poll_accel();
                for (i = 0; i < 3; i++) acc[i] += in.raw[i];
            }
            for (i = 0; i < 3; i++) acc[i] /= 20;
            if (phase == 0) for (i = 0; i < 3; i++) rest[i] = acc[i];
            else if (phase == 1) for (i = 0; i < 3; i++) right[i] = acc[i];
            else for (i = 0; i < 3; i++) fwd[i] = acc[i];
            phase++;
        }
    }
    {
        int idx = tm_calib_derive(rest, right, fwd);
        if (idx < 0)
        {
            clear_bg_plain();
            message("Tilts too small", "or not distinct", "press any button, retry");
            wait_button();
            return false;
        }
        cfg.axmap = idx;
        cfg.rest[0] = rest[0]; cfg.rest[1] = rest[1]; cfg.rest[2] = rest[2];
        config_save();
        {
            char l1[40];
            const struct tm_axmap *m = tm_axmap_get(idx);
            rb->snprintf(l1, sizeof l1, "x=%c%c  y=%c%c", m->sx > 0 ? '+' : '-', 'X' + m->ax,
                         m->sy > 0 ? '+' : '-', 'X' + m->ay);
            clear_bg_plain();
            message("Calibration saved", l1, "press any button");
            wait_button();
        }
    }
    return true;
}

static int pick_level(void)
{
    int sel = lvls.cur, top = 0;
    for (;;)
    {
        int i, rows = (LCD_HEIGHT - 50) / 22;
        char l[48], t[16];
        if (sel < top) top = sel;
        if (sel >= top + rows) top = sel - rows + 1;
        rb->lcd_set_foreground(RGB(250, 232, 190));
        rb->lcd_set_background(RGB(52, 31, 17));
        rb->lcd_clear_display();
        rb->lcd_putsxy(8, 8, "Select level");
        for (i = top; i < lvls.count && i < top + rows; i++)
        {
            level_info(i);
            if (cfg.best[i]) fmt_ms(t, sizeof t, cfg.best[i]); else rb->strlcpy(t, "--", sizeof t);
            rb->snprintf(l, sizeof l, "%c%2d %-14s %s", i == sel ? '>' : ' ', i + 1, lvls.title[i], t);
            rb->lcd_set_foreground(i == sel ? RGB(255, 255, 255) : RGB(210, 180, 140));
            rb->lcd_putsxy(4, 36 + (i - top) * 22, l);
        }
        rb->lcd_update();
        {
            long b = rb->button_get_w_tmo(HZ);
            if (rb->default_event_handler(b) == SYS_USB_CONNECTED) return -1;
            if (b == BUTTON_SCROLL_FWD || b == (BUTTON_SCROLL_FWD | BUTTON_REPEAT) || b == BUTTON_RIGHT)
                sel = (sel + 1) % lvls.count;
            else if (b == BUTTON_SCROLL_BACK || b == (BUTTON_SCROLL_BACK | BUTTON_REPEAT) || b == BUTTON_LEFT)
                sel = (sel + lvls.count - 1) % lvls.count;
            else if (b == BUTTON_SELECT) return sel;
            else if (b == BUTTON_MENU) return -1;
        }
    }
}

MENUITEM_STRINGLIST(main_menu, "Tilt Maze", NULL,
                    "Resume", "Restart level", "Level select", "Calibrate tilt",
                    "Set neutral position", "Toggle wheel-only control",
                    "Quit");

enum { M_RESUME, M_RESTART, M_SELECT, M_CALIB, M_NEUTRAL, M_CONTROL, M_QUIT };

/* ---- game ---------------------------------------------------------------------- */
enum { R_QUIT, R_RESTART, R_LEVEL };

static bool start_level(int idx)
{
    if (!load_level(idx, &lv))
    {
        lvls.info[idx] = INFO_BAD;
        rb->strlcpy(lvls.title[idx], "(invalid)", 24);
        show_error(errmsg);
        return false;
    }
    lvls.info[idx] = INFO_OK;
    rb->strlcpy(lvls.title[idx], lv.title[0] ? lv.title : lvls.name[idx], 24);
    lvls.cur = idx;
    tm_world_init(&world, &lv);
    render_background();
    return true;
}

static int level_complete(void)
{
    char a[40], b[40], t[16], bt[16];
    uint32_t ms = world_ms();
    bool record = !cfg.best[lvls.cur] || ms < cfg.best[lvls.cur];
    long btn;
    if (record) { cfg.best[lvls.cur] = ms; config_save(); }
    fmt_ms(t, sizeof t, ms);
    fmt_ms(bt, sizeof bt, cfg.best[lvls.cur]);
    rb->snprintf(a, sizeof a, "Level %d done: %s", lvls.cur + 1, t);
    rb->snprintf(b, sizeof b, record ? "New best time!" : "Best %s", bt);
    message(a, b, lvls.cur + 1 < lvls.count ? "SELECT: next level  MENU: menu" : "SELECT: replay  MENU: menu");
    for (;;)
    {
        btn = wait_button();
        if (btn == SYS_USB_CONNECTED) return R_QUIT;
        if (btn == BUTTON_SELECT)
        {
            if (lvls.cur + 1 < lvls.count) lvls.cur++;
            return R_LEVEL;
        }
        if (btn == BUTTON_MENU) return R_RESTART;
    }
}

static int play(void)
{
    uint32_t last = media_clock_now(), acc_us = 0, frame_start;
    int prev_x = -1000, prev_y = -1000, prev_r = -1;
    int menu_sel = 0, hud_tick = 0;
    uint32_t flash = 0;
    bool first = true;
    int tx, ty;

    in.wheel = in.sx = in.sy = 0;
    full_redraw();
    draw_hud();

    for (;;)
    {
        uint32_t now;
        long b;
        int steps = 0, cx, cy, r16;
        frame_start = media_clock_now();

        while ((b = rb->button_get(false)) != BUTTON_NONE)
        {
            if (b == BUTTON_SCROLL_FWD || b == (BUTTON_SCROLL_FWD | BUTTON_REPEAT))
                in.wheel = clampi(in.wheel + 220, -800, 800);
            else if (b == BUTTON_SCROLL_BACK || b == (BUTTON_SCROLL_BACK | BUTTON_REPEAT))
                in.wheel = clampi(in.wheel - 220, -800, 800);
            else if (b == BUTTON_SELECT)
            {
                int m;
                uint32_t t0 = media_clock_now();
                m = rb->do_menu(&main_menu, &menu_sel, NULL, false);
                switch (m)
                {
                case M_RESTART: return R_RESTART;
                case M_SELECT:
                {
                    int s = pick_level();
                    if (s >= 0) { lvls.cur = s; return R_LEVEL; }
                    break;
                }
                case M_CALIB: calibrate(); break;
                case M_NEUTRAL:
                    poll_accel();
                    if (have_accel) { rb->memcpy(cfg.rest, in.raw, sizeof cfg.rest); config_save(); }
                    break;
                case M_CONTROL: cfg.control ^= 1; config_save(); break;
                case M_QUIT: return R_QUIT;
                default: break;
                }
                (void)t0;
                last = media_clock_now();
                acc_us = 0;
                first = true;
                full_redraw();
                draw_hud();
            }
            else if (rb->default_event_handler(b) == SYS_USB_CONNECTED)
                return R_QUIT;
        }

        poll_accel();
        now = media_clock_now();
        acc_us += now - last;
        last = now;
        tilt_now(&tx, &ty);
        while (acc_us >= STEP_US && steps < MAX_CATCHUP)
        {
            tm_step(&world, tx, ty);
            acc_us -= STEP_US;
            steps++;
        }
        if (acc_us >= STEP_US) acc_us = 0;       /* drop what cannot be caught up */

        if (world.state == TM_FELL)
        {
            if (!flash) flash = now;
            if (now - flash > 450000)
            {
                tm_world_restart(&world);
                flash = 0;
                in.sx = in.sy = 0;
            }
        }
        if (world.state == TM_WON)
            return level_complete();
        if (lv.time_limit && world.state == TM_PLAY && world_ms() >= (uint32_t)lv.time_limit * 1000)
        {
            clear_bg_plain();
            message("Time is up", "restarting", NULL);
            rb->sleep(HZ);
            return R_RESTART;
        }

        cx = ox + (world.x >> 16);
        cy = oy + (world.y >> 16);
        r16 = tm_ball_radius16(&world);
        if (first || cx != prev_x || cy != prev_y || r16 / 16 != prev_r)
        {
            int x0, y0, x1, y1;
            if (first)
            {
                x0 = x1 = cx; y0 = y1 = cy;
            }
            else
            {
                x0 = cx < prev_x ? cx : prev_x; x1 = cx > prev_x ? cx : prev_x;
                y0 = cy < prev_y ? cy : prev_y; y1 = cy > prev_y ? cy : prev_y;
            }
            x0 -= SPR_C; y0 -= SPR_C; x1 += SPR - SPR_C; y1 += SPR - SPR_C;
            x0 = clampi(x0, 0, LCD_WIDTH - 1); y0 = clampi(y0, HUD_H, LCD_HEIGHT - 1);
            x1 = clampi(x1, 1, LCD_WIDTH); y1 = clampi(y1, HUD_H + 1, LCD_HEIGHT);
            if (x1 - x0 <= SCRATCH && y1 - y0 <= SCRATCH)
            {
                compose_ball(cx, cy, r16, x0, y0, x1 - x0, y1 - y0);
                rb->lcd_update_rect(x0, y0, x1 - x0, y1 - y0);
            }
            else
            {
                /* ball jumped far: restore the old spot, draw the new one */
                int ox0 = clampi(prev_x - SPR_C, 0, LCD_WIDTH - SPR), oy0 = clampi(prev_y - SPR_C, HUD_H, LCD_HEIGHT - SPR);
                blit_bg(ox0, oy0, SPR, SPR);
                rb->lcd_update_rect(ox0, oy0, SPR, SPR);
                x0 = clampi(cx - SPR_C, 0, LCD_WIDTH - SPR); y0 = clampi(cy - SPR_C, HUD_H, LCD_HEIGHT - SPR);
                compose_ball(cx, cy, r16, x0, y0, SPR, SPR);
                rb->lcd_update_rect(x0, y0, SPR, SPR);
            }
            prev_x = cx; prev_y = cy; prev_r = r16 / 16;
            first = false;
        }

        if (++hud_tick >= 6)
        {
            hud_tick = 0;
            draw_hud();
        }
        /* pace to 60 frames per second */
        while (media_clock_now() - frame_start < FRAME_US)
            rb->yield();
    }
}

enum plugin_status plugin_start(const void *parameter)
{
    int next;
    config_defaults();
    scan_levels();
    config_load();
    make_sprites();
    have_accel = rb->nano5g_accel->init() == 0;
    backlight_ignore_timeout();
    rb->lcd_clear_display();

    if (lvls.count == 0)
    {
        clear_bg_plain();
        message("No levels found", LEVEL_DIR, "press any button");
        full_redraw();
        message("No levels found", LEVEL_DIR, "press any button");
        wait_button();
        goto done;
    }
    if (!have_accel)
    {
        clear_bg_plain();
        message("No accelerometer", "wheel = tilt x", "buttons = tilt y");
        rb->sleep(HZ * 2);
    }
    /* the level named by the parameter (a file name or path), else the
     * first level that parses */
    next = -1;
    if (parameter)
    {
        const char *base = parameter, *p;
        for (p = parameter; *p; p++)
            if (*p == '/') base = p + 1;
        next = level_by_name(base);
    }
    if (next < 0)
    {
        next = 0;
        while (next < lvls.count && (level_info(next), lvls.info[next] == INFO_BAD)) next++;
    }
    if (next >= lvls.count)
    {
        load_level(0, &lv);
        show_error(errmsg);
        goto done;
    }
    lvls.cur = next;
    for (;;)
    {
        int r;
        if (!start_level(lvls.cur))
        {
            int n = (lvls.cur + 1) % lvls.count;
            if (n == lvls.cur) break;
            lvls.cur = n;
            continue;
        }
        r = play();
        if (r == R_QUIT) break;
    }
done:
    config_save();
    if (have_accel) rb->nano5g_accel->shutdown();
    backlight_use_settings();
    return PLUGIN_OK;
}
