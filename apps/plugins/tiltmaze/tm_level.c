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

#include "tm_json.h"
#include "tm_level.h"

#define L_MAXLAYERS 4
#define L_MAXOBJ    12
#define L_MAXPROP   10
#define L_NAME      16

struct l_obj
{
    char name[L_NAME], cls[L_NAME];
    int32_t x, y, w, h;
    int used;
};

struct l_prop
{
    char name[L_NAME];
    char str[24];
    int32_t fixed;
    int isstr;
    int used;
};

/* parser state; kept in one static block so the loader allocates nothing */
static struct
{
    struct tm_level *lv;
    uint8_t data[L_MAXLAYERS][TM_MAX_TILES];
    int data_n[L_MAXLAYERS];
    char ltype[L_MAXLAYERS][L_NAME];
    char lname[L_MAXLAYERS][L_NAME];
    int lw[L_MAXLAYERS], lh[L_MAXLAYERS];
    struct l_obj obj[L_MAXLAYERS][L_MAXOBJ];
    struct l_prop prop[L_MAXPROP];
    int map_w, map_h, tw, th;
    int32_t firstgid;
    int have_w, have_h;
    int bad_gid;
    int infinite;
    int bad_orient;
} S;

static const char *msg_text;

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static int starts(const char *s, const char *pre, const char **rest)
{
    while (*pre) { if (*s++ != *pre++) return 0; }
    *rest = s;
    return 1;
}

static void copy(char *dst, int size, const char *src)
{
    int i = 0;
    while (src[i] && i < size - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
}

/* read a non-negative decimal at *p and advance; -1 if none */
static int take_index(const char **p)
{
    int v = 0, n = 0;
    while (**p >= '0' && **p <= '9') { v = v * 10 + (**p - '0'); (*p)++; n++; if (v > 9999) break; }
    return n ? v : -1;
}

static int on_value(void *ctx, const char *path, const struct tmj_value *v,
                    const char **msg)
{
    const char *r, *q;
    int li, oi, pi;
    (void)ctx;

    if (streq(path, "width"))  { S.map_w = v->ival; S.have_w = 1; return 0; }
    if (streq(path, "height")) { S.map_h = v->ival; S.have_h = 1; return 0; }
    if (streq(path, "tilewidth"))  { S.tw = v->ival; return 0; }
    if (streq(path, "tileheight")) { S.th = v->ival; return 0; }
    if (streq(path, "infinite")) { S.infinite = v->boolean; return 0; }
    if (streq(path, "orientation"))
    {
        if (v->type == TMJ_STR && !streq(v->str, "orthogonal")) S.bad_orient = 1;
        return 0;
    }
    if (streq(path, "tilesets.0.firstgid")) { S.firstgid = v->ival; return 0; }

    if (starts(path, "properties.", &r))
    {
        pi = take_index(&r);
        if (pi < 0 || pi >= L_MAXPROP || *r++ != '.') return 0;
        S.prop[pi].used = 1;
        if (streq(r, "name") && v->type == TMJ_STR) copy(S.prop[pi].name, L_NAME, v->str);
        else if (streq(r, "value"))
        {
            if (v->type == TMJ_STR) { copy(S.prop[pi].str, sizeof S.prop[pi].str, v->str); S.prop[pi].isstr = 1; }
            else { S.prop[pi].fixed = v->fixed; S.prop[pi].isstr = 0; }
        }
        return 0;
    }

    if (!starts(path, "layers.", &r)) return 0;
    li = take_index(&r);
    if (li < 0 || *r++ != '.') return 0;
    if (li >= L_MAXLAYERS)
    {
        *msg = "too many layers (4 at most)";
        return 1;
    }
    if (streq(r, "type") && v->type == TMJ_STR) { copy(S.ltype[li], L_NAME, v->str); return 0; }
    if (streq(r, "name") && v->type == TMJ_STR) { copy(S.lname[li], L_NAME, v->str); return 0; }
    if (streq(r, "width"))  { S.lw[li] = v->ival; return 0; }
    if (streq(r, "height")) { S.lh[li] = v->ival; return 0; }
    if (starts(r, "data.", &q))
    {
        int k = take_index(&q);
        if (k < 0 || *q) return 0;
        if (v->type != TMJ_NUM || !v->is_int)
        {
            *msg = "tile layer data must hold integers (no compression or encoding)";
            return 1;
        }
        if (k >= TM_MAX_TILES)
        {
            *msg = "tile layer larger than 32x32";
            return 1;
        }
        if (v->ival < 0 || v->ival > 255) S.bad_gid = 1;
        S.data[li][k] = (uint8_t)(v->ival < 0 || v->ival > 255 ? 255 : v->ival);
        if (k + 1 > S.data_n[li]) S.data_n[li] = k + 1;
        return 0;
    }
    if (starts(r, "data", &q) && !*q)
    {
        *msg = "tile layer data must be an array of numbers";
        return 1;
    }
    if (starts(r, "objects.", &q))
    {
        oi = take_index(&q);
        if (oi < 0 || *q++ != '.') return 0;
        if (oi >= L_MAXOBJ)
        {
            *msg = "too many objects in a layer (12 at most)";
            return 1;
        }
        S.obj[li][oi].used = 1;
        if (streq(q, "name") && v->type == TMJ_STR) copy(S.obj[li][oi].name, L_NAME, v->str);
        else if ((streq(q, "class") || streq(q, "type")) && v->type == TMJ_STR)
            copy(S.obj[li][oi].cls, L_NAME, v->str);
        else if (streq(q, "x")) S.obj[li][oi].x = v->fixed;
        else if (streq(q, "y")) S.obj[li][oi].y = v->fixed;
        else if (streq(q, "width")) S.obj[li][oi].w = v->fixed;
        else if (streq(q, "height")) S.obj[li][oi].h = v->fixed;
    }
    return 0;
}

static int set_err(char *err, int errsz, const char *text)
{
    copy(err, errsz, text);
    return -1;
}

static const struct l_obj *find_obj(const char *kind)
{
    int l, o;
    for (l = 0; l < L_MAXLAYERS; l++)
        for (o = 0; o < L_MAXOBJ; o++)
            if (S.obj[l][o].used &&
                (streq(S.obj[l][o].cls, kind) || streq(S.obj[l][o].name, kind)))
                return &S.obj[l][o];
    return 0;
}

static int32_t clamp_fixed(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

int tm_level_parse(struct tm_level *lv, const char *buf, int len,
                   char *err, int errsz)
{
    int i, layer = -1, n;
    const struct l_obj *st, *go;
    char *p = (char *)&S;
    unsigned k;

    for (k = 0; k < sizeof S; k++) p[k] = 0;
    S.firstgid = 1;
    S.lv = lv;
    if (tmj_parse(buf, len, on_value, 0, err, errsz) < 0)
        return -1;
    if (S.infinite) return set_err(err, errsz, "infinite maps are not supported");
    if (S.bad_orient) return set_err(err, errsz, "only orthogonal maps are supported");
    if (!S.have_w || !S.have_h) return set_err(err, errsz, "map width/height missing");
    if (S.map_w < 3 || S.map_h < 3 || S.map_w > TM_MAX_W || S.map_h > TM_MAX_H)
        return set_err(err, errsz, "map size must be 3..32 tiles each way");
    if (S.tw <= 0 || S.tw != S.th || S.tw > 64)
        return set_err(err, errsz, "tiles must be square, at most 64 px");
    if (S.map_w * S.tw > 240 || S.map_h * S.tw > 336)
        return set_err(err, errsz, "map does not fit the 240x336 play area");

    for (i = 0; i < L_MAXLAYERS; i++)
    {
        if (streq(S.ltype[i], "tilelayer") && (layer < 0 || streq(S.lname[i], "maze")))
            layer = i;
    }
    if (layer < 0) return set_err(err, errsz, "no tile layer found");
    n = S.map_w * S.map_h;
    if (S.data_n[layer] != n)
        return set_err(err, errsz, "tile layer size differs from width*height");
    if (S.bad_gid) return set_err(err, errsz, "tile id out of range or flipped tile");

    lv->w = S.map_w; lv->h = S.map_h; lv->tile = S.tw;
    for (i = 0; i < n; i++)
    {
        int g = S.data[layer][i];
        int id = g == 0 ? 0 : g - S.firstgid;
        if (id < 0 || id >= TM_TILE_COUNT || id == 3)
            return set_err(err, errsz, "unknown tile id in the tile layer");
        lv->cell[i] = (uint8_t)id;
    }
    /* the play area must be closed: border tiles are walls (the engine also
     * treats everything outside as wall) */
    st = find_obj("start");
    go = find_obj("goal");
    if (!st) return set_err(err, errsz, "object 'start' missing");
    if (!go) return set_err(err, errsz, "object 'goal' missing");
    {
        const struct l_obj *o[2];
        int32_t *dx[2], *dy[2];
        int j;
        o[0] = st; o[1] = go;
        dx[0] = &lv->start_x; dy[0] = &lv->start_y;
        dx[1] = &lv->goal_x;  dy[1] = &lv->goal_y;
        for (j = 0; j < 2; j++)
        {
            int32_t x = o[j]->x + o[j]->w / 2, y = o[j]->y + o[j]->h / 2;
            int tx = (x >> 16) / lv->tile, ty = (y >> 16) / lv->tile;
            if (x < 0 || y < 0 || tx >= lv->w || ty >= lv->h)
                return set_err(err, errsz, j ? "goal lies outside the map" : "start lies outside the map");
            if (lv->cell[ty * lv->w + tx] == TM_WALL)
                return set_err(err, errsz, j ? "goal lies inside a wall" : "start lies inside a wall");
            *dx[j] = x; *dy[j] = y;
        }
    }
    lv->friction = 63570;          /* 0.97 */
    lv->gravity = 700;
    lv->time_limit = 0;
    lv->hole_r = TM_HOLE_CAPTURE_DEFAULT << 16;
    lv->title[0] = 0;
    for (i = 0; i < L_MAXPROP; i++)
    {
        const struct l_prop *pr = &S.prop[i];
        if (!pr->used) continue;
        if (streq(pr->name, "friction") && !pr->isstr)
            lv->friction = clamp_fixed(pr->fixed, 55000, 65500);
        else if (streq(pr->name, "gravity") && !pr->isstr)
            lv->gravity = (int)clamp_fixed(pr->fixed >> 16, 100, 2000);
        else if (streq(pr->name, "time_limit") && !pr->isstr)
            lv->time_limit = (int)clamp_fixed(pr->fixed >> 16, 0, 3600);
        else if (streq(pr->name, "title") && pr->isstr)
            copy(lv->title, sizeof lv->title, pr->str);
        else if (streq(pr->name, "hole_capture") && !pr->isstr)
            lv->hole_r = clamp_fixed(pr->fixed, 3 << 16, TM_HOLE_CAPTURE_MAX << 16);
    }
    /* the physics looks for holes in the 3x3 tiles around the ball */
    if (lv->hole_r > lv->tile << 16) lv->hole_r = lv->tile << 16;
    msg_text = 0;
    (void)msg_text;
    return 0;
}
