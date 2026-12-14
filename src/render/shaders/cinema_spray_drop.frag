#version 450
// Full-Res Ballistic Physical Droplet / Gravel Clod / Snowflake Fragment Pass!
// Tiny 1-3 px crisp streaks alpha-blended directly onto full-res HDR scene (zero overdraw cost, razor sharp at 4K!).

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_radiance; // rgb = lit HDR radiance, a = particle alpha
layout(location = 2) in vec4 v_meta;     // x = ndc_z (reversed-Z), y = soft_depth_m, z = kind, w = seed

layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_depth; // full-res reversed-Z D32_FLOAT

layout(set = 3, binding = 0) uniform SprayFragUBO {
    vec4 inv_res;   // xy = 1 / (w, h), z = near_plane, w = 0
    vec4 proj_info; // x = proj[2][2], y = proj[2][3], zw = 0
} u;

float linear_depth(float z_ndc) {
    if (z_ndc <= 1e-7) return 10000.0;
    return u.proj_info.y / max(z_ndc + u.proj_info.x, 1e-7);
}

void main() {
    float r2 = dot(v_uv, v_uv);
    if (r2 >= 1.0) discard;

    vec2 screen_uv = gl_FragCoord.xy * u.inv_res.xy;
    float scene_z = texture(u_depth, screen_uv).r;
    float part_z = v_meta.x;
    if (part_z < scene_z - 1e-6) discard;

    float d_scene = linear_depth(scene_z);
    float d_part = linear_depth(part_z);
    float soft_fade = smoothstep(0.0, max(v_meta.y, 0.02), max(d_scene - d_part, 0.0));

    float e = exp(-r2 * 4.2);
    float shape = smoothstep(1.0, 0.0, r2) * (0.45 + 0.55 * e);
    float a = clamp(v_radiance.a * shape * soft_fade, 0.0, 0.90);
    if (a < 0.002) discard;

    o_color = vec4(v_radiance.rgb, a);
}
