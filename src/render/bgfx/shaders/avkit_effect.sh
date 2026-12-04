#ifndef AVKIT_EFFECT_SH
#define AVKIT_EFFECT_SH

#include <bgfx_shader.sh>
#include "avkit_color.sh"

SAMPLER2D(s_effect0, 0);
SAMPLER2D(s_effect1, 1);
SAMPLER2D(s_effect2, 2);
SAMPLER2D(s_effect3, 3);
uniform vec4 u_effect_frame;
uniform vec4 u_effect_size;
uniform vec4 u_effect_params[4];
uniform vec4 u_effect_color[4];
uniform vec4 u_effect_uv[8];

vec4 avkitSample(sampler2D source, int slot, vec2 uv) {
    vec4 x = u_effect_uv[slot * 2];
    vec4 y = u_effect_uv[slot * 2 + 1];
    vec2 imageUv = vec2(dot(x.xy, uv) + x.z, dot(y.xy, uv) + y.z);
    vec2 inside = step(vec2_splat(0.0), imageUv) * step(imageUv, vec2_splat(1.0));
    imageUv = clamp(imageUv, vec2_splat(0.0), vec2_splat(1.0));
    vec4 modes = u_effect_color[slot];
    imageUv.y = mix(imageUv.y, 1.0 - imageUv.y, modes.x);
    return normalizeColor(texture2D(source, imageUv), modes.y, modes.z) * inside.x * inside.y * x.w;
}

vec4 avkitSample0(vec2 uv) { return avkitSample(s_effect0, 0, uv); }
vec4 avkitSample1(vec2 uv) { return avkitSample(s_effect1, 1, uv); }
vec4 avkitSample2(vec2 uv) { return avkitSample(s_effect2, 2, uv); }
vec4 avkitSample3(vec2 uv) { return avkitSample(s_effect3, 3, uv); }
float avkitProgress() { return u_effect_frame.x; }
float avkitLinearProgress() { return u_effect_frame.y; }
vec2 avkitTexelSize() { return u_effect_size.xy; }

#endif
