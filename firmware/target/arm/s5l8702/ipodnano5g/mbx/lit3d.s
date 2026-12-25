#             __________               __   ___.
#   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
#   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
#   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
#   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
#                     \/            \/     \/    \/            \/
#
# Copyright (C) 2026 by Viktor Krapivin
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.
#
# This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
# KIND, either express or implied.
#
#
; flat3d with one directional light: colour = base * (c8 + c7 * max(N.L, 0)); N in v1 (model space).
; c6 = light direction (towards the light), c7 = (kd, kd, kd, 0), c8 = (ka, ka, ka, 1).
.stage 2
.first 0
.cbase 0
dp4 r3.x, v0, c0
dp4 r3.y, v0, c1
dp4 r3.w, v0, c3
rcp r4, r3.w
mov o0, c4
mul o0.xy, r3, r4
dp3 r6.x, v1, c6
mov r6.yzw, c4
lit r7, r6
mul r8, r7.y, c7
add r8, r8, c8
mul r9, v2.zyxw, c5.y
mul o1, r9, r8
