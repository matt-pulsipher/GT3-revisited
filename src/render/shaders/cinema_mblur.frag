#version 450
// Motion blur (tier2): 6 to 12 taps along the largest velocity around the pixel (cinema_mblur_tile's neighbor max
// of 16x16 tiles), weighted by depth so near and far objects blur over each other correctly.
//   - The tile lookup is jittered, so tile edges leave no seams. Cars blur far less than what they pass.
//   - On-board cameras use a shorter shutter and a lower cap than replay cameras.
//
// MBLUR_HALF: the same gather at half resolution (one texel for each 2x2 pixels), into rgb with a in the share of the
// blur to lay over the full-resolution picture (cinema_mblur_comp.frag). The blur itself is soft, so a quarter of the
// pixels draw it; the full-resolution composite keeps the sharp picture where nothing moves (the followed car) and
// along depth edges.
layout(location = 0) in vec2 v_uv;
#ifdef MBLUR_HALF
layout(location = 0) out vec4 o_blur;
#else
layout(location = 0) out vec4 o_color;
#endif

layout(set = 2, binding = 0) uniform sampler2D u_color;      // linear HDR scene color (RGBA16F)
layout(set = 2, binding = 1) uniform sampler2D u_depth;      // full-res reversed-Z depth (center pixel)
layout(set = 2, binding = 2) uniform sampler2D u_vm;         // full-res velocity, material class (center pixel)
layout(set = 2, binding = 3) uniform sampler2D u_neigh;      // 1/16-res neighbor-max velocity (RG16F, nearest)
layout(set = 2, binding = 4) uniform sampler2D u_half_depth; // half-res R32F linear depth (the taps)
layout(set = 2, binding = 5) uniform sampler2D u_half_vel;   // half-res RG16F decoded velocity (the taps)

layout(set = 3, binding = 0) uniform MblurUniforms {
    vec4 params;     // x: shutter scale (for the frame time), y: largest blur (UV), z: 1 = on, w: inv_w
    vec4 size_info;  // x: inv_h, y: largest blur on cars (UV), z: proj[2][2], w: proj[2][3]
    vec4 tile_info;  // x: 1/tw, y: 1/th, z: 0, w: 0
} u;

float linearize_depth(vec2 uv) {
    float z = texture(u_depth, uv).r;
    if (z <= 1e-7) return 10000.0;
    return u.size_info.w / max(z + u.size_info.z, 1e-7);
}

float hash21(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    n = (n ^ (n >> 16u)) * 2246822519u;
    n = n ^ (n >> 13u);
    return float(n & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

vec2 decode_vel(vec4 vm, float max_blur) {
    vec2 v = vm.xy * u.params.x;
    bool is_car = (vm.w >= 0.65);
    // As a camera panning with the cars: car bodies and liveries stay sharp (0.24 of their velocity, capped
    // lower), walls, road, trees and grandstands get the full blur.
    if (is_car) {
        v *= 0.24;
        float vl = length(v);
        float car_cap = min(max_blur, u.size_info.y);
        if (vl > car_cap) v *= (car_cap / vl);
    } else {
        float vl = length(v);
        if (vl > max_blur) v *= (max_blur / vl);
    }
    return v;
}

#ifdef MBLUR_HALF
// Interleaved gradient noise (Jimenez): a dither that the bilinear upsampling of the composite smooths into an even blur.
float ign(vec2 p) { return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715)))); }

void main() {
    // This texel covers the picture's pixels 2x .. 2x+1: v_uv is the middle of the four, where the bilinear color is
    // their mean. (The scene's G-buffer may be smaller than the picture, after the temporal upscaling: read by place.)
    ivec2 vm_size = textureSize(u_vm, 0);
    ivec2 p00 = clamp(ivec2(v_uv * vec2(vm_size)), ivec2(0), vm_size - 1);
    vec3 center = texture(u_color, v_uv).rgb;
    if (u.params.z < 0.5) {
        o_blur = vec4(center, 0.0);
        return;
    }
    float max_blur = u.params.y;
    // The car or not by the scene's pixel there; the velocity the largest of its 2x2, decoded (half_vel).
    bool c_is_car = texelFetch(u_vm, p00, 0).w >= 0.65;
    vec2 c_vel = texture(u_half_vel, v_uv).xy;
    vec2 dom_vel = c_vel;
    float dom_len2 = dot(c_vel, c_vel);
    if (!c_is_car) {
        vec2 tj = vec2(hash21(gl_FragCoord.xy + vec2(17.0, 31.0)), hash21(gl_FragCoord.xy + vec2(53.0, 11.0))) - 0.5;
        vec2 tile_uv = clamp(v_uv + tj * u.tile_info.xy * 0.5, vec2(0.001), vec2(0.999));
        vec2 nv = texture(u_neigh, tile_uv).xy;
        float l2 = dot(nv, nv);
        if (l2 > dom_len2) {
            dom_len2 = l2;
            dom_vel = nv;
        }
    }
    float dom_len = sqrt(dom_len2);
    float px_step = max(u.params.w, u.size_info.x); // (a full-resolution pixel)
    float blur_px = dom_len / px_step;
    if (blur_px < 0.9) {
        o_blur = vec4(center, 0.0);
        return;
    }
    float c_len = length(c_vel);
    float cd = texture(u_half_depth, v_uv).r;

    // A tap every 1.5 full-resolution pixels of the blur, 8 to 16 (a quarter of the pixels: more taps than the full
    // resolution gather for less work, so a smoother blur).
    int n_taps = clamp(int(ceil(blur_px / 1.5)), 8, 16);
    float jitter = ign(gl_FragCoord.xy);
    float ramp = max((dom_len / float(n_taps)) * 1.75, px_step * 2.5);

    vec3 acc = center;
    float wsum = 1.0;
    for (int i = 0; i < n_taps; ++i) {
        float t = (float(i) + jitter) / float(n_taps) - 0.5;
        vec2 suv = clamp(v_uv + dom_vel * t, vec2(0.001), vec2(0.999));
        float dist_uv = abs(t) * dom_len;
        float sd = texture(u_half_depth, suv).r;
        float s_len = length(texture(u_half_vel, suv).xy);
        float z_range = max(0.22, min(cd, sd) * 0.05);
        float fg = clamp(1.0 - (sd - cd) / z_range, 0.0, 1.0);
        float bg = clamp(1.0 - (cd - sd) / z_range, 0.0, 1.0);
        float w_fg = fg * smoothstep(s_len + ramp, max(s_len - ramp, 0.0), dist_uv);
        float w_bg = bg * smoothstep(c_len + ramp, max(c_len - ramp, 0.0), dist_uv);
        float min_len = min(s_len, c_len);
        float w_same = smoothstep(min_len + ramp, max(min_len - ramp, 0.0), dist_uv);
        float w = max(max(w_fg, w_bg), w_same * (1.0 - abs(fg - bg)));
        if (w > 0.001) {
            acc += texture(u_color, suv).rgb * w;
            wsum += w;
        }
    }
    // Under one pixel of blur the sharp picture stays; from three, the blur alone.
    o_blur = vec4(acc / max(wsum, 1e-5), smoothstep(0.9, 3.0, blur_px));
}
#else
void main() {
    vec4 center = texture(u_color, v_uv);
    if (u.params.z < 0.5) {
        o_color = center;
        return;
    }

    float max_blur = u.params.y;
    vec4 c_vm = texture(u_vm, v_uv);
    bool c_is_car = (c_vm.w >= 0.65);
    vec2 c_vel = decode_vel(c_vm, max_blur);
    vec2 dom_vel = c_vel;
    float dom_len2 = dot(c_vel, c_vel);

    // Off the cars: the largest velocity among the neighboring tiles, so a moving edge blurs past its silhouette.
    if (!c_is_car) {
        vec2 tj = vec2(hash21(gl_FragCoord.xy + vec2(17.0, 31.0)),
                       hash21(gl_FragCoord.xy + vec2(53.0, 11.0))) - 0.5;
        vec2 tile_uv = clamp(v_uv + tj * u.tile_info.xy * 0.5, vec2(0.001), vec2(0.999));
        vec2 nv = texture(u_neigh, tile_uv).xy;
        float l2 = dot(nv, nv);
        if (l2 > dom_len2) {
            dom_len2 = l2;
            dom_vel = nv;
        }
    }

    float dom_len = sqrt(dom_len2);
    float px_step = max(u.params.w, u.size_info.x);
    if (dom_len < px_step * 0.90) {
        o_color = center;
        return;
    }

    float c_len = length(c_vel);
    float cd = linearize_depth(v_uv);

    // 6 taps for slight motion, up to 12 for fast pans and wheels.
    int n_taps = clamp(int(ceil((dom_len / px_step) * 0.55)), 6, 12);
    float jitter = hash21(gl_FragCoord.xy);
    float ramp = max((dom_len / float(n_taps)) * 1.75, px_step * 2.5);

    vec3 acc = center.rgb;
    float wsum = 1.0;

    for (int i = 0; i < n_taps; ++i) {
        float t = (float(i) + jitter) / float(n_taps) - 0.5;
        vec2 off = dom_vel * t;
        float dist_uv = abs(t) * dom_len;
        vec2 suv = clamp(v_uv + off, vec2(0.001), vec2(0.999));

        float sd = texture(u_half_depth, suv).r;
        vec2 sv = texture(u_half_vel, suv).xy;
        float s_len = length(sv);

        float z_range = max(0.22, min(cd, sd) * 0.05);
        float fg = clamp(1.0 - (sd - cd) / z_range, 0.0, 1.0);
        float bg = clamp(1.0 - (cd - sd) / z_range, 0.0, 1.0);

        float w_fg = fg * smoothstep(s_len + ramp, max(s_len - ramp, 0.0), dist_uv);
        float w_bg = bg * smoothstep(c_len + ramp, max(c_len - ramp, 0.0), dist_uv);
        float min_len = min(s_len, c_len);
        float w_same = smoothstep(min_len + ramp, max(min_len - ramp, 0.0), dist_uv);
        float w = max(max(w_fg, w_bg), w_same * (1.0 - abs(fg - bg)));

        if (w > 0.001) {
            acc += texture(u_color, suv).rgb * w;
            wsum += w;
        }
    }

    o_color = vec4(acc / max(wsum, 1e-5), center.a);
}
#endif
