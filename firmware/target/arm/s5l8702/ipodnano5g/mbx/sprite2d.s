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
; 2-D transform: o0 = v0 * c0 + c1 (position, pixels), rest as pass2d.
; c0 = (sx, sy, 1, 1), c1 = (ox, oy, 0, 0), c4 = (7, 256/255, 7, 7).
.stage 11
.first 101
.cbase 0x50
mul r0, v0, c0
add o0, r0, c1
mul o1, v2.zyxw, c4.y
mov o3, v3
mov o4, v4
