#version 450
// Fast 1-tap hardware-bilinear half-res HDR downsample (feeds both SSGI and DoF Pass 0, 4x L2 cache win!)
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_hdr;

layout(set = 2, binding = 0) uniform sampler2D u_hdr;

void main() {
    vec3 c = min(texture(u_hdr, v_uv).rgb, vec3(32.0));
    o_hdr = vec4(c, 1.0);
}
