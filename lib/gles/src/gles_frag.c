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
 * The pixel stage: the fragment record (struct gles_frag) and the words built from it.
 *
 * State word 0 and 1 follow the OS state builder, bit for bit:
 *   blend off            0x22000000 (blend on with ONE/ZERO)
 *   blend on             0x02000000 | src << 29 | dst << 26 (codes of the OS glBlendFunc,
 *                        ZERO 0, ONE 1, DST_COLOR / SRC_COLOR 2, ONE_MINUS_
 *                        3, SRC_ALPHA 4, ONE_MINUS_SRC_ALPHA 5, DST_ALPHA 6, ONE_MINUS_DST_ALPHA
 *                        7; SRC_ALPHA_SATURATE = bit 5); ONE/ZERO adds nothing, ZERO/ONE sets
 *                        bit 8 (colour write off), anything else bit 13 (frame buffer read)
 *   logic op on          0x40000000 | (op - GL_CLEAR) << 26; COPY nothing more, NOOP bit 8,
 *                        others bit 13
 *   depth test           (func - GL_NEVER) << 9 | (mask ? 0 : 0x80); off: 0xe80
 *   colour mask          partial: bit 14; none written: bit 8 (the per-channel bits go to
 *                        texture word 0 bits 8:5, see below)
 *   alpha test           word 1 = (func - GL_NEVER) << 29 | ref8 << 21 and bit 14; a test that
 *                        always passes is dropped, one that never passes sets bits 7 and 8
 *   fog                  bits 24 and 23 together (factor from o2.w, colour register +0x63c)
 *   shading              bit 22 smooth, bit 21 always (initial 0x600000)
 *   texture units        bits 19:17 the unit count, bit 16 with two units
 * Texture block: word 0 wrap S/T (31:30, 29:28: 0 repeat, 2 clamp), log2
 * sizes - 3 (27:24, 23:20), format (17:14), mip field 0xb (12:9), colour mask (8:5); word 1
 * device address >> 7, bit 31 linear; word 2 the environment word of the OS table
 * (indexed by unit, format class and mode).
 *
 * Channel order: this library packs colours so that red lands in the frame-buffer byte 0
 * (the R lane of the 0x14 format as gpu present() reads it). The OS packs them the other way
 * round (its byte 0 is blue), so the OS's per-channel bits are mapped by lane: the lane of
 * byte n is masked by bit 5 + n (device), i.e. red bit 5, green 6, blue 7, alpha 8.
 ****************************************************************************/
#include "gles_internal.h"

#define C gles_c

/* environment words: [unit][class A, L, LA, RGB, RGBA][MODULATE, DECAL, BLEND, REPLACE, ADD]
 * (class from the texture format, mode index from the OS glTexEnv). Device: only
 * unit 0 RGB MODULATE (0x86086610) has drawn. */
static const uint32_t env_words[2][5][5] = {
    { { 0xc6084610, 0xc6087610, 0xc6084610, 0xc6087610, 0xc6084610 },
      { 0x86086610, 0xd6086610, 0x84e06610, 0xd6086610, 0xc6806610 },
      { 0x86084610, 0xd6086610, 0x84e04610, 0xd6087610, 0xc6804610 },
      { 0x86086610, 0xd6086610, 0x84e06610, 0xd6086610, 0xc6806610 },
      { 0x86084610, 0xb1846610, 0x84e04610, 0xd6087610, 0xc6804610 } },
    { { 0xce084e10, 0xce087610, 0xce084e10, 0xce087610, 0xce084e10 },
      { 0x8e086e10, 0xd6086e10, 0x8ce06e10, 0xd6086e10, 0xce806e10 },
      { 0x8e084e10, 0xd6086e10, 0x8ce04e10, 0xd6087610, 0xce804e10 },
      { 0x8e086e10, 0xd6086e10, 0x8ce06e10, 0xd6086e10, 0xce806e10 },
      { 0x8e084e10, 0xb3846e10, 0x8ce04e10, 0xd6087610, 0xce804e10 } },
};

/* the OS's colour-mask-only texture block (no texture unit, partial colour mask):
 * word 0 0xa0015600 | mask, word 2 the RGB MODULATE word */
#define MASK_ONLY_W0  0xa0015600u
#define MASK_ONLY_ENV 0x86086610u

void gles_frag_init(struct gles_frag *f)
{
    gles_memset(f, 0, sizeof(*f));
    for (int u = 0; u < 2; u++)
        f->unit[u].env_mode = GL_MODULATE;
    f->alpha_func = GL_ALWAYS;
    f->blend_src = GL_ONE;
    f->blend_dst = GL_ZERO;
    f->logic_opcode = GL_COPY;
    f->depth_func = GL_LESS;
    f->depth_mask = true;
    f->color_mask[0] = f->color_mask[1] = f->color_mask[2] = f->color_mask[3] = true;
    f->smooth = true;
}

static uint32_t src_code(GLenum f)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_DST_COLOR: return 2;
    case GL_ONE_MINUS_DST_COLOR: return 3;
    case GL_SRC_ALPHA: return 4;
    case GL_ONE_MINUS_SRC_ALPHA: return 5;
    case GL_DST_ALPHA: return 6;
    case GL_ONE_MINUS_DST_ALPHA: return 7;
    }
    return 0;                                   /* GL_SRC_ALPHA_SATURATE: field 0, bit 5 */
}

static uint32_t dst_code(GLenum f)
{
    switch (f) {
    case GL_ZERO: return 0;
    case GL_ONE: return 1;
    case GL_SRC_COLOR: return 2;
    case GL_ONE_MINUS_SRC_COLOR: return 3;
    case GL_SRC_ALPHA: return 4;
    case GL_ONE_MINUS_SRC_ALPHA: return 5;
    case GL_DST_ALPHA: return 6;
    case GL_ONE_MINUS_DST_ALPHA: return 7;
    }
    return 0;
}

static uint32_t mask_bits(const struct gles_frag *f)
{
    uint32_t m = 0;
    for (int ch = 0; ch < 4; ch++)
        if (!f->color_mask[ch])
            m |= 0x20u << ch;
    return m;
}

static int env_index(GLenum mode)
{
    switch (mode) {
    case GL_DECAL: return 1;
    case GL_BLEND: return 2;
    case GL_REPLACE: return 3;
    case GL_ADD: return 4;
    }
    return 0;
}

/* GL_BLEND environment colour into state word 1 bits 20:0 as the OS packs it
 * (A6 << 15 | c5 << 10 | c5 << 5 | c5), lanes in this library's order */
static uint32_t env_color(const GLfloat *c)
{
    uint32_t r = (uint32_t)(gles_clampf(c[0], 0, 1) * 31.5f), g = (uint32_t)(gles_clampf(c[1], 0, 1) * 31.5f);
    uint32_t b = (uint32_t)(gles_clampf(c[2], 0, 1) * 31.5f), a = (uint32_t)(gles_clampf(c[3], 0, 1) * 63.5f);
    return a << 15 | b << 10 | g << 5 | r;
}

/* GL unit u into hardware unit hu (the units the core samples are counted from 0) */
static void tex_block(const struct gles_frag *f, int u, int hu, uint32_t cmask, uint32_t w[3], uint32_t *combiner)
{
    struct gles_tex *t = gles_tex_get(f->unit[u].tex);
    uint32_t ws = t->wrap_s == GL_CLAMP_TO_EDGE ? 2 : 0, wt = t->wrap_t == GL_CLAMP_TO_EDGE ? 2 : 0;
    uint32_t fmt = 6;                           /* ARGB8888 (device-drawn) */
    w[0] = ws << 30 | wt << 28 | (uint32_t)(t->lw - 3) << 24 | (uint32_t)(t->lh - 3) << 20 |
           fmt << 14 | 0xbu << 9 | cmask;
    bool linear = t->mag_filter == GL_LINEAR;
    w[1] = (t->dev >> 7) | (linear ? 0x80000000u : 0);
    int mode = env_index(f->unit[u].env_mode);
    w[2] = env_words[hu][t->cls][mode];
    if (mode == 2 && t->cls != 0)
        *combiner = env_color(f->unit[u].env_color);
}

bool gles_unit_ready(const struct gles_frag *f, int u)
{
    if (!f->unit[u].enabled || !f->unit[u].tex)
        return false;
    struct gles_tex *t = gles_tex_get(f->unit[u].tex);
    return t && t->defined && t->block >= 0;
}

void gles_frag_build(const struct gles_frag *f, struct gles_gpu_state *hw, uint32_t *changed)
{
    uint32_t w0 = 0x200000u | (f->smooth ? 0x400000u : 0), fbread = 0, w1;
    if (f->logic_op) {
        uint32_t op = f->logic_opcode - GL_CLEAR;
        w0 |= 0x40000000u | op << 26;
        if (op == 5)                            /* NOOP */
            w0 |= 0x100;
        else if (op != 3)                       /* not COPY */
            fbread = 0x2000;
    } else if (f->blend) {
        uint32_t factors = src_code(f->blend_src) << 29 | dst_code(f->blend_dst) << 26 |
                           (f->blend_src == GL_SRC_ALPHA_SATURATE ? 0x20u : 0);
        w0 |= 0x2000000u | factors;
        if (factors == 0x4000000u)              /* ZERO, ONE */
            w0 |= 0x100;
        else if (factors != 0x20000000u)        /* not ONE, ZERO */
            fbread = 0x2000;
    } else {
        w0 |= 0x22000000u;
    }
    if (f->fog)
        w0 |= 0x1800000u;                       /* both bits: either alone does nothing */
    uint32_t cmask = mask_bits(f);
    if (cmask) {
        fbread = 0x4000;
        if (cmask == 0x1e0u) {
            w0 |= 0x100;
            fbread = 0;
        }
    }
    w0 |= f->depth_test ? ((uint32_t)(f->depth_func - GL_NEVER) << 9 | (f->depth_mask ? 0 : 0x80u)) : 0xe80u;
    w1 = 0xe0000000u;
    if (f->alpha_test) {
        uint32_t ref = (uint32_t)(gles_clampf(f->alpha_ref, 0, 1) * 255.0f + 0.5f);
        uint32_t a = (uint32_t)(f->alpha_func - GL_NEVER) << 29 | ref << 21;
        /* always passes: ALWAYS, GEQUAL 0, LEQUAL 255 */
        if ((a & 0xe0000000u) != 0xe0000000u && a != 0xc0000000u && a != 0x7fe00000u) {
            /* never passes: NEVER, GREATER 255, LESS 0 */
            if ((a & 0xe0000000u) == 0 || a == 0x9fe00000u || a == 0x20000000u) {
                w0 |= 0x180;
            } else {
                w0 &= ~0x100u;
                fbread = 0x4000;
                w1 = a;
            }
        }
    }
    if (fbread == 0x2000 && ((w0 & 0x1ffu) >> 7) == 3)
        fbread = 0;
    w0 |= fbread;

    /* texture units */
    uint32_t tex0[3], tex1[3], combiner = 0;
    int units = 0;
    gles_memcpy(tex0, hw->tex0, sizeof(tex0));
    gles_memcpy(tex1, hw->tex1, sizeof(tex1));
    for (int u = 0; u < 2; u++) {
        if (!gles_unit_ready(f, u))
            continue;
        uint32_t *w = units == 0 ? tex0 : tex1;
        tex_block(f, u, units, cmask, w, &combiner);
        units++;
    }
    if (!units && cmask && cmask != 0x1e0u) {
        /* a partial colour mask without a texture: the OS's mask-only block */
        tex0[0] = MASK_ONLY_W0 | cmask;
        tex0[1] = 0;
        tex0[2] = MASK_ONLY_ENV;
        units = 1;
    }
    w0 |= (uint32_t)units << 17 | (units == 2 ? 0x10000u : 0);
    w1 |= combiner;

    uint32_t ch = 0;
    if (hw->word0 != w0) { hw->word0 = w0; ch |= GLES_GPU_SB_WORD0; }
    if (hw->word1 != w1) { hw->word1 = w1; ch |= GLES_GPU_SB_WORD1; }
    if (units >= 1 && gles_memcmp(hw->tex0, tex0, sizeof(tex0))) { gles_memcpy(hw->tex0, tex0, sizeof(tex0)); ch |= GLES_GPU_SB_TEX0; }
    if (units >= 2 && gles_memcmp(hw->tex1, tex1, sizeof(tex1))) { gles_memcpy(hw->tex1, tex1, sizeof(tex1)); ch |= GLES_GPU_SB_TEX1; }
    *changed |= ch;
}

/* ---- GL entry points of the pixel stage ---- */
void glBlendFunc(GLenum s, GLenum d)
{
    bool sok = s == GL_ZERO || s == GL_ONE || (s >= GL_SRC_ALPHA && s <= GL_SRC_ALPHA_SATURATE);
    bool dok = d == GL_ZERO || d == GL_ONE || (d >= GL_SRC_COLOR && d <= GL_ONE_MINUS_DST_ALPHA);
    if (s == GL_SRC_COLOR || s == GL_ONE_MINUS_SRC_COLOR)
        sok = false;
    if (!sok || !dok) { gles_error(GL_INVALID_ENUM); return; }
    C.frag.blend_src = s;
    C.frag.blend_dst = d;
    C.dirty |= D_WORDS;
}

void glAlphaFunc(GLenum func, GLclampf ref)
{
    if (func < GL_NEVER || func > GL_ALWAYS) { gles_error(GL_INVALID_ENUM); return; }
    C.frag.alpha_func = func;
    C.frag.alpha_ref = gles_clampf(ref, 0, 1);
    C.dirty |= D_WORDS;
}
void glAlphaFuncx(GLenum func, GLclampx ref) { glAlphaFunc(func, gles_x2f(ref)); }

void glDepthFunc(GLenum func)
{
    if (func < GL_NEVER || func > GL_ALWAYS) { gles_error(GL_INVALID_ENUM); return; }
    C.frag.depth_func = func;
    C.dirty |= D_WORDS;
}

void glDepthMask(GLboolean flag)
{
    C.frag.depth_mask = flag != GL_FALSE;
    C.dirty |= D_WORDS;
}

void glColorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a)
{
    C.frag.color_mask[0] = r != GL_FALSE;
    C.frag.color_mask[1] = g != GL_FALSE;
    C.frag.color_mask[2] = b != GL_FALSE;
    C.frag.color_mask[3] = a != GL_FALSE;
    C.dirty |= D_WORDS | D_TEX;
}

void glLogicOp(GLenum op)
{
    if (op < GL_CLEAR || op > GL_SET) { gles_error(GL_INVALID_ENUM); return; }
    C.frag.logic_opcode = op;
    C.dirty |= D_WORDS;
}
