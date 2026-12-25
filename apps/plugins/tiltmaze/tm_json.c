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

#define TMJ_MAX_DEPTH 14
#define TMJ_PATH_MAX  96
#define TMJ_STR_MAX   48

struct tmj
{
    const char *p, *end, *start;
    tmj_cb cb;
    void *ctx;
    char *err;
    int errsz;
    int depth;
    int plen;                     /* current path length */
    int plen_at[TMJ_MAX_DEPTH + 1];
    int index[TMJ_MAX_DEPTH + 1]; /* running array index per depth */
    char path[TMJ_PATH_MAX];
    char str[TMJ_STR_MAX];
};

static void put_text(char *dst, int size, const char *s)
{
    int i = 0;
    while (s[i] && i < size - 1) { dst[i] = s[i]; i++; }
    dst[i] = 0;
}

static int put_num(char *dst, int size, int v)
{
    char t[12];
    int n = 0, i = 0;
    if (v == 0) t[n++] = '0';
    while (v > 0) { t[n++] = '0' + v % 10; v /= 10; }
    while (n && i < size - 1) dst[i++] = t[--n];
    dst[i] = 0;
    return i;
}

static int fail(struct tmj *j, const char *text)
{
    int line = 1, col = 1;
    const char *q;
    int n;
    if (j->err && j->errsz > 0)
    {
        for (q = j->start; q < j->p && q < j->end; q++)
        {
            if (*q == '\n') { line++; col = 1; } else col++;
        }
        n = 0;
        j->err[0] = 0;
        put_text(j->err, j->errsz, "line ");
        n = 5;
        n += put_num(j->err + n, j->errsz - n, line);
        if (n < j->errsz - 1) put_text(j->err + n, j->errsz - n, " col ");
        n += 5;
        if (n < j->errsz) n += put_num(j->err + n, j->errsz - n, col);
        if (n < j->errsz - 1) put_text(j->err + n, j->errsz - n, ": ");
        n += 2;
        if (n < j->errsz) put_text(j->err + n, j->errsz - n, text);
    }
    return -1;
}

static void skip_ws(struct tmj *j)
{
    while (j->p < j->end &&
           (*j->p == ' ' || *j->p == '\t' || *j->p == '\n' || *j->p == '\r'))
        j->p++;
}

static int emit(struct tmj *j, const struct tmj_value *v)
{
    const char *msg = 0;
    if (j->cb && j->cb(j->ctx, j->path, v, &msg))
        return fail(j, msg ? msg : "stopped by the loader");
    return 0;
}

/* Path handling: push appends ".key" (or "key" at the root); pop restores. */
static void path_push(struct tmj *j, const char *seg, int num)
{
    int n = j->plen;
    char tmp[12];
    if (n && n < TMJ_PATH_MAX - 1) j->path[n++] = '.';
    if (seg)
    {
        while (*seg && n < TMJ_PATH_MAX - 1) j->path[n++] = *seg++;
    }
    else
    {
        const char *t;
        put_num(tmp, sizeof tmp, num);
        for (t = tmp; *t && n < TMJ_PATH_MAX - 1; t++) j->path[n++] = *t;
    }
    j->path[n] = 0;
    j->plen = n;
}

static void path_pop(struct tmj *j, int to)
{
    j->plen = to;
    j->path[to] = 0;
}

static int parse_string(struct tmj *j, char *out, int outsz)
{
    int n = 0;
    j->p++; /* opening quote */
    for (;;)
    {
        char c;
        if (j->p >= j->end) return fail(j, "unterminated string");
        c = *j->p++;
        if (c == '"') break;
        if ((unsigned char)c < 0x20) return fail(j, "control character in string");
        if (c == '\\')
        {
            if (j->p >= j->end) return fail(j, "unterminated string");
            c = *j->p++;
            switch (c)
            {
            case '"': case '\\': case '/': break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'u':
            {
                int k, code = 0;
                for (k = 0; k < 4; k++)
                {
                    char h;
                    if (j->p >= j->end) return fail(j, "bad \\u escape");
                    h = *j->p++;
                    if (h >= '0' && h <= '9') code = code * 16 + h - '0';
                    else if (h >= 'a' && h <= 'f') code = code * 16 + h - 'a' + 10;
                    else if (h >= 'A' && h <= 'F') code = code * 16 + h - 'A' + 10;
                    else return fail(j, "bad \\u escape");
                }
                c = code < 0x80 && code ? (char)code : '?';
                break;
            }
            default:
                return fail(j, "bad escape in string");
            }
        }
        if (out && n < outsz - 1) out[n++] = c;
    }
    if (out) out[n] = 0;
    return 0;
}

static int parse_number(struct tmj *j, struct tmj_value *v)
{
    int neg = 0, digits = 0, fracd = 0, exp = 0, expneg = 0;
    int64_t mant = 0;          /* all digits, up to 18 */
    int scale = 0;             /* power of ten the mantissa carries */
    int sawdot = 0, sawexp = 0;
    int64_t fixed, ipart;
    int k;

    if (j->p < j->end && *j->p == '-') { neg = 1; j->p++; }
    if (j->p >= j->end || *j->p < '0' || *j->p > '9')
        return fail(j, "invalid number");
    if (*j->p == '0' && j->p + 1 < j->end && j->p[1] >= '0' && j->p[1] <= '9')
        return fail(j, "number with a leading zero");
    while (j->p < j->end && *j->p >= '0' && *j->p <= '9')
    {
        if (digits < 18) { mant = mant * 10 + (*j->p - '0'); digits++; }
        else scale++;
        j->p++;
    }
    if (j->p < j->end && *j->p == '.')
    {
        sawdot = 1;
        j->p++;
        if (j->p >= j->end || *j->p < '0' || *j->p > '9')
            return fail(j, "digit expected after '.'");
        while (j->p < j->end && *j->p >= '0' && *j->p <= '9')
        {
            if (digits < 18) { mant = mant * 10 + (*j->p - '0'); digits++; fracd++; }
            j->p++;
        }
    }
    if (j->p < j->end && (*j->p == 'e' || *j->p == 'E'))
    {
        sawexp = 1;
        j->p++;
        if (j->p < j->end && (*j->p == '+' || *j->p == '-'))
            expneg = *j->p++ == '-';
        if (j->p >= j->end || *j->p < '0' || *j->p > '9')
            return fail(j, "digit expected in exponent");
        while (j->p < j->end && *j->p >= '0' && *j->p <= '9')
        {
            if (exp < 100) exp = exp * 10 + (*j->p - '0');
            j->p++;
        }
    }
    scale += (expneg ? -exp : exp) - fracd;

    /* value = mant * 10^scale; fixed = value * 65536, ipart = trunc(value) */
    ipart = mant;
    fixed = mant;
    if (mant == 0) { scale = 0; }
    if (scale >= 0)
    {
        for (k = 0; k < scale; k++)
        {
            if (ipart > (int64_t)1 << 40) { ipart = (int64_t)1 << 40; break; }
            ipart *= 10;
        }
        fixed = ipart > 32767 ? (int64_t)32767 << 16 : ipart << 16;
        if (ipart > 32767) fixed = (int64_t)0x7fffffff;
    }
    else
    {
        int64_t whole = mant, den = 1;
        for (k = 0; k < -scale && k < 18; k++) den *= 10;
        if (-scale > 18) { whole = 0; den = 1; }
        ipart = whole / den;
        fixed = (whole << 16) / den;      /* whole < 10^18 would overflow */
    }
    if (ipart > ((int64_t)1 << 30)) ipart = (int64_t)1 << 30;
    if (fixed > 0x7fffffff) fixed = 0x7fffffff;
    v->type = TMJ_NUM;
    v->is_int = !sawdot && !sawexp;
    v->ival = (int32_t)(neg ? -ipart : ipart);
    v->fixed = (int32_t)(neg ? -fixed : fixed);
    v->str = 0;
    return 0;
}

static int parse_value(struct tmj *j);

static int expect_word(struct tmj *j, const char *w)
{
    while (*w)
    {
        if (j->p >= j->end || *j->p != *w) return fail(j, "invalid literal");
        j->p++; w++;
    }
    return 0;
}

static int parse_array(struct tmj *j)
{
    int saved = j->plen, idx = 0;
    if (j->depth >= TMJ_MAX_DEPTH) return fail(j, "nesting too deep");
    j->depth++;
    j->p++;
    skip_ws(j);
    if (j->p < j->end && *j->p == ']') { j->p++; j->depth--; return 0; }
    for (;;)
    {
        skip_ws(j);
        path_push(j, 0, idx++);
        if (parse_value(j)) return -1;
        path_pop(j, saved);
        skip_ws(j);
        if (j->p >= j->end) return fail(j, "unterminated array");
        if (*j->p == ',') { j->p++; continue; }
        if (*j->p == ']') { j->p++; break; }
        return fail(j, "expected ',' or ']'");
    }
    j->depth--;
    return 0;
}

static int parse_object(struct tmj *j)
{
    int saved = j->plen;
    char key[TMJ_STR_MAX];
    if (j->depth >= TMJ_MAX_DEPTH) return fail(j, "nesting too deep");
    j->depth++;
    j->p++;
    skip_ws(j);
    if (j->p < j->end && *j->p == '}') { j->p++; j->depth--; return 0; }
    for (;;)
    {
        skip_ws(j);
        if (j->p >= j->end || *j->p != '"') return fail(j, "object key expected");
        if (parse_string(j, key, sizeof key)) return -1;
        skip_ws(j);
        if (j->p >= j->end || *j->p != ':') return fail(j, "expected ':'");
        j->p++;
        skip_ws(j);
        path_push(j, key, 0);
        if (parse_value(j)) return -1;
        path_pop(j, saved);
        skip_ws(j);
        if (j->p >= j->end) return fail(j, "unterminated object");
        if (*j->p == ',') { j->p++; continue; }
        if (*j->p == '}') { j->p++; break; }
        return fail(j, "expected ',' or '}'");
    }
    j->depth--;
    return 0;
}

static int parse_value(struct tmj *j)
{
    struct tmj_value v;
    skip_ws(j);
    if (j->p >= j->end) return fail(j, "value expected");
    v.fixed = 0; v.ival = 0; v.is_int = 0; v.boolean = 0; v.str = 0;
    switch (*j->p)
    {
    case '{': return parse_object(j);
    case '[': return parse_array(j);
    case '"':
        if (parse_string(j, j->str, sizeof j->str)) return -1;
        v.type = TMJ_STR;
        v.str = j->str;
        return emit(j, &v);
    case 't':
        if (expect_word(j, "true")) return -1;
        v.type = TMJ_BOOL; v.boolean = 1; v.ival = 1;
        return emit(j, &v);
    case 'f':
        if (expect_word(j, "false")) return -1;
        v.type = TMJ_BOOL;
        return emit(j, &v);
    case 'n':
        if (expect_word(j, "null")) return -1;
        v.type = TMJ_NULL;
        return emit(j, &v);
    default:
        if (parse_number(j, &v)) return -1;
        return emit(j, &v);
    }
}

int tmj_parse(const char *buf, int len, tmj_cb cb, void *ctx,
              char *err, int errsz)
{
    struct tmj j;
    int i;
    j.p = j.start = buf;
    j.end = buf + len;
    j.cb = cb; j.ctx = ctx;
    j.err = err; j.errsz = errsz;
    j.depth = 0; j.plen = 0; j.path[0] = 0;
    for (i = 0; i <= TMJ_MAX_DEPTH; i++) { j.plen_at[i] = 0; j.index[i] = 0; }
    if (err && errsz > 0) err[0] = 0;
    /* skip a UTF-8 byte order mark */
    if (len >= 3 && (unsigned char)buf[0] == 0xef &&
        (unsigned char)buf[1] == 0xbb && (unsigned char)buf[2] == 0xbf)
        j.p += 3;
    skip_ws(&j);
    if (j.p >= j.end) return fail(&j, "empty file");
    if (*j.p != '{') return fail(&j, "a map file must start with '{'");
    if (parse_value(&j)) return -1;
    skip_ws(&j);
    if (j.p != j.end) return fail(&j, "unexpected text after the map");
    return 0;
}
