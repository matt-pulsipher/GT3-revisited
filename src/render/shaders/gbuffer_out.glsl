// model.frag's GBUF variants: the lighting passes' G-buffer (gbuffer.glsl) written at outputs 1..3 in the scene's own pass
// (View3D::draw), from model.vert's GBUF outputs and the primitive's own texture (u_tex, sampled as cinema_aux.frag
// samples it). The fragment the scene draws is the G-buffer's: its own tests have already passed or discarded it.
#include "gbuffer.glsl"

layout(location = 7) in vec3 v_g_view_pos;
layout(location = 8) in vec3 v_g_view_normal;
layout(location = 9) in vec4 v_g_prev_clip;
layout(location = 10) in vec3 v_g_uv_a; // the texture coordinates and the vertex alpha as stored

layout(set = 3, binding = 1) uniform GbufFragUniforms {
    vec4 params; // gbuffer.glsl's uniforms; params.x > 0: the player's own car nearer than this (m) writes what a
    vec4 view_up; //   pixel nothing wrote holds (cinema_aux.frag's near clip, CinemaPass::encode_aux)
    vec4 inv_res;
    vec4 mat_diff;
} g;

layout(location = 1) out vec4 o_g_dn;
layout(location = 2) out vec4 o_g_vm;
layout(location = 3) out vec4 o_g_alb;

void gbuffer_write() {
    if (g.params.x > 0.0 && -v_g_view_pos.z < g.params.x) {
        o_g_dn = kGbufClearDn, o_g_vm = kGbufClearVm, o_g_alb = kGbufClearAlb;
        return;
    }
    gbuffer_values(texture(u_tex, v_g_uv_a.xy), v_g_view_pos, v_g_view_normal, v_g_prev_clip, v_g_uv_a.z, gl_FragCoord,
                   g.params, g.view_up, g.inv_res, g.mat_diff, o_g_dn, o_g_vm, o_g_alb);
}
