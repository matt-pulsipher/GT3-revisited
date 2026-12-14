#version 450
// Final Clean Cinema HDR Composite:
//   - Stage 1 (HDR): Linear HDR + Energy-Conserving Optical Glare/Bloom + Perceptual ICtCp Tone Mapping
//                    (Piecewise shoulder/toe curve + ITU-T T.302 ICtCp UCS in linear Rec.2020)
//   - Stage 2 (Optics): Multi-bounce GTAO contact shadows (paired with Two-Layer HDR Bokeh DoF & Tile Motion Blur)
//   - Stage 3 (Lighting): PBR Clearcoat/Asphalt + 2-Cascade CSM + 48 Dynamic 3D Lights + Subtle SSGI
//   - Stage 4 (Fluid): 3D Navier-Stokes GPU Fluid Grid + 131,072 Spray Particles (transmittance masks GTAO)
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_hdr;   // linear HDR scene (RGBA16F)
layout(set = 2, binding = 1) uniform sampler2D u_ao;    // blurred GTAO (white when off)
layout(set = 2, binding = 2) uniform sampler2D u_gi;    // blurred SSGI indirect bounce (black when off)
layout(set = 2, binding = 3) uniform sampler2D u_bloom; // energy-conserving Jimenez bloom (black when off)
layout(set = 2, binding = 4) uniform sampler2D u_spray;   // volumetric spray transmittance in .a (1.0 when clear/off)
layout(set = 2, binding = 5) uniform sampler2D u_autoexp; // 1x1 dual-stage auto-exposure state (.z = gain, 1.0 when off)

layout(set = 3, binding = 0) uniform CompositeUniforms {
    vec4 weights; // x: ao_w, y: tier3_w (ssgi), z: bloom_w, w: tonemap_w
    vec4 params;  // x: tier3_hdr_active (1=true HDR emitters present, 0=Tier 1/2 solo), y: exposure (1.00), z: unused, w: 0
} u;

vec3 lin_to_srgb(vec3 c) {
    return pow(clamp(c, vec3(0.0), vec3(1.0)), vec3(1.0 / 2.2));
}

// -----------------------------------------------------------------------------
// Perceptual Rec.2020 + ITU-T T.302 ICtCp Tone Mapping
//   - Operates in linear Rec.2020 at physical 100 cd/m^2 = 1.0 framebuffer scale
//   - SDR paper white = 250 cd/m^2 (fb = 2.5); sdrCorrectionFactor = 1.0 / 2.5
//   - Piecewise curve parameters:
//       alpha = 0.25, midPoint = 0.538, linearSection = 0.444, toeStrength = 1.280
//   - Unified Color Space: ITU-T T.302 ICtCp (PQ-encoded LMS)
//   - Hue-preserving chroma fade (0.98..1.16) blended with per-channel curve (ratio 0.6)
// -----------------------------------------------------------------------------

// Exact ITU-R BT.709 <-> BT.2020 linear RGB matrices (GLSL column-major)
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

// Vectorized SMPTE ST-2084 PQ EOTF / inverse-EOTF (1.0 fb <-> 100 cd/m^2)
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

// ITU-T T.302 Rec.2020 <-> ICtCp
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

    // 1. F7: Multi-bounce GTAO contact shadows (smoothly attenuated by volumetric spray/dust transmittance!)
    if (u.weights.x > 0.001) {
        float spray_T = clamp(texture(u_spray, v_uv).a, 0.0, 1.0);
        float ao = mix(1.0, texture(u_ao, v_uv).r, spray_T);
        vec3 multi_ao = mix(vec3(1.0), ao / max(1.0 - (1.0 - ao) * min(hdr, vec3(1.0)) * 0.55, vec3(0.25)), u.weights.x);
        hdr *= clamp(multi_ao, vec3(0.22), vec3(1.0));
    }

    // 2. F8: Subtle SSGI indirect colored bounce
    if (u.weights.y > 0.001) {
        hdr += texture(u_gi, v_uv).rgb * u.weights.y;
    }

    // 3. Fraunhofer optical glare/bloom + Dual-Stage Auto-Exposure + Perceptual ICtCp Tone Mapping
    float auto_gain = clamp(texelFetch(u_autoexp, ivec2(0, 0), 0).z, 0.72, 1.75);
    float total_exp = u.params.y * auto_gain;
    if (u.weights.z > 0.001 || u.weights.w > 0.001) {
        if (u.weights.z > 0.001) {
            // Wavelength dispersion is already baked per-mip into u_bloom via Fraunhofer RGB weights
            hdr += texture(u_bloom, v_uv).rgb * u.weights.z;
        }
        if (u.weights.w > 0.001) {
            vec3 mapped = tonemap_ictcp_sdr(hdr * total_exp);
            hdr = mix(clamp(hdr, vec3(0.0), vec3(1.0)), mapped, u.weights.w);
        } else if (u.params.x > 0.5) {
            // Lighting solo (without full ICtCp tone mapper): per-channel shoulder prevents hard HDR clipping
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
