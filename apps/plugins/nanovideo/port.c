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
#include "tlsf.h"
#include "port.h"
#include "lib/media_clock.h"
#include <sys/reent.h>

/* FFmpeg and newlib allocations share a bounded audio-buffer arena. The
 * aligned header also makes realloc correct for SIMD-aligned allocations.
 * Only the joined decoder worker uses this heap; ISR audio uses fixed RAM. */
static void *arena;
struct allocation { void *base; size_t size; };
int nv_heap_init(void *buffer, size_t size)
{
    /* newlib keeps freed strtod/dtoa big numbers on a list of its own
     * instead of returning them to the heap; after the arena is reset (each
     * video) that
     * list points into reused memory. Forget it with the arena. */
    struct _reent *r = _impure_ptr;
    _REENT_MP_FREELIST(r) = NULL;
    _REENT_MP_RESULT(r) = NULL;
    _REENT_MP_RESULT_K(r) = 0;
    _REENT_MP_P5S(r) = NULL;
    arena = buffer;
    return init_memory_pool(size, buffer) == (size_t)-1 ? -1 : 0;
}
void *__wrap_memalign(size_t alignment, size_t size)
{
    if (alignment < 32) alignment = 32;
    if (!arena || (alignment & (alignment - 1)) ||
        alignment > 0x100000 || size > 0x1000000) return NULL;
    void *base = malloc_ex(size + alignment - 1 + sizeof(struct allocation), arena);
    if (!base) return NULL;
    uintptr_t aligned = ((uintptr_t)base + sizeof(struct allocation) +
                         alignment - 1) & ~(uintptr_t)(alignment - 1);
    struct allocation *header = (struct allocation *)aligned - 1;
    header->base = base; header->size = size;
    return (void *)aligned;
}
void *__wrap_malloc(size_t size) { return __wrap_memalign(32, size); }
void __wrap_free(void *p)
{
    if (p) free_ex(((struct allocation *)p - 1)->base, arena);
}
void *__wrap_realloc(void *p, size_t size)
{
    if (!p) return __wrap_malloc(size);
    if (!size) { __wrap_free(p); return NULL; }
    void *new = __wrap_malloc(size);
    if (!new) return NULL;
    size_t old_size = ((struct allocation *)p - 1)->size;
    rb->memcpy(new, p, MIN(size, old_size));
    __wrap_free(p);
    return new;
}
void *__wrap_calloc(size_t n, size_t size)
{
    if (n && size > SIZE_MAX / n) return NULL;
    void *p = __wrap_malloc(n * size);
    if (p) rb->memset(p, 0, n * size);
    return p;
}
void *__wrap__malloc_r(void *r, size_t n) { (void)r; return __wrap_malloc(n); }
void *__wrap__realloc_r(void *r, void *p, size_t n)
{ (void)r; return __wrap_realloc(p, n); }
void *__wrap__calloc_r(void *r, size_t n, size_t size)
{ (void)r; return __wrap_calloc(n, size); }
void __wrap__free_r(void *r, void *p) { (void)r; __wrap_free(p); }

/* No FFmpeg protocol is enabled. The only filesystem access is custom AVIO.
 * Optional libc environment/entropy probes must not reach bare-metal stubs. */
char *__wrap_getenv(const char *name) { (void)name; return NULL; }
uint64_t nv_port_time_us(void)
{
    static struct media_clock clock;
    return media_clock_elapsed(&clock,media_clock_now());
}

const struct n5avc_api *nv_avc_api(void) { return rb->nano5g_avc; }
const struct n5mp4v_api *nv_mp4v_api(void) { return rb->nano5g_mp4v; }

