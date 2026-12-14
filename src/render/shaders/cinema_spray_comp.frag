#version 450
// Energy-Conserving Full-Res Weighted Blended OIT Composite for 131,072 GPU Fluid Particles.
// Directly hardware-blends onto cur_hdr (src_color = ONE, dst_color = SRC_ALPHA, src_alpha = ZERO, dst_alpha = ONE):
//   dst.rgb = (avg_rad * opacity) * 1.0 + dst.rgb * T
// Eliminates full-res 4K cur_hdr read + alt_hdr ping-pong and discards transparent pixels!

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_accum;  // half-res RGBA16F weighted particle radiance + weight
layout(set = 2, binding = 1) uniform sampler2D u_reveal; // half-res RGBA8 exact transmittance T = prod(1 - alpha)

layout(set = 3, binding = 0) uniform SprayCompUBO {
    vec4 params; // x = active (1/0), yzw = unused
} u;

void main() {
    if (u.params.x < 0.5) discard;
    float T = clamp(texture(u_reveal, v_uv).a, 0.0, 1.0);
    float opacity = 1.0 - T;
    if (opacity < 1e-4) discard;
    vec4 accum = texture(u_accum, v_uv);
    if (accum.a < 1e-5) discard;

    vec3 avg_rad = accum.rgb / max(accum.a, 1e-5);
    o_color = vec4(avg_rad * opacity, T);
}
