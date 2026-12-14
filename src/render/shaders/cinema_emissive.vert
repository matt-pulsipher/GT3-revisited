#version 450
// The cars' emissive light (headlights, taillights, brake lights, brake rotors, exhaust flames), added to hdr_a_
// with a depth test (GEQUAL) against aux_depth_.
layout(location = 0) in vec3 a_pos;
layout(location = 1) in vec3 a_normal;
layout(location = 2) in vec2 a_uv;
layout(location = 3) in vec4 a_color;

layout(set = 1, binding = 0) uniform EmissiveVertUBO {
    mat4 mvp;
    mat4 model;
    mat4 normal_mat;
} u;

layout(location = 0) out vec3 v_world;
layout(location = 1) out vec3 v_normal;
layout(location = 2) out vec2 v_uv;
layout(location = 3) out vec4 v_color;
layout(location = 4) out float v_fwd_dot;

void main() {
    vec4 clip = u.mvp * vec4(a_pos, 1.0);
    // A small bias toward the camera (reversed Z) so the lenses pass GEQUAL against their own depth in aux_depth_.
    clip.z += 2.5e-5 * clip.w;
    gl_Position = clip;
    v_world = (u.model * vec4(a_pos, 1.0)).xyz;
    v_normal = mat3(u.normal_mat) * a_normal;
    v_uv = a_uv;
    v_color = a_color;
    // The car's world-space forward direction, in column 3 of normal_mat (0: unknown, every lens a headlight).
    vec3 car_fwd = u.normal_mat[3].xyz;
    float fwd_len = length(car_fwd);
    float nlen = length(v_normal);
    v_fwd_dot = (fwd_len > 0.5 && nlen > 1e-4) ? dot(v_normal / nlen, car_fwd / fwd_len) : 1.0;
}
