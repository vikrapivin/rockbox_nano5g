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
#include <pthread.h>
#include <errno.h>
#include <string.h>
int pthread_attr_init(pthread_attr_t *p){memset(p,0,sizeof(*p));return 0;}
int pthread_attr_destroy(pthread_attr_t *p){(void)p;return 0;}
int pthread_attr_getstacksize(const pthread_attr_t *p,size_t *n){(void)p;*n=0;return 0;}
int pthread_attr_setstacksize(pthread_attr_t *p,size_t n){(void)p;(void)n;return 0;}
int pthread_mutex_init(pthread_mutex_t *p,const pthread_mutexattr_t *a){(void)a;memset(p,0,sizeof(*p));return 0;}
int pthread_mutex_destroy(pthread_mutex_t *p){(void)p;return 0;}
int pthread_mutex_lock(pthread_mutex_t *p){(void)p;return 0;}
int pthread_mutex_unlock(pthread_mutex_t *p){(void)p;return 0;}
int pthread_cond_init(pthread_cond_t *p,const pthread_condattr_t *a){(void)a;memset(p,0,sizeof(*p));return 0;}
int pthread_cond_destroy(pthread_cond_t *p){(void)p;return 0;}
int pthread_cond_wait(pthread_cond_t *p,pthread_mutex_t *m){(void)p;(void)m;__builtin_trap();}
int pthread_cond_signal(pthread_cond_t *p){(void)p;return 0;}
int pthread_cond_broadcast(pthread_cond_t *p){(void)p;return 0;}
int pthread_once(pthread_once_t *p,void(*fn)(void)){if(!*p){*p=1;fn();}return 0;}
int pthread_create(pthread_t *p,const pthread_attr_t *a,void *(*fn)(void*),void *arg){(void)p;(void)a;(void)fn;(void)arg;return EAGAIN;}
int pthread_join(pthread_t p,void **r){(void)p;(void)r;return ESRCH;}
