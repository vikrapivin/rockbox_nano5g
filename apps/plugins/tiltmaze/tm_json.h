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
/* Streaming parser for the subset of JSON the Tiled map format uses.
 * It allocates nothing: the caller supplies the text and receives one
 * callback per scalar value together with the value's path, for example
 * "layers.0.data.17" (object keys joined by '.', array indices as numbers). */

#ifndef TM_JSON_H
#define TM_JSON_H

#include <stdint.h>

enum tmj_type { TMJ_NULL, TMJ_BOOL, TMJ_NUM, TMJ_STR };

struct tmj_value
{
    enum tmj_type type;
    int32_t fixed;      /* number as signed 16.16, saturated */
    int32_t ival;       /* integer part of a number, saturated at +-2^30 */
    int is_int;         /* number without fraction or exponent */
    int boolean;
    const char *str;    /* TMJ_STR: NUL terminated, valid during the callback */
};

/* Return 0 to continue, nonzero to stop; the parse then fails with the
 * message the callback left in 'msg' (may be NULL for "stopped"). */
typedef int (*tmj_cb)(void *ctx, const char *path,
                      const struct tmj_value *v, const char **msg);

/* Returns 0 on success; otherwise a negative value and a message of the form
 * "line L col C: text" in err. */
int tmj_parse(const char *buf, int len, tmj_cb cb, void *ctx,
              char *err, int errsz);

#endif
