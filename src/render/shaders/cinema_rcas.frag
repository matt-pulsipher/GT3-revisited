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
// FSR's robust contrast-adaptive sharpening (RCAS) on the picture cinema_taau.frag rebuilt, at its own size, before the
// passes after it: the pixel and its four neighbours (highlights compressed as cinema_taau.frag compresses them), a negative
// lobe no stronger than keeps the result within the neighbours' range, so edges get crisper without rings and flat areas
// are left alone. Not on the native picture, which the temporal anti-aliasing sharpens itself.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform HP sampler2D u_hdr; // the rebuilt picture (linear HDR)

layout(set = 3, binding = 0) uniform RcasUniforms {
    vec4 params; // x: the strength, a share of the strongest lobe (FSR's -3/16)
} u;

HP vec3 compress(HP vec3 c) { return c / (1.0 + max(max(c.r, c.g), c.b)); }

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy), last = textureSize(u_hdr, 0) - 1;
    HP vec3 e = compress(max(texelFetch(u_hdr, p, 0).rgb, vec3(0.0)));
    HP vec3 b = compress(max(texelFetch(u_hdr, clamp(p + ivec2(0, -1), ivec2(0), last), 0).rgb, vec3(0.0)));
    HP vec3 d = compress(max(texelFetch(u_hdr, clamp(p + ivec2(-1, 0), ivec2(0), last), 0).rgb, vec3(0.0)));
    HP vec3 f = compress(max(texelFetch(u_hdr, clamp(p + ivec2(1, 0), ivec2(0), last), 0).rgb, vec3(0.0)));
    HP vec3 h = compress(max(texelFetch(u_hdr, clamp(p + ivec2(0, 1), ivec2(0), last), 0).rgb, vec3(0.0)));
    HP vec3 mn = min(min(b, d), min(f, h)), mx = max(max(b, d), max(f, h));
    HP vec3 hit_min = min(mn, e) / (4.0 * mx + 1e-4);
    HP vec3 hit_max = (1.0 - max(mx, e)) / (4.0 * mn - 4.0 - 1e-4);
    HP vec3 lobe3 = max(-hit_min, hit_max);
    HP float lobe = clamp(max(max(lobe3.r, lobe3.g), lobe3.b), -0.1875, 0.0) * u.params.x;
    vec3 c = clamp((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), vec3(0.0), vec3(0.999));
    o_color = vec4(c / max(1.0 - max(max(c.r, c.g), c.b), 1e-3), 1.0);
}
