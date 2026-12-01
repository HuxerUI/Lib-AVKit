$input a_position, a_texcoord0
$output v_texcoord0, v_targetcoord, v_face_weight, v_lip_motion, v_eye_weight

#include <bgfx_shader.sh>
#include "avkit_color.sh"

uniform vec4 u_destination;
uniform vec4 u_off_diagonal;
uniform vec4 u_face_reference[13];
uniform vec4 u_lip_tracking[12];
uniform vec4 u_eye_reference[11];
SAMPLER2D(s_face_source, 4);

float eyeMatch(int first) {
    float low = 1.0;
    float high = 0.0;
    float middle = 0.0;
    float lidContrast = 1.0;
    float error = 0.0;
    for (int i = 0; i < 5; ++i) {
        vec4 probe = u_eye_reference[first + i];
        vec4 color = normalizeColor(texture2DLod(s_face_source, probe.xy, 0.0),
                                    u_face_reference[0].z, u_face_reference[0].w);
        float luma = dot(color.rgb, vec3(0.2126, 0.7152, 0.0722));
        if (i == 0) middle = luma;
        if (i < 3) {
            low = min(low, luma);
            high = max(high, luma);
        } else {
            lidContrast = min(lidContrast, abs(middle - luma));
        }
        error += abs(luma - probe.z) + 0.35 * abs(color.r - color.b - probe.w);
    }
    return smoothstep(0.035, 0.085, max(high - low, lidContrast)) *
           (1.0 - smoothstep(0.035, 0.115, error / 5.0));
}

float lipMatch(vec3 transform) {
    vec4 faceX = u_lip_tracking[1];
    vec2 shift = faceX.xy * transform.x + u_lip_tracking[2].xy * transform.y;
    vec2 stretch = faceX.xy * (transform.z - 1.0);
    float difference = 0.0;
    vec2 low = vec2(1.0, 1.0);
    vec2 high = vec2(-1.0, -1.0);
    for (int i = 3; i < 12; ++i) {
        vec4 probe = u_lip_tracking[i];
        float x = dot(faceX.zw, probe.xy - u_lip_tracking[0].zw);
        vec2 uv = probe.xy + shift + stretch * x;
        if (any(lessThan(uv, vec2_splat(0.0))) || any(greaterThan(uv, vec2_splat(1.0)))) return 1.0;
        vec4 color = normalizeColor(texture2DLod(s_face_source, uv, 0.0), u_face_reference[0].z, u_face_reference[0].w);
        float luma = dot(color.rgb, vec3(0.2126, 0.7152, 0.0722));
        float chroma = color.r - color.b;
        if (i == 4 || i == 7 || i == 10) {
            low = min(low, vec2(luma, chroma));
            high = max(high, vec2(luma, chroma));
        }
        difference += abs(luma - probe.z) + 0.42 * abs(chroma - probe.w);
    }
    return dot(high - low, vec2(1.0, 0.42)) < 0.016 ? 1.0 : difference / 9.0;
}

void tryLipMotion(vec3 candidate, inout vec3 best, inout float error, inout float score) {
    float e = lipMatch(candidate);
    vec2 hint = u_lip_tracking[2].zw;
    // A moving mouth can change its appearance as it opens. Avoid matching it back to the old position.
    // After a missed observation, rely more on the current image.
    float motionCost = 0.23 + min(length(hint) * 2.0, 0.20) * (1.0 - u_lip_tracking[0].y);
    float ranked = e + motionCost * length(candidate.xy - hint) + 0.060 * abs(candidate.z - 1.0);
    if (ranked < score) {
        best = candidate;
        error = e;
        score = ranked;
    }
}

vec4 findLipMotion() {
    vec2 hint = u_lip_tracking[2].zw;
    vec3 best = vec3(hint, 1.0);
    float error = lipMatch(best);
    float score = error;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x) {
            vec2 offset = clamp(hint + vec2(float(x) * 0.033, float(y) * 0.025),
                                vec2(-0.16, -0.11), vec2(0.16, 0.11));
            tryLipMotion(vec3(offset, 1.0), best, error, score);
        }
    }
    // Turning changes the projected width. Keep the mouth opening at its measured height.
    vec2 center = best.xy;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 candidate = clamp(center + vec2(float(x), float(y)) * 0.014,
                                   vec2(-0.16, -0.11), vec2(0.16, 0.11));
            for (int s = -1; s <= 1; ++s) {
                tryLipMotion(vec3(candidate, 1.0 + float(s) * 0.14), best, error, score);
            }
        }
    }
    float recovery = u_lip_tracking[0].y;
    float confidence = 1.0 - smoothstep(mix(0.039, 0.028, recovery), mix(0.095, 0.064, recovery), error);
    return vec4(best, confidence);
}

void main() {
    vec2 position = a_position.xy * u_destination.zw + a_position.yx * u_off_diagonal.xy;
    position += u_destination.xy;
    gl_Position = vec4(position, a_position.z, 1.0);
    v_texcoord0 = a_texcoord0;
    v_targetcoord = position * vec2(0.5, -0.5) + vec2_splat(0.5);
    v_face_weight = 1.0;
    v_lip_motion = vec4(0.0, 0.0, 1.0, 1.0);
    v_eye_weight = vec2_splat(1.0);
    vec4 reference = u_face_reference[0];
    if (reference.x > 0.0) {
        float difference = 0.0;
        for (int i = 1; i < 13; ++i) {
            vec4 probe = u_face_reference[i];
            vec4 color = normalizeColor(texture2DLod(s_face_source, probe.xy, 0.0), reference.z, reference.w);
            float luma = dot(color.rgb, vec3(0.2126, 0.7152, 0.0722));
            difference += abs(luma - probe.z) + reference.x * abs(color.r - color.b - probe.w);
        }
        v_face_weight = difference < 12.0 * reference.y ? 1.0 : 0.0;
    }
    if (u_lip_tracking[0].x > 0.0 && v_face_weight > 0.5) v_lip_motion = findLipMotion();
    if (v_face_weight > 0.5) {
        if (u_eye_reference[0].x > 0.0) v_eye_weight.x = eyeMatch(1);
        if (u_eye_reference[0].y > 0.0) v_eye_weight.y = eyeMatch(6);
    }
}
