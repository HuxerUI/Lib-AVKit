$input v_texcoord0

#include "avkit_effect.sh"

vec2 pictureUv(vec2 uv) {
    vec2 inset = max(avkitTexelSize(), vec2_splat(0.0001)) * 0.5;
    return clamp(uv, inset, vec2_splat(1.0) - inset);
}

vec4 silk(vec2 uv, float progress, float motion, float direction) {
    // The wave front bends both live pictures and exposes the lit folds of the ribbon.
    float x = (uv.x - 0.5) * direction + 0.5;
    float y = uv.y - 0.5;
    float wave = sin(uv.y * 6.283185 + progress * 3.5) * 0.12 + y * 0.28;
    float distance = x - mix(-0.34, 1.34, progress) - wave * motion;
    float width = 0.085 + 0.15 * motion;
    float fold = distance / width;
    float ripple = exp(-fold * fold * 1.2) * motion;
    vec2 bend = vec2(direction * ripple * 0.23, ripple * (0.12 * y + 0.04 * wave));
    vec4 outgoing = avkitSample0(pictureUv(uv - bend));
    vec4 incoming = avkitSample1(pictureUv(uv + bend * 0.76));
    vec4 image = mix(outgoing, incoming, 1.0 - smoothstep(-0.026, 0.031, distance));

    float pleats = cos(fold * 21.0 + uv.y * 9.0 + wave * 7.0);
    float glint = pow(max(0.0, pleats), 7.0);
    vec3 fabric = mix(vec3(0.12, 0.004, 0.025), vec3(0.75, 0.038, 0.090), 0.48 + 0.31 * pleats);
    fabric += vec3(0.69, 0.31, 0.14) * glint * 0.52;
    image.rgb = mix(image.rgb, fabric * image.a, ripple * 0.92);
    return image;
}

vec4 prism(vec2 uv, float progress, float motion, float direction, vec2 focus) {
    // The three facets stagger their handoff while each keeps a live picture under its edge.
    float panelCoord = ((uv.x - 0.5) * direction + 0.5 + (uv.y - 0.5) * motion * 0.16) * 3.0;
    panelCoord = clamp(panelCoord, 0.001, 2.999);
    float pane = floor(panelCoord) - 1.0;
    float u = fract(panelCoord);
    float split = smoothstep(0.25, 0.80, motion);
    float phase = clamp(progress - pane * 0.29 * motion, 0.0, 1.0);
    float slope = (u - 0.5) * (1.0 + pane * 0.17);
    float slide = pane * split * 0.138;
    vec2 lens = vec2(focus.x + (slope * 0.56 + pane * 0.035) * direction,
                     mix(uv.y, focus.y, split * (0.13 + abs(pane) * 0.12)));
    vec2 folded = mix(uv, lens, split * 0.95);
    vec4 outgoing = avkitSample0(pictureUv(folded - vec2(slide * 0.22, slide * phase)));
    vec4 incoming = avkitSample1(pictureUv(folded + vec2(slide * 0.17, slide * (1.0 - phase))));
    float boundary = mix(-0.33, 1.33, phase) + (u - 0.5) * 0.27 * split;
    vec4 image = mix(outgoing, incoming, 1.0 - smoothstep(boundary - 0.05, boundary + 0.05, uv.y));
    float seam = 1.0 - smoothstep(0.006, 0.028, min(u, 1.0 - u));
    float bevel = smoothstep(0.01, 0.13, min(u, 1.0 - u));
    image.rgb *= 1.0 - split * (0.22 * abs(pane) + (1.0 - bevel) * 0.35);
    image.rgb = mix(image.rgb, vec3(1.0, 0.67, 0.34) * image.a, seam * split * 0.78);
    return image;
}

vec2 rotateUv(vec2 centered, float angle, vec2 focus, float scale) {
    vec2 square = centered * vec2(1.777778, 1.0);
    float s = sin(angle);
    float c = cos(angle);
    vec2 turned = vec2(c * square.x - s * square.y, s * square.x + c * square.y);
    return pictureUv(focus + turned * vec2(0.5625, 1.0) * scale);
}

vec4 vortex(vec2 uv, float progress, float motion, float direction, vec2 focus) {
    // An expanding iris carries a radial acceleration. The three taps approximate shutter drag.
    vec2 r = uv - focus;
    float radius = length(r * vec2(1.777778, 1.0));
    float edge = mix(-0.10, 1.54, progress);
    float falloff = 1.0 - smoothstep(0.09, 1.45, radius);
    float bend = motion * direction * (0.16 + 0.88 * falloff);
    float drag = motion * (0.05 + 0.18 * falloff);
    vec4 outgoing = avkitSample0(rotateUv(r, bend, focus, 1.0 - motion * 0.57)) * 0.54;
    outgoing += avkitSample0(rotateUv(r, bend - drag, focus, 1.0 - motion * 0.48)) * 0.30;
    outgoing += avkitSample0(rotateUv(r, bend + drag, focus, 1.0 - motion * 0.67)) * 0.16;
    vec4 incoming = avkitSample1(rotateUv(r, -bend * 0.52, focus, 1.0 - motion * 0.42)) * 0.64;
    incoming += avkitSample1(rotateUv(r, -bend * 0.52 + drag, focus, 1.0 - motion * 0.33)) * 0.36;
    vec4 image = mix(outgoing, incoming, 1.0 - smoothstep(edge - 0.043, edge + 0.054, radius));
    float rim = 1.0 - smoothstep(0.008, 0.054, abs(radius - edge));
    image.rgb = mix(image.rgb, vec3(0.96, 0.60, 0.30) * image.a, rim * motion * 0.51);
    return image;
}

void main() {
    vec2 uv = v_texcoord0;
    float progress = avkitProgress();
    vec4 params = u_effect_params[0];
    float motion = sin(3.14159265 * progress) * clamp(u_effect_params[1].x, 0.0, 1.0);
    float direction = params.y < 0.0 ? -1.0 : 1.0;
    vec4 image;
    if (progress <= 0.0) image = avkitSample0(uv);
    else if (progress >= 1.0) image = avkitSample1(uv);
    else if (params.x < 0.5) image = silk(uv, progress, motion, direction);
    else if (params.x < 1.5) image = prism(uv, progress, motion, direction, params.zw);
    else image = vortex(uv, progress, motion, direction, params.zw);
    gl_FragColor = image * u_effect_frame.w;
}
