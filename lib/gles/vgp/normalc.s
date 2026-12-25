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

; As normal with GL_COLOR_MATERIAL and a colour array: ambient and diffuse from the vertex.
.stage 6
.first 14
.cbase 0
dp3 r1.x, v1, c8
dp3 r1.y, v1, c9
dp3 r1.z, v1, c10
mul r11, v2.zyxw, c18.z
mov r10, r11
mul r2, r10, c17
add r2, r2, c16
mov r12, c29
