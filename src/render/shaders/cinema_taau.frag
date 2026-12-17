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
// Temporal upscaling (tier3, CinemaOptions::upscale): the picture rebuilt at its own size from the scene drawn smaller
// (in_size), each frame a fraction of one of its pixels aside (View3D::draw's jitter), and the frames before it.
//   - This frame's colour at each pixel of the picture: the scene's 3 x 3 samples around it weighted by a Lanczos-2
//     window of their distance (in the scene's pixels), held within the range of those samples (no ringing).
//   - The history (at the picture's size) along the motion of the nearest surface of the 3 x 3, held to the range of
//     this frame's samples there (YCoCg mean and deviation), so nothing trails.
//   - The two mixed by how near this frame's samples fall to the pixel: one lying on it counts for much, one a pixel
//     away for little, so over the frames each pixel takes in the samples that landed on it.
//   - Weighed with the highlights compressed, so a single bright sample does not flicker.
//   - Not sharpened as the native one is: pulled towards its scene samples' range, which spans more of the picture, an edge
//     went back to the scene's steps.
//   - Where the surface was hidden the frame before (the last frame's depth there nearer than this surface was then:
//     the ground a car has just uncovered), the history is dropped, as FSR 2's depth clip drops it.
layout(location = 0) in vec2 v_uv;
#ifdef HALF
// (The history alone: the sharpening reads the picture from it, so it is written to memory once, as Mali's bandwidth
// wants. Without HALF also the picture in the HDR format, which the sharpening reads.)
layout(location = 0) out vec4 o_history;
#else
layout(location = 0) out vec4 o_color;   // the picture
layout(location = 1) out vec4 o_history; // what the next frame averages with
#endif

layout(set = 2, binding = 0) uniform HP sampler2D u_cur;   // linear HDR, this frame, the scene's size
layout(set = 2, binding = 1) uniform HP sampler2D u_hist;  // the last frame's o_history, the picture's size
layout(set = 2, binding = 2) uniform sampler2D u_vm;    // aux_vm_: xy the motion in UV, without the jitter
layout(set = 2, binding = 3) uniform sampler2D u_depth; // reversed-Z depth, the scene's size
layout(set = 2, binding = 4) uniform sampler2D u_prev_depth; // the last frame's linear depth, half the scene's size

layout(set = 3, binding = 0) uniform TaauUniforms {
    mat4 reproject; // this frame's clip space -> the last one's (both without the jitter)
    vec4 size;      // the picture: xy 1 / size, zw size
    vec4 params;    // x: 1 = the history is valid, y: the current frame's weight at the scene's own size, zw: the jitter (UV)
    vec4 in_size;   // the scene: xy 1 / size, zw size
    vec4 extra;     // xy: the scene's share of the picture each way, zw: 0
    mat4 inv_view;  // this frame's view -> world
    mat4 prev_view; // world -> the last frame's view
    vec4 lens;      // x, y: the projection's [2][2] and [2][3] (linear depth = y / (z + x)); z, w: tan of the half angles
} u;

vec3 compress(vec3 c) { return c / (1.0 + max(max(c.r, c.g), c.b)); }
#ifdef HALF
HP vec3 compress_hp(HP vec3 c) { return c / (1.0 + max(max(c.r, c.g), c.b)); }
HP vec3 to_ycocg_hp(HP vec3 c) {
    return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
#define kRangeStart 60000.0 // (within half precision's range)
#else
#define compress_hp compress
#define to_ycocg_hp to_ycocg
#define kRangeStart 1e9
#endif
vec3 expand(vec3 c) { return c / max(1.0 - max(max(c.r, c.g), c.b), 1e-3); }
vec3 to_ycocg(vec3 c) {
    return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
vec3 to_rgb(vec3 c) {
    float t = c.x - c.z;
    return vec3(t + c.y, c.x + c.z, t - c.y);
}

// The Lanczos-2 window of a squared distance below 4 (FSR's polynomial form), 0 beyond.
float lanczos2(float d2) {
    if (d2 >= 4.0) return 0.0;
    float a = 0.4 * d2 - 1.0, b = 0.25 * d2 - 1.0;
    return (1.5625 * a * a - 0.5625) * (b * b);
}

// The history by a Catmull-Rom filter in five bilinear taps: no blur builds up while the picture moves.
vec3 history(vec2 uv) {
    vec2 p = uv * u.size.zw;
    vec2 c = floor(p - 0.5) + 0.5;
    vec2 f = p - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (c - 1.0) * u.size.xy, t12 = (c + w2 / w12) * u.size.xy, t3 = (c + 2.0) * u.size.xy;
    float a = w12.x * w0.y, b = w0.x * w12.y, m = w12.x * w12.y, d = w3.x * w12.y, e = w12.x * w3.y;
    vec3 s = texture(u_hist, vec2(t12.x, t0.y)).rgb * a + texture(u_hist, vec2(t0.x, t12.y)).rgb * b +
             texture(u_hist, t12).rgb * m + texture(u_hist, vec2(t3.x, t12.y)).rgb * d +
             texture(u_hist, vec2(t12.x, t3.y)).rgb * e;
    return max(s / (a + b + m + d + e), vec3(0.0));
}

void main() {
    // The pixel's centre in the scene's pixels: the scene was drawn shifted by the jitter, so a point at v_uv in the
    // picture (still) lies at v_uv + jitter there.
    vec2 at = (v_uv + u.params.zw) * u.in_size.zw - 0.5;
    ivec2 centre = ivec2(floor(at + 0.5)), last = ivec2(u.in_size.zw) - 1;
    // (The samples' mean and deviation in full precision: their difference is small.)
    HP vec3 sum = vec3(0.0);
    vec3 m1 = vec3(0.0), m2 = vec3(0.0);
    HP vec3 lo = vec3(kRangeStart), hi = vec3(-kRangeStart);
    float wsum = 0.0, nearest_d2 = 8.0, near = -1.0;
    ivec2 near_px = clamp(centre, ivec2(0), last);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            ivec2 q = clamp(centre + ivec2(x, y), ivec2(0), last);
            HP vec3 s = compress_hp(max(texelFetch(u_cur, q, 0).rgb, vec3(0.0)));
            vec2 d = vec2(centre + ivec2(x, y)) - at;
            float d2 = dot(d, d);
            float w = lanczos2(d2);
            sum += s * w, wsum += w;
            nearest_d2 = min(nearest_d2, d2);
            HP vec3 c = to_ycocg_hp(s);
            m1 += c, m2 += c * c, lo = min(lo, c), hi = max(hi, c);
            float z = texelFetch(u_depth, q, 0).r;
            if (z > near) near = z, near_px = q;
        }
    m1 /= 9.0;
    vec3 sigma = sqrt(max(m2 / 9.0 - m1 * m1, vec3(0.0)));
    // This frame's colour, held within its samples' range (the window's negative lobes would ring at edges).
    vec3 cur = clamp(to_ycocg(sum / max(wsum, 1e-4)), lo, hi);

    vec2 motion;
    if (near > 1e-7) {
        motion = texelFetch(u_vm, near_px, 0).xy;
    } else {
        vec4 was = u.reproject * vec4(v_uv.x * 2.0 - 1.0, 1.0 - v_uv.y * 2.0, 0.0, 1.0);
        motion = was.w > 1e-5 ? v_uv - vec2(was.x / was.w * 0.5 + 0.5, 0.5 - was.y / was.w * 0.5) : vec2(0.0);
    }
    vec2 prev = v_uv - motion;

    // Disocclusion: the nearest sample's point, seen from the last frame's eye, against the last frame's depth there.
    bool uncovered = false;
    if (near > 1e-7 && u.params.x > 0.5) {
        float lin = u.lens.y / max(near + u.lens.x, 1e-7);
        vec2 suv = (vec2(near_px) + 0.5) * u.in_size.xy - u.params.zw; // (the sample's point, without the jitter)
        vec2 ndc = vec2(suv.x * 2.0 - 1.0, 1.0 - suv.y * 2.0);
        vec3 world = (u.inv_view * vec4(ndc.x * u.lens.z * lin, ndc.y * u.lens.w * lin, -lin, 1.0)).xyz;
        float then = -(u.prev_view * vec4(world, 1.0)).z;
        // The farthest of the 2 x 2 texels around (an edge between them is not a disocclusion).
        vec2 dsize = vec2(textureSize(u_prev_depth, 0));
        ivec2 d0 = ivec2(floor(prev * dsize - 0.5)), dl = ivec2(dsize) - 1;
        float far_then = 0.0;
        for (int k = 0; k < 4; ++k) far_then = max(far_then, texelFetch(u_prev_depth, clamp(d0 + ivec2(k & 1, k >> 1), ivec2(0), dl), 0).r);
        uncovered = far_then > 0.05 && then - far_then > 0.03 * then + 0.05;
    }

    vec3 mean = cur;
    if (u.params.x > 0.5 && !uncovered && all(greaterThan(prev, vec2(0.0))) && all(lessThan(prev, vec2(1.0)))) {
        float moved = length(motion * u.size.zw);
        vec3 half_box = sigma * mix(1.5, 1.0, clamp(moved * 0.1, 0.0, 1.0)) + 1e-4;
        vec3 old = to_ycocg(compress(history(prev)));
        // Pulled towards the mean until it lies in the box (its hue kept, as a clamp per channel would not).
        vec3 off = old - m1;
        vec3 out_by = abs(off) / half_box;
        float k = max(max(out_by.x, out_by.y), out_by.z);
        if (k > 1.0) old = m1 + off / k;
        // The current frame's weight: as at the scene's own size where a sample lies on the pixel (in the picture's
        // pixels), divided by the share of the pixels a frame samples, so a pixel's history spans as many of its own
        // samples; little where the nearest lies a pixel of the picture away. More while moving, as the native one.
        float share = u.extra.x * u.extra.y;
        float d_out2 = nearest_d2 / max(share, 1e-3);
        float landed = exp(-d_out2 * 2.0);
        float base = mix(u.params.y, u.params.y * 2.0, clamp(moved * 0.04, 0.0, 1.0));
        float weight = clamp(base / max(share, 0.25) * landed, 0.02, 0.8);
        mean = mix(old, cur, weight);
    }
    vec3 kept = expand(clamp(to_rgb(mean), vec3(0.0), vec3(0.999)));
    if (any(isnan(kept)) || any(isinf(kept))) kept = expand(clamp(to_rgb(cur), vec3(0.0), vec3(0.999)));
    o_history = vec4(kept, 1.0);
#ifndef HALF
    o_color = vec4(kept, 1.0);
#endif
}
