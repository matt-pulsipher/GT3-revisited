#version 450
// GT3's camera-facing tyre puffs, already sorted back to front.
layout(location = 0) in vec3 a_pos;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;

layout(set = 1, binding = 0) uniform VeilVertex {
    mat4 mvp;
} u;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_color;

void main() {
    gl_Position = u.mvp * vec4(a_pos, 1.0);
    v_uv = a_uv;
    v_color = a_color;
}
