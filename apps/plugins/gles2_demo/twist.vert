//             __________               __   ___.
//   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
//   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
//   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
//   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
//                     \/            \/     \/    \/            \/
//
// Copyright (C) 2026 by Viktor Krapivin
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
// KIND, either express or implied.
//

// scene 1: twist and breathing from a time uniform, five bone matrices indexed per vertex
attribute vec3 a_pos;
attribute vec2 a_bone;     // x: bone index, y: weight of that bone (the next one gets 1 - y)
uniform mat4 u_vp;
uniform mat4 u_bone[5];
uniform vec4 u_pal[5];
uniform float u_time;
uniform float u_twist;
void main() {
    float a = u_twist * a_pos.y + u_time;
    float s = sin(a), c = cos(a);
    vec3 p = vec3(c * a_pos.x - s * a_pos.z, a_pos.y, s * a_pos.x + c * a_pos.z);
    p.xz *= 1.0 + 0.2 * sin(3.0 * a_pos.y - 2.0 * u_time);
    vec4 q = vec4(p, 1.0);
    vec4 w = a_bone.y * (u_bone[int(a_bone.x)] * q) + (1.0 - a_bone.y) * (u_bone[int(a_bone.x) + 1] * q);
    gl_Position = u_vp * w;
    vec4 col = mix(u_pal[int(a_bone.x)], u_pal[int(a_bone.x) + 1], 1.0 - a_bone.y);
    gl_FrontColor = vec4(col.rgb * (0.6 + 0.4 * c), 1.0);
}
