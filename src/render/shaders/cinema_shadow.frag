#version 450
// The cars' shadow maps (tier3): the alpha test; with no alpha test the texture is not read.
layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_tex;

layout(set = 3, binding = 0) uniform ShadowFragUniforms {
    vec4 params; // x: alpha reference (<= 0: no alpha test)
} u;

void main() {
    if (u.params.x > 0.0) {
        if (texture(u_tex, v_uv).a < u.params.x) discard;
    }
}
