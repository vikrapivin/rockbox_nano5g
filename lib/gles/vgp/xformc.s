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

; As xform with the colour array (v2, packed bytes read as .zyxw).
dp4 r3.x, v0, c[MVP]
dp4 r3.y, v0, c[MVP+1]
dp4 r3.z, v0, c[MVP+2]
dp4 r3.w, v0, c[MVP+3]
mov o0, r3
mul o1, v2.zyxw, c[MISC].z
dp4 o5.x, r3, c[NEAR]
dp4 o5.y, r3, c[FAR]
