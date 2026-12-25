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

// scene 2: a wave grid lit by point lights: loops, a run-time continue, an early return
attribute vec2 a_xz;
uniform mat4 u_mvp;
uniform vec4 u_light[4];    // xyz position, w radius
uniform vec4 u_lcol[4];
uniform int u_nlights;
uniform int u_mode;
uniform float u_time;
float atten(float d, float r) {
    if (d > r)
        return 0.0;
    float t = 1.0 - d / r;
    return t * t;
}
void main() {
    vec2 w = sin(vec2(1.7, 3.4) * a_xz.x + vec2(1.0, 2.0) * u_time + a_xz.y);
    float h = dot(w, vec2(0.15, 0.07));
    vec3 p = vec3(a_xz.x, h, a_xz.y);
    vec3 n = normalize(vec3(-0.6 * h, 1.0, 0.3 * w.y));
    vec3 c = vec3(0.05);
    for (int i = 0; i < 4; i++) {
        if (i >= u_nlights)
            continue;
        vec3 L = u_light[i].xyz - p;
        float d = length(L);
        c += atten(d, u_light[i].w) * max(dot(n, L / d), 0.0) * u_lcol[i].rgb;
    }
    if (u_mode == 1)
        c = c.brg;
    else if (u_mode == 2)
        c = vec3(dot(c, vec3(0.3, 0.59, 0.11)));
    gl_FrontColor = vec4(min(c, 1.0), 1.0);
    gl_Position = u_mvp * vec4(p, 1.0);
}
