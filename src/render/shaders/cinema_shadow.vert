#version 450
// Stage 2: Cascaded Shadow Map (CSM) depth-only vertex shader (light-space orthographic projection).
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;

layout(set = 1, binding = 0) uniform ShadowVertUniforms {
    mat4 light_mvp;
} u;

layout(location = 0) out vec2 v_uv;

void main() {
    v_uv = a_uv;
    gl_Position = u.light_mvp * vec4(a_pos, 1.0);
}
