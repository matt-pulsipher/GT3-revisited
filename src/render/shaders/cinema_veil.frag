#version 450
// Ambient occlusion under the game's own smoke, dust and spray: the blurred half-res GTAO is blended toward 1
// where such a puff lies in front of the scene, so the occlusion of walls and crowds hidden behind thick dust or
// smoke does not show through it. Cars in front of the puff keep theirs.
layout(location = 0) in vec3 v_view_pos;
layout(location = 1) in vec3 v_view_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_prev_clip;
layout(location = 4) in vec2 v_clip_info;
layout(location = 5) in float v_color_a;

layout(set = 2, binding = 0) uniform sampler2D u_tex; // the puff's texture
layout(set = 2, binding = 1) uniform sampler2D u_dn;  // half_dn_ (linear eye depth in .w)

layout(set = 3, binding = 0) uniform VeilUniforms {
    vec4 inv_res; // xy: 1/hw, 1/hh; zw: 0
} u;

layout(location = 0) out vec4 o_ao;

void main() {
    vec2 uv = clamp(gl_FragCoord.xy * u.inv_res.xy, vec2(0.001), vec2(0.999));
    float puff_d = max(-v_view_pos.z, 0.01);
    float scene_d = texture(u_dn, uv).w;
    // Behind the scene (a car or barrier in front of it): discarded.
    if (scene_d > 0.05 && puff_d > scene_d + 0.20) discard;
    float tex_a = texture(u_tex, v_uv).a;
    float a = clamp(tex_a * v_color_a * 1.45, 0.0, 1.0);
    if (a <= 0.01) discard;
    o_ao = vec4(1.0, 1.0, 1.0, a);
}
