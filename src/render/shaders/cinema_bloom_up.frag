#version 450
// Progressive Optical Bloom Upsample: 9-Tap B-Spline Tent Upsample with per-mip Fraunhofer wavelength dispersion (weight_r/g/b).
// Longer red wavelengths diffract wider (outer mips carry warmer fringe) while inner mips stay tight and neutral-crisp.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_lower;  // coarser mip (9-tap tent upsampled)
layout(set = 2, binding = 1) uniform sampler2D u_higher; // finer mip at this resolution

layout(set = 3, binding = 0) uniform BloomUpUniforms {
    vec4 texel;      // xy: 1/lower_w, 1/lower_h; z: scatter weight; w: 1 = additive HDR pyramid (F8), 0 = convex mix (F6 solo)
    vec4 rgb_weight; // xyz: per-mip Fraunhofer wavelength dispersion weight (R, G, B); w: unused
} u;

void main() {
    vec2 t = u.texel.xy;
    vec3 up = vec3(0.0);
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

    vec3 hi = texture(u_higher, v_uv).rgb;
    vec3 disp = u.rgb_weight.rgb;
    if (u.texel.w > 0.5) {
        // Additive Fraunhofer multi-band diffraction pyramid
        o_color = vec4(hi + up * (disp * u.texel.z), 1.0);
    } else {
        // F6 solo convex blend with subtle wavelength dispersion
        o_color = vec4(mix(hi, up * disp, u.texel.z), 1.0);
    }
}
