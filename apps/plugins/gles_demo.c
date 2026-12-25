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
/* OpenGL ES demo for the nano 5G GPU: five scenes that exercise the GL library, cycled with
 * Select while playing. The title screen: Select plays (Menu returns to it), Play runs the benchmark
 * of all scenes and returns to it, Menu leaves:
 *   0 cube      lit, rotating, textured with a generated brick texture (one directional
 *               light, MODULATE, depth test, back-face culling, glDrawElements)
 *   1 torus     Gouraud-lit with three lights (directional, positional, spot), colour
 *               array + GL_COLOR_MATERIAL, specular, GL_NORMALIZE, one strip per ring
 *   2 fountain  blended, alpha-tested particles (textured quads), points and lines
 *   3 depth     intersecting objects drawn back to front and front to back (depth test)
 *   4 waves     a GL_ARB_vertex_program: grid displaced by two waves on the VGP
 * The benchmark writes /Benchmarks/gles-demo.txt: per scene the frames, the timing, the GL
 * and driver errors and a check of the rendered frame, so a device run shows which GL
 * features draw on the unit. */
#include "plugin.h"
#include "gpu_common.h"
#include "lib/gles_rockbox.h"
#include "GLES/gl.h"
#include "GLES/glext.h"
#include "gles-vgp.h"

#define NSCENES 5
#define TORUS_U 24
#define TORUS_V 12
#define GRID    20
#define NPART   96
#define NSPARK  48

struct scene_result {
    uint32_t frames, us, gpu_errors, gl_error, drawn, colors, check;
    bool ok;
};

struct pvert { GLfloat x, y, z, s, t; GLubyte c[4]; };
struct particle { GLfloat x, y, z, vx, vy, vz, life; };

static struct gg gg;
static struct gg_cfg cfg;
static int gles_rc = N5GPU_E_NODEV;
static struct scene_result res[NSCENES];
static const char *const scene_names[NSCENES] = { "cube", "torus", "fountain", "depth", "waves" };
static GLuint tex_brick, tex_glow, prog_waves;
static bool asm_match;

static GLfloat cube_v[24][8];                    /* x y z  nx ny nz  s t */
static GLushort cube_i[36];
static GLfloat torus_p[(TORUS_U + 1) * (TORUS_V + 1)][6];
static GLubyte torus_c[(TORUS_U + 1) * (TORUS_V + 1)][4];
static GLushort torus_i[TORUS_U][2 * (TORUS_V + 1)];
static GLfloat grid_v[GRID * GRID][3];
static GLushort grid_i[GRID - 1][2 * GRID];
static struct particle part[NPART];
static struct pvert pquad[NPART * 6];
static GLfloat sparks[NSPARK][3];
static GLfloat ground[44][3];

/* the waves program in VGP assembly (the same text as the "waves" kernel of lib/gles/vgp/waves.s) */
static const char waves_src[] =
    "!!VGP1.0\n"
    ".stage 4\n"
    "mul r1, v0.x, c4.x\n"
    "mad r1.x, v0.z, c4.y, r1.x\n"
    "add r1.x, r1.x, c5.x\n"
    "mul r1.y, v0.x, c4.y\n"
    "mad r1.y, v0.z, c4.x, r1.y\n"
    "add r1.y, r1.y, c5.y\n"
    "mul r2, r1, c9.y\n"
    "add r2, r2, c8.w\n"
    "frc r2, r2\n"
    "mul r2, r2, c9.x\n"
    "add r2, r2, -c9.z\n"
    "mul r3, r2, r2\n"
    "mul r4, r3, r2\n"
    "mad r5, -r4, c8.x, r2\n"
    "mul r4, r4, r3\n"
    "mad r5, r4, c8.y, r5\n"
    "mul r4, r4, r3\n"
    "mad r5, -r4, c8.z, r5\n"
    "mul r4, r4, r3\n"
    "mad r5, r4, c9.w, r5\n"
    "add r6.x, r5.x, r5.y\n"
    "mul r6.x, r6.x, c4.z\n"
    "mov r7, v0\n"
    "add r7.y, r7.y, r6.x\n"
    "dp4 o0.x, r7, c0\n"
    "dp4 o0.y, r7, c1\n"
    "dp4 o0.z, r7, c2\n"
    "dp4 o0.w, r7, c3\n"
    "mul r6.x, r6.x, c4.w\n"
    "add r6.x, r6.x, c8.w\n"
    "mul r8, r6.x, c7\n"
    "add o1, r8, c6\n";

static GLfloat fsin(int a) { return gg_sin(a) / 16384.0f; }   /* a: 1024 per turn */
static GLfloat fcos(int a) { return gg_cos(a) / 16384.0f; }

/* ---- content ---- */
static void make_textures(void)
{
    static GLubyte brick[64 * 64 * 3];
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            int row = y / 8, off = (row & 1) ? 8 : 0;
            bool mortar = (y % 8) == 0 || ((x + off) % 16) == 0;
            int n = (int)((gg_rand() >> 24) & 31);
            GLubyte *p = &brick[(y * 64 + x) * 3];
            if (mortar) {
                p[0] = (GLubyte)(200 + n / 2); p[1] = (GLubyte)(196 + n / 2); p[2] = (GLubyte)(180 + n / 2);
            } else {
                p[0] = (GLubyte)(150 + n); p[1] = (GLubyte)(60 + n / 2); p[2] = (GLubyte)(40 + n / 2);
            }
        }
    static GLubyte glow[16 * 16 * 2];
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            int dx = 2 * x - 15, dy = 2 * y - 15, d2 = dx * dx + dy * dy;
            int a = 255 - d2 * 255 / 225;
            if (a < 0) a = 0;
            glow[(y * 16 + x) * 2] = 255;
            glow[(y * 16 + x) * 2 + 1] = (GLubyte)a;
        }
    glGenTextures(1, &tex_brick);
    glBindTexture(GL_TEXTURE_2D, tex_brick);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB, 64, 64, 0, GL_RGB, GL_UNSIGNED_BYTE, brick);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenTextures(1, &tex_glow);
    glBindTexture(GL_TEXTURE_2D, tex_glow);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, 16, 16, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, glow);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
}

static void make_cube(void)
{
    static const int8_t faces[6][3] = { { 0, 0, 1 }, { 0, 0, -1 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 }, { 0, -1, 0 } };
    for (int f = 0; f < 6; f++) {
        GLfloat n[3] = { faces[f][0], faces[f][1], faces[f][2] };
        /* two axes in the face plane, u x v = n */
        GLfloat u[3], v[3];
        if (n[0] != 0) { u[0] = 0; u[1] = 0; u[2] = -n[0]; v[0] = 0; v[1] = 1; v[2] = 0; }
        else if (n[1] != 0) { u[0] = 1; u[1] = 0; u[2] = 0; v[0] = 0; v[1] = 0; v[2] = -n[1]; }
        else { u[0] = n[2]; u[1] = 0; u[2] = 0; v[0] = 0; v[1] = 1; v[2] = 0; }
        static const int8_t corner[4][2] = { { -1, -1 }, { 1, -1 }, { 1, 1 }, { -1, 1 } };
        for (int k = 0; k < 4; k++) {
            GLfloat *p = cube_v[f * 4 + k];
            for (int a = 0; a < 3; a++)
                p[a] = n[a] + corner[k][0] * u[a] + corner[k][1] * v[a];
            p[3] = n[0]; p[4] = n[1]; p[5] = n[2];
            p[6] = corner[k][0] > 0 ? 1.0f : 0.0f;
            p[7] = corner[k][1] > 0 ? 1.0f : 0.0f;
        }
        GLushort b = (GLushort)(f * 4);
        GLushort *ix = &cube_i[f * 6];
        ix[0] = b; ix[1] = b + 1; ix[2] = b + 2; ix[3] = b; ix[4] = b + 2; ix[5] = b + 3;
    }
}

static void make_torus(void)
{
    for (int i = 0; i <= TORUS_U; i++)
        for (int j = 0; j <= TORUS_V; j++) {
            int a = i * 1024 / TORUS_U, b = j * 1024 / TORUS_V;
            GLfloat ca = fcos(a), sa = fsin(a), cb = fcos(b), sb = fsin(b);
            GLfloat *p = torus_p[i * (TORUS_V + 1) + j];
            p[0] = (1.0f + 0.4f * cb) * ca;
            p[1] = (1.0f + 0.4f * cb) * sa;
            p[2] = 0.4f * sb;
            p[3] = cb * ca; p[4] = cb * sa; p[5] = sb;
            GLubyte *c = torus_c[i * (TORUS_V + 1) + j];
            c[0] = (GLubyte)(128 + 127 * ca);
            c[1] = (GLubyte)(160 + 90 * sa);
            c[2] = (GLubyte)(200 - 60 * cb);
            c[3] = 255;
        }
    for (int i = 0; i < TORUS_U; i++)
        for (int j = 0; j <= TORUS_V; j++) {
            torus_i[i][2 * j] = (GLushort)(i * (TORUS_V + 1) + j);
            torus_i[i][2 * j + 1] = (GLushort)((i + 1) * (TORUS_V + 1) + j);
        }
}

static void make_grid(void)
{
    for (int z = 0; z < GRID; z++)
        for (int x = 0; x < GRID; x++) {
            grid_v[z * GRID + x][0] = (x - (GRID - 1) / 2.0f) * 0.2f;
            grid_v[z * GRID + x][1] = 0;
            grid_v[z * GRID + x][2] = (z - (GRID - 1) / 2.0f) * 0.2f;
        }
    for (int z = 0; z < GRID - 1; z++)
        for (int x = 0; x < GRID; x++) {
            grid_i[z][2 * x] = (GLushort)(z * GRID + x);
            grid_i[z][2 * x + 1] = (GLushort)((z + 1) * GRID + x);
        }
    for (int k = 0; k < 11; k++) {
        GLfloat t = -2.0f + 0.4f * k;
        GLfloat *a = ground[4 * k];
        a[0] = t; a[1] = -1.2f; a[2] = -2;   a[3] = t; a[4] = -1.2f; a[5] = 2;
        a[6] = -2; a[7] = -1.2f; a[8] = t;   a[9] = 2; a[10] = -1.2f; a[11] = t;
    }
}

static void make_program(void)
{
    glGenProgramsARB(1, &prog_waves);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog_waves);
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, (GLsizei)rb->strlen(waves_src), waves_src);
    /* the in-library assembler against the host assembler's words (gles-vgp.h, assembled by tools/vgpasm) */
    static uint32_t bin[GLES_VP_HEADER + 2 * GV_WAVES_COUNT];
    memset(bin, 0, sizeof(bin));
    bin[0] = GLES_VP_MAGIC;
    bin[1] = 1;
    bin[2] = GV_WAVES_COUNT;
    bin[3] = 1u << 4;
    bin[4 + 4] = (uint32_t)(GV_WAVES_COUNT - 1) << 8;
    memcpy(&bin[GLES_VP_HEADER], gv_waves, sizeof(gv_waves));
    const uint32_t *words = NULL;
    int n = gles_program_words(prog_waves, &words);
    asm_match = n == GV_WAVES_COUNT && words && !memcmp(words, gv_waves, sizeof(gv_waves));
    /* the binary format: the same words with the header of glext.h */
    GLuint check;
    glGenProgramsARB(1, &check);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, check);
    glProgramStringARB(GL_VERTEX_PROGRAM_ARB, GL_PROGRAM_FORMAT_VGP_N5G, (GLsizei)sizeof(bin), bin);
    asm_match = asm_match && glGetError() == GL_NO_ERROR && gles_program_words(check, &words) == GV_WAVES_COUNT;
    glDeleteProgramsARB(1, &check);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog_waves);
}


/* ---- scenes ---- */
static void projection(GLfloat near_, GLfloat far_)
{
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    GLfloat aspect = (GLfloat)LCD_WIDTH / LCD_HEIGHT;
    glFrustumf(-0.5f * aspect * near_ * 1.2f, 0.5f * aspect * near_ * 1.2f, -0.5f * near_ * 1.2f, 0.5f * near_ * 1.2f, near_, far_);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
}

static void common_frame_start(GLfloat r, GLfloat g, GLfloat b)
{
    glViewport(0, 0, LCD_WIDTH, LCD_HEIGHT);
    glClearColor(r, g, b, 1);
    glClearDepthf(1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

static void scene_cube(int f)
{
    common_frame_start(0.08f, 0.10f, 0.18f);
    projection(1, 20);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glFrontFace(GL_CCW);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    static const GLfloat ldir[4] = { 0.4f, 0.7f, 1.0f, 0 };
    static const GLfloat white[4] = { 1, 1, 1, 1 }, amb[4] = { 0.25f, 0.25f, 0.25f, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, ldir);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, white);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    static const GLfloat mat[4] = { 1, 1, 1, 1 };
    glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE, mat);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex_brick);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glTranslatef(0, 0, -6);
    glRotatef((GLfloat)(f * 3 % 360), 0.3f, 1, 0.2f);
    glRotatef((GLfloat)(f * 2 % 360), 1, 0, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(3, GL_FLOAT, sizeof(cube_v[0]), &cube_v[0][0]);
    glNormalPointer(GL_FLOAT, sizeof(cube_v[0]), &cube_v[0][3]);
    glTexCoordPointer(2, GL_FLOAT, sizeof(cube_v[0]), &cube_v[0][6]);
    glDrawElements(GL_TRIANGLES, 36, GL_UNSIGNED_SHORT, cube_i);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
}

static void scene_torus(int f)
{
    common_frame_start(0.02f, 0.02f, 0.05f);
    projection(1, 20);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LEQUAL);
    glEnable(GL_LIGHTING);
    glShadeModel(GL_SMOOTH);
    glEnable(GL_NORMALIZE);
    glEnable(GL_COLOR_MATERIAL);
    static const GLfloat d0[4] = { -0.5f, 0.6f, 1, 0 }, c0[4] = { 0.7f, 0.7f, 0.7f, 1 };
    static const GLfloat c1[4] = { 1.0f, 0.3f, 0.2f, 1 }, c2[4] = { 0.2f, 0.4f, 1.0f, 1 };
    static const GLfloat spec[4] = { 1, 1, 1, 1 }, zero[4] = { 0, 0, 0, 1 }, amb[4] = { 0.1f, 0.1f, 0.1f, 1 };
    GLfloat p1[4] = { 2.0f * fcos(f * 8), 2.0f * fsin(f * 8), 2.0f, 1 };
    static const GLfloat p2[4] = { 0, -2.5f, 1.5f, 1 }, sd[3] = { 0, 1, -0.6f };
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, amb);
    glEnable(GL_LIGHT0);
    glLightfv(GL_LIGHT0, GL_POSITION, d0);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, c0);
    glLightfv(GL_LIGHT0, GL_SPECULAR, spec);
    glEnable(GL_LIGHT1);
    glLightfv(GL_LIGHT1, GL_POSITION, p1);
    glLightfv(GL_LIGHT1, GL_DIFFUSE, c1);
    glLightfv(GL_LIGHT1, GL_SPECULAR, c1);
    glLightf(GL_LIGHT1, GL_LINEAR_ATTENUATION, 0.15f);
    glEnable(GL_LIGHT2);
    glLightfv(GL_LIGHT2, GL_POSITION, p2);
    glLightfv(GL_LIGHT2, GL_DIFFUSE, c2);
    glLightfv(GL_LIGHT2, GL_SPECULAR, zero);
    glLightfv(GL_LIGHT2, GL_SPOT_DIRECTION, sd);
    glLightf(GL_LIGHT2, GL_SPOT_CUTOFF, 35);
    glLightf(GL_LIGHT2, GL_SPOT_EXPONENT, 8);
    glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, spec);
    glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 24);
    glTranslatef(0, 0, -5.5f);
    glRotatef((GLfloat)(f * 2 % 360), 1, 0.4f, 0);
    glRotatef((GLfloat)(f % 360), 0, 0, 1);
    glScalef(1.1f, 1.1f, 1.1f);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);
    glVertexPointer(3, GL_FLOAT, sizeof(torus_p[0]), &torus_p[0][0]);
    glNormalPointer(GL_FLOAT, sizeof(torus_p[0]), &torus_p[0][3]);
    glColorPointer(4, GL_UNSIGNED_BYTE, 0, torus_c);
    for (int i = 0; i < TORUS_U; i++)
        glDrawElements(GL_TRIANGLE_STRIP, 2 * (TORUS_V + 1), GL_UNSIGNED_SHORT, torus_i[i]);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glDisable(GL_COLOR_MATERIAL);
    glDisable(GL_NORMALIZE);
    glDisable(GL_LIGHT0);
    glDisable(GL_LIGHT1);
    glDisable(GL_LIGHT2);
    glDisable(GL_LIGHTING);
}

static void particles_step(void)
{
    for (int i = 0; i < NPART; i++) {
        struct particle *p = &part[i];
        p->life -= 0.02f;
        if (p->life <= 0) {
            p->x = 0; p->y = -1.0f; p->z = 0;
            p->vx = ((int)(gg_rand() & 255) - 128) / 2600.0f;
            p->vz = ((int)(gg_rand() & 255) - 128) / 2600.0f;
            p->vy = 0.07f + (gg_rand() & 255) / 9000.0f;
            p->life = 0.5f + (gg_rand() & 255) / 512.0f;
        }
        p->x += p->vx; p->y += p->vy; p->z += p->vz;
        p->vy -= 0.0035f;
    }
}

static void scene_fountain(int f)
{
    (void)f;
    common_frame_start(0.0f, 0.0f, 0.0f);
    projection(1, 20);
    particles_step();
    /* ground lines and sparks, opaque */
    glTranslatef(0, 0, -5);
    glRotatef(20, 1, 0, 0);
    glEnableClientState(GL_VERTEX_ARRAY);
    glColor4f(0.2f, 0.5f, 0.3f, 1);
    glLineWidth(1.5f);
    glVertexPointer(3, GL_FLOAT, 0, ground);
    glDrawArrays(GL_LINES, 0, 44);
    for (int i = 0; i < NSPARK; i++) {
        const struct particle *p = &part[(i * 7) % NPART];
        sparks[i][0] = p->x * 1.05f; sparks[i][1] = p->y + 0.1f; sparks[i][2] = p->z;
    }
    glColor4f(1, 1, 0.6f, 1);
    glPointSize(3);
    glVertexPointer(3, GL_FLOAT, 0, sparks);
    glDrawArrays(GL_POINTS, 0, NSPARK);
    /* billboards: corners in eye space, so the model-view is the camera translation only */
    glLoadIdentity();
    for (int i = 0; i < NPART; i++) {
        const struct particle *p = &part[i];
        GLfloat ex = p->x, ey = p->y * 0.94f - p->z * 0.34f, ez = p->y * 0.34f + p->z * 0.94f - 5.0f;
        GLfloat s = 0.12f + 0.1f * (1.0f - p->life);
        GLubyte a = (GLubyte)(p->life > 1 ? 255 : p->life * 255);
        GLubyte r = 120, g = (GLubyte)(160 + 90 * (p->life > 1 ? 1 : p->life)), b = 255;
        static const GLfloat cx[6] = { -1, 1, 1, -1, 1, -1 }, cy[6] = { -1, -1, 1, -1, 1, 1 };
        for (int k = 0; k < 6; k++) {
            struct pvert *v = &pquad[i * 6 + k];
            v->x = ex + cx[k] * s; v->y = ey + cy[k] * s; v->z = ez;
            v->s = (cx[k] + 1) * 0.5f; v->t = (cy[k] + 1) * 0.5f;
            v->c[0] = r; v->c[1] = g; v->c[2] = b; v->c[3] = a;
        }
    }
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.05f);
    glBindTexture(GL_TEXTURE_2D, tex_glow);
    glEnable(GL_TEXTURE_2D);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glEnableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glVertexPointer(3, GL_FLOAT, sizeof(struct pvert), &pquad[0].x);
    glTexCoordPointer(2, GL_FLOAT, sizeof(struct pvert), &pquad[0].s);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(struct pvert), pquad[0].c);
    glDrawArrays(GL_TRIANGLES, 0, NPART * 6);
    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_BLEND);
}

static void quad(GLfloat x0, GLfloat y0, GLfloat x1, GLfloat y1, GLfloat z0, GLfloat z1)
{
    GLfloat v[4][3] = { { x0, y0, z0 }, { x1, y0, z1 }, { x0, y1, z0 }, { x1, y1, z1 } };
    glVertexPointer(3, GL_FLOAT, 0, v);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

static void scene_depth(int f)
{
    common_frame_start(0.1f, 0.1f, 0.1f);
    projection(1, 20);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glEnableClientState(GL_VERTEX_ARRAY);
    glTranslatef(0, 0, -6);
    /* fixed check: red near (z -0.5) drawn first, green far (z -1.5) drawn after over the
     * same centre: with the depth test the centre stays red */
    glColor4f(1, 0, 0, 1);
    quad(-0.6f, -0.6f, 0.6f, 0.6f, -0.5f, -0.5f);
    glColor4f(0, 1, 0, 1);
    quad(-1.0f, -0.4f, 1.0f, 0.4f, -1.5f, -1.5f);
    /* intersecting planes in the upper half: blue slanted through yellow */
    glPushMatrix();
    glTranslatef(0, 1.8f, 0);
    glRotatef((GLfloat)(f * 4 % 360), 0, 1, 0);
    glColor4f(1, 1, 0, 1);
    quad(-1.0f, -0.5f, 1.0f, 0.5f, -0.8f, 0.8f);
    glColor4f(0.2f, 0.4f, 1, 1);
    quad(-1.0f, -0.5f, 1.0f, 0.5f, 0.8f, -0.8f);
    glPopMatrix();
    /* lower half: same pair, drawn in the other order */
    glPushMatrix();
    glTranslatef(0, -1.8f, 0);
    glRotatef((GLfloat)(-f * 4 % 360), 0, 1, 0);
    glColor4f(0.2f, 0.4f, 1, 1);
    quad(-1.0f, -0.5f, 1.0f, 0.5f, 0.8f, -0.8f);
    glColor4f(1, 1, 0, 1);
    quad(-1.0f, -0.5f, 1.0f, 0.5f, -0.8f, 0.8f);
    glPopMatrix();
    glDisable(GL_DEPTH_TEST);
}

static void scene_waves(int f)
{
    common_frame_start(0.0f, 0.05f, 0.1f);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    projection(1, 20);
    glTranslatef(0, -0.1f, -5.2f);
    glRotatef(35, 1, 0, 0);
    glRotatef((GLfloat)(f % 360), 0, 1, 0);
    GLfloat mv[16], pr[16], m[16];
    glGetFloatv(GL_MODELVIEW_MATRIX, mv);
    glGetFloatv(GL_PROJECTION_MATRIX, pr);
    for (int c = 0; c < 4; c++)
        for (int r = 0; r < 4; r++)
            m[c * 4 + r] = pr[r] * mv[c * 4] + pr[4 + r] * mv[c * 4 + 1] + pr[8 + r] * mv[c * 4 + 2] + pr[12 + r] * mv[c * 4 + 3];
    for (int r = 0; r < 4; r++)
        glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, (GLuint)r, m[r], m[4 + r], m[8 + r], m[12 + r]);
    const GLfloat amp = 0.12f;
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, 4, 3.0f, 1.7f, amp, 1.0f / (4 * amp));
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, 5, f * 0.15f, f * 0.11f, 0, 0);
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, 6, 0.05f, 0.15f, 0.45f, 1);
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, 7, 0.75f, 0.8f, 0.5f, 0);
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, 8, 1.0f / 6, 1.0f / 120, 1.0f / 5040, 0.5f);
    glProgramEnvParameter4fARB(GL_VERTEX_PROGRAM_ARB, 9, 6.28318531f, 0.15915494f, 3.14159265f, 1.0f / 362880);
    glBindProgramARB(GL_VERTEX_PROGRAM_ARB, prog_waves);
    glEnable(GL_VERTEX_PROGRAM_ARB);
    glDisableClientState(GL_VERTEX_ARRAY);
    glEnableVertexAttribArrayARB(0);
    glVertexAttribPointerARB(0, 3, GL_FLOAT, GL_FALSE, 0, grid_v);
    for (int z = 0; z < GRID - 1; z++)
        glDrawElements(GL_TRIANGLE_STRIP, 2 * GRID, GL_UNSIGNED_SHORT, grid_i[z]);
    glDisableVertexAttribArrayARB(0);
    glDisable(GL_VERTEX_PROGRAM_ARB);
    glDisable(GL_DEPTH_TEST);
}

static void (*const scenes[NSCENES])(int) = { scene_cube, scene_torus, scene_fountain, scene_depth, scene_waves };

/* ---- checks on the rendered frame ---- */
static uint32_t lane_rgb(uint32_t w) { return (w & 0xff) << 16 | (w & 0xff00) | ((w >> 16) & 0xff); }

static void check_frame(int scene, const uint32_t *px, struct scene_result *r)
{
    const int W = LCD_WIDTH, H = LCD_HEIGHT;
    uint32_t bg = lane_rgb(px[2 * W + 2]);         /* a corner: the clear colour */
    uint32_t drawn = 0, seen[32];
    int nseen = 0;
    for (int y = 0; y < H; y += 2)
        for (int x = 0; x < W; x += 2) {
            uint32_t c = lane_rgb(px[y * W + x]);
            if (c == bg)
                continue;
            drawn++;
            if (nseen < 32) {
                bool known = false;
                for (int k = 0; k < nseen; k++)
                    if (seen[k] == c) { known = true; break; }
                if (!known)
                    seen[nseen++] = c;
            }
        }
    r->drawn = drawn;
    r->colors = (uint32_t)nseen;
    uint32_t centre = lane_rgb(px[(H / 2) * W + W / 2]);
    r->check = centre;
    switch (scene) {
    case 0: r->ok = drawn > 500 && nseen >= 8; break;          /* textured and lit */
    case 1: r->ok = drawn > 500 && nseen >= 16; break;         /* Gouraud */
    case 2: r->ok = drawn > 200 && nseen >= 4; break;
    case 3: r->ok = ((centre >> 16) & 0xff) > 0xc0 && ((centre >> 8) & 0xff) < 0x40; break;   /* red in front */
    default: r->ok = drawn > 500 && nseen >= 8; break;
    }
}

/* ---- frame loop ---- */
/* the fps counter and the scene label, drawn by the library on every frame it shows */
static char overlay_label[40];

static void overlay_draw(void *ctx)
{
    (void)ctx;
    int w, h;
    rb->lcd_getstringsize("Ag", &w, &h);
    gg_overlay(&gg, overlay_label);
    gles_mark_rows(0, 14 + h + 2);
}

/* the report of gpu_common.h prints these fields: they come from the library's statistics */
static void sync_report(void)
{
    struct gles_stats st;
    gles_get_stats(&st);
    gg.frames = st.frames;
    gg.sum_frame = st.frame_us;
    gg.sum_build = st.build_us;
    gg.sum_wait = st.wait_us;
    gg.sum_render = st.render_us;
    gg.sum_geom = st.geom_us;
    gg.sum_present = st.present_us;
    gg.sum_convert = st.convert_us;
    gg.gpu_errors = st.pipe_errors;
}

static bool run_scene_frame(int scene, int f, struct scene_result *r, bool check)
{
    gg_frame_start(&gg);
    uint32_t t0 = gg_us();
    struct gles_stats before;
    gles_get_stats(&before);
    if (gles_begin_frame() < 0) {
        r->gpu_errors++;
        gles_swap();
        gg_fps_tick(&gg);
        return gles_alive();
    }
    scenes[scene](f);
    GLenum e = glGetError();
    if (e && !r->gl_error)
        r->gl_error = e;
    rb->snprintf(overlay_label, sizeof(overlay_label), "%d %s", scene, scene_names[scene]);
    gles_swap();
    gg_fps_tick(&gg);
    bool alive = gles_alive();
    struct gles_stats after;
    gles_get_stats(&after);
    r->gpu_errors += (after.pipe_errors - before.pipe_errors) + (after.gpu_errors - before.gpu_errors);
    r->frames++;
    r->us += gg_us() - t0;
    if (check && gles_frame_pixels())
        check_frame(scene, gles_frame_pixels(), r);
    return alive;
}

static bool write_report(void)
{
    static char extra[2048];
    int n = rb->snprintf(extra, sizeof(extra), "gles_init_rc=%d\nasm_match=%d\n", gles_rc, asm_match ? 1 : 0);
    struct gles_stats st;
    gles_get_stats(&st);
    n += rb->snprintf(extra + n, sizeof(extra) - n,
        "gl_draws=%lu\ngl_prims=%lu\ngl_verts=%lu\ngl_state_packets=%lu\ngl_const_vec4=%lu\ngl_prog_slots=%lu\n"
        "gl_range_words=%lu\ngl_first_error=0x%lx\n",
        UL(st.draws), UL(st.prims), UL(st.verts), UL(st.state_packets), UL(st.const_vec4),
        UL(st.prog_slots), UL(st.range_words), UL(st.first_error));
    int ok = 0;
    for (int s = 0; s < NSCENES && n < (int)sizeof(extra) - 160; s++) {
        struct scene_result *r = &res[s];
        uint32_t fr = r->frames ? r->frames : 1;
        n += rb->snprintf(extra + n, sizeof(extra) - n,
            "scene%d=%s ok=%d frames=%lu frame_us=%lu fps_x100=%lu gl_error=0x%lx gpu_errors=%lu drawn=%lu colors=%lu centre=%06lx\n",
            s, scene_names[s], r->ok ? 1 : 0, UL(r->frames), UL(r->us / fr),
            UL(r->us ? (uint32_t)((uint64_t)r->frames * 100000000u / r->us) : 0), UL(r->gl_error),
            UL(r->gpu_errors), UL(r->drawn), UL(r->colors), UL(r->check));
        ok += r->ok;
    }
    rb->snprintf(extra + n, sizeof(extra) - n,
        "scenes_ok=%d\nlcd_rows_avg=%lu\nlcd_rows_total=%lu\nlcd_displays=%lu\n", ok,
        UL(st.displays ? st.display_rows / st.displays : 0), UL(st.display_rows), UL(st.displays));
    /* the gpu_common report under the GL demo's name, the scene lines appended */
    rb->mkdir(BENCH_DIR);
    sync_report();
    if (!gg_write_report(&gg, "gles-demo", NULL))
        return false;
    int fd = rb->open(BENCH_DIR "/gpu-gles-demo.txt", O_WRONLY | O_APPEND);
    if (fd < 0)
        return false;
    int len = (int)rb->strlen(extra);
    bool ok_w = rb->write(fd, extra, len) == len;
    rb->close(fd);
    rb->remove(BENCH_DIR "/gles-demo.txt");
    return ok_w && rb->rename(BENCH_DIR "/gpu-gles-demo.txt", BENCH_DIR "/gles-demo.txt") == 0;
}

static bool report_ok;

static void run_bench(uint32_t frames)
{
    memset(res, 0, sizeof(res));
    gg.bench = true;
    gg_quit = false;
    for (int s = 0; s < NSCENES && gg.use_gpu && !gg_quit; s++) {
        uint32_t n = frames ? frames : 1;
        for (uint32_t f = 0; f < n + 1 && gg.use_gpu; f++)  /* +1: the last frame is checked after its wait */
            if (gg_bench_quit() || !run_scene_frame(s, (int)f * 4, &res[s], f + 1 >= n))
                break;
    }
    gg.bench = false;
    gg.last_us = gg_us();
    report_ok = write_report();
}

static void message(const char *l1, const char *l2)
{
    rb->lcd_set_background(LCD_BLACK);
    rb->lcd_clear_display();
    rb->lcd_set_foreground(LCD_WHITE);
    rb->lcd_putsxy(4, 4, "OpenGL ES demo");
    rb->lcd_putsxy(4, 24, l1);
    if (l2)
        rb->lcd_putsxy(4, 40, l2);
    rb->lcd_putsxy(4, 64, "Select: play");
    rb->lcd_putsxy(4, 80, "Play:   benchmark");
    rb->lcd_putsxy(4, 96, "Menu:   quit");
    rb->lcd_putsxy(4, 120, "In play: Select = next scene,");
    rb->lcd_putsxy(4, 136, "Menu = back to this screen");
    rb->lcd_update();
}

/* the scenes until Menu; Select steps to the next scene */
static void play(void)
{
    int scene = 0, f = 0;
    gles_display_all();
    for (;;) {
        struct gg_input in;
        gg_read_input(&in);
        if (in.menu)
            return;
        if (in.select) {
            scene = (scene + 1) % NSCENES;
            f = 0;
        }
        if (!run_scene_frame(scene, f++, &res[scene], false))
            return;
        gg_pace(&gg);
    }
}

enum plugin_status plugin_start(const void *param)
{
    (void)param;
    gg_sin_init();
    gg_load_cfg("gles_demo", &cfg);
    gg_rng = 0x6c35e7a1u;
    memset(&gg, 0, sizeof(gg));
    rb->strlcpy(gg.name, "gles_demo", sizeof(gg.name));
    gg.gpu = rb->nano5g_gpu;
    gg.init_rc = N5GPU_E_NODEV;
    if (!cfg.force_cpu) {
        gles_rc = gles_rockbox_open();
        gg.init_rc = gles_rc;
        gg.use_gpu = gles_rc == 0;
        gles_set_overlay(overlay_draw, NULL);
    }
    if (gg.use_gpu) {
        if (gles_rc == 0) {
            make_textures();
            make_cube();
            make_torus();
            make_grid();
            make_program();
            glGetError();
        }
    }
    if (cfg.autobench) {
        run_bench((uint32_t)cfg.frames);
        gles_close();
        return PLUGIN_OK;
    }
    if (!gg.use_gpu) {
        char l2[40];
        rb->snprintf(l2, sizeof(l2), "GPU rc %d, GL rc %d", gg.init_rc, gles_rc);
        message("no 3-D GPU path", l2);
        rb->button_get(true);
        write_report();
        gles_close();
        return PLUGIN_OK;
    }
    char status[48] = "renderer: GPU";
    for (;;) {
        message(status, NULL);
        long b = rb->button_get(true);
        if (b == BUTTON_MENU)
            break;
        if (b == BUTTON_PLAY) {
            gles_display_all();
            run_bench((uint32_t)cfg.frames);
            rb->snprintf(status, sizeof(status), "%s: /Benchmarks/gles-demo.txt",
                         report_ok ? "report saved" : "report FAILED");
        } else if (b == BUTTON_SELECT) {
            play();
        }
    }
    gles_close();
    return PLUGIN_OK;
}
