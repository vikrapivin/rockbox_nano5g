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
/* Prism Swarm: steer a ship along the bottom of the screen with the click
 * wheel and catch the falling crystals while dodging mines. A shield pulse
 * (Select) destroys nearby mines; it zooms and shakes the whole picture,
 * which the model-view matrix does for every rectangle. Several hundred
 * rectangles per frame are drawn through OpenGL ES (lib/gles) as one
 * indexed triangle list; the library converts the finished frame and sends
 * only the rows that changed to the panel.
 *
 *   wheel         move the ship          Left / Right  nudge
 *   Select        shield pulse           Play          pause
 *   Menu          back / quit
 */
#include "gles_game.h"

#define W LCD_WIDTH
#define H LCD_HEIGHT
#define MAX_SHARDS 110
#define MAX_STARS  72
#define MAX_SPARKS 48
#define SHIP_Y     330
#define SHIP_W     22

enum { K_NONE, K_CRYSTAL, K_MINE };

struct shard {
    int32_t x, y, vx, vy;            /* Q8 pixels */
    uint8_t w, h, kind, hue;
};
struct star { int16_t x, y; uint8_t speed, shade; };
struct spark { int32_t x, y, vx, vy; uint8_t life; uint32_t col; };

static struct {
    struct shard sh[MAX_SHARDS];
    struct star st[MAX_STARS];
    struct spark sp[MAX_SPARKS];
    int32_t px, pvx;                 /* ship centre, Q8 */
    int score, combo, lives, energy, best;
    int pulse, invuln, frame, spawn_wait, level;
    bool over, paused;
    char text[40];
} G;

static struct gg gg;

/* ---- renderer: rectangles collected in painter's order, drawn with one glDrawElements ---- */
#define MAX_RECTS 420

struct rvert { GLfloat x, y; GLubyte c[4]; };

static struct rvert rv[4 * MAX_RECTS];
static GLushort rv_idx[6 * MAX_RECTS];
static int nrect;

static inline void r_rect(int x, int y, int w, int h, uint32_t argb)
{
    if (nrect >= MAX_RECTS)
        return;
    struct rvert *v = &rv[4 * nrect++];
    GLfloat x0 = gl_f(x, 0), x1 = gl_f(x + w, 0), y0 = gl_f(y, 0), y1 = gl_f(y + h, 0);
    GLubyte r = (argb >> 16) & 0xff, g = (argb >> 8) & 0xff, b = argb & 0xff;
    v[0].x = x0; v[0].y = y0;
    v[1].x = x1; v[1].y = y0;
    v[2].x = x0; v[2].y = y1;
    v[3].x = x1; v[3].y = y1;
    for (int i = 0; i < 4; i++) {
        v[i].c[0] = r; v[i].c[1] = g; v[i].c[2] = b; v[i].c[3] = 0xff;
    }
}

static void rect_indices(void)
{
    for (int i = 0; i < MAX_RECTS; i++) {
        GLushort b = (GLushort)(4 * i), *o = &rv_idx[6 * i];
        o[0] = b; o[1] = b + 1; o[2] = b + 2;
        o[3] = b + 1; o[4] = b + 3; o[5] = b + 2;
    }
}

/* pixel coordinates, y down, zoomed by s16 (Q16) about the origin and shifted by ox, oy */
static void r_begin(int32_t s16, int32_t ox, int32_t oy, uint32_t bg)
{
    nrect = 0;
    glViewport(0, 0, W, H);
    glClearColor(((bg >> 16) & 0xff) / 255.0f, ((bg >> 8) & 0xff) / 255.0f, (bg & 0xff) / 255.0f, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrthof(0, W, H, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef((GLfloat)ox, (GLfloat)oy, 0);
    GLfloat s = s16 * (1.0f / 65536.0f);
    glScalef(s, s, 1);
}

static void r_end(void)
{
    if (!nrect)
        return;
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(2, GL_FLOAT, sizeof(rv[0]), &rv[0].x);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(rv[0]), rv[0].c);
    glDrawElements(GL_TRIANGLES, 6 * nrect, GL_UNSIGNED_SHORT, rv_idx);
    glDisableClientState(GL_COLOR_ARRAY);
}

/* ---- game ---- */
static void spawn_spark(int32_t x, int32_t y, uint32_t col)
{
    for (int i = 0; i < MAX_SPARKS; i++)
        if (!G.sp[i].life) {
            G.sp[i].x = x; G.sp[i].y = y;
            G.sp[i].vx = ((int)(gg_rand() & 0x3ff) - 512) * 3;
            G.sp[i].vy = ((int)(gg_rand() & 0x3ff) - 700) * 3;
            G.sp[i].life = 14 + (gg_rand() & 7);
            G.sp[i].col = col;
            return;
        }
}

static void game_reset(void)
{
    memset(&G, 0, sizeof(G));
    for (int i = 0; i < MAX_STARS; i++) {
        G.st[i].x = gg_rand() % W;
        G.st[i].y = gg_rand() % H;
        G.st[i].speed = 1 + (i & 3);
        G.st[i].shade = 0x30 + G.st[i].speed * 0x20;
    }
    G.px = (W / 2) << 8;
    G.lives = 3;
    G.energy = 40;
    G.spawn_wait = 10;
}

static void spawn(void)
{
    for (int i = 0; i < MAX_SHARDS; i++)
        if (G.sh[i].kind == K_NONE) {
            struct shard *s = &G.sh[i];
            bool mine = (int)(gg_rand() % 100) < (30 + G.level * 3 > 60 ? 60 : 30 + G.level * 3);
            s->kind = mine ? K_MINE : K_CRYSTAL;
            s->w = mine ? 14 + (gg_rand() & 7) : 8 + (gg_rand() & 5);
            s->h = mine ? s->w : s->w + 4;
            s->hue = gg_rand() & 3;
            s->x = (int32_t)(gg_rand() % (W - s->w)) << 8;
            s->y = (int32_t)(-s->h) << 8;
            s->vx = mine ? ((int)(gg_rand() & 0xff) - 128) : 0;
            s->vy = 480 + (int32_t)(gg_rand() & 0x1ff) + G.level * 40;
            return;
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
    /* ship: the wheel adds speed, friction takes it away */
    G.pvx += in->wheel * 190;
    if (in->left) G.pvx -= 1200;
    if (in->right) G.pvx += 1200;
    G.pvx -= G.pvx >> 3;
    if (G.pvx > 2600) G.pvx = 2600;
    if (G.pvx < -2600) G.pvx = -2600;
    G.px += G.pvx;
    if (G.px < (SHIP_W / 2) << 8) { G.px = (SHIP_W / 2) << 8; G.pvx = 0; }
    if (G.px > (W - SHIP_W / 2) << 8) { G.px = (W - SHIP_W / 2) << 8; G.pvx = 0; }
    int pxi = G.px >> 8;

    if (G.energy < 100 && (G.frame & 7) == 0)
        G.energy++;
    if (in->select && G.energy >= 100 && !G.pulse) {
        G.pulse = 24;
        G.energy = 0;
    }
    if (G.pulse)
        G.pulse--;
    if (G.invuln)
        G.invuln--;
    G.level = G.frame / 600;

    if (--G.spawn_wait <= 0) {
        spawn();
        int base = 9 - G.level;
        G.spawn_wait = base < 2 ? 2 : base;
    }
    for (int i = 0; i < MAX_STARS; i++) {
        G.st[i].y += G.st[i].speed;
        if (G.st[i].y >= H) { G.st[i].y -= H; G.st[i].x = gg_rand() % W; }
    }
    for (int i = 0; i < MAX_SHARDS; i++) {
        struct shard *s = &G.sh[i];
        if (s->kind == K_NONE)
            continue;
        s->x += s->vx;
        s->y += s->vy;
        int sx = s->x >> 8, sy = s->y >> 8;
        if (sy > H) {
            if (s->kind == K_CRYSTAL)
                G.combo = 0;
            s->kind = K_NONE;
            continue;
        }
        if (G.pulse && s->kind == K_MINE && abs(sx - pxi) < 100 && abs(sy - SHIP_Y) < 110) {
            for (int k = 0; k < 4; k++)
                spawn_spark(s->x + (s->w << 7), s->y + (s->h << 7), 0xffff60c0);
            G.score += 5;
            s->kind = K_NONE;
            continue;
        }
        if (sy + s->h > SHIP_Y - 6 && sy < SHIP_Y + 14 && sx + s->w > pxi - SHIP_W / 2 && sx < pxi + SHIP_W / 2) {
            if (s->kind == K_CRYSTAL) {
                G.combo++;
                G.score += 10 * (1 + (G.combo > 8 ? 8 : G.combo) / 2);
                G.energy += 12;
                if (G.energy > 100) G.energy = 100;
                for (int k = 0; k < 5; k++)
                    spawn_spark(s->x + (s->w << 7), s->y + (s->h << 7), 0xff80ffff);
            } else if (!G.invuln) {
                G.lives--;
                G.invuln = 70;
                G.combo = 0;
                for (int k = 0; k < 10; k++)
                    spawn_spark(G.px, SHIP_Y << 8, 0xffff8040);
                if (G.lives <= 0) {
                    G.over = true;
                    if (G.score > G.best) G.best = G.score;
                }
            }
            s->kind = K_NONE;
        }
    }
    for (int i = 0; i < MAX_SPARKS; i++)
        if (G.sp[i].life) {
            G.sp[i].x += G.sp[i].vx;
            G.sp[i].y += G.sp[i].vy;
            G.sp[i].vy += 40;
            G.sp[i].life--;
        }
    if (G.over)
        rb->snprintf(G.text, sizeof(G.text), "GAME OVER %d  Select: again", G.score);
    else
        rb->snprintf(G.text, sizeof(G.text), "Score %d  Lives %d  x%d", G.score, G.lives, G.combo);
}

static const uint32_t crystal_col[4] = { 0xff30e0ff, 0xff40ff90, 0xffffe050, 0xff9090ff };
static const uint32_t mine_col[4]    = { 0xffff3070, 0xffff5030, 0xffd030ff, 0xffff2020 };

static void game_draw(void)
{
    /* the pulse zooms the picture out from the screen centre and shakes it; the GPU applies this
     * to every rectangle (2-D transform program), the CPU renderer applies the same numbers */
    int env = G.pulse ? gg_sin((24 - G.pulse) * 21) : 0;               /* 0 .. 16384 .. 0 */
    int32_t s16 = 65536 + (env * 5) / 2;
    int shk = G.pulse ? (int)(gg_rand() % 5) - 2 : 0;
    int32_t ox = (W / 2) - (int32_t)(((int64_t)(W / 2) * s16) >> 16) + shk;
    int32_t oy = (H / 2) - (int32_t)(((int64_t)(H / 2) * s16) >> 16) - shk;
    r_begin(s16, ox, oy, G.pulse ? 0xff180830 : 0xff080c1c);

    for (int i = 0; i < MAX_STARS; i++) {
        uint32_t c = 0xff000000u | G.st[i].shade << 16 | G.st[i].shade << 8 | 0xff;
        r_rect(G.st[i].x, G.st[i].y, G.st[i].speed > 2 ? 2 : 1, G.st[i].speed + 1, c);
    }
    for (int i = 0; i < MAX_SHARDS; i++) {
        const struct shard *s = &G.sh[i];
        if (s->kind == K_NONE)
            continue;
        int x = s->x >> 8, y = s->y >> 8;
        if (s->kind == K_CRYSTAL) {
            uint32_t c = crystal_col[s->hue];
            r_rect(x, y, s->w, s->h, c);
            r_rect(x + 2, y + 2, s->w / 3, s->h / 2, 0xffffffff);
        } else {
            uint32_t c = mine_col[s->hue];
            r_rect(x, y, s->w, s->h, c);
            r_rect(x + s->w / 4, y + s->h / 4, s->w / 2, s->h / 2, 0xff200010);
        }
    }
    for (int i = 0; i < MAX_SPARKS; i++)
        if (G.sp[i].life)
            r_rect(G.sp[i].x >> 8, G.sp[i].y >> 8, 3, 3, G.sp[i].col);
    if (!G.over && !(G.invuln & 4)) {
        int x = (G.px >> 8) - SHIP_W / 2;
        r_rect(x + 8, SHIP_Y - 12, 6, 22, 0xffe8f0ff);
        r_rect(x, SHIP_Y + 2, SHIP_W, 6, 0xff5080ff);
        r_rect(x + 2, SHIP_Y - 4, 4, 10, 0xff8090ff);
        r_rect(x + SHIP_W - 6, SHIP_Y - 4, 4, 10, 0xff8090ff);
        r_rect(x + 9, SHIP_Y + 10, 4, 4 + (G.frame & 3) * 2, 0xffffa020);
    }
    if (G.pulse)
        r_rect((G.px >> 8) - 90 + (24 - G.pulse) * 3, SHIP_Y - 100 + (24 - G.pulse) * 4, 4, 200 - (24 - G.pulse) * 8, 0xff80c0ff);
    /* energy bar and lives */
    r_rect(130, 4, 104, 8, 0xff202840);
    r_rect(132, 6, G.energy, 4, G.energy >= 100 ? 0xff60ff60 : 0xff3080ff);
    for (int i = 0; i < G.lives; i++)
        r_rect(8 + i * 12, H - 12, 8, 8, 0xffff6060);
    r_end();
}

static void title(const char *msg, const char *l2)
{
    rb->lcd_set_drawmode(DRMODE_SOLID);
    rb->lcd_set_foreground(LCD_RGBPACK(8, 12, 28));
    rb->lcd_fillrect(0, 0, W, H);
    rb->lcd_set_drawmode(DRMODE_FG);
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_putsxy(20, 60, "PRISM SWARM");
    rb->lcd_putsxy(20, 90, msg);
    rb->lcd_putsxy(20, 106, l2);
    rb->lcd_putsxy(20, 140, "Select: play");
    rb->lcd_putsxy(20, 172, "Menu:   quit");
    rb->lcd_update();
}

/* one frame of the loop; returns false when the player leaves */
static bool run_frame(void)
{
    struct gg_input in;
    gg_frame_start(&gg);
    gg_read_input(&in);
    if (in.menu)
        return false;
    game_update(&in);
    if (gles_begin_frame() >= 0) {
        game_draw();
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
    rect_indices();
    rb->srand(0x5a17);
    gg_rng = 0x2545f491u;
    gl_game_open(&gg, "swarm", G.text);
    if (!gg.use_gpu) {
        gl_no_gpu_screen("PRISM SWARM", &gg);
        rb->button_get(true);
        gles_close();
        return PLUGIN_OK;
    }
    for (;;) {
        title("GPU rectangles (OpenGL ES)", "renderer: GPU");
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
