#version 450
// Zero-Moire 5-Pass Half-Res Signed-CoC Optical Bokeh DoF
//   pass_mode == 0: Half-res 2x2 anti-aliased prefilter + signed CoC pack -> dof_src_ (RGBA16F)
//   pass_mode == 3: Horizontal separable near-field CoC dilation -> dof_coc_tmp_ (R16F)
//   pass_mode == 4: Vertical separable near-field CoC dilation -> dof_coc_ (R16F)
//   pass_mode == 1: Half-res 20-32 tap PCG-hashed two-layer circular bokeh gather + subtle optical chromatic fringe -> dof_out_
//   pass_mode == 2: Full-res 9-tap tent bokeh reconstruction over razor-sharp native full-res in-focus pixels
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;

layout(set = 2, binding = 0) uniform sampler2D u_color; // full-res linear HDR scene color (RGBA16F)
layout(set = 2, binding = 1) uniform sampler2D u_depth; // full-res exact 32-bit reversed-Z depth (D32_FLOAT, nearest)
layout(set = 2, binding = 2) uniform sampler2D u_dof;   // half-res prefiltered (pass 1/3) or gathered bokeh (pass 2)
layout(set = 2, binding = 3) uniform sampler2D u_coc;   // half-res dilated near-field CoC (pass 4/1/2, R16F)

layout(set = 3, binding = 0) uniform DofUniforms {
    vec4 lens;       // x: focus_m, y: coc_scale, z: max_radius_uv_y, w: far_m
    vec4 size_info;  // x: inv_aspect (h/w), y: active (1=on), z: is_hdr (1=linear HDR input), w: pass_mode (0..4)
    vec4 texel;      // x: 1/pw, y: 1/ph, z: 1/hw, w: 1/hh
    vec4 depth_proj; // x: proj[2][2], y: proj[2][3], z: 0, w: 0
} u;

float linearize_depth(vec2 uv) {
    float z = texture(u_depth, uv).r;
    if (z <= 1e-7) return u.lens.w;
    return u.depth_proj.y / max(z + u.depth_proj.x, 1e-7);
}

float signed_coc(float d) {
    float z = min(max(d, 0.1), u.lens.w);
    float focus = max(u.lens.x, 0.2);
    float deadzone = max(2.4, focus * 0.11);
    float diff = z - focus;
    float mag = max(abs(diff) - deadzone, 0.0);
    float coc = (mag / max(z * focus, 1e-3)) * u.lens.y;
    return sign(diff) * clamp(coc, 0.0, u.lens.z);
}

float hash21(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    n = (n ^ (n >> 16u)) * 2246822519u;
    n = n ^ (n >> 13u);
    return float(n & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

void main() {
    float mode = u.size_info.w;

    // PASS 0: Half-res prefilter (1 hardware bilinear fetch of cur_hdr + hardware textureGather for exact 2x2 CoC!)
    if (mode < 0.5) {
        vec3 avg_c = min(texture(u_color, v_uv).rgb, vec3(32.0));
        vec4 gz = textureGather(u_depth, clamp(v_uv, vec2(0.0005), vec2(0.9995)), 0);
        float d0 = (gz.x <= 1e-7) ? u.lens.w : (u.depth_proj.y / max(gz.x + u.depth_proj.x, 1e-7));
        float d1 = (gz.y <= 1e-7) ? u.lens.w : (u.depth_proj.y / max(gz.y + u.depth_proj.x, 1e-7));
        float d2 = (gz.z <= 1e-7) ? u.lens.w : (u.depth_proj.y / max(gz.z + u.depth_proj.x, 1e-7));
        float d3 = (gz.w <= 1e-7) ? u.lens.w : (u.depth_proj.y / max(gz.w + u.depth_proj.x, 1e-7));
        float k0 = signed_coc(d0);
        float k1 = signed_coc(d1);
        float k2 = signed_coc(d2);
        float k3 = signed_coc(d3);

        float min_k = min(min(k0, k1), min(k2, k3));
        float avg_k = (k0 + k1 + k2 + k3) * 0.25;
        float packed_coc = (min_k < -0.0006) ? min_k : avg_k;
        o_color = vec4(avg_c, packed_coc);
        return;
    }

    // PASS 3: Horizontal separable near-field CoC dilation + soft Gaussian envelope
    if (mode > 2.5 && mode < 3.5) {
        float step_x = (u.lens.z * u.size_info.x) / 4.0;
        float max_near = 0.0;
        float smooth_near = 0.0;
        float wsum = 0.0;
        for (int i = -4; i <= 4; ++i) {
            float fi = float(i);
            vec2 suv = clamp(v_uv + vec2(fi * step_x, 0.0), vec2(0.0005), vec2(0.9995));
            float near_c = max(-texture(u_dof, suv).a, 0.0);
            float gw = exp(-0.168 * fi * fi);
            float dist_y = abs(fi) * (u.lens.z / 4.0);
            float reach = smoothstep(dist_y * 0.65, dist_y * 1.15 + 0.001, near_c);
            max_near = max(max_near, near_c * reach);
            smooth_near += near_c * gw;
            wsum += gw;
        }
        float out_coc = max(max_near, smooth_near / max(wsum, 1e-4));
        o_color = vec4(out_coc, 0.0, 0.0, 1.0);
        return;
    }

    // PASS 4: Vertical separable near-field CoC dilation + soft Gaussian envelope
    if (mode > 3.5) {
        float step_y = u.lens.z / 4.0;
        float max_near = 0.0;
        float smooth_near = 0.0;
        float wsum = 0.0;
        for (int i = -4; i <= 4; ++i) {
            float fi = float(i);
            vec2 suv = clamp(v_uv + vec2(0.0, fi * step_y), vec2(0.0005), vec2(0.9995));
            float near_c = texture(u_coc, suv).r;
            float gw = exp(-0.168 * fi * fi);
            float dist_y = abs(fi) * step_y;
            float reach = smoothstep(dist_y * 0.65, dist_y * 1.15 + 0.001, near_c);
            max_near = max(max_near, near_c * reach);
            smooth_near += near_c * gw;
            wsum += gw;
        }
        float out_coc = max(max_near, smooth_near / max(wsum, 1e-4));
        o_color = vec4(out_coc, 0.0, 0.0, 1.0);
        return;
    }

    // PASS 2: Exact 4-tap bilinear tent bokeh composite hardware-blended directly onto cur_hdr (zero 4K ping-pong!)
    if (mode > 1.5) {
        if (u.size_info.y < 0.5) discard;
        // Fast early-out for in-focus pixels: check full-res CoC + dilated near-field CoC BEFORE 4-tap gather!
        float full_coc = abs(signed_coc(linearize_depth(v_uv)));
        float near_dil = texture(u_coc, v_uv).r;
        if (full_coc <= 0.0007 && near_dil <= 0.0005) discard;

        // Exact 3x3 tent filter [1 2 1; 2 4 2; 1 2 1]/16 via 4 bilinear taps at (+/-0.5, +/-0.5) half-res texels!
        vec2 h = u.texel.zw * 0.5;
        vec4 b = (texture(u_dof, clamp(v_uv + vec2(-h.x, -h.y), vec2(0.001), vec2(0.999))) +
                  texture(u_dof, clamp(v_uv + vec2( h.x, -h.y), vec2(0.001), vec2(0.999))) +
                  texture(u_dof, clamp(v_uv + vec2(-h.x,  h.y), vec2(0.001), vec2(0.999))) +
                  texture(u_dof, clamp(v_uv + vec2( h.x,  h.y), vec2(0.001), vec2(0.999)))) * 0.25;

        float blend = clamp(max(smoothstep(0.0007, 0.0032, full_coc), b.a), 0.0, 1.0);
        if (blend < 0.001) discard;
        o_color = vec4(b.rgb, blend);
        return;
    }

    // PASS 1: Half-res 20-32 tap isotropic PCG-hashed two-layer circular bokeh gather + subtle optical chromatic fringe
    vec4 center = texture(u_dof, v_uv);
    float c_scoc = center.a;
    float c_abs = abs(c_scoc);

    // Exact separable-dilated near-field CoC (replaces coarse 8-tap radial probe — zero blind spots!)
    float max_near_coc = max(-c_scoc, texture(u_coc, v_uv).r);

    float gather_coc = max(c_abs, max_near_coc);
    if (gather_coc < 0.0007) {
        o_color = vec4(center.rgb, 0.0);
        return;
    }

    vec2 rad = vec2(gather_coc * u.size_info.x, gather_coc);
    float rot = hash21(gl_FragCoord.xy) * 6.2831853;
    const float kGolden = 2.39996323;
    int n_taps = (gather_coc > u.lens.z * 0.45) ? 24 : 16;

    // Subtle telephoto optical axial/lateral bokeh chromatic aberration
    float ca_amt = smoothstep(0.0025, u.lens.z, gather_coc) * 0.032;

    vec3 bg_acc = (c_scoc >= 0.0) ? center.rgb : vec3(0.0);
    float bg_w = (c_scoc >= 0.0) ? 1.0 : 0.0;

    vec3 fg_acc = (c_scoc < -0.0008) ? center.rgb : vec3(0.0);
    float fg_w = (c_scoc < -0.0008) ? 1.0 : 0.0;
    float fg_cov_sum = (c_scoc < -0.0008) ? 1.0 : 0.0;

    for (int i = 0; i < n_taps; ++i) {
        float r = sqrt((float(i) + 0.5) / float(n_taps));
        float th = float(i) * kGolden + rot;
        vec2 off = vec2(cos(th), sin(th)) * r * rad;
        vec2 suv = clamp(v_uv + off, vec2(0.001), vec2(0.999));

        vec4 s = texture(u_dof, suv);
        vec3 sc = s.rgb;
        float s_scoc = s.a;
        float tap_dist = r * gather_coc;

        float lum = max(max(sc.r, sc.g), sc.b);
        // Apply subtle chromatic bokeh edge dispersion on bright out-of-focus specular discs (lights, chrome glints)
        if (ca_amt > 0.004 && lum > 1.15 && r > 0.48) {
            float cr = texture(u_dof, clamp(v_uv + off * (1.0 + ca_amt), vec2(0.001), vec2(0.999))).r;
            float cb = texture(u_dof, clamp(v_uv + off * (1.0 - ca_amt), vec2(0.001), vec2(0.999))).b;
            sc = vec3(mix(sc.r, cr, 0.55), sc.g, mix(sc.b, cb, 0.55));
        }

        float bokeh_boost = u.size_info.z > 0.5
            ? (1.0 + smoothstep(1.0, 4.0, lum) * 2.0)
            : (1.0 + smoothstep(0.75, 1.0, lum) * 1.5);

        if (c_scoc >= 0.0 && c_abs > 0.0007) {
            float soft_edge = max(c_abs * 0.35, 0.003);
            float in_disc = smoothstep(c_abs + soft_edge, max(c_abs - soft_edge, 0.0), tap_dist);
            float coc_ok = (s_scoc >= c_scoc * 0.85) ? 1.0 : smoothstep(0.0, c_abs, s_scoc);
            float bw = in_disc * coc_ok;
            if (bw > 0.001) {
                float tw = bw * bokeh_boost;
                bg_acc += sc * tw;
                bg_w += tw;
            }
        }

        if (s_scoc < -0.0008) {
            float near_r = -s_scoc;
            float falloff = max(near_r * 0.50, 0.0045);
            float cov = smoothstep(near_r + falloff, max(near_r - falloff, 0.0), tap_dist);
            if (cov > 0.001) {
                float tw = cov * bokeh_boost;
                fg_acc += sc * tw;
                fg_w += tw;
                fg_cov_sum += cov;
            }
        }
    }

    vec3 bg_col = (bg_w > 1e-4) ? (bg_acc / bg_w) : center.rgb;
    vec3 fg_col = (fg_w > 1e-4) ? (fg_acc / fg_w) : center.rgb;

    float fg_alpha = clamp((fg_cov_sum / float(n_taps + 1)) * 1.75, 0.0, 1.0);
    if (c_scoc < -0.0008) {
        fg_alpha = max(fg_alpha, smoothstep(0.0008, 0.0035, -c_scoc));
    }

    vec3 out_col = mix(bg_col, fg_col, fg_alpha);
    o_color = vec4(out_col, fg_alpha);
}
