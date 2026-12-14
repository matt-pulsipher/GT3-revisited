#version 450
// Lightweight 3D HDR Car Emissive fragment shader (additive linear HDR lift matching model.frag's forward HDR formula).
layout(location = 0) in vec3 v_world;
layout(location = 1) in vec3 v_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_color;
layout(location = 4) in float v_fwd_dot;

layout(location = 0) out vec4 o_hdr;

layout(set = 2, binding = 0) uniform sampler2D u_tex;

layout(set = 3, binding = 0) uniform EmissiveFragUBO {
    vec4 cam_pos;  // xyz = eye world pos, w = mode (0 = emissive lamp lens, 1 = additive car glow)
    vec4 emission; // rgb = mat.emission + mat.lamp_emission * item.lamp, w = alpha_ref (<0 off)
    vec4 params;   // x = tint, y = alpha, z = inv_scale, w = textured (1 or 0)
} u;

void main() {
    vec4 t = u.params.w > 0.5 ? texture(u_tex, v_uv) : vec4(1.0);
    if (u.emission.w >= 0.0 && t.a * v_color.a <= u.emission.w) discard;

    if (u.cam_pos.w > 0.5) {
        // Additive car glows (glowing brake rotors, exhaust flames)
        vec3 base = max(t.rgb * v_color.rgb * u.params.x, vec3(0.0));
        float a = clamp(t.a * v_color.a * u.params.y, 0.0, 1.0);
        vec3 hdr = pow(base, vec3(2.2)) * (5.5 * a);
        o_hdr = vec4(hdr, 0.0);
        return;
    }

    vec3 n_em = normalize(v_normal);
    float fwd_dot = v_fwd_dot;
    if (!gl_FrontFacing) {
        n_em = -n_em;
        fwd_dot = -fwd_dot;
    }
    vec3 to_cam = normalize(u.cam_pos.xyz - v_world);
    float facing = max(dot(n_em, to_cam), 0.0);
    vec3 lens = max(t.rgb * u.emission.rgb, vec3(0.0));
    float is_red = clamp((lens.r - max(lens.g, lens.b)) * 3.0, 0.0, 1.0);
    // Forward-facing white/amber lenses -> high-intensity headlight beam lobe.
    // Side/roof white emissives (e.g. Le Mans backlit race number panels like #7 Bentley Speed 8)
    // stay gently backlit (0.35) so the black race number stays razor-sharp instead of blooming white!
    float head_w = smoothstep(0.28, 0.58, fwd_dot);
    float white_mul = mix(0.35, 2.5 + 22.0 * pow(facing, 1.8), head_w);
    float red_mul = 2.2 + 6.5 * pow(facing, 0.8);
    float hdr_mul = mix(white_mul, red_mul, is_red);
    vec3 hdr_srgb = pow(lens, vec3(1.5)) * (hdr_mul * u.params.z * u.params.x);
    vec3 hdr_lin = max(hdr_srgb, vec3(0.0));
    o_hdr = vec4(hdr_lin, 0.0);
}
