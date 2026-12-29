#version 450
// Bloom downsample: a 13-tap downsample; the first pass also thresholds, compresses fireflies in the log domain
// and, without tier3, weights its taps by a Karis average.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_src;

layout(set = 3, binding = 0) uniform BloomDownUniforms {
    vec4 texel;  // xy: src texel size (1/src_w, 1/src_h), z: 1 = linear HDR input, w: 1 = no Karis average (tier3)
    vec4 params; // x: pass index (0: the prefilter pass), y: threshold, z: knee, w: lift for bright lights below 1
} u;

vec3 srgb_to_lin(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

vec3 prefilter(vec3 col) {
    vec3 lin = (u.texel.z > 0.5) ? max(col, vec3(0.0)) : srgb_to_lin(col);
    vec3 hdr = lin;
    if (u.params.w > 0.001) {
        float lum = max(max(lin.r, lin.g), lin.b);
        // Lifts lights a little below 1 (neon signs, streetlamps, windows); the lift fades out from 1.1 to 2.2, and HDR
        // lamps above 2.2 are left alone.
        float extra = smoothstep(0.76, 1.0, min(lum, 1.0)) * (1.0 - smoothstep(1.1, 2.2, lum));
        hdr = lin * (1.0 + u.params.w * extra * extra);
    }
    // Luminance above 6 rolls off logarithmically, hue kept, so specular spikes on car panels do not halo.
    float luma = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
    if (luma > 6.0) {
        float comp = 6.0 + 4.5 * log2(1.0 + (luma - 6.0) * 0.16);
        hdr *= (comp / max(luma, 1e-5));
    }
    float br = max(max(hdr.r, hdr.g), hdr.b);
    float thr = u.params.y;
    float knee = u.params.z;
    float soft = clamp(br - thr + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / max(4.0 * knee, 1e-5);
    float contrib = max(soft, br - thr) / max(br, 1e-5);
    return max(hdr * contrib, vec3(0.0));
}

float karis_w(vec3 c) {
    return 1.0 / (1.0 + dot(c, vec3(0.2126, 0.7152, 0.0722)));
}

vec3 sample_src(vec2 uv) {
    vec2 c = clamp(uv, vec2(0.5) * u.texel.xy, vec2(1.0) - vec2(0.5) * u.texel.xy);
    vec3 col = texture(u_src, c).rgb;
    return u.params.x < 0.5 ? prefilter(col) : col;
}

void main() {
    vec2 uv = v_uv;
    vec2 t = u.texel.xy;

    // Pass 0 (from the full-size scene): 5 bilinear taps cover the 4x4 footprint with fewer fetches and
    // prefilter evaluations than 13.
    if (u.params.x < 0.5) {
        vec3 g0 = sample_src(uv);
        vec3 g1 = sample_src(uv + vec2(-1.0, -1.0) * t);
        vec3 g2 = sample_src(uv + vec2( 1.0, -1.0) * t);
        vec3 g3 = sample_src(uv + vec2(-1.0,  1.0) * t);
        vec3 g4 = sample_src(uv + vec2( 1.0,  1.0) * t);
        if (u.texel.w < 0.5) {
            float w0 = karis_w(g0) * 0.5;
            float w1 = karis_w(g1) * 0.125;
            float w2 = karis_w(g2) * 0.125;
            float w3 = karis_w(g3) * 0.125;
            float w4 = karis_w(g4) * 0.125;
            o_color = vec4((g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / max(w0 + w1 + w2 + w3 + w4, 1e-5), 1.0);
        } else {
            o_color = vec4(g0 * 0.5 + (g1 + g2 + g3 + g4) * 0.125, 1.0);
        }
        return;
    }

    vec3 a = sample_src(uv + vec2(-2.0, -2.0) * t);
    vec3 b = sample_src(uv + vec2( 0.0, -2.0) * t);
    vec3 c = sample_src(uv + vec2( 2.0, -2.0) * t);
    vec3 d = sample_src(uv + vec2(-1.0, -1.0) * t);
    vec3 e = sample_src(uv + vec2( 1.0, -1.0) * t);
    vec3 f = sample_src(uv + vec2(-2.0,  0.0) * t);
    vec3 g = sample_src(uv);
    vec3 h = sample_src(uv + vec2( 2.0,  0.0) * t);
    vec3 i = sample_src(uv + vec2(-1.0,  1.0) * t);
    vec3 j = sample_src(uv + vec2( 1.0,  1.0) * t);
    vec3 k = sample_src(uv + vec2(-2.0,  2.0) * t);
    vec3 l = sample_src(uv + vec2( 0.0,  2.0) * t);
    vec3 m = sample_src(uv + vec2( 2.0,  2.0) * t);

    vec3 g0 = (d + e + i + j) * 0.25;
    vec3 g1 = (a + b + g + f) * 0.25;
    vec3 g2 = (b + c + h + g) * 0.25;
    vec3 g3 = (f + g + l + k) * 0.25;
    vec3 g4 = (g + h + m + l) * 0.25;

    o_color = vec4(g0 * 0.5 + (g1 + g2 + g3 + g4) * 0.125, 1.0);
}
