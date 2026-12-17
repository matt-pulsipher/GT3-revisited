#version 450
#ifdef HALF
// (HALF: the half-precision build, CinemaPass's on Arm GPUs (GpuContext::half_precision_passes): HP marks what is
// worked out in mediump. Positions, texture coordinates and depths stay in full precision.)
precision highp int;
precision highp float;
#define HP mediump
#else
#define HP
#endif
// Bloom upsample: a 9-tap tent over the coarser mip, weighted per channel per mip (rgb_weight) so the outer mips
// spread warmer and the inner ones stay neutral.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform HP sampler2D u_lower;  // coarser mip (9-tap tent upsampled)
layout(set = 2, binding = 1) uniform HP sampler2D u_higher; // finer mip at this resolution

layout(set = 3, binding = 0) uniform BloomUpUniforms {
    vec4 texel;      // xy: 1/lower_w, 1/lower_h; z: scatter weight; w: 1 = added (tier3), 0 = mixed
    vec4 rgb_weight; // xyz: this mip's weight per channel; w: unused
} u;

void main() {
    vec2 t = u.texel.xy;
    HP vec3 up = vec3(0.0);
    up += texture(u_lower, clamp(v_uv + vec2(-1.0, -1.0) * t, vec2(0.001), vec2(0.999))).rgb * 1.0;
    up += texture(u_lower, clamp(v_uv + vec2( 0.0, -1.0) * t, vec2(0.001), vec2(0.999))).rgb * 2.0;
    up += texture(u_lower, clamp(v_uv + vec2( 1.0, -1.0) * t, vec2(0.001), vec2(0.999))).rgb * 1.0;
    up += texture(u_lower, clamp(v_uv + vec2(-1.0,  0.0) * t, vec2(0.001), vec2(0.999))).rgb * 2.0;
    up += texture(u_lower, clamp(v_uv,                        vec2(0.001), vec2(0.999))).rgb * 4.0;
    up += texture(u_lower, clamp(v_uv + vec2( 1.0,  0.0) * t, vec2(0.001), vec2(0.999))).rgb * 2.0;
    up += texture(u_lower, clamp(v_uv + vec2(-1.0,  1.0) * t, vec2(0.001), vec2(0.999))).rgb * 1.0;
    up += texture(u_lower, clamp(v_uv + vec2( 0.0,  1.0) * t, vec2(0.001), vec2(0.999))).rgb * 2.0;
    up += texture(u_lower, clamp(v_uv + vec2( 1.0,  1.0) * t, vec2(0.001), vec2(0.999))).rgb * 1.0;
    up *= (1.0 / 16.0);

    HP vec3 hi = texture(u_higher, v_uv).rgb;
    HP vec3 disp = u.rgb_weight.rgb;
    if (u.texel.w > 0.5) {
        // Tier3: the coarser mips added.
        o_color = vec4(hi + up * (disp * u.texel.z), 1.0);
    } else {
        // Without tier3: mixed in.
        o_color = vec4(mix(hi, up * disp, u.texel.z), 1.0);
    }
}
