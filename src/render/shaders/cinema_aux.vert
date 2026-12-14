#version 450
// The aux G-buffer's vertex shader: the view-space position and normal, the previous frame's clip position and the
// vertex alpha. The fragment shader divides the previous clip position per pixel, so a large road quad that crosses
// prev w = 0 shows no seam in its velocity.
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;

layout(set = 1, binding = 0) uniform AuxVertUniforms {
    mat4 cur_mvp;
    mat4 prev_mvp;   // prev_vp * prev_world
    mat4 mv;
    mat4 normal_mv;  // upper 3x3: view-space normal matrix
    vec4 params;     // x: far clip (0: none), y: near clip (0.85 on the player's own car), z: 1 on cars, w: 0
} u;

layout(location = 0) out vec3 v_view_pos;
layout(location = 1) out vec3 v_view_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_prev_clip;
layout(location = 4) out vec2 v_clip_info; // x: far_diff, y: near_diff
layout(location = 5) out float v_color_a;

void main() {
    vec4 cur = u.cur_mvp * vec4(a_pos, 1.0);
    vec4 vp = u.mv * vec4(a_pos, 1.0);
    gl_Position = cur;
    v_view_pos = vp.xyz;
    v_view_normal = mat3(u.normal_mv) * a_normal;
    v_uv = a_uv;
    v_prev_clip = u.prev_mvp * vec4(a_pos, 1.0);
    float far_diff = u.params.x > 0.0 ? (-vp.z - u.params.x) : -1.0;
    float near_diff = u.params.y > 0.0 ? (u.params.y - (-vp.z)) : -1.0;
    v_clip_info = vec2(far_diff, near_diff);
    v_color_a = a_color.a;
}
