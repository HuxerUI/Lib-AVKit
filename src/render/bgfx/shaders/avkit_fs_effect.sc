$input v_texcoord0

#include "avkit_effect.sh"

vec4 over(vec4 foreground, vec4 background) {
    return foreground + background * (1.0 - foreground.a);
}

vec4 page(vec2 uv, float turn) {
    // Invert a cylindrical fold within the exposed strip of the moving page.
    float edge = (1.0 - turn) * 1.12 - 0.06;
    float width = 0.06 + 0.12 * sin(turn * 3.14159265);
    float x = uv.x - edge;
    if (x > width) return vec4_splat(0.0);
    if (x <= 0.0) return avkitSample0(uv);
    float arc = asin(clamp(x / width, 0.0, 1.0));
    vec2 sourceUv = vec2(edge + arc * width, uv.y);
    vec4 color = avkitSample0(sourceUv);
    color.rgb *= 0.58 + 0.42 * cos(arc);
    return color;
}

vec3 lutColor(vec3 color, float size) {
    float blue = color.b * (size - 1.0);
    float slice = floor(blue);
    vec2 cell = (vec2(color.r, color.g) * (size - 1.0) + 0.5) / size;
    vec3 low = avkitSample1(vec2((slice + cell.x) / size, cell.y)).rgb;
    vec3 high = avkitSample1(vec2((min(slice + 1.0, size - 1.0) + cell.x) / size, cell.y)).rgb;
    return mix(low, high, fract(blue));
}

vec4 whipSample(vec2 uv, float travel, float direction) {
    float x = clamp(uv.x, 0.0, 1.0) - direction * travel;
    if (x >= 0.0 && x <= 1.0) return avkitSample0(vec2(x, uv.y));
    return avkitSample1(vec2(x + direction, uv.y));
}

vec4 whipPan(vec2 uv, float progress, vec2 params) {
    if (progress <= 0.0) return avkitSample0(uv);
    if (progress >= 1.0) return avkitSample1(uv);
    float direction = params.x < 0.0 ? -1.0 : 1.0;
    float travel = progress * progress * (3.0 - 2.0 * progress);
    // The smear follows the velocity of the cubic sweep and disappears as the picture settles.
    float shutter = clamp(params.y, 0.0, 0.28) * 4.0 * progress * (1.0 - progress);
    if (shutter <= 0.0) return whipSample(uv, travel, direction);
    vec4 sum = vec4_splat(0.0);
    for (int i = -8; i <= 8; ++i) {
        float tap = float(i);
        sum += whipSample(uv + vec2(tap * shutter * 0.125, 0.0), travel, direction) * (9.0 - abs(tap));
    }
    return sum / 81.0;
}

void main() {
    vec2 uv = v_texcoord0;
    float progress = avkitProgress();
    float kind = u_effect_frame.z;
    vec4 result = avkitSample0(uv);
    vec4 params = u_effect_params[0];
    if (kind < 0.5) {
        result = mix(result, avkitSample1(uv), progress);
    } else if (kind < 1.5) {
        float angle = params.x * 0.01745329;
        vec2 direction = vec2(cos(angle), sin(angle));
        float coordinate = dot(uv - vec2_splat(0.5), direction) / (abs(direction.x) + abs(direction.y)) + 0.5;
        float edge = mix(-params.y, 1.0 + params.y, progress);
        float coverage = params.y > 0.0 ? 1.0 - smoothstep(edge - params.y, edge + params.y, coordinate)
                                       : step(coordinate, edge);
        result = mix(result, avkitSample1(uv), coverage);
    } else if (kind < 2.5) {
        float luma = dot(result.rgb, vec3(0.2126, 0.7152, 0.0722));
        result.rgb = clamp(mix(vec3_splat(luma), result.rgb, params.y) * exp2(params.x),
                           vec3_splat(0.0), vec3_splat(result.a));
    } else if (kind < 3.5) {
        result = page(uv, clamp(params.x < 0.0 ? progress : params.x, 0.0, 1.0));
    } else if (kind < 4.5) {
        float turn = clamp(params.y < 0.0 ? progress : params.y, 0.0, 1.0);
        float caster = avkitSample1(uv - vec2(0.037, 0.008)).a;
        float visible = avkitSample1(uv).a;
        result.rgb *= 1.0 - clamp(caster - visible, 0.0, 1.0) * clamp(params.x, 0.0, 1.0) * sin(turn * 3.14159265);
    } else if (kind < 5.5) {
        result = over(avkitSample1(uv), result);
    } else if (kind < 6.5) {
        vec2 delta = vec2_splat(max(params.x, 0.0));
        result = result * 0.25 +
            (avkitSample0(uv + vec2(delta.x, 0.0)) + avkitSample0(uv - vec2(delta.x, 0.0)) +
             avkitSample0(uv + vec2(0.0, delta.y)) + avkitSample0(uv - vec2(0.0, delta.y))) * 0.125 +
            (avkitSample0(uv + delta) + avkitSample0(uv - delta) +
             avkitSample0(uv + vec2(delta.x, -delta.y)) + avkitSample0(uv + vec2(-delta.x, delta.y))) * 0.0625;
    } else if (kind < 7.5 && result.a > 0.0) {
        vec3 straight = clamp(result.rgb / result.a, vec3_splat(0.0), vec3_splat(1.0));
        result.rgb = mix(result.rgb, lutColor(straight, max(2.0, params.y)) * result.a, clamp(params.x, 0.0, 1.0));
    } else if (kind > 7.5 && kind < 8.5) {
        float coverage = avkitSample2(uv).r;
        coverage = mix(coverage, 1.0 - coverage, params.y);
        float feather = max(params.x * 0.5, 0.0);
        float weight = feather > 0.0 ? smoothstep(0.5 - feather, 0.5 + feather, coverage) : step(0.5, coverage);
        result = mix(result, avkitSample1(uv), weight);
    } else if (kind > 9.5 && kind < 10.5) {
        result = whipPan(uv, progress, params.xy);
    }
    gl_FragColor = result * u_effect_frame.w;
}
