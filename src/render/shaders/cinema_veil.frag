#version 450
// Translucent smoke / dirt dust / rain & snow spray AO veil pass:
// Blends half-res GTAO smoothly toward 1.0 wherever an alpha-blended puff lies IN FRONT of opaque scenery,
// preventing hidden crowd/wall silhouettes from bleeding through thick rally dust or tire smoke while keeping
// cars in front of the dust plume 100% grounded!
layout(location = 0) in vec3 v_view_pos;
layout(location = 1) in vec3 v_view_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_prev_clip;
layout(location = 4) in vec2 v_clip_info;
layout(location = 5) in float v_color_a;

layout(set = 2, binding = 0) uniform sampler2D u_tex; // smoke/dust puff texture
layout(set = 2, binding = 1) uniform sampler2D u_dn;  // full-res aux_dn (linear eye depth in .w)

layout(set = 3, binding = 0) uniform VeilUniforms {
    vec4 inv_res; // xy: 1/hw, 1/hh; zw: 0
} u;

layout(location = 0) out vec4 o_ao;

void main() {
    vec2 uv = clamp(gl_FragCoord.xy * u.inv_res.xy, vec2(0.001), vec2(0.999));
    float puff_d = max(-v_view_pos.z, 0.01);
    float scene_d = texture(u_dn, uv).w;
    // Discard if puff is behind an opaque car or barrier in front of it
    if (scene_d > 0.05 && puff_d > scene_d + 0.20) discard;
    float tex_a = texture(u_tex, v_uv).a;
    float a = clamp(tex_a * v_color_a * 1.45, 0.0, 1.0);
    if (a <= 0.01) discard;
    o_ao = vec4(1.0, 1.0, 1.0, a);
}
