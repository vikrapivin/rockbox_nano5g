;             __________               __   ___.
;   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
;   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
;   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
;   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
;                     \/            \/     \/    \/            \/
;
; Copyright (C) 2026 by Viktor Krapivin
;
; This program is free software; you can redistribute it and/or
; modify it under the terms of the GNU General Public License
; as published by the Free Software Foundation; either version 2
; of the License, or (at your option) any later version.
;
; This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
; KIND, either express or implied.
;

; One directional light per pass (loop count = directional lights).
.stage 8
.first 25
.cbase 0
arl a0, r12
add r12, r12, c18.y
mov r6.w, c18.x
dp3 r6.x, r1, c[a0+0]
dp3 r6.y, r1, c[a0+1]
lit r6, r6
mad r2, r10, c[a0+2], r2
mul r5, r11, c[a0+3]
mad r2, r6.y, r5, r2
mad r2, r6.z, c[a0+4], r2
