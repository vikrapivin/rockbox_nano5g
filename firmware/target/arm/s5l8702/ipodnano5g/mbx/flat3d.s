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
; 3-D transform and perspective divide: o0 = (x/w, y/w, 0.5, 1) of MVP * v0, o1 = colour * c5.y.
; c0..c3 = MVP rows, c4 = (0, 0, 0.5, 1), c5 = (-, 256/255, -, -).
.stage 2
.first 0
.cbase 0
dp4 r3.x, v0, c0
dp4 r3.y, v0, c1
dp4 r3.w, v0, c3
rcp r4, r3.w
mov o0, c4
mul o0.xy, r3, r4
mul o1, v2.zyxw, c5.y
