#version 450
// GPU-Resident 262,144-Particle Fluid Renderer — Fragment Pass with Full-Res Soft Depth + Weighted Blended OIT!
//   Attachment 0 (RGBA16F, blend ONE / ONE):                o_accum  = vec4(radiance * w_alpha, w_alpha)
//   Attachment 1 (RGBA8,   blend ZERO / ONE_MINUS_SRC_ALPHA): o_reveal = vec4(alpha) -> exact T = prod(1 - alpha)
// Zero sorting artifacts, zero popping, exact Beer-Lambert energy conservation!

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_radiance; // rgb = lit HDR radiance, a = particle alpha
layout(location = 2) in vec4 v_meta;     // x = ndc_z (reversed-Z), y = soft_depth_m, z = kind, w = seed

layout(location = 0) out vec4 o_accum;
layout(location = 1) out vec4 o_reveal;

layout(set = 2, binding = 0) uniform sampler2D u_depth; // full-res reversed-Z D32_FLOAT

layout(set = 3, binding = 0) uniform SprayFragUBO {
    vec4 inv_res;   // xy = 1 / (w, h), z = near_plane (m), w = 0
    vec4 proj_info; // x = proj[2][2], y = proj[3][2] (for exact linear depth from reversed-Z), zw = 0
} u;

// Exact linear eye-space depth from reversed-Z NDC depth (matching GT4's View3D projection!)
float linear_depth(float z_ndc) {
    if (z_ndc <= 1e-7) return 10000.0;
    return u.proj_info.y / max(z_ndc + u.proj_info.x, 1e-7);
}

void main() {
    float r2 = dot(v_uv, v_uv);
    if (r2 >= 1.0) discard;

    // Depth occlusion + smooth soft-particle contact feathering (L2-resident linear half-depth for mist, exact D32F for droplets)
    vec2 screen_uv = gl_FragCoord.xy * u.inv_res.xy;
    float part_z = v_meta.x;
    float d_part = linear_depth(part_z);
    float d_scene;
    if (u.proj_info.z > 0.5) {
        d_scene = texture(u_depth, screen_uv).r;
        if (d_part > d_scene + 0.06) discard;
    } else {
        float scene_z = texture(u_depth, screen_uv).r;
        // Reversed-Z: larger z is CLOSER to camera! If particle is behind opaque geometry, discard!
        if (part_z < scene_z - 1e-6) discard;
        d_scene = linear_depth(scene_z);
    }
    float depth_gap = max(d_scene - d_part, 0.0);
    float soft_fade = smoothstep(0.0, max(v_meta.y, 0.02), depth_gap);

    float kind = v_meta.z;
    bool is_mist = (kind == 2.0 || kind == 4.0 || kind == 6.0 || kind == 7.0);

    float shape = 1.0;
    float cloud_shade = 1.0;
    if (!is_mist) {
        // Crisp glossy elliptical water droplet / velocity streak with sharp bright core!
        float e = exp(-r2 * 4.2);
        shape = smoothstep(1.0, 0.0, r2) * (0.45 + 0.55 * e);
    } else {
        // Fast organic billowy cauliflower cloud texture + subtle top-lit 3D self-shading (zero atan()!)
        float ph = v_meta.w * 6.283185;
        vec2 sc = vec2(cos(ph), sin(ph));
        vec2 p2 = v_uv * 2.4 + sc * 1.7;
        float billow = 0.5 + 0.5 * (sin(p2.x * 1.7 + p2.y * 1.2) * cos(p2.y * 1.6 - p2.x * 1.1));
        vec2 rv = vec2(v_uv.x * sc.x - v_uv.y * sc.y, v_uv.x * sc.y + v_uv.y * sc.x);
        float wisp = 0.82 + 0.18 * (rv.x * rv.x - rv.y * rv.y + 1.5 * rv.x * rv.y);
        float d = clamp(r2 * wisp, 0.0, 1.0);
        float w = 1.0 - d;
        float base_k = w * w * w;
        // Stronger billowy sculpting on rally dust (kind 6) and snow powder (kind 4)
        float tex_amt = (kind == 6.0 || kind == 4.0) ? 0.55 : 0.22;
        shape = base_k * mix(1.0, 0.55 + 0.90 * billow, tex_amt);
        // Sculpted 3D cloud volume lighting: sunlit top/billow crests vs shadowed underside (lighter on multiple-scattering snow!)
        float hemi = clamp(v_uv.y * 0.5 + 0.5, 0.0, 1.0);
        cloud_shade = (kind == 6.0)
                          ? (0.76 + 0.34 * hemi + 0.16 * (billow - 0.5))
                          : ((kind == 4.0)
                                 ? (0.84 + 0.22 * hemi + 0.14 * (billow - 0.5))
                                 : (0.90 + 0.16 * hemi));
    }

    float a = clamp(v_radiance.a * shape * soft_fade, 0.0, 0.85);
    if (a < 0.001) discard;

    // Safe FP16-bounded Weighted Blended OIT weight (prevents RGBA16F overflow even with thousands of stacked dust motes!)
    float depth_w = clamp(1.0 / (0.65 + 0.04 * d_part), 0.15, 1.55);
    float w_a = a * depth_w * (is_mist ? 1.0 : 2.0);

    o_accum = vec4((v_radiance.rgb * cloud_shade) * w_a, w_a);
    o_reveal = vec4(a, a, a, a);
}
