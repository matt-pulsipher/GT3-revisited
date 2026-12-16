#version 450
// Temporal anti-aliasing (tier3, CinemaOptions::temporal_aa): the lit linear HDR picture, drawn each frame a fraction of
// a pixel aside (View3D::draw's jitter), averaged with the frames before it along the motion vectors. The lighting reads
// one sample a pixel, so MSAA cannot smooth its edges, glints and ray-traced reflections; this does.
//   - The motion is the nearest surface's of the 3x3 pixels around, so a moving car's outline keeps its own history. Where
//     nothing was drawn (the sky) it follows the camera alone.
//   - The history is held to the range of this frame's 3x3 pixels (YCoCg, mean and deviation), so nothing trails.
//   - Both are weighed with the highlights compressed, so a single bright pixel does not flicker.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;   // the picture, lightly sharpened
layout(location = 1) out vec4 o_history; // what the next frame averages with

layout(set = 2, binding = 0) uniform sampler2D u_cur;   // linear HDR, this frame
layout(set = 2, binding = 1) uniform sampler2D u_hist;  // the last frame's o_history
layout(set = 2, binding = 2) uniform sampler2D u_vm;    // aux_vm_: xy the motion in UV, without the jitter
layout(set = 2, binding = 3) uniform sampler2D u_depth; // reversed-Z depth

layout(set = 3, binding = 0) uniform TaaUniforms {
    mat4 reproject; // this frame's clip space -> the last one's (both without the jitter)
    vec4 size;      // xy: 1 / size, zw: size
    vec4 params;    // x: 1 = the history is valid, y: the least weight of this frame, zw: the jitter (UV)
} u;

vec3 compress(vec3 c) { return c / (1.0 + max(max(c.r, c.g), c.b)); }
vec3 expand(vec3 c) { return c / max(1.0 - max(max(c.r, c.g), c.b), 1e-3); }
vec3 to_ycocg(vec3 c) {
    return vec3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}
vec3 to_rgb(vec3 c) {
    float t = c.x - c.z;
    return vec3(t + c.y, c.x + c.z, t - c.y);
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
    ivec2 px = ivec2(gl_FragCoord.xy), last = ivec2(u.size.zw) - 1;
    vec3 here = compress(max(texelFetch(u_cur, px, 0).rgb, vec3(0.0)));
    vec3 cur = to_ycocg(here);
    vec3 m1 = vec3(0.0), m2 = vec3(0.0), lo = cur, hi = cur;
    float near = -1.0;
    ivec2 near_px = px;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) {
            ivec2 q = clamp(px + ivec2(x, y), ivec2(0), last);
            vec3 s = to_ycocg(compress(max(texelFetch(u_cur, q, 0).rgb, vec3(0.0))));
            m1 += s, m2 += s * s, lo = min(lo, s), hi = max(hi, s);
            float z = texelFetch(u_depth, q, 0).r;
            if (z > near) near = z, near_px = q;
        }
    m1 /= 9.0;
    vec3 sigma = sqrt(max(m2 / 9.0 - m1 * m1, vec3(0.0)));

    vec2 motion;
    if (near > 1e-7) {
        motion = texelFetch(u_vm, near_px, 0).xy;
    } else {
        vec2 uv = v_uv - u.params.zw;
        vec4 was = u.reproject * vec4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
        motion = was.w > 1e-5 ? uv - vec2(was.x / was.w * 0.5 + 0.5, 0.5 - was.y / was.w * 0.5) : vec2(0.0);
    }
    vec2 prev = v_uv - motion;

    vec3 mean = cur;
    if (u.params.x > 0.5 && all(greaterThan(prev, vec2(0.0))) && all(lessThan(prev, vec2(1.0)))) {
        float moved = length(motion * u.size.zw);
        vec3 half_box = sigma * mix(1.5, 1.0, clamp(moved * 0.1, 0.0, 1.0)) + 1e-4;
        vec3 old = to_ycocg(compress(history(prev)));
        // Pulled towards the mean until it lies in the box (its hue kept, as a clamp per channel would not).
        vec3 off = old - m1;
        vec3 out_by = abs(off) / half_box;
        float k = max(max(out_by.x, out_by.y), out_by.z);
        if (k > 1.0) old = m1 + off / k;
        float weight = mix(u.params.y, u.params.y * 2.0, clamp(moved * 0.04, 0.0, 1.0));
        mean = mix(old, cur, weight);
    }
    vec3 kept = expand(clamp(to_rgb(mean), vec3(0.0), vec3(0.999)));
    if (any(isnan(kept)) || any(isinf(kept))) kept = expand(here);
    o_history = vec4(kept, 1.0);
    // The average softens the texture a little: some of its detail back, within this frame's own range.
    vec3 sharp = clamp(mean + (mean - m1) * 0.6, min(lo, mean), max(hi, mean));
    vec3 rgb = expand(clamp(to_rgb(sharp), vec3(0.0), vec3(0.999)));
    o_color = vec4(any(isnan(rgb)) || any(isinf(rgb)) ? kept : rgb, 1.0);
}
