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
/* Register and rate-control behavior independently reconstructed from the iPod OS. */

#include <stdint.h>
#include "encoder-math.h"
/* Range reduction keeps the series well conditioned. Domain is the bounded
 * positive frame-statistic/QP range, not an exported general-purpose libm. */
double n5g_math_log(double x)
{
    if (x <= 0) return -1.0e30;
    int e=0;
    while (x >= 2) { x *= .5; ++e; }
    while (x < 1) { x *= 2; --e; }
    double t=(x-1)/(x+1), term=t, result=t, square=t*t;
    for (int n=3;n<=35;n+=2) { term*=square; result+=term/n; }
    return 2*result + e*0.69314718055994530942;
}
double n5g_math_pow(double x, double y)
{
    if (x == 0) return 0;
    double a=y*n5g_math_log(x);
    int e=(int)(a/0.69314718055994530942);
    double r=a-e*0.69314718055994530942, term=1, result=1;
    for (int n=1;n<=18;++n) { term*=r/n; result+=term; }
    while (e>0) { result*=2; --e; }
    while (e<0) { result*=.5; ++e; }
    return result;
}
double n5g_math_sqrt(double x)
{
    if (x <= 0) return 0;
    double scale=1;
    while (x >= 4) { x*=.25; scale*=2; }
    double r=1;
    for (int i=0;i<8;++i) r=(r+x/r)*.5;
    return r*scale;
}
