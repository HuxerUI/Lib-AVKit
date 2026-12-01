$input v_texcoord0, v_targetcoord, v_face_weight, v_lip_motion, v_eye_weight

#include <bgfx_shader.sh>
#include "avkit_color.sh"

uniform vec4 u_input_color;
uniform vec4 u_input_flips;
uniform vec4 u_sampling[6];
uniform vec4 u_occlusion[5];
uniform vec4 u_face_beauty[8];
uniform vec4 u_eye_warp[3];
uniform vec4 u_skin_brightening[13];
uniform vec4 u_lipstick[22];

SAMPLER2D(s_source, 0);
SAMPLER2D(s_mask, 2);
SAMPLER2D(s_depth, 3);
SAMPLER2D(s_face_source, 4);

vec2 mapUv(vec2 uv, vec4 x, vec4 y) {
    return vec2(dot(uv, x.xy) + x.z, dot(uv, y.xy) + y.z);
}

bool inRegion(vec2 uv, vec4 region) {
    return all(greaterThanEqual(uv, region.xy)) && all(lessThan(uv, region.xy + region.zw));
}

bool visibleAtDepth(vec2 targetUv) {
    if (u_occlusion[4].x <= 0.0) return true;
    if (!inRegion(targetUv, u_occlusion[3])) return false;
    vec2 uv = mapUv(targetUv, u_occlusion[0], u_occlusion[1]);
    vec4 valid = u_occlusion[2];
    if (!inRegion(uv, valid)) return false;
    vec2 texel = vec2(u_occlusion[0].w, u_occlusion[1].w);
    vec2 first = ceil(valid.xy / texel - 0.5);
    vec2 end = ceil((valid.xy + valid.zw) / texel - 0.5);
    if (any(lessThanEqual(end, first))) return false;
    uv = (clamp(floor(uv / texel), first, end - 1.0) + 0.5) * texel;
    uv.y = mix(uv.y, 1.0 - uv.y, u_occlusion[4].y);
    float depth = texture2D(s_depth, uv).r;
    return depth >= u_occlusion[4].x && depth <= 3.402823e38;
}

vec2 sourceRows(vec2 uv) {
    return vec2(uv.x, mix(uv.y, 1.0 - uv.y, u_input_flips.x));
}

vec2 eyeDisplacement(vec2 faceUv, vec4 eye, float amount) {
    if (amount <= 0.0) return vec2_splat(0.0);
    vec2 delta = faceUv - eye.xy;
    vec2 normalized = delta * eye.zw;
    float support = max(1.0 - dot(normalized, normalized), 0.0);
    return -delta * (amount * 0.32 * support * support);
}

float ellipse(vec2 position, vec4 region) {
    vec2 delta = (position - region.xy - region.zw * 0.5) / region.zw * 2.0;
    return dot(delta, delta);
}

vec4 softenSkin(vec4 color, vec2 uv, vec2 faceUv, float faceWeight) {
    float amount = u_face_beauty[0].w * faceWeight;
    if (amount <= 0.0 || color.a < 0.99) return color;
    float mask = 1.0 - smoothstep(0.68, 1.0, ellipse(faceUv, vec4(0.0, 0.0, 1.0, 1.0)));
    mask *= smoothstep(0.65, 1.3, ellipse(faceUv, u_face_beauty[4]));
    mask *= smoothstep(0.65, 1.3, ellipse(faceUv, u_face_beauty[5]));
    mask *= smoothstep(0.65, 1.3, ellipse(faceUv, u_face_beauty[6]));
    if (mask <= 0.0) return color;
    vec2 radius = u_face_beauty[7].xy;
    vec4 sum = color;
    float total = 1.0;
    for (int i = 0; i < 4; ++i) {
        vec2 offset = i < 2 ? vec2(radius.x, 0.0) : vec2(0.0, radius.y);
        offset *= i == 0 || i == 2 ? 1.0 : -1.0;
        vec4 tap = normalizeColor(texture2D(s_face_source, sourceRows(uv + offset)), u_input_color.x, u_input_color.z);
        vec3 diff = tap.rgb - color.rgb;
        float weight = (1.0 - smoothstep(0.002, 0.024, dot(diff, diff))) * step(0.99, tap.a);
        sum += tap * weight;
        total += weight;
    }
    return vec4(mix(color.rgb, (sum / total).rgb, amount * mask), color.a);
}

vec4 brightenSkin(vec4 color, vec2 faceUv, float amount) {
    if (amount <= 0.0 || color.a < 0.99 || !inRegion(faceUv, vec4(0.0, 0.08, 1.0, 0.92))) return color;
    float distance = 1.0;
    for (int i = 1; i < 13; ++i) {
        vec4 edge = u_skin_brightening[i];
        distance = min(distance, dot(edge.xy, faceUv) + edge.z);
    }
    float coverage = smoothstep(0.030, 0.105, distance) * smoothstep(0.08, 0.19, faceUv.y);
    coverage *= smoothstep(0.85, 1.9, ellipse(faceUv, u_face_beauty[4]));
    coverage *= smoothstep(0.85, 1.9, ellipse(faceUv, u_face_beauty[5]));
    coverage *= smoothstep(0.85, 1.9, ellipse(faceUv, u_face_beauty[6]));
    float light = dot(color.rgb, vec3(0.2126, 0.7152, 0.0722));
    float reference = u_skin_brightening[0].y;
    float chroma = (color.r - color.b) / max(light, 0.10);
    float skinChroma = u_skin_brightening[0].z / max(reference, 0.10);
    coverage *= 1.0 - smoothstep(0.22, 0.52, abs(chroma - skinChroma));
    coverage *= smoothstep(max(0.021, reference * 0.30), max(0.057, reference * 0.62), light);
    float lift = 0.30 * (1.0 - smoothstep(0.40, 0.90, light));
    float peak = max(color.r, max(color.g, color.b));
    float gain = 1.0 + min(amount * coverage * lift, max(1.0 - peak, 0.0) / max(peak, 0.001));
    return vec4(color.rgb * gain, color.a);
}

vec2 lipEdge(vec2 p, vec2 a, vec2 b, vec2 result) {
    vec2 edge = b - a;
    vec2 delta = p - a;
    vec2 distance = delta - edge * clamp(dot(delta, edge) / max(dot(edge, edge), 1.0e-8), 0.0, 1.0);
    result.x = min(result.x, dot(distance, distance));
    bool crosses = (a.y > p.y) != (b.y > p.y);
    if (crosses && (delta.x * edge.y < edge.x * delta.y) == (edge.y > 0.0)) result.y = 1.0 - result.y;
    return result;
}

float lipDistance(vec2 p, int first) {
    vec2 result = vec2(1.0, 0.0);
    vec2 previous = u_lipstick[first + 9].zw;
    for (int i = 0; i < 10; ++i) {
        vec4 pair = u_lipstick[first + i];
        result = lipEdge(p, previous, pair.xy, result);
        result = lipEdge(p, pair.xy, pair.zw, result);
        previous = pair.zw;
    }
    return sqrt(result.x) * (1.0 - 2.0 * result.y);
}

vec4 tintLips(vec4 color, vec2 p, float amount) {
    if (amount <= 0.0 || color.a < 0.99 || !inRegion(p, u_lipstick[1])) return color;
    float feather = clamp(u_lipstick[1].w * 0.08, 0.003, 0.009);
    float outer = smoothstep(0.0, feather, -lipDistance(p, 2));
    if (outer <= 0.0) return color;
    float inner = smoothstep(0.0, feather, lipDistance(p, 12));
    vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    float light = dot(color.rgb, luma);
    float chroma = max(color.r, max(color.g, color.b)) - min(color.r, min(color.g, color.b));
    float teeth = smoothstep(0.57, 0.80, light) * (1.0 - smoothstep(0.055, 0.13, chroma));
    float coverage = outer * inner * (1.0 - teeth) * smoothstep(0.025, 0.11, light);
    vec3 tint = u_lipstick[0].rgb;
    vec3 tinted = clamp(vec3_splat(light) + (tint - vec3_splat(dot(tint, luma))) * 0.78, 0.0, 1.0);
    return vec4(mix(color.rgb, tinted, amount * coverage), color.a);
}

void main() {
    vec2 originalUv = mapUv(v_texcoord0, u_sampling[0], u_sampling[1]);
    vec2 uv = originalUv;
    vec2 faceUv = vec2_splat(0.0);
    vec2 eyeAmount = v_face_weight * v_eye_weight * u_eye_warp[2].xy;
    bool warp = v_face_weight > 0.5 && (u_face_beauty[1].w > 0.0 || eyeAmount.x > 0.0 || eyeAmount.y > 0.0);
    bool filterSource = v_face_weight > 0.5 && (u_face_beauty[0].w > 0.0 || u_face_beauty[1].w > 0.0);
    float lipstick = v_face_weight * v_lip_motion.w * u_lipstick[0].w;
    float brightening = v_face_weight * u_skin_brightening[0].x;
    if (warp || filterSource || lipstick > 0.0 || brightening > 0.0) {
        faceUv = mapUv(uv, u_face_beauty[0], u_face_beauty[1]);
        float jaw = smoothstep(0.47, 0.78, faceUv.y) * (1.0 - smoothstep(0.9, 1.18, faceUv.y));
        float edge = 1.0 - smoothstep(0.43, 0.8, abs(faceUv.x - 0.5));
        float pull = u_face_beauty[1].w * 0.30 * jaw * edge;
        vec2 eyeOffset = eyeDisplacement(faceUv, u_eye_warp[0], eyeAmount.x) +
                         eyeDisplacement(faceUv, u_eye_warp[1], eyeAmount.y);
        if (pull > 0.0 || any(notEqual(eyeOffset, vec2_splat(0.0)))) {
            faceUv.x += (faceUv.x - 0.5) * pull;
            faceUv += eyeOffset;
            uv = mapUv(faceUv, u_face_beauty[2], u_face_beauty[3]);
            filterSource = true;
        }
    }
    vec4 color = filterSource ? texture2D(s_face_source, sourceRows(uv)) : texture2D(s_source, sourceRows(uv));
    vec4 foreground = normalizeColor(color, u_input_color.x, u_input_color.z);
    foreground = softenSkin(foreground, uv, faceUv, v_face_weight);
    foreground = brightenSkin(foreground, faceUv, brightening);
    vec2 lipUv = faceUv - v_lip_motion.xy;
    float lipCenterX = u_lipstick[1].x + 0.5 * u_lipstick[1].z;
    lipUv.x = lipCenterX + (lipUv.x - lipCenterX) / v_lip_motion.z;
    foreground = tintLips(foreground, lipUv, lipstick);
    if (u_sampling[0].w > 0.5) {
        vec2 drawUv = v_texcoord0;
        if (warp) {
            vec2 delta = uv - originalUv;
            vec2 x = u_sampling[0].xy;
            vec2 y = u_sampling[1].xy;
            float determinant = x.x * y.y - x.y * y.x;
            if (abs(determinant) > 1.0e-8) {
                drawUv += vec2(y.y * delta.x - x.y * delta.y, x.x * delta.y - y.x * delta.x) / determinant;
            }
        }
        vec2 maskUv = mapUv(drawUv, u_sampling[2], u_sampling[3]);
        vec4 valid = u_sampling[4];
        float coverage = 0.0;
        vec2 halfTexel = vec2(u_sampling[2].w, u_sampling[3].w);
        vec2 texel = 2.0 * halfTexel;
        vec2 first = ceil((valid.xy - halfTexel) / texel);
        vec2 end = ceil((valid.xy + valid.zw - halfTexel) / texel);
        if (all(greaterThanEqual(maskUv, valid.xy)) && all(lessThan(maskUv, valid.xy + valid.zw)) &&
            all(greaterThan(end, first))) {
            maskUv = clamp(maskUv, first * texel + halfTexel, end * texel - halfTexel);
            maskUv.y = mix(maskUv.y, 1.0 - maskUv.y, u_input_flips.z);
            coverage = texture2D(s_mask, maskUv).r;
            coverage = mix(coverage, 1.0 - coverage, u_sampling[1].w);
        }
        foreground *= coverage;
        foreground += u_sampling[5] * (1.0 - foreground.a);
    }
    gl_FragColor = visibleAtDepth(v_targetcoord) ? foreground * u_input_flips.w : vec4_splat(0.0);
}
