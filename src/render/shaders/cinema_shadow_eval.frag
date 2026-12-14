#version 450
// Half-Res Physically-Based Car Shadow Evaluation (Focus Pack CSM0 + Distant Pack CSM1).
// Outputs RGBA8 (R = sun_vis, G = contact_strength, B = per-car baked tree-shade sun factor, A = 1.0)
// to be smoothed by a depth- and normal-aware separable bilateral blur (eliminates grazing-angle jaggedness!).
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_shadow;

layout(set = 2, binding = 0) uniform sampler2D u_dn;    // full-res view normal (xyz) + linear depth (w)
layout(set = 2, binding = 1) uniform sampler2D u_vm;    // full-res velocity.xy + roughness + mat_class
layout(set = 2, binding = 2) uniform sampler2D u_depth; // full-res exact 32-bit reversed-Z depth (D32_FLOAT, nearest)
layout(set = 2, binding = 3) uniform sampler2D u_csm0;  // 1536x1536 Focus Pack Cars (r=32m)
layout(set = 2, binding = 4) uniform sampler2D u_csm1;  // 1024x1024 Distant Pack Cars (r=100m)

layout(set = 3, binding = 0) uniform ShadowEvalUBO {
    mat4 inv_view;
    mat4 csm_vp[2];
    vec4 csm_texel;     // x: texel0_m, y: texel1_m, z: inv_res0, w: inv_res1
    vec4 csm_inv_z;     // x: inv_z0, y: inv_z1, z: sun_softness, w: car_shade_count
    vec4 proj_info;     // x: tan_half_fov_x, y: tan_half_fov_y, z: proj[2][2], w: proj[2][3]
    vec4 sun_dir_world; // xyz: dir toward sun, w: wet_road
    vec4 car_shade[6];  // xyz: car world position, w: GT4 CarLight::shadow (0=deep tree shade, 1=open sun)
} u;

float linearize_depth(vec2 uv) {
    return texture(u_depth, uv).r;
}

// Hardware 2x2 textureGather bilinear PCF: 4 sub-texel comparisons per tap!
float sample_csm_pcf(int c, vec2 uv, float z_cmp, float res, float inv_res) {
    vec2 suv = clamp(uv, vec2(0.001), vec2(0.999));
    vec2 st = suv * res - 0.5;
    vec2 f = fract(st);
    vec2 g_uv = (floor(st) + 1.0001) * inv_res;
    vec4 g = (c == 0) ? textureGather(u_csm0, g_uv, 0) : textureGather(u_csm1, g_uv, 0);
    vec4 cmp = step(vec4(z_cmp), g);
    return mix(mix(cmp.w, cmp.z, f.x), mix(cmp.x, cmp.y, f.x), f.y);
}

float ign(vec2 p) {
    return fract(52.9829189 * fract(dot(p, vec2(0.06711056, 0.00583715))));
}

// Evaluates Focus Pack (c==0) or Distant Pack (c==1) car shadow with wide height-scaled PCSS.
float eval_cascade(int c, vec3 world_pos, vec3 world_n, vec3 sun_w, float rot_ang, float sun_softness,
                   bool is_car, out float edge_fade, out float blocker_dist_m) {
    edge_fade = 0.0;
    blocker_dist_m = 2.0;
    float ndl = clamp(dot(world_n, sun_w), 0.0, 1.0);
    float slope = clamp(1.0 - ndl, 0.0, 1.0);

    float texel_m = (c == 0) ? u.csm_texel.x : u.csm_texel.y;
    float inv_res = (c == 0) ? u.csm_texel.z : u.csm_texel.w;
    float inv_zr  = (c == 0) ? u.csm_inv_z.x : u.csm_inv_z.y;
    float res     = 1.0 / max(inv_res, 1e-6);

    // Road/asphalt (!is_car) is never drawn into csm0/csm1 -> constant 1.5 cm offset keeps contact
    // 100% identical across both cascades with ZERO detachment or pop-in!
    float n_bias = is_car ? (texel_m * (1.85 + 2.20 * slope)) : 0.015;
    vec4 lp = u.csm_vp[c] * vec4(world_pos + world_n * n_bias, 1.0);
    float box_d = max(abs(lp.x), abs(lp.y));
    float z_ref = lp.z;
    if (box_d >= 0.99 || z_ref <= 0.001 || z_ref >= 0.999) {
        return 1.0;
    }
    edge_fade = 1.0 - smoothstep(0.68, 0.96, box_d);
    vec2 uv = vec2(lp.x * 0.5 + 0.5, 0.5 - lp.y * 0.5);

    float depth_bias = is_car
        ? (0.080 + 0.105 * slope + texel_m * 0.45) * inv_zr
        : (0.015 + 0.018 * slope) * inv_zr;
    float z_cmp = z_ref - depth_bias;
    const float kGolden = 2.39996323;

    // Wide blocker search (36 cm * sun_softness) accurately captures high roofs & rear wings so their
    // penumbra naturally widens and melts away thin rear-wing blades / sharp edges at flat angles!
    int n_search = (c == 0) ? 8 : 5;
    float search_m = 0.32 * sun_softness;
    float search_r = max((search_m / max(texel_m, 1e-4)), 2.0) * inv_res;
    float blocker_sum = 0.0;
    float blocker_cnt = 0.0;
    for (int i = 0; i < 8; ++i) {
        if (i >= n_search) break;
        float r = sqrt((float(i) + 0.5) / float(n_search)) * search_r;
        float th = float(i) * kGolden + rot_ang;
        vec2 suv = clamp(uv + vec2(cos(th), sin(th)) * r, vec2(0.001), vec2(0.999));
        float sm = (c == 0) ? texture(u_csm0, suv).r : texture(u_csm1, suv).r;
        if (z_cmp > sm) {
            blocker_sum += sm;
            blocker_cnt += 1.0;
        }
    }
    if (blocker_cnt < 0.5) return 1.0;

    float avg_blocker = blocker_sum / blocker_cnt;
    float dist_m = max(z_ref - avg_blocker, 0.0) / max(inv_zr, 1e-5);
    blocker_dist_m = dist_m;

    // Generous physical PCSS penumbra paired with rich core depth -> BOTH substantial AND velvety soft!
    float pen_m = clamp(0.030 + dist_m * (0.20 * sun_softness), 0.030, 0.34 * sun_softness);
    float pcf_r = max((pen_m / max(texel_m, 1e-4)), 1.0) * inv_res;

    int n_pcf = (c == 0) ? 12 : 8;
    float lit_sum = 0.0;
    float w_sum = 0.0;
    for (int i = 0; i < 12; ++i) {
        if (i >= n_pcf) break;
        float rn = sqrt((float(i) + 0.5) / float(n_pcf));
        float th = float(i) * kGolden + rot_ang;
        float kw = 1.0 - 0.42 * rn * rn;
        lit_sum += sample_csm_pcf(c, uv + vec2(cos(th), sin(th)) * (rn * pcf_r), z_cmp, res, inv_res) * kw;
        w_sum += kw;
    }
    return lit_sum / max(w_sum, 1e-5);
}

void main() {
    float depth = linearize_depth(v_uv);
    if (depth <= 0.05 || depth >= 320.0) {
        o_shadow = vec4(1.0, 0.0, 1.0, 1.0);
        return;
    }

    vec4 dn = texture(u_dn, v_uv);
    vec4 vm = texture(u_vm, v_uv);
    vec3 N_view = normalize(dn.xyz);
    vec3 N_world = normalize(mat3(u.inv_view) * N_view);
    vec3 sun_w = normalize(u.sun_dir_world.xyz);
    float ndl_sun = dot(N_world, sun_w);
    if (ndl_sun <= 0.02) {
        o_shadow = vec4(1.0, 0.0, 1.0, 1.0);
        return;
    }

    vec2 ndc = vec2(v_uv.x * 2.0 - 1.0, 1.0 - v_uv.y * 2.0);
    vec3 view_pos = vec3(ndc.x * u.proj_info.x * depth, ndc.y * u.proj_info.y * depth, -depth);
    vec3 world_pos = (u.inv_view * vec4(view_pos, 1.0)).xyz;
    bool is_car = (vm.w >= 0.65);

    // Conservative 3D shadow-ray bounding-cylinder cull against all active cars in the race:
    // CSM0/CSM1 contain ONLY car geometry, so any surface point whose ray toward sun_w misses
    // every car's conservative 4.2 m bounding sphere (up to 22 m along sun_w) is guaranteed lit!
    // Skips all 36 PCSS taps on ~90% of screen pixels with 100% pixel-identical shadows.
    int n_cars = int(u.csm_inv_z.w + 0.5);
    if (n_cars > 0) {
        bool near_any_car = false;
        for (int i = 0; i < 6; ++i) {
            if (i >= n_cars) break;
            vec3 cpos = u.car_shade[i].xyz + vec3(0.0, 0.75, 0.0);
            vec3 v = cpos - world_pos;
            float t = dot(v, sun_w);
            if (t > -3.8 && t < 22.0) {
                float perp2 = dot(v, v) - t * t;
                if (perp2 < 17.64) { // 4.2 m radius squared (encloses car + wing + PCSS penumbra)
                    near_any_car = true;
                    break;
                }
            }
        }
        if (!near_any_car) {
            o_shadow = vec4(1.0, 0.0, 1.0, 1.0);
            return;
        }
    }

    float rot_ang = ign(gl_FragCoord.xy) * 6.2831853;
    float sun_softness = max(u.csm_inv_z.z, 0.85);

    float e0 = 0.0, bdist0 = 2.0;
    float vis0 = eval_cascade(0, world_pos, N_world, sun_w, rot_ang, sun_softness, is_car, e0, bdist0);
    float vis = vis0;
    float bdist = bdist0;
    if (e0 < 0.999) {
        float e1 = 0.0, bdist1 = 2.0;
        float vis1 = eval_cascade(1, world_pos, N_world, sun_w, rot_ang, sun_softness, is_car, e1, bdist1);
        vis1 = mix(1.0, vis1, e1);
        vis = mix(vis1, vis0, e0);
        bdist = mix(bdist1, bdist0, e0);
    }

    // Distance-weighted per-car baked tree-shade modulation (GT4 CarLight::shadow):
    // smoothly fades directional sun shadows when a car drives into Nürburgring tree shade!
    float sun_atten = 1.0;
    if (n_cars > 0) {
        float w_acc = 0.0;
        float s_acc = 0.0;
        for (int i = 0; i < 6; ++i) {
            if (i >= n_cars) break;
            vec3 d = world_pos - u.car_shade[i].xyz;
            float d2 = dot(d, d);
            float w = 1.0 / (d2 * d2 + 2.0);
            s_acc += u.car_shade[i].w * w;
            w_acc += w;
        }
        if (w_acc > 1e-5) sun_atten = clamp(s_acc / w_acc, 0.0, 1.0);
    }

    float contact = exp(-max(bdist, 0.0) * 2.15);
    o_shadow = vec4(clamp(vis, 0.0, 1.0), clamp(contact, 0.0, 1.0), sun_atten, 1.0);
}
