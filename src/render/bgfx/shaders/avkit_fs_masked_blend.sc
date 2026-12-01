$input v_texcoord0, v_targetcoord, v_face_weight, v_lip_motion, v_eye_weight

#include <bgfx_shader.sh>
#include "avkit_color.sh"

uniform vec4 u_input_color;

SAMPLER2D(s_source, 0);
SAMPLER2D(s_incoming, 1);
SAMPLER2D(s_mask, 2);

uniform vec4 u_input_flips;
uniform vec4 u_mask_parameters;
uniform vec4 u_mask_region;
uniform vec4 u_script_transition[3];

vec2 sourceUv(vec2 uv, float flipV) {
    return vec2(uv.x, mix(uv.y, 1.0 - uv.y, flipV));
}

void main() {
    if (u_mask_parameters.z > 0.5) {
        vec4 settings = u_script_transition[0];
        float progress = settings.z;
        vec2 fromUv = (v_texcoord0 - u_script_transition[1].xy) / u_script_transition[1].zw;
        vec2 toUv = (v_texcoord0 - u_script_transition[2].xy) / u_script_transition[2].zw;
        vec2 fromClamped = clamp(fromUv, vec2_splat(0.0), vec2_splat(1.0));
        vec2 toClamped = clamp(toUv, vec2_splat(0.0), vec2_splat(1.0));
        vec4 outgoing = normalizeColor(texture2D(s_source, sourceUv(fromClamped, u_input_flips.x)), u_input_color.x, u_input_color.z);
        vec4 incoming = normalizeColor(texture2D(s_incoming, sourceUv(toClamped, u_input_flips.y)), u_input_color.y, u_input_color.w);
        if (any(notEqual(fromUv, fromClamped))) outgoing = vec4_splat(0.0);
        if (any(notEqual(toUv, toClamped))) incoming = vec4_splat(0.0);
        float span = abs(settings.x) + abs(settings.y);
        float weight = progress;
        if (span > 0.0 && progress > 0.0 && progress < 1.0) {
            float coordinate = dot(v_texcoord0 - vec2_splat(0.5), settings.xy) / span + 0.5;
            float edge = mix(-settings.w, 1.0 + settings.w, progress);
            weight = settings.w > 0.0 ? 1.0 - smoothstep(edge - settings.w, edge + settings.w, coordinate)
                                     : step(coordinate, edge);
        }
        gl_FragColor = mix(outgoing, incoming, weight) * u_input_flips.w;
        return;
    }
    vec4 outgoing = normalizeColor(texture2D(s_source, sourceUv(v_texcoord0, u_input_flips.x)), u_input_color.x, u_input_color.z);
    vec4 incoming = normalizeColor(texture2D(s_incoming, sourceUv(v_texcoord0, u_input_flips.y)), u_input_color.y, u_input_color.w);
    vec2 maskUv = clamp((v_texcoord0 - u_mask_region.xy) / u_mask_region.zw, vec2_splat(0.0), vec2_splat(1.0));
    float coverage = texture2D(s_mask, sourceUv(maskUv, u_input_flips.z)).r;
    coverage = mix(coverage, 1.0 - coverage, u_mask_parameters.y);
    float feather = u_mask_parameters.x * 0.5;
    float weight = feather > 0.0 ? smoothstep(0.5 - feather, 0.5 + feather, coverage) : step(0.5, coverage);
    gl_FragColor = mix(outgoing, incoming, weight) * u_input_flips.w;
}
