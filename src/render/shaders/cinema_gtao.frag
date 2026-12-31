#version 450
// Ambient occlusion (tier2): GTAO at half resolution, 3 directions of 3 steps each way. The depth is 32-bit (FP16
// depth shows stair-step moire on car bodies and hillsides); the jitter is an integer hash, which leaves no
// diagonal stripes.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_ao;

layout(set = 2, binding = 0) uniform sampler2D u_dn;    // view normal (xyz)
layout(set = 2, binding = 1) uniform sampler2D u_depth; // half-res linear depth (R32F, nearest)

layout(set = 3, binding = 0) uniform GtaoUniforms {
    vec4 proj_info; // x: 1/proj[0][0] (tan of half the FOV in x), y: 1/proj[1][1] (in y), z: radius (m), w: strength
    vec4 size_info; // x: inv_w, y: inv_h, zw: the lens's offset (proj[2].xy: 0 but in a VR eye)
} u;

vec3 reconstruct_view_pos(vec2 uv_norm, float depth) {
    vec2 ndc = vec2(uv_norm.x * 2.0 - 1.0, 1.0 - uv_norm.y * 2.0) + u.size_info.zw;
    return vec3(ndc.x * u.proj_info.x * depth, ndc.y * u.proj_info.y * depth, -depth);
}

// An integer (PCG) hash of the pixel: no diagonal stripes or moire.
float hash21(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    n = (n ^ (n >> 16u)) * 2246822519u;
    n = n ^ (n >> 13u);
    return float(n & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

void main() {
    // The half-resolution depth comes from the top-left full-resolution sample of each 2x2 block.
    ivec2 px = ivec2(gl_FragCoord.xy);
    ivec2 size = textureSize(u_depth, 0);
    vec2 center = (vec2(px) * 2.0 + 0.5) * u.size_info.xy;
    float depth = texelFetch(u_depth, px, 0).r;
    if (depth > 300.0 || depth <= 0.05) {
        o_ao = vec4(1.0);
        return;
    }

    vec3 N = normalize(texelFetch(u_dn, px, 0).xyz);
    vec3 P = reconstruct_view_pos(center, depth);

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
                // Reconstruct at the actual depth tap. At grazing angles a fractional offset
                // paired with a neighbour's depth makes flat road appear to occlude itself.
                ivec2 tap = ivec2(sample_vuv * vec2(size));
                float sd = texelFetch(u_depth, tap, 0).r;
                if (sd > 380.0 || sd <= 0.05) continue;
                vec3 S = reconstruct_view_pos((vec2(tap) * 2.0 + 0.5) * u.size_info.xy, sd);
                vec3 diff = S - P;
                float dist2 = dot(diff, diff);
                if (dist2 < 1e-4) continue;
                float dist = sqrt(dist2);
                float falloff = clamp(1.0 - dist / (radius_m * 1.25), 0.0, 1.0);
                falloff *= falloff;
                // A 0.10 slope bias: curved bodies do not occlude themselves, tires and crevices still do.
                float nd = dot(N, diff / dist) - 0.10;
                if (nd > 0.0) {
                    max_h = max(max_h, nd * falloff);
                }
            }
            occ += max_h;
        }
    }

    occ = occ / float(kDirs * 2);
    // Faded out from 45 m to 145 m, away from the flat crowd and scenery cutouts in the distance.
    float dist_fade = 1.0 - smoothstep(45.0, 145.0, depth);
    float ao = clamp(1.0 - occ * u.proj_info.w * dist_fade, 0.30, 1.0);
    o_ao = vec4(ao, ao, ao, 1.0);
}
