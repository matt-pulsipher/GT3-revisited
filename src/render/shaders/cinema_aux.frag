#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef AUX_OPAQUE
layout(early_fragment_tests) in;
#endif
// The aux G-buffer (gbuffer.glsl), in a pass of its own (CinemaPass::encode_aux). GBUF_SHIFT: the same at outputs 1..3, in
// the scene's own pass after its last draws (the cars' glass: CinemaPass::encode_scene_glass), its picture at output 0
// left as it is.
layout(location = 0) in vec3 v_view_pos;
layout(location = 1) in vec3 v_view_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_prev_clip;
layout(location = 4) in vec2 v_clip_info;
layout(location = 5) in float v_color_a;

layout(set = 2, binding = 0) uniform sampler2D u_tex;

layout(set = 3, binding = 0) uniform AuxFragUniforms {
    vec4 params;   // gbuffer.glsl's uniforms
    vec4 view_up;
    vec4 inv_res;
    vec4 mat_diff;
} u;

#include "gbuffer.glsl"

#ifdef GBUF_SHIFT
layout(location = 1) out vec4 o_dn;
layout(location = 2) out vec4 o_vm;
layout(location = 3) out vec4 o_alb;
#else
layout(location = 0) out vec4 o_dn;
layout(location = 1) out vec4 o_vm;
layout(location = 2) out vec4 o_alb;
#endif

void main() {
#ifndef AUX_OPAQUE
    if (v_clip_info.x > 0.0 || v_clip_info.y > 0.0) discard;
#endif
    vec4 tex = texture(u_tex, v_uv);
#ifndef AUX_OPAQUE
    if (u.params.x > 0.0) {
        if (tex.a * v_color_a <= u.params.x) discard;
    }
#endif
    gbuffer_values(tex, v_view_pos, v_view_normal, v_prev_clip, v_color_a, gl_FragCoord, u.params, u.view_up, u.inv_res,
                   u.mat_diff, o_dn, o_vm, o_alb);
}
