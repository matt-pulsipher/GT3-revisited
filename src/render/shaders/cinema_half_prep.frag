#version 450
// The half-resolution G-buffer (hw x hh) in one pass, three targets:
//   o_dn    (RGBA16F): xyz the view normal, w the linear depth (the bilateral blurs, GTAO, SSGI, shadows)
//   o_depth (R32F):    the linear depth, 32-bit (FP16 would show moire)
//   o_vel   (RG16F):   the largest velocity of the 2x2 pixels, scaled by the shutter and capped (lower on cars),
//                      for motion blur
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_dn;
layout(location = 1) out float o_depth;
layout(location = 2) out vec2 o_vel;

layout(set = 2, binding = 0) uniform sampler2D u_dn;    // full-res aux_dn_ (dn_fmt_: the packed view normal)
layout(set = 2, binding = 1) uniform sampler2D u_vm;    // full-res aux_vm_ (RGBA16F)
layout(set = 2, binding = 2) uniform sampler2D u_depth; // full-res aux_depth_ (D32F, nearest)

layout(set = 3, binding = 0) uniform HalfPrepUBO {
    vec4 proj_info; // x: proj[2][2], y: proj[2][3], z: shutter scale, w: largest blur (UV)
    vec4 params;    // x: largest blur on cars (UV), y: full_w, z: full_h, w: 1 = write o_vel
} u;

float linearize_raw(float z) {
    if (z <= 1e-7) return 10000.0;
    return u.proj_info.y / max(z + u.proj_info.x, 1e-7);
}

vec2 decode_vel(ivec2 c) {
    vec4 vm = texelFetch(u_vm, c, 0);
    vec2 v = vm.xy * u.proj_info.z;
    if (vm.w >= 0.65) {
        v *= 0.24;
        float vl = length(v);
        float cap = min(u.proj_info.w, u.params.x);
        if (vl > cap) v *= (cap / vl);
    } else {
        float vl = length(v);
        if (vl > u.proj_info.w) v *= (u.proj_info.w / vl);
    }
    return v;
}

void main() {
    ivec2 full_max = ivec2(int(u.params.y) - 1, int(u.params.z) - 1);
    ivec2 hp = ivec2(gl_FragCoord.xy);
    ivec2 p00 = min(hp * 2, full_max);

    float z = texelFetch(u_depth, p00, 0).r;
    float d = linearize_raw(z);
    vec3 n = normalize(texelFetch(u_dn, p00, 0).xyz * 2.0 - 1.0);

    o_dn = vec4(n, d);
    o_depth = d;

    if (u.params.w > 0.5) {
        ivec2 p10 = min(p00 + ivec2(1, 0), full_max);
        ivec2 p01 = min(p00 + ivec2(0, 1), full_max);
        ivec2 p11 = min(p00 + ivec2(1, 1), full_max);

        vec2 best = decode_vel(p00);
        float bl2 = dot(best, best);
        vec2 v1 = decode_vel(p10); float l1 = dot(v1, v1); if (l1 > bl2) { best = v1; bl2 = l1; }
        vec2 v2 = decode_vel(p01); float l2 = dot(v2, v2); if (l2 > bl2) { best = v2; bl2 = l2; }
        vec2 v3 = decode_vel(p11); float l3 = dot(v3, v3); if (l3 > bl2) { best = v3; }
        o_vel = best;
    } else {
        o_vel = vec2(0.0);
    }
}
