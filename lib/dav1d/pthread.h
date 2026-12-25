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
/* Single-owner compatibility for the native video decoder. */
#ifndef DAV1D_SINGLE_PTHREAD_H
#define DAV1D_SINGLE_PTHREAD_H
#include <stddef.h>
typedef int pthread_t, pthread_attr_t, pthread_mutex_t, pthread_mutexattr_t, pthread_cond_t, pthread_condattr_t, pthread_once_t;
#define PTHREAD_ONCE_INIT 0
#define PTHREAD_MUTEX_INITIALIZER 0
int pthread_attr_init(pthread_attr_t *p);
int pthread_attr_destroy(pthread_attr_t *p);
int pthread_attr_getstacksize(const pthread_attr_t *p,size_t *n);
int pthread_attr_setstacksize(pthread_attr_t *p,size_t n);
int pthread_mutex_init(pthread_mutex_t *p,const pthread_mutexattr_t *a);
int pthread_mutex_destroy(pthread_mutex_t *p);
int pthread_mutex_lock(pthread_mutex_t *p);
int pthread_mutex_unlock(pthread_mutex_t *p);
int pthread_cond_init(pthread_cond_t *p,const pthread_condattr_t *a);
int pthread_cond_destroy(pthread_cond_t *p);
int pthread_cond_wait(pthread_cond_t *p,pthread_mutex_t *m);
int pthread_cond_signal(pthread_cond_t *p);
int pthread_cond_broadcast(pthread_cond_t *p);
int pthread_once(pthread_once_t *p,void(*fn)(void));
int pthread_create(pthread_t *p,const pthread_attr_t *a,void *(*fn)(void*),void *arg);
int pthread_join(pthread_t p,void **r);
#endif
