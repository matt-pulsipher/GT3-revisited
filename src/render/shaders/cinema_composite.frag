#version 450
// The cinema passes' composite into the display picture: the linear HDR scene with ambient occlusion (tier2,
// faded behind the spray of tier4), SSGI (tier3) and bloom (tier1) applied, then auto exposure and the tone mapping
// (tier1: a piecewise toe/shoulder curve with a hue-preserving highlight fade in ICtCp, in linear Rec.2020).
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_hdr;   // linear HDR scene (RGBA16F)
layout(set = 2, binding = 1) uniform sampler2D u_ao;    // blurred GTAO (white when off)
layout(set = 2, binding = 2) uniform sampler2D u_gi;    // blurred SSGI indirect bounce (black when off)
layout(set = 2, binding = 3) uniform sampler2D u_bloom; // bloom (black when off)
layout(set = 2, binding = 4) uniform sampler2D u_spray;   // volumetric spray transmittance in .a (1.0 when clear/off)
layout(set = 2, binding = 5) uniform sampler2D u_autoexp; // 1x1 auto-exposure state (.z = gain, 1.0 when off)

layout(set = 3, binding = 0) uniform CompositeUniforms {
    vec4 weights; // x: ambient occlusion, y: SSGI, z: bloom, w: tone mapping
    vec4 params;  // x: 1 = tier3 (HDR lights in the scene), y: exposure (from the course's post grade), z: > 1 an HDR
                  // output (GpuContext::hdr_output) with this headroom over SDR white (linear out), else SDR, w: 0
} u;

vec3 lin_to_srgb(vec3 c) {
    return pow(clamp(c, vec3(0.0), vec3(1.0)), vec3(1.0 / 2.2));
}

// Tone mapping in linear Rec.2020, 1.0 = 100 cd/m^2, with SDR paper white at 250 cd/m^2 (2.5).
//   - The piecewise curve: alpha 0.25, mid point 0.538, linear section 0.444, toe strength 1.28.
//   - ICtCp (PQ-encoded LMS) for the hue-preserving chroma fade (0.98..1.16 of the paper white's I), mixed 0.6
//     with the per-channel curve.

// BT.709 <-> BT.2020 linear RGB matrices (column-major)
const mat3 kRec709ToRec2020 = mat3(
    0.6274039, 0.0690973, 0.0163914,
    0.3292830, 0.9195404, 0.0880133,
    0.0433131, 0.0113623, 0.8955953
);

const mat3 kRec2020ToRec709 = mat3(
     1.6604910, -0.1245505, -0.0181508,
    -0.5876411,  1.1328999, -0.1005789,
    -0.0728499, -0.0083494,  1.1187297
);

const float kTonePaperWhite = 2.5; // 250 cd/m^2 / 100 cd/m^2 reference luminance
const float kToneTargetUcsI = 0.602559155; // ST-2084 PQ(250 nits)

// Precomputed piecewise tone-curve constants for peakIntensity = 2.5:
//   k = (0.444 - 1.0) / (0.25 - 1.0) = 0.741333333
const float kToneMidPoint      = 0.538;
const float kToneLinearEnd     = 1.110;        // 0.444 * 2.5
const float kToneToeStrength   = 1.280;
const float kToneCurveKA       = 2.963333333;  // peak * lin + peak * k
const float kToneCurveKB       = -3.373351238; // -peak * k * exp(lin / k)
const float kToneCurveKC       = -0.539568345; // -1.0 / (k * peak)

vec3 tonemap_curve_v2(vec3 x) {
    vec3 xv = max(x, vec3(0.0));
    vec3 w_lin = smoothstep(vec3(0.0), vec3(kToneMidPoint), xv);
    vec3 toe_mapped = kToneMidPoint * pow(max(xv / kToneMidPoint, vec3(0.0)), vec3(kToneToeStrength));
    vec3 lower = mix(toe_mapped, xv, w_lin);
    vec3 shoulder = kToneCurveKA + kToneCurveKB * exp(xv * kToneCurveKC);
    return mix(shoulder, lower, step(xv, vec3(kToneLinearEnd)));
}

// SMPTE ST 2084 (PQ) EOTF and its inverse (1.0 <-> 100 cd/m^2)
vec3 inv_eotf_st2084(vec3 v) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    vec3 y = max(v, vec3(0.0)) * (100.0 / 10000.0);
    vec3 ym = pow(y, vec3(m1));
    return exp2(m2 * (log2(c1 + c2 * ym) - log2(1.0 + c3 * ym)));
}

vec3 eotf_st2084(vec3 n) {
    const float m1 = 0.1593017578125;
    const float m2 = 78.84375;
    const float c1 = 0.8359375;
    const float c2 = 18.8515625;
    const float c3 = 18.6875;
    vec3 nc = clamp(n, vec3(0.0), vec3(1.0));
    vec3 np = pow(nc, vec3(1.0 / m2));
    vec3 l = max(np - c1, vec3(0.0)) / max(c2 - c3 * np, vec3(1e-7));
    return pow(l, vec3(1.0 / m1)) * (10000.0 / 100.0);
}

// Rec.2020 <-> ICtCp
vec3 rgb2020_to_ictcp(vec3 rgb) {
    vec3 lms = vec3(
        (rgb.r * 1688.0 + rgb.g * 2146.0 + rgb.b * 262.0) / 4096.0,
        (rgb.r *  683.0 + rgb.g * 2951.0 + rgb.b * 462.0) / 4096.0,
        (rgb.r *   99.0 + rgb.g *  309.0 + rgb.b * 3688.0) / 4096.0
    );
    vec3 pq = inv_eotf_st2084(lms);
    return vec3(
        ( 2048.0 * pq.x +  2048.0 * pq.y) / 4096.0,
        ( 6610.0 * pq.x - 13613.0 * pq.y + 7003.0 * pq.z) / 4096.0,
        (17933.0 * pq.x - 17390.0 * pq.y -  543.0 * pq.z) / 4096.0
    );
}

vec3 ictcp_to_rgb2020(vec3 ictcp) {
    vec3 lms_pq = vec3(
        ictcp.x + 0.00860904 * ictcp.y + 0.11103  * ictcp.z,
        ictcp.x - 0.00860904 * ictcp.y - 0.11103  * ictcp.z,
        ictcp.x + 0.560031   * ictcp.y - 0.320627 * ictcp.z
    );
    vec3 lms = eotf_st2084(lms_pq);
    return max(vec3(
         3.43661   * lms.x - 2.50645   * lms.y + 0.0698454 * lms.z,
        -0.79133   * lms.x + 1.9836    * lms.y - 0.192271  * lms.z,
        -0.0259499 * lms.x - 0.0989137 * lms.y + 1.12486   * lms.z
    ), vec3(0.0));
}

// The same tone mapping with its shoulder at `peak` (the paper white's multiple: 1 = SDR white): the toe and the linear
// part, which do not depend on the peak, are the SDR curve's below 0.444 of SDR white; the highlights go on towards the
// peak and the chroma fade starts at it. Linear Rec.709 out, 1 = SDR white, up to `peak`.
vec3 tonemap_curve_peak(vec3 x, float peak) {
    const float k = 0.741333333; // (0.444 - 1) / (0.25 - 1)
    float ka = peak * (0.444 + k), kb = -peak * k * exp(0.444 / k), kc = -1.0 / (k * peak);
    vec3 xv = max(x, vec3(0.0));
    vec3 w_lin = smoothstep(vec3(0.0), vec3(kToneMidPoint), xv);
    vec3 toe_mapped = kToneMidPoint * pow(max(xv / kToneMidPoint, vec3(0.0)), vec3(kToneToeStrength));
    vec3 lower = mix(toe_mapped, xv, w_lin);
    vec3 shoulder = ka + kb * exp(xv * kc);
    return mix(shoulder, lower, step(xv, vec3(0.444 * peak)));
}

vec3 tonemap_ictcp_hdr(vec3 hdr_rec709, float headroom) {
    float peak = kTonePaperWhite * headroom;
    vec3 fb2020 = max(kRec709ToRec2020 * max(hdr_rec709, vec3(0.0)), vec3(0.0)) * kTonePaperWhite;
    vec3 ucs = rgb2020_to_ictcp(fb2020);
    vec3 skewed_rgb = tonemap_curve_peak(fb2020, peak);
    vec3 skewed_ucs = rgb2020_to_ictcp(skewed_rgb);
    float target_i = inv_eotf_st2084(vec3(peak)).x;
    float chroma_scale = 1.0 - smoothstep(0.98, 1.16, ucs.x / target_i);
    vec3 scaled_rgb = ictcp_to_rgb2020(vec3(skewed_ucs.x, ucs.y * chroma_scale, ucs.z * chroma_scale));
    vec3 out2020 = min(mix(skewed_rgb, scaled_rgb, 0.6), vec3(peak)) * (1.0 / kTonePaperWhite);
    return clamp(kRec2020ToRec709 * out2020, vec3(0.0), vec3(headroom));
}

// An HDR output's value for a tone-mapped one (1 = SDR white): below SDR white what the SDR output shows (it writes
// c^(1/2.2) and the display decodes it as sRGB), above it the value itself, so the mid tones look as they do in SDR.
vec3 hdr_display(vec3 c) {
    vec3 e = pow(clamp(c, vec3(0.0), vec3(1.0)), vec3(1.0 / 2.2));
    vec3 lo = mix(e / 12.92, pow((e + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), e));
    return mix(lo, c, step(vec3(1.0), c));
}

vec3 tonemap_ictcp_sdr(vec3 hdr_rec709) {
    // Convert SDR-normalized Rec.709 (1.0 = paper white) into Rec.2020 physical units (2.5 = 250 nits)
    vec3 fb2020 = max(kRec709ToRec2020 * max(hdr_rec709, vec3(0.0)), vec3(0.0)) * kTonePaperWhite;

    // 1. Original color in ICtCp UCS (separates perceptual luminance I and chroma Ct/Cp)
    vec3 ucs = rgb2020_to_ictcp(fb2020);

    // 2. Per-channel tone curve ("skewed" camera-like response)
    vec3 skewed_rgb = tonemap_curve_v2(fb2020);
    vec3 skewed_ucs = rgb2020_to_ictcp(skewed_rgb);

    // 3. Hue-preserving highlight chroma fade in ICtCp using skewed luminance for smooth rolloff
    float chroma_scale = 1.0 - smoothstep(0.98, 1.16, ucs.x / kToneTargetUcsI);
    vec3 scaled_ucs = vec3(skewed_ucs.x, ucs.y * chroma_scale, ucs.z * chroma_scale);
    vec3 scaled_rgb = ictcp_to_rgb2020(scaled_ucs);

    // 4. Blend per-channel (40%) + hue-preserving UCS (60%) in Rec.2020, apply SDR paper-white factor
    const float blend_ratio = 0.6;
    vec3 blended = mix(skewed_rgb, scaled_rgb, blend_ratio);
    vec3 out2020 = min(blended, vec3(kTonePaperWhite)) * (1.0 / kTonePaperWhite);

    return clamp(kRec2020ToRec709 * out2020, vec3(0.0), vec3(1.0));
}

void main() {
    vec4 base = texture(u_hdr, v_uv);
    vec3 hdr = max(base.rgb, vec3(0.0));

    // Ambient occlusion, multi-bounce, faded where the spray hides the surface (its transmittance).
    if (u.weights.x > 0.001) {
        float spray_T = clamp(texture(u_spray, v_uv).a, 0.0, 1.0);
        float ao = mix(1.0, texture(u_ao, v_uv).r, spray_T);
        vec3 multi_ao = mix(vec3(1.0), ao / max(1.0 - (1.0 - ao) * min(hdr, vec3(1.0)) * 0.55, vec3(0.25)), u.weights.x);
        hdr *= clamp(multi_ao, vec3(0.22), vec3(1.0));
    }

    // SSGI: the indirect bounce.
    if (u.weights.y > 0.001) {
        hdr += texture(u_gi, v_uv).rgb * u.weights.y;
    }

    // Bloom, auto exposure and tone mapping.
    float auto_gain = clamp(texelFetch(u_autoexp, ivec2(0, 0), 0).z, 0.72, 1.75);
    float total_exp = u.params.y * auto_gain;
    if (u.params.z > 1.0) {
        // An HDR output: as below, with the curves' shoulder at the display's headroom (linear out, 1 = SDR white).
        if (u.weights.z > 0.001) hdr += texture(u_bloom, v_uv).rgb * u.weights.z;
        vec3 mapped;
        if (u.weights.w > 0.001) {
            mapped = mix(clamp(hdr, vec3(0.0), vec3(1.0)), tonemap_ictcp_hdr(hdr * total_exp, u.params.z), u.weights.w);
        } else if (u.params.x > 0.5) {
            float peak = kTonePaperWhite * u.params.z;
            mapped = min(tonemap_curve_peak(hdr * (total_exp * kTonePaperWhite), peak), vec3(peak)) * (1.0 / kTonePaperWhite);
        } else {
            mapped = clamp(hdr, vec3(0.0), vec3(1.0));
        }
        o_color = vec4(hdr_display(mapped), 1.0);
        return;
    }
    if (u.weights.z > 0.001 || u.weights.w > 0.001) {
        if (u.weights.z > 0.001) {
            // (u_bloom already carries the per-channel mip weights.)
            hdr += texture(u_bloom, v_uv).rgb * u.weights.z;
        }
        if (u.weights.w > 0.001) {
            vec3 mapped = tonemap_ictcp_sdr(hdr * total_exp);
            hdr = mix(clamp(hdr, vec3(0.0), vec3(1.0)), mapped, u.weights.w);
        } else if (u.params.x > 0.5) {
            // Tier3 without the tone mapping: the per-channel curve instead of a hard clip.
            vec3 fb = hdr * (total_exp * kTonePaperWhite);
            hdr = min(tonemap_curve_v2(fb), vec3(kTonePaperWhite)) * (1.0 / kTonePaperWhite);
        } else {
            hdr = clamp(hdr, vec3(0.0), vec3(1.0));
        }
    } else if (u.params.x > 0.5) {
        vec3 fb = hdr * (total_exp * kTonePaperWhite);
        hdr = min(tonemap_curve_v2(fb), vec3(kTonePaperWhite)) * (1.0 / kTonePaperWhite);
    }

    o_color = vec4(lin_to_srgb(hdr), 1.0);
}
