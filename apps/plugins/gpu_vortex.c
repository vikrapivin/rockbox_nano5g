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
/* Vortex Run: fly down a winding twelve-sided tunnel. The ship rides on the
 * tunnel wall and the camera turns with it, so the wheel spins the whole
 * tunnel around you. Walls ("gates") close part of the tunnel at intervals;
 * turn the ship into the gap. About four hundred triangles per frame are
 * transformed by the 3-D core through OpenGL ES (lib/gles: one model-view
 * and projection matrix, one directional light); the library converts the
 * finished frame and sends only the rows that changed to the panel.
 *
 *   wheel         turn the ship around the tunnel     Left / Right  nudge
 *   Play          pause                               Menu          back / quit
 */
#include "gles_game.h"

#define W LCD_WIDTH
#define H LCD_HEIGHT
#define NS 12                          /* sides */
#define NR 14                          /* segments in view; rings = NR + 1 */
#define UNIT 1024                      /* world unit, Q10 */
#define RADIUS 1331                    /* 1.3 */
#define ZNEAR 360                      /* segments nearer than this are not drawn */
#define ZSHIP 3072
#define MAXQ 16384                     /* Q14 one */
#define FX_Q14 14746                   /* 0.9 : horizontal focal factor */
#define FY_Q14 9400                    /* 0.574 : vertical (keeps pixels square) */

struct ring {
    int32_t cx, cy;                    /* centre, Q10 */
    uint32_t vx[NS], vy[NS];           /* side vertices, float bits */
    uint16_t gate;                     /* blocked sides */
    uint8_t hue;
    bool passed;
};

static struct {
    struct ring ring[NR + 1];
    int head;                          /* ring slot of j = 0 */
    int32_t scroll;                    /* Q10 along the tunnel, 0 .. UNIT */
    uint32_t idx;                      /* absolute index of j = 0 */
    int32_t pathvx, pathvy;
    int ang;                           /* ship angle, 1024 per turn */
    int angv;
    int32_t speed;
    int lives, score, best, invuln, level, since_gate;
    uint32_t frame;
    bool over, paused;
    char text[40];
} G;

static int32_t side_dx[NS], side_dy[NS];        /* Q10 offsets of the side vertices */
static uint32_t side_nx[NS], side_ny[NS];       /* inward normals, float bits */
struct gvert { GLfloat x, y, z, nx, ny, nz; GLubyte c[4]; };

static struct gvert vtx[2 * (NS + 1)];
static struct gvert gate_v[3 * NS];
static struct gg gg;

static const uint8_t pal[6][3] = {
    { 60, 140, 255 }, { 255, 90, 160 }, { 255, 200, 60 }, { 90, 230, 140 }, { 180, 110, 255 }, { 255, 140, 60 } };

static inline struct ring *R(int j) { return &G.ring[(G.head + j) % (NR + 1)]; }
static inline int32_t ring_z(int j) { return j * UNIT - G.scroll; }

static uint32_t shade(int hue, int f)           /* base colour * f / 256, opaque */
{
    return 0xff000000u | ((pal[hue][0] * f >> 8) << 16) | ((pal[hue][1] * f >> 8) << 8) | (pal[hue][2] * f >> 8);
}

static void ring_make(struct ring *r, int32_t cx, int32_t cy, uint8_t hue)
{
    r->cx = cx; r->cy = cy; r->hue = hue; r->gate = 0; r->passed = false;
    for (int i = 0; i < NS; i++) {
        r->vx[i] = n5gpu_f(cx + side_dx[i], 10);
        r->vy[i] = n5gpu_f(cy + side_dy[i], 10);
    }
}

static void tunnel_init(void)
{
    for (int i = 0; i < NS; i++) {
        int a = i * 1024 / NS;
        side_dx[i] = (int32_t)(gg_cos(a) * (int64_t)RADIUS >> 14);
        side_dy[i] = (int32_t)(gg_sin(a) * (int64_t)RADIUS >> 14);
        side_nx[i] = n5gpu_f(-gg_cos(a), 14);
        side_ny[i] = n5gpu_f(-gg_sin(a), 14);
    }
}

static void game_reset(void)
{
    memset(&G, 0, sizeof(G));
    G.lives = 3;
    G.speed = 120;
    for (int j = 0; j <= NR; j++)
        ring_make(&G.ring[j], 0, 0, j % 6);
    G.since_gate = 0;
}

/* recycle ring 0 as the new farthest ring */
static void advance_ring(void)
{
    struct ring *far = R(NR);
    int32_t cx = far->cx, cy = far->cy;
    G.pathvx += (int)(gg_rand() % 61) - 30;
    G.pathvy += (int)(gg_rand() % 61) - 30;
    if (G.pathvx > 90) G.pathvx = 90;
    if (G.pathvx < -90) G.pathvx = -90;
    if (G.pathvy > 90) G.pathvy = 90;
    if (G.pathvy < -90) G.pathvy = -90;
    cx += G.pathvx;
    cy += G.pathvy;
    if (cx > 700) { cx = 700; G.pathvx = -G.pathvx; }
    if (cx < -700) { cx = -700; G.pathvx = -G.pathvx; }
    if (cy > 700) { cy = 700; G.pathvy = -G.pathvy; }
    if (cy < -700) { cy = -700; G.pathvy = -G.pathvy; }
    struct ring *r = R(0);
    G.head = (G.head + 1) % (NR + 1);
    G.idx++;
    ring_make(r, cx, cy, G.idx % 6);
    G.since_gate++;
    if (G.since_gate >= 5 && G.idx > 8 && (gg_rand() % 100) < 35) {
        int span = 6 + (gg_rand() & 1) + (G.level > 4 ? 1 : 0);
        int start = gg_rand() % NS;
        for (int i = 0; i < span; i++)
            r->gate |= 1u << ((start + i) % NS);
        G.since_gate = 0;
    }
}

static void game_update(const struct gg_input *in)
{
    G.frame++;
    if (in->play)
        G.paused = !G.paused;
    if (G.paused)
        return;
    if (G.over) {
        if (in->select) {
            int best = G.best;
            game_reset();
            G.best = best;
        }
        return;
    }
    G.angv += in->wheel * 5;
    if (in->left) G.angv -= 14;
    if (in->right) G.angv += 14;
    G.angv -= G.angv >> 3;
    G.ang = (G.ang + G.angv) & 1023;
    G.level = G.score / 40;
    G.speed = 120 + (G.level > 12 ? 12 : G.level) * 14;
    G.scroll += G.speed;
    while (G.scroll >= UNIT) {
        G.scroll -= UNIT;
        advance_ring();
        G.score++;
    }
    if (G.invuln)
        G.invuln--;
    /* a gate that reaches the ship */
    for (int j = 0; j <= NR; j++) {
        struct ring *r = R(j);
        if (!r->passed && ring_z(j) <= ZSHIP) {
            r->passed = true;
            if (r->gate) {
                int side = (G.ang * NS) >> 10;
                if ((r->gate >> side & 1) && !G.invuln) {
                    G.lives--;
                    G.invuln = 80;
                    if (G.lives <= 0) {
                        G.over = true;
                        if (G.score > G.best) G.best = G.score;
                    }
                }
            }
        }
    }
    if (G.over)
        rb->snprintf(G.text, sizeof(G.text), "CRASH %d  Select: again", G.score);
    else
        rb->snprintf(G.text, sizeof(G.text), "Dist %d  Lives %d", G.score, G.lives);
}

/* ---- camera: the tunnel centre at z = 0, rolled so the ship is at the bottom of the screen ---- */
struct cam { int32_t x, y; int32_t ca, sa; };      /* Q10 centre, Q14 cos/sin of the roll */

static void cam_make(struct cam *c)
{
    struct ring *a = R(0), *b = R(1);
    c->x = a->cx + (int32_t)(((int64_t)(b->cx - a->cx) * G.scroll) >> 10);
    c->y = a->cy + (int32_t)(((int64_t)(b->cy - a->cy) * G.scroll) >> 10);
    int al = (-256 - G.ang) & 1023;
    c->ca = gg_cos(al);
    c->sa = gg_sin(al);
}

/* the model-view matrix (column major) maps the world to the eye: the tunnel centre moved to the
 * origin, rolled so the ship is at the bottom of the screen, z turned to look down -z; the
 * projection is a frustum with the horizontal and vertical focal factors */
static void camera_load(const struct cam *c)
{
    GLfloat ca = c->ca * (1.0f / MAXQ), sa = c->sa * (1.0f / MAXQ);
    GLfloat cx = c->x * (1.0f / UNIT), cy = c->y * (1.0f / UNIT);
    GLfloat mv[16] = {
        ca,  sa, 0, 0,
        -sa, ca, 0, 0,
        0,   0, -1, 0,
        -(ca * cx - sa * cy), -(sa * cx + ca * cy), 0, 1,
    };
    const GLfloat n = 0.1f, f = 40.0f;
    GLfloat fx = FX_Q14 * (1.0f / MAXQ), fy = FY_Q14 * (1.0f / MAXQ);
    glViewport(0, 0, W, H);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glFrustumf(-n / fx, n / fx, -n / fy, n / fy, n, f);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixf(mv);
    /* the light towards the viewer, slightly from the side, in tunnel coordinates (the matrix
     * turns it with the roll): ambient 0.35, diffuse 0.75 */
    static const GLfloat ldir[4] = { 0.35f, 0.45f, -0.82f, 0 };
    static const GLfloat diff[4] = { 0.75f, 0.75f, 0.75f, 1 }, amb[4] = { 0.35f, 0.35f, 0.35f, 1 };
    static const GLfloat zero[4] = { 0, 0, 0, 1 };
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_COLOR_MATERIAL);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glLightfv(GL_LIGHT0, GL_POSITION, ldir);
    glLightfv(GL_LIGHT0, GL_AMBIENT, zero);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, diff);
}

/* ---- drawing ---- */
static inline void setv(struct gvert *v, uint32_t x, uint32_t y, uint32_t z, uint32_t nx, uint32_t ny, uint32_t nz, uint32_t argb)
{
    union { uint32_t u; GLfloat f; } b;
    b.u = x; v->x = b.f;
    b.u = y; v->y = b.f;
    b.u = z; v->z = b.f;
    b.u = nx; v->nx = b.f;
    b.u = ny; v->ny = b.f;
    b.u = nz; v->nz = b.f;
    v->c[0] = (argb >> 16) & 0xff; v->c[1] = (argb >> 8) & 0xff; v->c[2] = argb & 0xff; v->c[3] = argb >> 24;
}

static void draw_verts(GLenum mode, const struct gvert *v, int n)
{
    glVertexPointer(3, GL_FLOAT, sizeof(*v), &v->x);
    glNormalPointer(GL_FLOAT, sizeof(*v), &v->nx);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(*v), v->c);
    glDrawArrays(mode, 0, n);
}

static void draw_gl(void)
{
    struct cam cam;
    cam_make(&cam);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    camera_load(&cam);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    /* a small quad behind the far ring: fills the opening (the clear colour is black) */
    {
        struct ring *r = R(NR);
        uint32_t z = n5gpu_f(ring_z(NR) + 600, 10), c = 0xff10143c;
        int32_t cx = r->cx, cy = r->cy, e = 3 * UNIT;
        struct gvert q[4];
        setv(&q[0], n5gpu_f(cx - e, 10), n5gpu_f(cy + e, 10), z, 0, 0, 0xbf800000u, c);
        setv(&q[1], n5gpu_f(cx - e, 10), n5gpu_f(cy - e, 10), z, 0, 0, 0xbf800000u, c);
        setv(&q[2], n5gpu_f(cx + e, 10), n5gpu_f(cy + e, 10), z, 0, 0, 0xbf800000u, c);
        setv(&q[3], n5gpu_f(cx + e, 10), n5gpu_f(cy - e, 10), z, 0, 0, 0xbf800000u, c);
        draw_verts(GL_TRIANGLE_STRIP, q, 4);
    }
    for (int j = NR - 1; j >= 0; j--) {
        int32_t za = ring_z(j), zb = ring_z(j + 1);
        struct ring *a = R(j), *b = R(j + 1);
        if (zb > ZNEAR) {
            /* the segment that passes the camera is cut at the near plane: its near ring moves to
             * z = ZNEAR (same wall, same x and y), so the picture stays closed at the screen edges */
            if (za < ZNEAR) za = ZNEAR;
            uint32_t fa = za * 256 / (NR * UNIT);
            int f = 256 - (int)fa;
            if (f < 50) f = 50;
            uint32_t col = shade(a->hue, f);
            uint32_t zab = n5gpu_f(za, 10), zbb = n5gpu_f(zb, 10);
            for (int i = 0; i <= NS; i++) {
                int s = i == NS ? 0 : i;
                setv(&vtx[2 * i],     a->vx[s], a->vy[s], zab, side_nx[s], side_ny[s], 0, col);
                setv(&vtx[2 * i + 1], b->vx[s], b->vy[s], zbb, side_nx[s], side_ny[s], 0, col);
            }
            draw_verts(GL_TRIANGLE_STRIP, vtx, 2 * (NS + 1));
        }
        if (a->gate && ring_z(j) >= ZNEAR) {
            int n = 0;
            uint32_t z = n5gpu_f(za, 10), cxb = n5gpu_f(a->cx, 10), cyb = n5gpu_f(a->cy, 10);
            uint32_t col = (G.frame & 8) ? 0xffff4030 : 0xffd02020;
            for (int i = 0; i < NS; i++)
                if (a->gate >> i & 1) {
                    int i2 = (i + 1) % NS;
                    setv(&gate_v[n++], cxb, cyb, z, 0, 0, 0xbf800000u, col);
                    setv(&gate_v[n++], a->vx[i], a->vy[i], z, 0, 0, 0xbf800000u, col);
                    setv(&gate_v[n++], a->vx[i2], a->vy[i2], z, 0, 0, 0xbf800000u, col);
                }
            draw_verts(GL_TRIANGLES, gate_v, n);
        }
    }
    /* the ship: a four-sided pyramid on the wall, pointing down the tunnel */
    if (!(G.invuln & 4)) {
        struct ring *r = R(3);
        int32_t z0 = ring_z(3);
        int32_t px = r->cx + (int32_t)(gg_cos(G.ang) * 900 >> 14), py = r->cy + (int32_t)(gg_sin(G.ang) * 900 >> 14);
        static const int16_t bx[3] = { 230, -115, -115 }, by[3] = { 0, 199, -199 };
        struct gvert t[12];
        uint32_t ap[3] = { n5gpu_f(px, 10), n5gpu_f(py, 10), n5gpu_f(z0 + 700, 10) };
        uint32_t bxf[3], byf[3], zb = n5gpu_f(z0, 10);
        for (int i = 0; i < 3; i++) {
            bxf[i] = n5gpu_f(px + bx[i], 10);
            byf[i] = n5gpu_f(py + by[i], 10);
        }
        static const uint32_t cols[4] = { 0xffffffff, 0xffc0e0ff, 0xff80c0ff, 0xff4080e0 };
        int n = 0;
        for (int f = 0; f < 3; f++) {
            int g2 = (f + 1) % 3;
            uint32_t nxv = n5gpu_f(bx[f] + bx[g2], 11), nyv = n5gpu_f(by[f] + by[g2], 11);
            setv(&t[n++], bxf[f], byf[f], zb, nxv, nyv, 0x3f000000u, cols[f]);
            setv(&t[n++], bxf[g2], byf[g2], zb, nxv, nyv, 0x3f000000u, cols[f]);
            setv(&t[n++], ap[0], ap[1], ap[2], nxv, nyv, 0x3f000000u, cols[f]);
        }
        draw_verts(GL_TRIANGLES, t, n);
        setv(&t[0], bxf[0], byf[0], zb, 0, 0, 0xbf800000u, cols[3]);
        setv(&t[1], bxf[1], byf[1], zb, 0, 0, 0xbf800000u, cols[3]);
        setv(&t[2], bxf[2], byf[2], zb, 0, 0, 0xbf800000u, cols[3]);
        draw_verts(GL_TRIANGLES, t, 3);
    }
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_LIGHT0);
    glDisable(GL_LIGHTING);
}

static void title(const char *msg, const char *l2)
{
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_foreground(LCD_RGBPACK(8, 12, 40));
    rb->lcd_fillrect(0, 0, W, H);
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_putsxy(20, 60, "VORTEX RUN");
    rb->lcd_putsxy(20, 90, msg);
    rb->lcd_putsxy(20, 106, l2);
    rb->lcd_putsxy(20, 140, "Select: play");
    rb->lcd_putsxy(20, 172, "Menu:   quit");
    rb->lcd_update();
}

static bool run_frame(void)
{
    struct gg_input in;
    gg_frame_start(&gg);
    gg_read_input(&in);
    if (in.menu)
        return false;
    game_update(&in);
    if (gles_begin_frame() >= 0) {
        draw_gl();
        glGetError();
    }
    gles_swap();
    if (!gl_frame_done(&gg))
        gg.use_gpu = false;
    gg_pace(&gg);
    return true;
}

enum plugin_status plugin_start(const void *param)
{
    (void)param;
    gg_sin_init();
    tunnel_init();
    gg_rng = 0x2545f491u;
    gl_game_open(&gg, "vortex", G.text);
    if (!gg.use_gpu) {
        gl_no_gpu_screen("VORTEX RUN", &gg);
        rb->button_get(true);
        gles_close();
        return PLUGIN_OK;
    }
    for (;;) {
        title("GPU triangles (OpenGL ES)", "renderer: GPU lit");
        long b = rb->button_get(true);
        if (b == BUTTON_MENU)
            break;
        if (b == BUTTON_SELECT) {
            game_reset();
            gles_display_all();
            gg.start_us = 0;
            while (gg.use_gpu && run_frame()) {}
        }
    }
    gles_close();
    return PLUGIN_OK;
}
