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
// Motion blur's composite (tier2): the half-resolution blur (cinema_mblur.frag, MBLUR_HALF) laid over the full
// resolution picture by its share (a), upsampled from the four texels around each pixel weighted by their nearness and
// by how close their depth is to the pixel's, so the blur of what lies behind a sharp edge (a car's outline, a post)
// does not spread over it. It is alpha-blended onto the picture (a = the share): where nothing blurs, the fragment is
// discarded and the picture is neither read nor written (at 4K this pass is bound by memory), and no copy of the
// picture is made.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform HP sampler2D u_blur;       // the half-resolution blur: rgb, a its share
layout(set = 2, binding = 1) uniform sampler2D u_half_depth; // the scene's half-size R32F linear depth (nearest)
layout(set = 2, binding = 2) uniform sampler2D u_depth;      // the scene's reversed-Z depth (nearest)
// (The scene may be smaller than the picture, after the temporal upscaling: the depths are read by place.)

layout(set = 3, binding = 0) uniform MblurCompUniforms {
    vec4 proj; // x: proj[2][2], y: proj[2][3], zw: the picture's size
} u;

void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    ivec2 hs = textureSize(u_blur, 0);
    vec2 out_size = u.proj.zw;
    vec2 st = (vec2(p) + 0.5) * vec2(hs) / out_size - 0.5;
    vec2 inv_hs = 1.0 / vec2(hs);
    ivec2 b = ivec2(floor(st));
    vec2 f = st - vec2(b);
    ivec2 last = hs - 1;
    ivec2 q[4] = ivec2[4](clamp(b, ivec2(0), last), clamp(b + ivec2(1, 0), ivec2(0), last),
                          clamp(b + ivec2(0, 1), ivec2(0), last), clamp(b + ivec2(1, 1), ivec2(0), last));
    HP vec4 t[4] = vec4[4](texelFetch(u_blur, q[0], 0), texelFetch(u_blur, q[1], 0), texelFetch(u_blur, q[2], 0),
                        texelFetch(u_blur, q[3], 0));
    if (max(max(t[0].a, t[1].a), max(t[2].a, t[3].a)) < 1.0 / 512.0) discard;
    float z = texture(u_depth, (vec2(p) + 0.5) / out_size).r;
    float cd = z <= 1e-7 ? 10000.0 : u.proj.y / max(z + u.proj.x, 1e-7);
    float bw[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
    float inv_range = 1.0 / max(0.12 * cd, 0.15); // (a road seen at a grazing angle changes depth fast between texels)
    HP vec4 acc = vec4(0.0);
    float wsum = 0.0;
    for (int i = 0; i < 4; ++i) {
        float dd = (texture(u_half_depth, (vec2(q[i]) + 0.5) * inv_hs).r - cd) * inv_range;
        float w = bw[i] * exp(-dd * dd);
        acc += t[i] * w;
        wsum += w;
    }
    // None of the four at this pixel's depth (a thin part, an antenna, a post, finer than the half-resolution
    // texels): the pixel stays as it is rather than take the blur of what lies behind it.
    if (wsum < 0.05) discard;
    HP vec4 bl = acc / wsum;
    o_color = vec4(bl.rgb, clamp(bl.a, 0.0, 1.0));
}
