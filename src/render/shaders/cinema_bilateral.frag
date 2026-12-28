#version 450
// A separable 7-tap bilateral blur weighted by depth and normal (the shadow mask, GTAO and SSGI).
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_out;

layout(set = 2, binding = 0) uniform sampler2D u_src;
layout(set = 2, binding = 1) uniform sampler2D u_dn; // half-res view normal (xyz) + linear depth (w): half_dn_

layout(set = 3, binding = 0) uniform BilateralUniforms {
    vec4 dir_step;  // xy: step in u_src UV space, zw: uv_scale for u_dn (pw/W, ph/H)
    vec4 params;    // x: depth sigma relative to depth, y: normal power, z: src_max_u, w: src_max_v
} u;

void main() {
    vec2 dn_uv = v_uv * u.dir_step.zw;
    vec4 c_dn = texture(u_dn, dn_uv);
    float cd = c_dn.w;
    vec3 cn = c_dn.xyz;
    vec4 c_val = texture(u_src, v_uv);
    if (cd > 400.0 || cd <= 0.05) {
        o_out = c_val;
        return;
    }

    const float kGauss[4] = float[4](0.234637, 0.201117, 0.125698, 0.055866);
    vec4 sum = c_val * kGauss[0];
    float wsum = kGauss[0];
    float inv_ds = 1.0 / max(cd * u.params.x, 0.08);

    for (int i = -3; i <= 3; ++i) {
        if (i == 0) continue;
        vec2 suv = clamp(v_uv + u.dir_step.xy * float(i), vec2(0.0), u.params.zw);
        vec4 s_dn = texture(u_dn, suv * u.dir_step.zw);
        float dd = (s_dn.w - cd) * inv_ds;
        float dw = exp(-dd * dd);
        float nw = pow(clamp(dot(cn, s_dn.xyz), 0.0, 1.0), u.params.y);
        float w = kGauss[abs(i)] * dw * nw;
        sum += texture(u_src, suv) * w;
        wsum += w;
    }

    o_out = sum / max(wsum, 1e-5);
}
