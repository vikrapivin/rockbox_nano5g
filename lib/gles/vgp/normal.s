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

; Eye-space normal, material from constants, emission + light-model ambient, first light.
dp3 r1.x, v1, c[NORMAL]
dp3 r1.y, v1, c[NORMAL+1]
dp3 r1.z, v1, c[NORMAL+2]
mov r10, c[MAT_AMB]
mov r11, c[MAT_DIF]
mul r2, r10, c[SCENE]
add r2, r2, c[MAT_EMI]
mov r12, c[LBASE]
