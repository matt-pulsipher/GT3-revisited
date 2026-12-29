#version 450
// Tier3's SSGI: indirect light from the lit scene at half resolution, 4 directions of 3 steps each, from the
// 32-bit linear depth, jittered by an integer (PCG) hash.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_gi;

layout(set = 2, binding = 0) uniform sampler2D u_hdr;   // the lit linear HDR scene at half resolution (hdr_rgb_fmt_)
layout(set = 2, binding = 1) uniform sampler2D u_dn;    // view normal (xyz)
layout(set = 2, binding = 2) uniform sampler2D u_alb;   // surface albedo (rgb)
layout(set = 2, binding = 3) uniform sampler2D u_depth; // half-res linear depth (R32F, nearest)

layout(set = 3, binding = 0) uniform SsgiUBO {
    vec4 proj_info; // x: tan_x, y: tan_y, z: radius_m (5.0), w: strength (0.45)
    vec4 size_info; // x: inv_w, y: inv_h, zw: the lens's offset (proj[2].xy: 0 but in a VR eye)
} u;

float linearize_depth(vec2 uv) {
    return texture(u_depth, uv).r;
}

vec3 reconstruct_view_pos(vec2 uv, float depth) {
    vec2 ndc = vec2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0) + u.size_info.zw;
    return vec3(ndc.x * u.proj_info.x * depth, ndc.y * u.proj_info.y * depth, -depth);
}

float hash21(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    n = (n ^ (n >> 16u)) * 2246822519u;
    n = n ^ (n >> 13u);
    return float(n & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

void main() {
    float depth = linearize_depth(v_uv);
    if (depth <= 0.1 || depth > 180.0) {
        o_gi = vec4(0.0);
        return;
    }

    vec3 N = texture(u_dn, v_uv).xyz;
    vec3 P = reconstruct_view_pos(v_uv, depth);
    float radius_m = u.proj_info.z;

    float rad_x = radius_m / (depth * u.proj_info.x * 2.0);
    float rad_y = radius_m / (depth * u.proj_info.y * 2.0);
    float clamp_sc = min(1.0, 0.14 / max(max(rad_x, rad_y), 1e-5));
    vec2 rad_uv = vec2(rad_x, rad_y) * clamp_sc;
    if (max(rad_uv.x, rad_uv.y) < max(u.size_info.x, u.size_info.y) * 1.5) {
        o_gi = vec4(0.0);
        return;
    }

    float noise = hash21(gl_FragCoord.xy);
    float jitter = hash21(gl_FragCoord.xy + vec2(19.0, 53.0));
    const int kDirs = 4;
    const int kSteps = 3;

    vec3 gi_acc = vec3(0.0);
    for (int d = 0; d < kDirs; ++d) {
        float ang = (float(d) + noise) * (6.2831853 / float(kDirs));
        vec2 dir = vec2(cos(ang), sin(ang));
        float max_elev = -0.15;

        for (int s = 1; s <= kSteps; ++s) {
            float frac = (float(s) - 0.35 + 0.35 * jitter) / float(kSteps);
            frac = frac * frac;
            vec2 suv = v_uv + dir * rad_uv * frac;
            if (suv.x < 0.005 || suv.x > 0.995 || suv.y < 0.005 || suv.y > 0.995) continue;

            float sd = linearize_depth(suv);
            if (sd <= 0.1 || sd > 260.0) continue;

            vec3 S = reconstruct_view_pos(suv, sd);
            vec3 diff = S - P;
            float dist2 = dot(diff, diff);
            if (dist2 < 0.02 || dist2 > radius_m * radius_m * 1.6) continue;

            float dist = sqrt(dist2);
            vec3 L = diff / dist;
            float ndl = dot(N, L);
            if (ndl <= max_elev || ndl <= 0.10) continue;

            vec3 SN = texture(u_dn, suv).xyz;
            float back_face = clamp(dot(SN, -L) * 0.7 + 0.35, 0.0, 1.0);
            float falloff = clamp(1.0 - dist / (radius_m * 1.25), 0.0, 1.0);
            falloff *= falloff;

            vec3 s_hdr = min(texture(u_hdr, suv).rgb, vec3(6.0));
            float w = (ndl - max(max_elev, 0.0)) * back_face * falloff;
            gi_acc += s_hdr * w;
            max_elev = ndl;
        }
    }

    vec3 albedo = pow(max(texture(u_alb, v_uv).rgb, vec3(0.05)), vec3(2.2));
    float dist_fade = 1.0 - smoothstep(100.0, 180.0, depth);
    vec3 bounce = (gi_acc / float(kDirs)) * albedo * (u.proj_info.w * dist_fade);
    o_gi = vec4(clamp(bounce, vec3(0.0), vec3(1.2)), 1.0);
}
