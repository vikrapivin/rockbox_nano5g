/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2026 Viktor Krapivin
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
/* Shardfall: skim low over an endless lit crystal valley. Hostile shards
 * hover ahead; dodge them or shoot them, and shoot the geodes on the ground
 * for points. The speed rises with the distance.
 *
 * The game is also the 3-D core's load test, drawn through OpenGL ES
 * (lib/gles): one model-view and projection matrix, one directional light with
 * the vertex colours as material. The terrain is a world-fixed height grid
 * drawn far to near as one long lit triangle strip per row (no depth
 * buffer: painter's order), the polyhedra and particles are sorted by depth on
 * the CPU and drawn between the rows. Detail levels 1..8 scale the grid, the
 * objects and the particles; AUTO (the default) raises the load every frame
 * until the frame takes about 16.7 ms and holds it there. Every frame is
 * planned to fit the driver's per-frame word and primitive limits. The
 * library converts the finished frame and sends only the rows that changed.
 *
 *   wheel         steer                   Left / Right  nudge
 *   Select        fire                    Play          next detail level
 *   Menu          pause (again: quit)
 */
#include "gles_game.h"

#define W LCD_WIDTH
#define H LCD_HEIGHT
#define UNIT 1024                      /* world unit, Q10 */
#define ZN0 307                        /* nearest terrain row, 0.3 */
#define ZFAR (20 * UNIT)               /* farthest terrain row */
#define ZSKY (28 * UNIT)
#define ZSHIP 2253                     /* ship, 2.2 ahead of the camera */
#define SHIP_ALT 720                   /* ship above the ground */
#define CAM_UP 560                     /* camera above the ship */
#define PITCH 51                       /* camera looks 18 degrees down (1024 per turn) */
#define FX_Q14 21299                   /* 1.3 : horizontal focal factor */
#define FY_Q14 13596                   /* 1.3 * 240 / 376 : square pixels */
#define MAXC 160                       /* columns per terrain row */
#define DX_MIN 272                     /* finest grid: MAXC columns at ZFAR */
#define LMAX 99                        /* load steps */
#define NLEVELS 8
#define WORD_BUDGET 31000              /* driver list: 32768 words, minus program, margins */
#define MARK_BUDGET 1900               /* driver: 2048 primitives per frame */
#define FIXED_WORDS 1600               /* sky, ship, the library's programs and constants */
#define SEG_LONG 128                   /* vertices per strip call */
#define MAX_SHARDS 12
#define MAX_GEODES 24
#define MAX_PARTS 240
#define MAX_BOLTS 6
#define MAX_ITEMS (MAX_SHARDS + MAX_GEODES + MAX_PARTS + MAX_BOLTS + 1)
#define PEND 48                        /* sprite triangles per draw call */
#define T_HI 16667                     /* AUTO: frame budget, us */
#define T_LO 15300                     /* AUTO: grow below this */

enum { K_SHARD, K_GEODE, K_PART, K_BOLT, K_SHIP };
enum { MD_OCTA, MD_SPIKE, MD_ICOSA, MD_DART, MD_COUNT };

struct model {
    int nv, nf;
    int16_t v[12][3];                  /* Q8 */
    uint8_t f[20][3];
    int16_t n[20][3];                  /* outward face normals, Q14 */
};

struct gvert { GLfloat x, y, z, nx, ny, nz; GLubyte c[4]; };   /* vertex array record: 7 words */

struct rowc {                          /* one terrain row, columns c0 .. c0 + n - 1 */
    int c0, n;
    int32_t z;                         /* relative to the camera, Q10 */
    struct gvert *v;                   /* MAXC vertices of this row in rowv */
};

struct sv { int32_t x, y, z; int16_t nx, ny, nz; uint32_t argb; };   /* sprite vertex, Q10 / Q14 */

struct shard { int32_t x, y, vx; uint32_t z; int16_t ang, angv, size; uint8_t type, hue, alive; };
struct geode { int32_t x, y; uint32_t z; int16_t ang, size; uint8_t hue, alive; };
struct part { int32_t x, y; uint32_t z; int16_t vx, vy, vz, rot; uint8_t life, size, burst; uint32_t col; };
struct bolt { int32_t x, y; uint32_t z; uint8_t alive; };
struct item { int32_t z; uint16_t idx; uint8_t kind; };

struct cam { int32_t x, y; int32_t cp, sp, cr, sr; };     /* Q10 position, Q14 pitch and roll */

struct plan {                          /* one frame's geometry budget */
    int32_t dx;                        /* grid spacing, Q10 */
    int sprite_cap;                    /* sprite triangles */
    int terrain_tris;
    int words, marks;
    bool capped;                       /* the driver limits, not the load, set the grid */
};

static struct {
    int32_t px, py, vx;                /* ship, Q10 */
    int32_t camx;
    int roll;
    uint32_t travel;                   /* distance flown, Q10 (the camera's z) */
    int32_t speed;
    int lives, score, bonus, best, invuln, cooldown, spawn_wait, frame;
    bool over, paused;
    struct shard sh[MAX_SHARDS];
    struct geode ge[MAX_GEODES];
    struct part pa[MAX_PARTS];
    struct bolt bo[MAX_BOLTS];
    char text[44];
} G;

static struct model models[MD_COUNT];
static struct gvert rowv[2 * MAXC];
static struct rowc rows[2] = { { 0, 0, 0, rowv }, { 0, 0, 0, rowv + MAXC } };
static struct gvert tbuf[3 * PEND];
static struct gvert skyv[4];
static GLushort sidx[SEG_LONG];
static const struct gvert *cur_arr;   /* the vertex arrays GL points at */
static struct sv pend[3 * PEND];
static int npend;
static struct item items[MAX_ITEMS];
static int nitems, item_at;
static uint32_t pal[48];
static int16_t nrm_tab[256];
static struct gg gg;
static struct cam cam;
static int ovh;                        /* extra words per primitive (state per primitive without batch3d) */

/* load control */
static const uint8_t level_L[NLEVELS] = { 0, 12, 24, 36, 50, 64, 80, 99 };
static int detail;                     /* 0 = AUTO, 1..NLEVELS */
static int load_L, load_ceiling, load_cap;
static uint32_t frame_ema, wait_ema;   /* smoothed frame time and time blocked in wait(), us */
static struct plan P;
static int tris_frame, sprite_tris;
/* overlay rates */
static uint32_t ov_t0, ov_tris, ov_tps;

/* light towards (0.35, 0.80, -0.48), kd 0.7, ka 0.3 */
#define LX 5734
#define LY 13107
#define LZ (-7864)
#define KD 11469
#define KA 4915

/* ---- small helpers ---- */
static uint32_t isqrt64(uint64_t v)
{
    uint64_t r = 0, b = 1ull << 62;
    while (b > v)
        b >>= 2;
    while (b) {
        if (v >= r + b) {
            v -= r + b;
            r = (r >> 1) + b;
        } else {
            r >>= 1;
        }
        b >>= 2;
    }
    return (uint32_t)r;
}

static inline int32_t floordiv(int32_t a, int32_t b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

static uint32_t rgb(int r, int g, int b)
{
    return 0xff000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

/* ---- terrain: three waves (one folded into ridges) and a winding valley ---- */
struct hterm { int16_t amp, fx, fz; uint8_t ridge; };
static const struct hterm hterms[3] = { { 1126, 90, 40, 0 }, { 600, -60, 130, 1 }, { 230, 260, 190, 0 } };

static int32_t terrain_h(int32_t x, uint32_t z, int32_t *sx, int32_t *sz)
{
    int32_t h = 0, gx = 0, gz = 0;
    for (int k = 0; k < 3; k++) {
        const struct hterm *t = &hterms[k];
        int a = ((x * t->fx) >> 10) + (int)(((uint64_t)z * (uint32_t)t->fz) >> 10);
        int s = gg_sin(a), c = gg_cos(a);
        if (t->ridge && s < 0) {
            s = -s;
            c = -c;
        }
        h += (t->amp * s) >> 14;
        int32_t d = (t->amp * c) >> 14;
        gx += (d * t->fx) >> 4;
        gz += (d * t->fz) >> 4;
    }
    int32_t xc = (int32_t)((gg_sin((int)(((uint64_t)z * 12) >> 10)) * (int64_t)(4 * UNIT)) >> 14);
    int32_t d = x - xc, vg = 0;
    if (d > -6 * UNIT && d < 6 * UNIT) {
        h += ((d >> 2) * (d >> 2)) >> 10;
        vg = 2 * d;
    } else {
        h += 2304;
    }
    if (sx) {
        *sx = ((gx * 6434) >> 12) + vg;
        *sz = (gz * 6434) >> 12;
    }
    return h;
}

/* half the visible width at relative depth z, with room for the roll */
static inline int32_t half_width(int32_t z, int32_t dx)
{
    return z * 61 / 64 + 600 + dx;
}

static void row_range(int32_t z, int32_t dx, int *c0, int *n)
{
    int32_t hw = half_width(z, dx);
    int a = floordiv(cam.x - hw, dx), b = floordiv(cam.x + hw, dx) + 1;
    if (b - a + 1 > MAXC)
        a = b + 1 - MAXC;
    *c0 = a;
    *n = b - a + 1;
}

static void fill_row(struct rowc *r, uint32_t zabs, int32_t z, int c0, int n, int32_t dx)
{
    r->c0 = c0;
    r->n = n;
    r->z = z;
    GLfloat zf = gl_f(z, 10);
    int fog = (z - ZFAR / 2) * 256 / (ZFAR / 2);   /* 0 near .. 256 at ZFAR */
    if (fog < 0) fog = 0;
    if (fog > 256) fog = 256;
    for (int i = 0; i < n; i++) {
        int32_t x = (c0 + i) * dx, sx, sz;
        int32_t h = terrain_h(x, zabs, &sx, &sz);
        uint64_t s2 = (uint64_t)((int64_t)sx * sx) + (uint64_t)((int64_t)sz * sz);
        uint64_t k = s2 >> 23;
        int s = nrm_tab[k > 255 ? 255 : k];
        int nx = (-sx * s) >> 14, ny = s, nz = (-sz * s) >> 14;
        if (nx > 16384) nx = 16384;
        if (nx < -16384) nx = -16384;
        if (nz > 16384) nz = 16384;
        if (nz < -16384) nz = -16384;
        int pi = (h + 1536) >> 7;
        pi = pi < 0 ? 0 : (pi > 47 ? 47 : pi);
        uint32_t c = pal[pi];
        uint32_t cell = (uint32_t)(c0 + i) * 0x9e3779b1u ^ (uint32_t)(zabs / (uint32_t)dx) * 0x85ebca6bu;
        if ((cell >> 27) == 0)
            c |= 0x00303030;                    /* a glint on one facet in 32 */
        if (fog) {                              /* fade towards the horizon glow, lit like the sky */
            int fr = 200, fg = 90, fb = 170;
            int cr = (c >> 16) & 0xff, cg = (c >> 8) & 0xff, cb = c & 0xff;
            c = rgb(cr + (((fr - cr) * fog) >> 8), cg + (((fg - cg) * fog) >> 8), cb + (((fb - cb) * fog) >> 8));
            nx += ((LX - nx) * fog) >> 8;
            ny += ((LY - ny) * fog) >> 8;
            nz += ((LZ - nz) * fog) >> 8;
        }
        struct gvert *v = &r->v[i];
        v->x = gl_f(x, 10);
        v->y = gl_f(h, 10);
        v->z = zf;
        v->nx = gl_f(nx, 14);
        v->ny = gl_f(ny, 14);
        v->nz = gl_f(nz, 14);
        v->c[0] = (c >> 16) & 0xff; v->c[1] = (c >> 8) & 0xff; v->c[2] = c & 0xff; v->c[3] = 0xff;
    }
}

/* ---- camera ---- */
static void cam_make(void)
{
    cam.x = G.camx;
    cam.y = G.py + CAM_UP;
    cam.cp = gg_cos(PITCH);
    cam.sp = gg_sin(PITCH);
    cam.cr = gg_cos(G.roll);
    cam.sr = gg_sin(G.roll);
}

/* the model-view matrix (column major) maps the world to the eye: a yaw-free camera pitched down and
 * rolled, looking down -z; the projection is a frustum with the focal factors. The light is
 * set with the model-view in place, so the matrix turns it like the normals. */
static void camera_load(void)
{
    GLfloat cp = cam.cp * (1.0f / 16384), sp = cam.sp * (1.0f / 16384);
    GLfloat cr = cam.cr * (1.0f / 16384), sr = cam.sr * (1.0f / 16384);
    GLfloat cx = cam.x * (1.0f / UNIT), cy = cam.y * (1.0f / UNIT);
    GLfloat srcp = sr * cp, srsp = sr * sp, crcp = cr * cp, crsp = cr * sp;
    GLfloat mv[16] = {
        cr,    sr,    0,   0,
        -srcp, crcp,  sp,  0,
        -srsp, crsp, -cp,  0,
        -(cr * cx - srcp * cy), -(sr * cx + crcp * cy), -sp * cy, 1,
    };
    const GLfloat n = 0.05f, f = 64.0f;
    GLfloat fx = FX_Q14 * (1.0f / 16384), fy = FY_Q14 * (1.0f / 16384);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustumf(-n / fx, n / fx, -n / fy, n / fy, n, f);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixf(mv);
    /* light towards (0.35, 0.80, -0.48): ambient 0.3 (light model), diffuse 0.7 */
    GLfloat ldir[4] = { gl_f(LX, 14), gl_f(LY, 14), gl_f(LZ, 14), 0 };
    GLfloat diff[4] = { gl_f(KD, 14), gl_f(KD, 14), gl_f(KD, 14), 1 };
    GLfloat amb[4] = { gl_f(KA, 14), gl_f(KA, 14), gl_f(KA, 14), 1 };
    static const GLfloat zero[4] = { 0, 0, 0, 1 };
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_POSITION, ldir);
    glLightfv(GL_LIGHT0, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, diff);
}

/* ---- draw calls ---- */
static void setg(struct gvert *v, int32_t x, int32_t y, int32_t z, int nx, int ny, int nz, uint32_t argb)
{
    v->x = gl_f(x, 10); v->y = gl_f(y, 10); v->z = gl_f(z, 10);
    v->nx = gl_f(nx, 14); v->ny = gl_f(ny, 14); v->nz = gl_f(nz, 14);
    v->c[0] = (argb >> 16) & 0xff; v->c[1] = (argb >> 8) & 0xff; v->c[2] = argb & 0xff; v->c[3] = argb >> 24;
}

static void use_arrays(const struct gvert *v)
{
    if (cur_arr == v)
        return;
    cur_arr = v;
    glVertexPointer(3, GL_FLOAT, sizeof(*v), &v->x);
    glNormalPointer(GL_FLOAT, sizeof(*v), &v->nx);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(*v), v->c);
}

static void flush_sprites(void)
{
    if (!npend)
        return;
    for (int i = 0; i < 3 * npend; i++) {
        const struct sv *s = &pend[i];
        setg(&tbuf[i], s->x, s->y, s->z, s->nx, s->ny, s->nz, s->argb);
    }
    use_arrays(tbuf);
    glDrawArrays(GL_TRIANGLES, 0, 3 * npend);
    tris_frame += npend;
    npend = 0;
}

static void sprite_tri(const struct sv *a, const struct sv *b, const struct sv *c)
{
    if (sprite_tris >= P.sprite_cap)
        return;
    sprite_tris++;
    pend[3 * npend] = *a;
    pend[3 * npend + 1] = *b;
    pend[3 * npend + 2] = *c;
    if (++npend == PEND)
        flush_sprites();
}

/* ---- polyhedra ---- */
static void model_finish(struct model *m)
{
    int32_t cx = 0, cy = 0, cz = 0;
    for (int i = 0; i < m->nv; i++) {
        cx += m->v[i][0]; cy += m->v[i][1]; cz += m->v[i][2];
    }
    cx /= m->nv; cy /= m->nv; cz /= m->nv;
    for (int f = 0; f < m->nf; f++) {
        int16_t *a = m->v[m->f[f][0]], *b = m->v[m->f[f][1]], *c = m->v[m->f[f][2]];
        int32_t e1[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] }, e2[3] = { c[0] - a[0], c[1] - a[1], c[2] - a[2] };
        int64_t n[3] = { (int64_t)e1[1] * e2[2] - (int64_t)e1[2] * e2[1], (int64_t)e1[2] * e2[0] - (int64_t)e1[0] * e2[2],
                         (int64_t)e1[0] * e2[1] - (int64_t)e1[1] * e2[0] };
        int64_t out = n[0] * (a[0] + b[0] + c[0] - 3 * cx) + n[1] * (a[1] + b[1] + c[1] - 3 * cy) +
                      n[2] * (a[2] + b[2] + c[2] - 3 * cz);
        if (out < 0) {
            uint8_t t = m->f[f][1];
            m->f[f][1] = m->f[f][2];
            m->f[f][2] = t;
            n[0] = -n[0]; n[1] = -n[1]; n[2] = -n[2];
        }
        uint32_t len = isqrt64((uint64_t)(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]));
        for (int k = 0; k < 3; k++)
            m->n[f][k] = len ? (int16_t)(n[k] * 16384 / len) : 0;
    }
}

static void models_init(void)
{
    struct model *m = &models[MD_OCTA];
    static const int16_t ov[6][3] = { { 256, 0, 0 }, { -256, 0, 0 }, { 0, 256, 0 }, { 0, -256, 0 }, { 0, 0, 256 }, { 0, 0, -256 } };
    m->nv = 6; m->nf = 8;
    memcpy(m->v, ov, sizeof(ov));
    for (int f = 0; f < 8; f++) {
        m->f[f][0] = f >> 2; m->f[f][1] = 2 + (f >> 1 & 1); m->f[f][2] = 4 + (f & 1);
    }
    model_finish(m);

    m = &models[MD_SPIKE];                     /* hexagonal bipyramid, long point up */
    static const int16_t sv6[6][2] = { { 150, 0 }, { 75, 130 }, { -75, 130 }, { -150, 0 }, { -75, -130 }, { 75, -130 } };
    m->nv = 8; m->nf = 12;
    m->v[0][0] = 0; m->v[0][1] = 420; m->v[0][2] = 0;
    m->v[1][0] = 0; m->v[1][1] = -260; m->v[1][2] = 0;
    for (int i = 0; i < 6; i++) {
        m->v[2 + i][0] = sv6[i][0]; m->v[2 + i][1] = 0; m->v[2 + i][2] = sv6[i][1];
        m->f[2 * i][0] = 0; m->f[2 * i][1] = 2 + i; m->f[2 * i][2] = 2 + (i + 1) % 6;
        m->f[2 * i + 1][0] = 1; m->f[2 * i + 1][1] = 2 + i; m->f[2 * i + 1][2] = 2 + (i + 1) % 6;
    }
    model_finish(m);

    m = &models[MD_ICOSA];                     /* faces: every triple of vertices one edge apart */
    m->nv = 12; m->nf = 0;
    for (int i = 0; i < 4; i++) {
        int16_t a = (i & 1) ? -135 : 135, b = (i & 2) ? -218 : 218;
        int16_t *v0 = m->v[i], *v1 = m->v[4 + i], *v2 = m->v[8 + i];
        v0[0] = 0; v0[1] = a; v0[2] = b;
        v1[0] = a; v1[1] = b; v1[2] = 0;
        v2[0] = b; v2[1] = 0; v2[2] = a;
    }
    for (int i = 0; i < 12; i++)
        for (int j = i + 1; j < 12; j++)
            for (int k = j + 1; k < 12; k++) {
                int t[3] = { i, j, k }, ok = 1;
                for (int e = 0; e < 3 && ok; e++) {
                    int16_t *p = m->v[t[e]], *q = m->v[t[(e + 1) % 3]];
                    int32_t d = (p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]);
                    ok = d > 66000 && d < 80000;          /* edge 270 */
                }
                if (ok && m->nf < 20) {
                    m->f[m->nf][0] = i; m->f[m->nf][1] = j; m->f[m->nf][2] = k;
                    m->nf++;
                }
            }
    model_finish(m);

    m = &models[MD_DART];                      /* the ship, nose along +z */
    static const int16_t dv[5][3] = { { 0, 0, 300 }, { -230, 0, -100 }, { 230, 0, -100 }, { 0, 70, -70 }, { 0, -40, -70 } };
    static const uint8_t df[6][3] = { { 0, 1, 3 }, { 0, 3, 2 }, { 0, 1, 4 }, { 0, 2, 4 }, { 1, 2, 3 }, { 1, 2, 4 } };
    m->nv = 5; m->nf = 6;
    memcpy(m->v, dv, sizeof(dv));
    memcpy(m->f, df, sizeof(df));
    model_finish(m);
}

/* rotation about x (ax), then y (ay), then z (az), Q14 */
static void mat_make(int32_t m[9], int ax, int ay, int az)
{
    int32_t ca = gg_cos(ax), sa = gg_sin(ax), cb = gg_cos(ay), sb = gg_sin(ay), cc = gg_cos(az), sc = gg_sin(az);
    int32_t r[9] = { cb, (sb * sa) >> 14, (sb * ca) >> 14,
                     0, ca, -sa,
                     -sb, (cb * sa) >> 14, (cb * ca) >> 14 };   /* Ry * Rx */
    for (int j = 0; j < 3; j++) {                              /* Rz * r */
        m[j] = (cc * r[j] - sc * r[3 + j]) >> 14;
        m[3 + j] = (sc * r[j] + cc * r[3 + j]) >> 14;
        m[6 + j] = r[6 + j];
    }
}

/* the faces of a convex model that face the camera (no depth buffer: none of them overlap) */
static void emit_model(int type, int32_t px, int32_t py, int32_t pz, int32_t size, const int32_t m[9], uint32_t argb)
{
    const struct model *md = &models[type];
    int32_t wx[12], wy[12], wz[12];
    for (int i = 0; i < md->nv; i++) {
        const int16_t *v = md->v[i];
        int32_t rx = (m[0] * v[0] + m[1] * v[1] + m[2] * v[2]) >> 14;
        int32_t ry = (m[3] * v[0] + m[4] * v[1] + m[5] * v[2]) >> 14;
        int32_t rz = (m[6] * v[0] + m[7] * v[1] + m[8] * v[2]) >> 14;
        wx[i] = px + ((rx * size) >> 8);
        wy[i] = py + ((ry * size) >> 8);
        wz[i] = pz + ((rz * size) >> 8);
    }
    for (int f = 0; f < md->nf; f++) {
        const int16_t *n = md->n[f];
        int32_t nx = (m[0] * n[0] + m[1] * n[1] + m[2] * n[2]) >> 14;
        int32_t ny = (m[3] * n[0] + m[4] * n[1] + m[5] * n[2]) >> 14;
        int32_t nz = (m[6] * n[0] + m[7] * n[1] + m[8] * n[2]) >> 14;
        int a = md->f[f][0];
        int64_t facing = (int64_t)nx * (cam.x - wx[a]) + (int64_t)ny * (cam.y - wy[a]) + (int64_t)nz * (0 - wz[a]);
        if (facing <= 0)
            continue;
        struct sv t[3];
        for (int k = 0; k < 3; k++) {
            int i = md->f[f][k];
            t[k].x = wx[i]; t[k].y = wy[i]; t[k].z = wz[i];
            t[k].nx = (int16_t)nx; t[k].ny = (int16_t)ny; t[k].nz = (int16_t)nz;
            t[k].argb = argb;
        }
        sprite_tri(&t[0], &t[1], &t[2]);
    }
}

/* ---- game state ---- */
static const uint8_t hues[6][3] = {
    { 255, 80, 120 }, { 255, 170, 40 }, { 90, 255, 160 }, { 120, 180, 255 }, { 230, 110, 255 }, { 255, 240, 120 } };

static uint32_t hue_col(int h, int f)
{
    return rgb(hues[h][0] * f >> 8, hues[h][1] * f >> 8, hues[h][2] * f >> 8);
}

static void palette_init(void)
{
    static const uint8_t stop[5][3] = { { 30, 18, 90 }, { 110, 50, 190 }, { 40, 170, 200 }, { 170, 235, 255 }, { 255, 255, 255 } };
    for (int i = 0; i < 48; i++) {
        int s = i * 4 * 256 / 47, k = s >> 8, f = s & 255;
        if (k >= 4) { k = 3; f = 256; }
        pal[i] = rgb(stop[k][0] + (((stop[k + 1][0] - stop[k][0]) * f) >> 8),
                     stop[k][1] + (((stop[k + 1][1] - stop[k][1]) * f) >> 8),
                     stop[k][2] + (((stop[k + 1][2] - stop[k][2]) * f) >> 8));
    }
    for (int i = 0; i < 256; i++)                  /* 1 / sqrt(1 + i / 32), Q14 */
        nrm_tab[i] = (int16_t)isqrt64(((uint64_t)32 << 28) / (uint64_t)(32 + i));
}

static int level_of(void)                          /* difficulty from the distance */
{
    int l = G.score / 300;
    return l > 12 ? 12 : l;
}

static void game_reset(void)
{
    memset(&G, 0, sizeof(G));
    G.lives = 3;
    G.speed = 100;
    G.travel = 64 * UNIT;
    G.py = terrain_h(0, G.travel + ZSHIP, NULL, NULL) + SHIP_ALT;
    G.spawn_wait = 60;
}

static void burst(int32_t x, int32_t y, uint32_t z, uint32_t col, int n)
{
    for (int i = 0; i < MAX_PARTS && n > 0; i++) {
        struct part *p = &G.pa[i];
        if (p->life && p->burst)
            continue;
        p->x = x; p->y = y; p->z = z;
        p->vx = (int16_t)((int)(gg_rand() & 127) - 64);
        p->vy = (int16_t)((int)(gg_rand() & 127) - 40);
        p->vz = (int16_t)((int)(gg_rand() & 127) - 64 + G.speed);
        p->rot = (int16_t)(gg_rand() & 1023);
        p->life = 24 + (gg_rand() & 15);
        p->size = 60 + (gg_rand() & 31);
        p->burst = 1;
        p->col = col;
        n--;
    }
}

static int load_parts(void) { return 12 + 2 * load_L; }      /* particles in the air */
static int load_geodes(void) { int n = 2 + load_L / 5; return n > MAX_GEODES ? MAX_GEODES : n; }

static void spawn_shard(void)
{
    for (int i = 0; i < MAX_SHARDS; i++)
        if (!G.sh[i].alive) {
            struct shard *s = &G.sh[i];
            s->z = G.travel + ZFAR - UNIT;
            s->x = G.px + (int32_t)(gg_rand() % (10 * UNIT)) - 5 * UNIT;
            s->y = terrain_h(s->x, s->z, NULL, NULL) + 600 + (int32_t)(gg_rand() % 500);
            s->vx = level_of() > 3 ? (int32_t)(gg_rand() % 21) - 10 : 0;
            s->type = (gg_rand() & 1) ? MD_OCTA : MD_SPIKE;
            s->size = 360 + (gg_rand() & 127);
            s->ang = gg_rand() & 1023;
            s->angv = 6 + (gg_rand() & 15);
            s->hue = gg_rand() % 2;
            s->alive = 1;
            return;
        }
}

static void spawn_geode(struct geode *g, bool anywhere)
{
    g->z = G.travel + (anywhere ? 3 * UNIT + gg_rand() % (ZFAR - 3 * UNIT) : ZFAR - (gg_rand() & 1023));
    g->x = G.px + (int32_t)(gg_rand() % (16 * UNIT)) - 8 * UNIT;
    g->size = 300 + (gg_rand() % 400);
    g->y = terrain_h(g->x, g->z, NULL, NULL) + g->size / 3;
    g->ang = gg_rand() & 1023;
    g->hue = 2 + gg_rand() % 4;
    g->alive = 1;
}

static void spawn_mote(struct part *p, bool anywhere)
{
    uint32_t dz = anywhere ? 2 * UNIT + gg_rand() % (ZFAR - 2 * UNIT) : ZFAR - (gg_rand() & 2047);
    p->z = G.travel + dz;
    p->x = G.camx + (int32_t)(gg_rand() % (uint32_t)(2 * half_width(dz, 0))) - half_width(dz, 0);
    p->y = terrain_h(p->x, p->z, NULL, NULL) + 200 + (int32_t)(gg_rand() % 2500);
    p->vx = (int16_t)((int)(gg_rand() & 15) - 8);
    p->vy = (int16_t)((int)(gg_rand() & 7) - 3);
    p->vz = 0;
    p->rot = (int16_t)(gg_rand() & 1023);
    p->life = 255;
    p->size = 40 + (gg_rand() & 31);
    p->burst = 0;
    p->col = (gg_rand() & 1) ? rgb(200, 240, 255) : rgb(255, 200, 250);
}

static void lose_life(void)
{
    burst(G.px, G.py, G.travel + ZSHIP, rgb(255, 220, 120), 20 + load_L / 3);
    if (G.invuln)
        return;
    G.lives--;
    G.invuln = 90;
    if (G.lives <= 0) {
        G.over = true;
        if (G.score > G.best)
            G.best = G.score;
    }
}

static const char *detail_name(char *buf, int n)
{
    if (detail == 0)
        rb->snprintf(buf, n, "AUTO %d", load_L);
    else
        rb->snprintf(buf, n, "D%d", detail);
    return buf;
}

static void game_update(const struct gg_input *in)
{
    G.frame++;
    if (G.over)
        return;
    G.vx += in->wheel * 40;
    if (in->left) G.vx -= 60;
    if (in->right) G.vx += 60;
    G.vx -= G.vx >> 3;
    G.px += G.vx;
    if (G.px > 40 * UNIT) G.px = 40 * UNIT;
    if (G.px < -40 * UNIT) G.px = -40 * UNIT;
    G.camx += (G.px - G.camx) >> 2;
    G.roll = -G.vx / 6;
    if (G.roll > 48) G.roll = 48;
    if (G.roll < -48) G.roll = -48;
    int lvl = level_of();
    G.speed = 100 + lvl * 13;
    G.travel += (uint32_t)G.speed;
    G.score = (int)((G.travel - 64 * UNIT) / UNIT) + G.bonus;
    /* the ship follows the ground ahead */
    int32_t tgt = INT32_MIN;
    for (int k = 0; k < 3; k++) {
        int32_t h = terrain_h(G.px, G.travel + ZSHIP + k * 512, NULL, NULL);
        if (h > tgt)
            tgt = h;
    }
    tgt += SHIP_ALT;
    G.py += (tgt - G.py) / 5;
    if (G.py < tgt - 250)
        G.py = tgt - 250;
    if (G.invuln)
        G.invuln--;
    if (G.cooldown)
        G.cooldown--;
    if (in->select && !G.cooldown) {
        for (int i = 0; i < MAX_BOLTS; i++)
            if (!G.bo[i].alive) {
                G.bo[i].alive = 1;
                G.bo[i].x = G.px;
                G.bo[i].y = G.py;
                G.bo[i].z = G.travel + ZSHIP + 300;
                G.cooldown = 8;
                break;
            }
    }
    /* bolts */
    for (int i = 0; i < MAX_BOLTS; i++) {
        struct bolt *b = &G.bo[i];
        if (!b->alive)
            continue;
        b->z += 720;
        if ((int32_t)(b->z - G.travel) > ZFAR) {
            b->alive = 0;
            continue;
        }
        for (int j = 0; j < MAX_SHARDS && b->alive; j++) {
            struct shard *s = &G.sh[j];
            int32_t dz = (int32_t)(s->z - b->z);
            if (s->alive && dz > -900 && dz < 300 && abs(s->x - b->x) < s->size + 260 && abs(s->y - b->y) < s->size + 380) {
                s->alive = 0;
                b->alive = 0;
                burst(s->x, s->y, s->z, hue_col(s->hue, 256), 16 + load_L / 4);
                G.bonus += 25;
            }
        }
        for (int j = 0; j < MAX_GEODES && b->alive; j++) {
            struct geode *g = &G.ge[j];
            int32_t dz = (int32_t)(g->z - b->z);
            if (g->alive && dz > -900 && dz < 300 && abs(g->x - b->x) < g->size + 200 && abs(g->y - b->y) < g->size + 300) {
                g->alive = 0;
                b->alive = 0;
                burst(g->x, g->y, g->z, hue_col(g->hue, 256), 10 + load_L / 6);
                G.bonus += 5;
            }
        }
    }
    /* shards */
    if (--G.spawn_wait <= 0) {
        spawn_shard();
        G.spawn_wait = 70 - lvl * 4 + (int)(gg_rand() & 31);
    }
    for (int i = 0; i < MAX_SHARDS; i++) {
        struct shard *s = &G.sh[i];
        if (!s->alive)
            continue;
        s->ang = (s->ang + s->angv) & 1023;
        s->x += s->vx;
        if (s->vx && ((s->x < G.px && s->vx < 0) || (s->x > G.px && s->vx > 0)) && (gg_rand() & 63) == 0)
            s->vx = -s->vx;
        int32_t dz = (int32_t)(s->z - G.travel);
        if (dz < ZSHIP + 400 && dz > ZSHIP - 400 && abs(s->x - G.px) < s->size + 330 &&
            abs(s->y - G.py) < s->size + 260) {
            s->alive = 0;
            lose_life();
        } else if (dz < ZN0) {
            s->alive = 0;
        }
    }
    /* geodes: kept at the detail level's count */
    int ng = load_geodes();
    for (int i = 0; i < MAX_GEODES; i++) {
        struct geode *g = &G.ge[i];
        if (g->alive && (int32_t)(g->z - G.travel) < ZN0)
            g->alive = 0;
        if (i < ng && !g->alive)
            spawn_geode(g, G.frame < 3);
        else if (i >= ng)
            g->alive = 0;
        g->ang = (g->ang + 2) & 1023;
    }
    /* particles: bursts first, the rest drifting motes up to the detail level's count */
    int motes = 0, want = load_parts(), spawned = 0;
    if (want > MAX_PARTS) want = MAX_PARTS;
    for (int i = 0; i < MAX_PARTS; i++) {
        struct part *p = &G.pa[i];
        if (!p->life)
            continue;
        p->x += p->vx; p->y += p->vy; p->z += (uint32_t)(int32_t)p->vz;
        p->rot = (int16_t)((p->rot + 9) & 1023);
        if (p->burst) {
            p->vy -= 4;
            p->life--;
        } else if (++motes > want) {
            p->life = 0;
        }
        if ((int32_t)(p->z - G.travel) < ZN0 + 200)
            p->life = 0;
    }
    for (int i = 0; i < MAX_PARTS && motes < want && spawned < 24; i++)
        if (!G.pa[i].life) {
            spawn_mote(&G.pa[i], G.frame < 3 || spawned < 4);
            motes++;
            spawned++;
        }
    if (G.over)
        return;
    char dn[12];
    rb->snprintf(G.text, sizeof(G.text), "Score %d  Lives %d  %s", G.score, G.lives, detail_name(dn, sizeof(dn)));
}

/* ---- frame plan: grid spacing and sprite budget that fit the driver's per-frame limits ---- */
static void count_terrain(int32_t dx, int *tris, int *words, int *marks)
{
    int vw = 7, seg = SEG_LONG;
    uint32_t iz = (G.travel + ZN0 + dx / 3 + dx - 1) / (uint32_t)dx;
    int t = 0, w = 0, mk = 0;
    for (;; iz++) {
        int32_t z = (int32_t)(iz * (uint32_t)dx - G.travel);
        if (z > ZFAR)
            break;
        int c0, n;
        row_range(z, dx, &c0, &n);
        int q = n - 1;
        t += 2 * q;
        int qs = seg / 2 - 1, segs = (q + qs - 1) / qs;
        w += segs * (2 + ovh) + vw * 2 * (q + segs);
        mk += segs;
    }
    *tris = t;
    *words = w;
    *marks = mk;
}

static void make_plan(void)
{
    int vw = 7;                         /* position, normal and colour words per vertex */
    int per_tri = 2 + ovh + 3 * vw;
    /* sprites: front faces of the objects (upper bounds), particles, bolts */
    int s = load_parts() + load_geodes() * 12 + MAX_SHARDS * 7 + MAX_BOLTS * 4;
    if (s * per_tri > WORD_BUDGET / 3)
        s = WORD_BUDGET / 3 / per_tri;
    P.sprite_cap = s;
    int tw = WORD_BUDGET - FIXED_WORDS - s * per_tri, tm = MARK_BUDGET - 8 - s;
    int target = 240 + 36 * load_L;
    int32_t dx = (int32_t)isqrt64(((uint64_t)840 << 20) / (uint64_t)target);
    if (dx < DX_MIN)
        dx = DX_MIN;
    P.capped = false;
    for (;;) {
        count_terrain(dx, &P.terrain_tris, &P.words, &P.marks);
        if (P.words <= tw && P.marks <= tm)
            break;
        dx += dx / 16 + 1;
        P.capped = true;
    }
    P.dx = dx;
}

/* ---- the scene, far to near ---- */
static int item_cmp(const void *a, const void *b)
{
    int32_t za = ((const struct item *)a)->z, zb = ((const struct item *)b)->z;
    return za < zb ? 1 : (za > zb ? -1 : 0);
}

static void collect_items(void)
{
    nitems = 0;
    for (int i = 0; i < MAX_SHARDS; i++)
        if (G.sh[i].alive)
            items[nitems++] = (struct item){ (int32_t)(G.sh[i].z - G.travel), (uint16_t)i, K_SHARD };
    for (int i = 0; i < MAX_GEODES; i++)
        if (G.ge[i].alive)
            items[nitems++] = (struct item){ (int32_t)(G.ge[i].z - G.travel), (uint16_t)i, K_GEODE };
    for (int i = 0; i < MAX_PARTS; i++)
        if (G.pa[i].life)
            items[nitems++] = (struct item){ (int32_t)(G.pa[i].z - G.travel), (uint16_t)i, K_PART };
    for (int i = 0; i < MAX_BOLTS; i++)
        if (G.bo[i].alive)
            items[nitems++] = (struct item){ (int32_t)(G.bo[i].z - G.travel), (uint16_t)i, K_BOLT };
    if (!G.over && !(G.invuln & 4))
        items[nitems++] = (struct item){ ZSHIP, 0, K_SHIP };
    rb->qsort(items, nitems, sizeof(items[0]), item_cmp);
    item_at = 0;
}

static void emit_item(const struct item *it)
{
    int32_t m[9];
    int32_t z = it->z;
    if (z < ZN0 + 150 || z > ZSKY)
        return;
    switch (it->kind) {
    case K_SHARD: {
        struct shard *s = &G.sh[it->idx];
        mat_make(m, 160, s->ang, s->ang >> 1);
        int bob = gg_sin(G.frame * 12 + it->idx * 97) >> 7;
        emit_model(s->type, s->x, s->y + bob, z, s->size, m, hue_col(s->hue, 256));
        break;
    }
    case K_GEODE: {
        struct geode *g = &G.ge[it->idx];
        mat_make(m, 0, g->ang, 0);
        emit_model(MD_ICOSA, g->x, g->y, z, g->size, m, hue_col(g->hue, 220));
        break;
    }
    case K_BOLT: {
        struct bolt *b = &G.bo[it->idx];
        mat_make(m, 0, G.frame * 40, 0);
        emit_model(MD_OCTA, b->x, b->y, z, 150, m, rgb(255, 255, 200));
        break;
    }
    case K_SHIP:
        mat_make(m, 20, 0, -G.roll * 2);
        emit_model(MD_DART, G.px, G.py, z, 380, m, (G.invuln & 8) ? rgb(255, 120, 120) : rgb(230, 240, 255));
        break;
    default: {
        struct part *p = &G.pa[it->idx];
        int f = p->burst ? 80 + p->life * 6 : 256;
        if (f > 256) f = 256;
        uint32_t c = p->col, col = rgb(((c >> 16) & 0xff) * f >> 8, ((c >> 8) & 0xff) * f >> 8, (c & 0xff) * f >> 8);
        struct sv t[3];
        for (int k = 0; k < 3; k++) {
            int a = p->rot + k * 341;
            t[k].x = p->x + ((gg_cos(a) * p->size) >> 14);
            t[k].y = p->y + ((gg_sin(a) * p->size) >> 14);
            t[k].z = z;
            t[k].nx = LX; t[k].ny = LY; t[k].nz = LZ;     /* facing the light: full brightness */
            t[k].argb = col;
        }
        sprite_tri(&t[0], &t[1], &t[2]);
        break;
    }
    }
}

/* draw the sorted objects down to depth z */
static void items_until(int32_t z)
{
    while (item_at < nitems && items[item_at].z >= z)
        emit_item(&items[item_at++]);
    flush_sprites();
}

static void draw_sky(void)
{
    static const uint8_t band[5][3] = { { 12, 8, 40 }, { 40, 22, 100 }, { 100, 45, 150 }, { 200, 90, 170 }, { 200, 90, 170 } };
    static const int16_t by[5] = { 40, 14, 6, 1, -14 };      /* units above the camera */
    int32_t x0 = cam.x - 40 * UNIT, x1 = cam.x + 40 * UNIT;
    for (int i = 0; i < 4; i++) {
        int32_t ya = cam.y + by[i] * UNIT, yb = cam.y + by[i + 1] * UNIT;
        uint32_t c = rgb(band[i][0], band[i][1], band[i][2]);
        setg(&skyv[0], x0, ya, ZSKY, LX, LY, LZ, c);
        setg(&skyv[1], x0, yb, ZSKY, LX, LY, LZ, c);
        setg(&skyv[2], x1, ya, ZSKY, LX, LY, LZ, c);
        setg(&skyv[3], x1, yb, ZSKY, LX, LY, LZ, c);
        use_arrays(skyv);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        tris_frame += 2;
    }
}

/* one strip between the near row a and the far row b over columns lo .. hi: the vertices of both
 * rows are in rowv, the strip is an index list */
static void emit_strip(const struct rowc *a, const struct rowc *b, int lo, int hi)
{
    int qs = SEG_LONG / 2 - 1;
    int base_a = (int)(a->v - rowv), base_b = (int)(b->v - rowv);
    use_arrays(rowv);
    for (int s = lo; s < hi; s += qs) {
        int e = s + qs < hi ? s + qs : hi, n = 0;
        for (int c = s; c <= e; c++) {
            sidx[n++] = (GLushort)(base_a + c - a->c0);
            sidx[n++] = (GLushort)(base_b + c - b->c0);
        }
        glDrawElements(GL_TRIANGLE_STRIP, n, GL_UNSIGNED_SHORT, sidx);
        tris_frame += n - 2;
    }
}

static void draw_scene(void)
{
    int32_t dx = P.dx;
    cam_make();
    tris_frame = sprite_tris = 0;
    npend = 0;
    cur_arr = NULL;
    glClearColor(12 / 255.0f, 8 / 255.0f, 40 / 255.0f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    camera_load();
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    draw_sky();
    collect_items();
    /* farthest world row, then every nearer one; the nearest row sits at ZN0 */
    uint32_t iz_lo = (G.travel + ZN0 + dx / 3 + dx - 1) / (uint32_t)dx;
    uint32_t iz = iz_lo;
    while ((int32_t)((iz + 1) * (uint32_t)dx - G.travel) <= ZFAR)
        iz++;
    struct rowc *far = &rows[0], *near = &rows[1];
    int32_t zf = (int32_t)(iz * (uint32_t)dx - G.travel);
    int c0, n;
    row_range(zf, dx, &c0, &n);
    items_until(zf);
    fill_row(far, iz * (uint32_t)dx, zf, c0, n, dx);
    for (;;) {
        bool last = iz < iz_lo || iz == iz_lo;
        uint32_t zabs;
        int32_t z;
        if (!last) {
            iz--;
            zabs = iz * (uint32_t)dx;
            z = (int32_t)(zabs - G.travel);
        } else {
            z = ZN0;
            zabs = G.travel + ZN0;
        }
        /* this strip spans far->z .. z: objects beyond it first */
        items_until(far->z);
        int lo, cnt;
        row_range(far->z, dx, &lo, &cnt);
        int hi = lo + cnt - 1;
        if (lo < far->c0) lo = far->c0;
        if (hi > far->c0 + far->n - 1) hi = far->c0 + far->n - 1;
        fill_row(near, zabs, z, lo, hi - lo + 1, dx);
        emit_strip(near, far, lo, hi);
        struct rowc *t = far;
        far = near;
        near = t;
        if (last)
            break;
    }
    items_until(INT32_MIN);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_LIGHT0);
    glDisable(GL_LIGHTING);
}

/* ---- overlay: rates and the core's timing ---- */
static void overlay_more(struct gg *g)
{
    int w, h;
    rb->lcd_getstringsize("Ag", &w, &h);
    rb->lcd_putsxyf(2, 26, "tri %d/f  %luk/s", tris_frame, UL(ov_tps / 1000));
    if (g->use_gpu) {
        struct gles_gpu_stats st;
        gles_get_gpu_stats(&st);
        rb->lcd_putsxyf(2, 38, "geo %lu ren %lu wait %lu", UL(st.geom_us), UL(st.render_us), UL(st.wait_us));
        rb->lcd_putsxy(2, 50, wait_ema > 1000 ? "bound: GPU" : "bound: CPU");
    }
    gles_mark_rows(14, 50 + h + 2);
    if (G.paused) {
        rb->lcd_putsxy(60, 160, "PAUSED");
        rb->lcd_putsxy(30, 180, "Select: resume");
        rb->lcd_putsxy(30, 196, "Menu:   quit");
        gles_mark_rows(160, 196 + h + 2);
    } else if (G.over) {
        rb->lcd_putsxyf(40, 160, "GAME OVER  %d", G.score);
        rb->lcd_putsxyf(40, 176, "best %d", G.best);
        rb->lcd_putsxy(30, 196, "Select: again");
        rb->lcd_putsxy(30, 212, "Menu:   quit");
        gles_mark_rows(160, 212 + h + 2);
    }
}

static void rate_tick(void)
{
    uint32_t t = gg_us();
    ov_tris += (uint32_t)tris_frame;
    if (t - ov_t0 >= 500000u) {
        ov_tps = (uint32_t)((uint64_t)ov_tris * 1000000u / (t - ov_t0));
        ov_tris = 0;
        ov_t0 = t;
    }
}

/* ---- AUTO: grow the load each frame until the frame takes ~16.7 ms, then hold just below.
 * The frame time (build, streaming, present, wait) is what has to fit; the time wait() blocked
 * shows which side sets it: the core (render still running at wait) or the CPU (build/stream). ---- */
static void auto_step(uint32_t frame_us, uint32_t wait_us, bool err)
{
    wait_ema = (wait_ema * 3 + wait_us) / 4;
    if (detail) {
        load_L = level_L[detail - 1];
        return;
    }
    if (err) {                                  /* a refused draw or a lost frame: back off for good */
        load_ceiling = load_L > 4 ? load_L - 4 : 0;
        load_L = load_L * 3 / 4;
        frame_ema = 0;
        return;
    }
    frame_ema = frame_ema ? (frame_ema * 3 + frame_us) / 4 : frame_us;
    if (frame_ema > T_HI + 3000)
        load_L -= 4;
    else if (frame_ema > T_HI)
        load_L -= 1;
    else if (frame_ema < T_LO && !P.capped)
        load_L += 1;
    if (load_L > load_ceiling) load_L = load_ceiling;
    if (load_L < 0) load_L = 0;
    if (P.capped && load_cap > load_L)
        load_cap = load_L;
}

/* ---- frame ---- */
static bool run_frame(void)
{
    struct gg_input in;
    gg_frame_start(&gg);
    gg_read_input(&in);
    if (in.menu) {
        if (G.paused || G.over)
            return false;
        G.paused = true;
    }
    if (in.play) {
        detail = (detail + 1) % (NLEVELS + 1);
        load_ceiling = LMAX;
        load_cap = LMAX;
    }
    if (in.select && G.paused) {
        G.paused = false;
        in.select = false;
    }
    if (in.select && G.over) {
        int best = G.best;
        game_reset();
        G.best = best;
        in.select = false;
    }
    struct gles_stats gb;
    struct gles_gpu_stats gs;
    gles_get_stats(&gb);
    gles_get_gpu_stats(&gs);
    uint32_t t_err = gs.timeouts + gb.pipe_errors + gb.gpu_errors;
    if (!G.paused)
        game_update(&in);
    make_plan();
    if (gles_begin_frame() >= 0) {
        draw_scene();
        glGetError();
    }
    gles_swap();
    if (!gl_frame_done(&gg))
        gg.use_gpu = false;
    uint32_t ft = gg_us() - gg.t_build0;
    struct gles_stats ga;
    gles_get_stats(&ga);
    gles_get_gpu_stats(&gs);
    bool err = gs.timeouts + ga.pipe_errors + ga.gpu_errors != t_err;
    rate_tick();
    auto_step(ft, gs.wait_us, err);
    gg_pace(&gg);
    return true;
}

static void title(const char *msg, const char *l2)
{
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_foreground(LCD_RGBPACK(14, 8, 40));
    rb->lcd_fillrect(0, 0, W, H);
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_putsxy(20, 60, "SHARDFALL");
    rb->lcd_putsxy(20, 90, msg);
    rb->lcd_putsxy(20, 106, l2);
    rb->lcd_putsxy(20, 140, "Select: play");
    rb->lcd_putsxy(20, 172, "Menu:   quit");
    rb->lcd_putsxy(20, 204, "In game: wheel steer,");
    rb->lcd_putsxy(20, 220, "Select fire, Play detail");
    rb->lcd_update();
}

enum plugin_status plugin_start(const void *param)
{
    (void)param;
    gg_sin_init();
    palette_init();
    models_init();
    gg_rng = 0x2545f491u;
    gl_game_open(&gg, "shardfall", G.text);
    gg.overlay_hook = overlay_more;
    ovh = gg.use_gpu && !gles_get_gpu_caps()->batch3d ? 9 : 0;
    detail = 0;
    load_L = 0;
    load_ceiling = load_cap = LMAX;
    if (!gg.use_gpu) {
        gl_no_gpu_screen("SHARDFALL", &gg);
        rb->button_get(true);
        gles_close();
        return PLUGIN_OK;
    }
    char l2[40];
    rb->snprintf(l2, sizeof(l2), "renderer: GPU lit%s", ovh ? " unbatched" : "");
    for (;;) {
        title("GPU lit terrain (OpenGL ES)", l2);
        long b = rb->button_get(true);
        if (b == BUTTON_MENU)
            break;
        if (b == BUTTON_SELECT) {
            game_reset();
            gles_display_all();
            gg.start_us = 0;
            frame_ema = 0;
            while (gg.use_gpu && run_frame()) {}
        }
    }
    gles_close();
    return PLUGIN_OK;
}
