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

; Position to clip space, near/far distances, the current colour (no colour array).
.stage 2
.first 2
.cbase 0
dp4 r3.x, v0, c0
dp4 r3.y, v0, c1
dp4 r3.z, v0, c2
dp4 r3.w, v0, c3
mov o0, r3
mov o1, c11
dp4 o5.x, r3, c12
dp4 o5.y, r3, c13
