#version 450
// The spray's weighted blended OIT composite (tier4), blended onto the full-size HDR scene in place
// (src_color ONE, dst_color SRC_ALPHA, src_alpha ZERO, dst_alpha ONE):
//   dst.rgb = avg_rad * opacity + dst.rgb * T
// Pixels with no spray are discarded.

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_accum;  // RGBA16F weighted radiance and weight
layout(set = 2, binding = 1) uniform sampler2D u_reveal; // RGBA8 transmittance T = prod(1 - alpha)

layout(set = 3, binding = 0) uniform SprayCompUBO {
    vec4 params; // x = 1: on, y: the share of the spray's opacity kept, zw = unused
} u;

void main() {
    if (u.params.x < 0.5) discard;
    float T = clamp(texture(u_reveal, v_uv).a, 0.0, 1.0);
    float opacity = (1.0 - T) * u.params.y;
    if (opacity < 1e-4) discard;
    vec4 accum = texture(u_accum, v_uv);
    if (accum.a < 1e-5) discard;

    vec3 avg_rad = accum.rgb / max(accum.a, 1e-5);
    o_color = vec4(avg_rad * opacity, 1.0 - opacity);
}
