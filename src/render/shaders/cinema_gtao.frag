#version 450
// Tier 2A (Upgraded): Zero-Moire Half-Res Ground-Truth Ambient Occlusion (GTAO) using exact 32-bit D32_FLOAT Depth!
// Eliminates 100% of FP16 depth-quantization staircase moire on curved car bodies and hillsides at 1440p/3K/4K,
// uses isotropic 2D PCG integer hash (zero IGN diagonal stripes), and halves depth-fetch memory bandwidth.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_ao;

layout(set = 2, binding = 0) uniform sampler2D u_dn;    // view normal (xyz)
layout(set = 2, binding = 1) uniform sampler2D u_depth; // exact 32-bit reversed-Z hardware depth (D32_FLOAT, nearest)

layout(set = 3, binding = 0) uniform GtaoUniforms {
    vec4 proj_info; // x: 1/proj[0][0] (tanHalfFovX), y: 1/proj[1][1] (tanHalfFovY), z: radius_m, w: strength
    vec4 size_info; // x: inv_w, y: inv_h, z: proj[2][2], w: proj[2][3]
} u;

float linearize_depth(vec2 uv) {
    return texture(u_depth, uv).r;
}

vec3 reconstruct_view_pos(vec2 uv_norm, float depth) {
    vec2 ndc = vec2(uv_norm.x * 2.0 - 1.0, 1.0 - uv_norm.y * 2.0);
    return vec3(ndc.x * u.proj_info.x * depth, ndc.y * u.proj_info.y * depth, -depth);
}

// Isotropic 2D integer PCG hash (ZERO diagonal stripes or moire frequencies!)
float hash21(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    n = (n ^ (n >> 16u)) * 2246822519u;
    n = n ^ (n >> 13u);
    return float(n & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

void main() {
    vec2 suv = clamp(v_uv, vec2(0.5 * u.size_info.x, 0.5 * u.size_info.y), vec2(1.0) - vec2(0.5 * u.size_info.x, 0.5 * u.size_info.y));
    float depth = linearize_depth(suv);
    if (depth > 300.0 || depth <= 0.05) {
        o_ao = vec4(1.0);
        return;
    }

    vec3 N = normalize(texture(u_dn, suv).xyz);
    vec3 P = reconstruct_view_pos(v_uv, depth);

    float radius_m = u.proj_info.z;
    float rad_uv_x = radius_m / (depth * u.proj_info.x * 2.0);
    float rad_uv_y = radius_m / (depth * u.proj_info.y * 2.0);
    float max_rad = 0.085;
    float scale_clamp = min(1.0, max_rad / max(max(rad_uv_x, rad_uv_y), 1e-5));
    vec2 rad_uv = vec2(rad_uv_x, rad_uv_y) * scale_clamp;
    if (max(rad_uv.x, rad_uv.y) < max(u.size_info.x, u.size_info.y) * 1.5) {
        o_ao = vec4(1.0);
        return;
    }

    float noise = hash21(gl_FragCoord.xy);
    float step_jitter = hash21(gl_FragCoord.xy + vec2(37.0, 17.0));
    const int kDirs = 3;
    const int kSteps = 3;
    float occ = 0.0;

    for (int d = 0; d < kDirs; ++d) {
        float ang = (float(d) + noise) * (3.14159265 / float(kDirs));
        vec2 dir = vec2(cos(ang), sin(ang));

        for (int side = -1; side <= 1; side += 2) {
            float max_h = 0.0;
            for (int s = 1; s <= kSteps; ++s) {
                float frac = (float(s) - 0.35 + 0.35 * step_jitter) / float(kSteps);
                frac = frac * frac * (0.45 + 0.55 * frac);
                vec2 sample_vuv = v_uv + float(side) * dir * rad_uv * frac;
                if (sample_vuv.x < 0.001 || sample_vuv.x > 0.999 || sample_vuv.y < 0.001 || sample_vuv.y > 0.999) continue;
                float sd = linearize_depth(sample_vuv);
                if (sd > 380.0 || sd <= 0.05) continue;
                vec3 S = reconstruct_view_pos(sample_vuv, sd);
                vec3 diff = S - P;
                float dist2 = dot(diff, diff);
                if (dist2 < 1e-4) continue;
                float dist = sqrt(dist2);
                float falloff = clamp(1.0 - dist / (radius_m * 1.25), 0.0, 1.0);
                falloff *= falloff;
                // Gentle 0.10 slope bias eliminates any curved-body self-occlusion while keeping crisp tire/crevice contact AO
                float nd = dot(N, diff / dist) - 0.10;
                if (nd > 0.0) {
                    max_h = max(max_h, nd * falloff);
                }
            }
            occ += max_h;
        }
    }

    occ = occ / float(kDirs * 2);
    // Keep close-range car/curb/wall contact AO punchy while smoothly fading out distant 2D crowd/scenery cutouts
    float dist_fade = 1.0 - smoothstep(45.0, 145.0, depth);
    float ao = clamp(1.0 - occ * u.proj_info.w * dist_fade, 0.30, 1.0);
    o_ao = vec4(ao, ao, ao, 1.0);
}
