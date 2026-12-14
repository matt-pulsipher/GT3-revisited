#version 450
// Stage 2: Cascaded Shadow Map alpha-test fragment shader (for foliage/fences; opaque passes skip texture work).
layout(location = 0) in vec2 v_uv;

layout(set = 2, binding = 0) uniform sampler2D u_tex;

layout(set = 3, binding = 0) uniform ShadowFragUniforms {
    vec4 params; // x: alpha_ref (<=0 disables alpha test)
} u;

void main() {
    if (u.params.x > 0.0) {
        if (texture(u_tex, v_uv).a < u.params.x) discard;
    }
}
