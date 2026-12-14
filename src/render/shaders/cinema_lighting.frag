#version 450
// Stages 1 + 2 + 3: Unified Deferred Linear HDR (RGBA16F) PBR Lighting Engine
//   - Exact 32-bit D32_FLOAT world-position reconstruction (ZERO FP16 stair-stepping!)
//   - Bilateral-denoised half-res Car Shadow buffer (Focus Pack CSM0 + Distant Pack CSM1),
//     upsampled with 4-tap depth/normal-aware bilateral weights -> silky smooth even at 5° grazing track angles,
//     with per-car GT4 baked tree-shade modulation and ZERO scenery-zone popping!
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_hdr;

layout(set = 2, binding = 0) uniform sampler2D u_scene;  // GT4 resolved 3D color (RGBA16F HDR or RGBA8)
layout(set = 2, binding = 1) uniform sampler2D u_dn;     // full-res packed view normal (R10G10B10A2_UNORM: n*0.5+0.5)
layout(set = 2, binding = 2) uniform sampler2D u_vm;     // velocity (xy) + roughness (z) + mat_class (w)
layout(set = 2, binding = 3) uniform sampler2D u_alb;    // surface albedo (rgb) + metallic/asphalt mask (a)
layout(set = 2, binding = 4) uniform sampler2D u_shadow; // Bilateral-smoothed half-res Car Shadow (sun_vis, contact, sun_atten)
layout(set = 2, binding = 5) uniform samplerCube u_env;  // GT4 live per-frame environment cubemap
layout(set = 2, binding = 6) uniform sampler2D u_depth;       // Exact 32-bit reversed-Z depth (D32_FLOAT, nearest)
layout(set = 2, binding = 7) uniform usampler2D u_light_mask; // 32x32 tiled 48-light bitmask (RG32_UINT, nearest)

const int kMaxLights = 48;

layout(set = 3, binding = 0) uniform LightingUBO {
    mat4 inv_view;
    mat4 proj;
    vec4 sh_info;       // xy: inv half-res shadow texel size (1/hw, 1/hh), z: car_occ count, w: unused
    vec4 proj_info;     // x: tan_x, y: tan_y, z: sun_strength, w: shadow_strength
    vec4 sun_dir_world; // xyz: normalized toward sun (world), w: night_factor (0=day, 1=night)
    vec4 sun_dir_view;  // xyz: normalized toward sun (view), w: wet_road (0 or 1)
    vec4 sun_color;     // rgb: linear sun radiance, w: has_env_cube (0 or 1)
    vec4 sky_color;     // rgb: linear sky dome zenith color, w: light_count
    vec4 horizon_color; // rgb: linear ground bounce color, w: sun_softness
    vec4 flags;         // x: enable_pbr, y: enable_shadows, z: enable_dyn_lights, w: enable_atmo
    vec4 light_pos[kMaxLights]; // xyz: world pos, w: range (m)
    vec4 light_dir[kMaxLights]; // xyz: world spot aim dir, w: cos_outer (<= -1.5 = point light)
    vec4 light_col[kMaxLights]; // rgb: linear HDR color*intensity, w: cos_inner
    vec4 car_occ[6];            // xyz: car body world center, w: occluder radius (m) for car-to-car headlight occlusion
    vec4 src_uv_scale;          // xy: pw/cap_w, ph/cap_h, zw: max clamped UV ((pw-0.5)/cap_w, (ph-0.5)/cap_h)
} u;

const float kPi = 3.14159265;

vec3 srgb_to_lin(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

float linearize_depth(vec2 uv) {
    float z = texture(u_depth, uv).r;
    if (z <= 1e-7) return 10000.0;
    return u.proj[3][2] / max(z + u.proj[2][2], 1e-7);
}

// Isotropic 2D integer PCG hash (ZERO IGN diagonal stripes!)
float hash21_pcg(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    n = (n ^ (n >> 16u)) * 2246822519u;
    n = n ^ (n >> 13u);
    return float(n & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// Fast 2D hash & value noise for procedural world-space asphalt micro-grain normals & roughness
float hash21(vec2 p) {
    p = fract(p * vec2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return fract(p.x * p.y);
}

float vnoise(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}

// Analytical 2D value-noise gradient (1/3 the ALU of finite differences, identical derivative!)
vec2 vnoise_grad(vec2 p) {
    vec2 i = floor(p);
    vec2 f = fract(p);
    vec2 u = f * f * (3.0 - 2.0 * f);
    vec2 du = 6.0 * f * (1.0 - f);
    float a = hash21(i);
    float b = hash21(i + vec2(1.0, 0.0));
    float c = hash21(i + vec2(0.0, 1.0));
    float d = hash21(i + vec2(1.0, 1.0));
    float k = a - b - c + d;
    return vec2((b - a) + k * u.y, (c - a) + k * u.x) * du;
}

// GGX / Trowbridge-Reitz microfacet specular BRDF (supports finite area-light solid-angle widening)
float d_ggx_alpha(float ndh, float a) {
    float a2 = max(a * a, 1e-5);
    float d = (ndh * ndh) * (a2 - 1.0) + 1.0;
    return a2 / (kPi * d * d + 1e-6);
}

float d_ggx(float ndh, float rough) {
    return d_ggx_alpha(ndh, rough * rough);
}

float g_smith_ggx(float ndv, float ndl, float rough) {
    float k = (rough + 1.0);
    k = (k * k) * 0.125;
    float gv = ndv / (ndv * (1.0 - k) + k + 1e-5);
    float gl = ndl / (ndl * (1.0 - k) + k + 1e-5);
    return gv * gl;
}

vec3 f_schlick(float cos_t, vec3 f0) {
    return f0 + (1.0 - f0) * pow(clamp(1.0 - cos_t, 0.0, 1.0), 5.0);
}

vec3 cook_torrance_spec_area(vec3 N, vec3 V, vec3 L, float rough, vec3 f0, float light_radius, float dist, out vec3 out_F) {
    float ndl = max(dot(N, L), 0.0);
    float ndv = max(dot(N, V), 1e-3);
    out_F = vec3(0.0);
    if (ndl <= 0.0) return vec3(0.0);
    vec3 H = normalize(V + L);
    float ndh = max(dot(N, H), 0.0);
    float vdh = max(dot(V, H), 0.0);
    // Finite sphere/disc area-light roughness widening (Karis 2013):
    // widens GGX alpha by lamp angular radius (R / 2d) so close headlights reflect as glossy discs, not aliasing points!
    float a = rough * rough;
    float a_area = (light_radius > 0.0) ? clamp(a + light_radius / max(2.0 * dist, 0.35), a, 1.0) : a;
    float D = d_ggx_alpha(ndh, a_area);
    float G = g_smith_ggx(ndv, ndl, sqrt(a_area));
    out_F = f_schlick(vdh, f0);
    return (D * G * out_F) / max(4.0 * ndv * ndl, 1e-4) * ndl;
}

vec3 cook_torrance_spec(vec3 N, vec3 V, vec3 L, float rough, vec3 f0) {
    vec3 unused_F;
    return cook_torrance_spec_area(N, V, L, rough, f0, 0.0, 1.0, unused_F);
}

// 4-tap depth- and normal-aware bilateral upsample from half-res smoothed shadow buffer to full-res!
// Stops crisply at car/bumper/tire silhouettes while keeping grazing-angle road shadows buttery smooth.
vec3 sample_shadow_upsample(vec2 uv, float cd, vec3 cn) {
    vec2 hstep = u.sh_info.xy;
    vec2 st = uv / max(hstep, vec2(1e-5)) - 0.5;
    vec2 f = fract(st);
    vec2 base = (floor(st) + 0.5) * hstep;
    const vec2 kOff[4] = vec2[4](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0), vec2(1.0, 1.0));
    float bw[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);

    float inv_ds = 1.0 / max(cd * 0.06, 0.08);
    vec3 acc = vec3(0.0);
    float wsum = 0.0;
    for (int i = 0; i < 4; ++i) {
        vec2 suv = clamp(base + kOff[i] * hstep, vec2(0.001), vec2(0.999));
        vec3 sn = normalize(texture(u_dn, suv).xyz * 2.0 - 1.0);
        float sd = linearize_depth(suv);
        float dd = abs(sd - cd) * inv_ds;
        float dw = exp(-dd * dd);
        float nw = pow(max(dot(cn, sn), 0.0), 10.0);
        float w = bw[i] * dw * nw + 1e-4 * bw[i];
        acc += texture(u_shadow, suv).rgb * w;
        wsum += w;
    }
    return acc / max(wsum, 1e-5);
}

void main() {
    vec4 base_raw = texture(u_scene, min(v_uv * u.src_uv_scale.xy, u.src_uv_scale.zw));
    // Undo GS floor(c*255)/255 half-LSB downward bias on non-zero RGBA8 pixels so midtones match unclamped HDR exactly!
    vec3 base_adj = base_raw.rgb + step(vec3(0.002), base_raw.rgb) * (0.5 / 255.0);
    vec3 base_lin = srgb_to_lin(clamp(base_adj, vec3(0.0), vec3(1.0))) + max(base_raw.rgb - vec3(1.0), vec3(0.0));
    vec4 dn = texture(u_dn, v_uv);
    vec4 vm = texture(u_vm, v_uv);
    vec4 alb_tex = texture(u_alb, v_uv);

    // Smooth HDR highlight core expansion ONLY for night-track 8-bit scenery/sky streetlamps & neon signs
    // (mat_class < 0.25). Never boost cars (already handled by true 3D cinema_emissive) or road surfaces!
    if (u.flags.x > 0.5 && u.sun_dir_world.w > 0.5 && vm.w < 0.25) {
        float mx = max(max(base_raw.r, base_raw.g), base_raw.b);
        if (mx > 0.68) {
            float core = smoothstep(0.68, 1.0, mx);
            base_lin *= (1.0 + 2.2 * core * core);
        }
    }

    float depth = linearize_depth(v_uv);
    float rough = clamp(vm.z, 0.05, 0.98);
    float mat_class = vm.w;

    vec2 ndc = vec2(v_uv.x * 2.0 - 1.0, 1.0 - v_uv.y * 2.0);
    vec3 view_ray = normalize(vec3(ndc.x * u.proj_info.x, ndc.y * u.proj_info.y, -1.0));
    vec3 sun_v = normalize(u.sun_dir_view.xyz);
    vec3 sun_w = normalize(u.sun_dir_world.xyz);

    vec3 hdr = base_lin;

    // Sky pixels (depth >= 3500)
    if (depth <= 0.05 || depth >= 3500.0) {
        if (u.flags.w > 0.5 && u.sun_dir_world.w < 0.5) {
            float sun_dot = max(dot(view_ray, sun_v), 0.0);
            float mie = pow(sun_dot, 48.0) * 0.25 + pow(sun_dot, 256.0) * 2.0;
            hdr += u.sun_color.rgb * mie * u.proj_info.z;
        }
        o_hdr = vec4(hdr, base_raw.a);
        return;
    }

    vec3 view_pos = vec3(ndc.x * u.proj_info.x * depth, ndc.y * u.proj_info.y * depth, -depth);
    vec3 N_view = normalize(dn.xyz * 2.0 - 1.0);

    vec3 world_pos = (u.inv_view * vec4(view_pos, 1.0)).xyz;
    vec3 eye_world = (u.inv_view * vec4(0.0, 0.0, 0.0, 1.0)).xyz;
    vec3 V_world = normalize(eye_world - world_pos);
    vec3 N_world = normalize(mat3(u.inv_view) * N_view);

    vec3 albedo = max(srgb_to_lin(alb_tex.rgb), vec3(0.03));
    bool is_road      = (mat_class > 0.25 && mat_class < 0.65);
    bool is_car_matte = (mat_class >= 0.65 && mat_class < 0.95);
    bool is_car_paint = (mat_class >= 0.95 && mat_class < 1.5);
    bool is_car_glass = (mat_class >= 1.5);
    bool is_car       = (mat_class >= 0.65);

    // 1. Procedural World-Space Isotropic Asphalt Micro-Grain Normals & Roughness (Stage 1)
    if (u.flags.x > 0.5 && is_road && depth < 140.0) {
        float dist_fade = 1.0 - smoothstep(35.0, 140.0, depth);
        const mat2 rot1 = mat2( 0.80, -0.60,  0.60,  0.80);
        const mat2 rot2 = mat2(-0.53, -0.85,  0.85, -0.53);
        vec2 r1 = rot1 * world_pos.xz;
        vec2 r2 = rot2 * world_pos.xz;
        const float eps = 0.08;
        vec2 g = (vnoise_grad(r1 * 26.0) * 0.65 + vnoise_grad(r2 * 64.0) * 0.35) * eps;
        vec2 g_world = transpose(rot1) * g;
        float macro = vnoise(r1 * 1.9) * 0.6 + vnoise(r2 * 4.3) * 0.4;
        float bump = (u.sun_dir_view.w > 0.5 ? 0.16 : 0.24) * dist_fade;
        N_world = normalize(N_world + vec3(g_world.x * bump, 0.0, g_world.y * bump));
        rough = clamp(rough + (macro - 0.5) * 0.14 * dist_fade, 0.20, 0.86);
    }

    // 2. Stage 2: Physically Shaded, Bilateral-Smoothed Car Shadows (Silky even at 5° flat track angles!)
    //    - Evaluated at half-res + 9x9 depth/normal-aware separable bilateral blur + 4-tap bilateral upsample
    //    - Modulated smoothly by GT4's per-car baked tree-shade factor (no fake sun shadows inside tree shade!)
    //    - Zero scenery-CSM popping (GT4's smooth baked course lightmap shades cars cleanly under trees/bridges)
    float sun_vis = 1.0;
    if (u.flags.y > 0.5 && u.proj_info.w > 0.01 && depth < 320.0) {
        float ndl_sun = dot(N_world, sun_w);
        if (ndl_sun > 0.02) {
            vec3 sh = sample_shadow_upsample(v_uv, depth, N_view);
            sun_vis = sh.r;
            float contact = sh.g;
            float sun_atten = sh.b;

            float raw_sh = smoothstep(0.01, 0.92, 1.0 - sun_vis);
            // Smoothly extinguish directional sun shadows inside complete tunnel / heavy roof shade (GT4 undercar AO stays planted)
            float tree_fade = mix(0.08, 1.0, smoothstep(0.05, 0.85, sun_atten));
            float in_shadow = raw_sh * smoothstep(0.02, 0.20, ndl_sun) * tree_fade;

            if (in_shadow > 0.001) {
                float sky_open = mix(0.84, 0.24, contact);

                float hemi_up = clamp(N_world.y * 0.5 + 0.5, 0.0, 1.0);
                vec3 sky_zen = clamp(u.sky_color.rgb * 1.15 + vec3(0.10, 0.14, 0.24), vec3(0.16, 0.20, 0.30), vec3(0.75, 0.86, 1.0));
                vec3 gnd_bnc = clamp(u.horizon_color.rgb * 0.85 + vec3(0.05, 0.05, 0.06), vec3(0.05), vec3(0.30));
                vec3 hemi_light = mix(gnd_bnc, sky_zen, hemi_up);

                float sun_l = max(dot(u.sun_color.rgb, vec3(0.2126, 0.7152, 0.0722)), 0.05);
                float hemi_l = max(dot(hemi_light, vec3(0.2126, 0.7152, 0.0722)), 0.05);
                vec3 sun_chroma = u.sun_color.rgb / sun_l;
                vec3 sky_chroma = hemi_light / hemi_l;
                vec3 cool_shift = mix(vec3(1.0), clamp(sky_chroma / max(sun_chroma, vec3(0.55)), vec3(0.72), vec3(1.24)), 0.52);

                // Linear-calibrated shadow depth (gamma 2.2) so cast shadow core matches GT4 Original's rich
                // sRGB substance while maintaining a wide, velvety cool sky-lit penumbra!
                float direct_share = clamp(u.proj_info.w, 0.56, 0.82);
                float indirect_gain = (1.0 - direct_share) * mix(0.34, 0.78, sky_open);

                float hdr_lum = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
                vec3 base_soft = mix(vec3(hdr_lum), hdr, 0.84);
                vec3 shaded_hdr = base_soft * cool_shift * indirect_gain + albedo * hemi_light * (0.010 * sky_open);
                shaded_hdr = min(shaded_hdr, hdr);

                float apply_w = clamp(in_shadow * (is_car_glass ? 0.45 : 1.0), 0.0, 1.0);
                hdr = mix(hdr, shaded_hdr, apply_w);
            }
        }
    }

    // 3. Stage 1: Energy-Conserving Dual-Layer Clearcoat + Live env_cube IBL
    //    GT4's forward pass already shades base diffuse + environment reflections; keep deferred sun specular
    //    physically bounded (finite solar disc + macro surface roughness floor, achromatic dielectric clearcoat)
    //    so bright sunlit liveries (e.g. lime-green / silver LMP wings) get crisp photographic highlights, never neon glow!
    if (u.flags.x > 0.5) {
        float ndv = clamp(dot(N_world, V_world), 0.0, 1.0);
        if (is_car_paint) {
            float coat_w = clamp(alb_tex.a, 0.18, 1.0);
            // Finite solar disc angular radius (~0.0047 rad) + deferred curvature roughness floor (0.11) prevents
            // 1000-nit delta-spike explosions on flat car roofs/wings while preserving tight crisp sun glints.
            vec3 F_coat_sun;
            vec3 spec_coat = cook_torrance_spec_area(N_world, V_world, sun_w, 0.11, vec3(0.042), 0.014, 1.0, F_coat_sun) * coat_w;
            vec3 under_sun = vec3(1.0) - F_coat_sun * coat_w;
            // Subtle metallic flake sheen beneath dielectric clearcoat (low chromatic F0 so painted panels stay paint, not LEDs)
            vec3 f0_paint = mix(vec3(0.04), albedo, 0.30);
            vec3 spec_base = cook_torrance_spec(N_world, V_world, sun_w, max(rough, 0.34), f0_paint);
            vec3 sun_spec = (under_sun * spec_base * 0.22 + spec_coat * 0.55) * u.sun_color.rgb * (u.proj_info.z * sun_vis);
            // Soft energy ceiling on deferred sun glint (prevents raw GGX peak from flooding optical glare)
            float s_lum = dot(sun_spec, vec3(0.2126, 0.7152, 0.0722));
            if (s_lum > 1.8) {
                sun_spec *= (1.8 + 1.4 * log2(1.0 + (s_lum - 1.8) * 0.35)) / max(s_lum, 1e-5);
            }
            hdr += sun_spec;

            if (u.sun_color.w > 0.5) {
                vec3 R = reflect(-V_world, N_world);
                vec3 env_col = srgb_to_lin(texture(u_env, R).rgb);
                // Night: lift 8-bit neon/streetlamp reflections in cubemap; Day: keep sky reflections natural & restrained.
                float env_lum = max(max(env_col.r, env_col.g), env_col.b);
                float lift_k = (u.sun_dir_world.w > 0.5) ? 2.6 : 0.65;
                float hdr_lift = 1.0 + lift_k * pow(smoothstep(0.72, 1.0, env_lum), 2.2);
                env_col *= hdr_lift;
                float fres = 0.03 + 0.97 * pow(1.0 - ndv, 5.0);
                float env_gain = (u.sun_dir_world.w > 0.5) ? (0.24 * alb_tex.a + 0.06) : (0.14 * alb_tex.a + 0.03);
                hdr += env_col * fres * env_gain * mix(0.65, 1.0, sun_vis);
            }
        } else if (is_car_glass) {
            vec3 spec_glass = cook_torrance_spec(N_world, V_world, sun_w, 0.09, vec3(0.055));
            vec3 g_rad = spec_glass * u.sun_color.rgb * (u.proj_info.z * sun_vis * 0.55);
            float g_lum = dot(g_rad, vec3(0.2126, 0.7152, 0.0722));
            if (g_lum > 2.0) g_rad *= (2.0 + 1.2 * log2(1.0 + (g_lum - 2.0) * 0.35)) / max(g_lum, 1e-5);
            hdr += g_rad;
        } else if (is_road) {
            vec3 spec_road = cook_torrance_spec(N_world, V_world, sun_w, rough, vec3(0.035));
            float road_gain = u.sun_dir_view.w > 0.5 ? 0.50 : 0.24;
            hdr += spec_road * u.sun_color.rgb * (u.proj_info.z * sun_vis * road_gain * alb_tex.a);
        }
    }

    // 4. Stage 3: Up to 48 Real-Time Dynamic 3D Point & Spot Lights
    //    - Dual-layer energy-conserving automotive clearcoat + colored metallic basecoat
    //    - Finite area-light headlight/lamp radius widening (glossy twin circular headlight discs on car ahead!)
    //    - Decoupled near-field specular vs. road diffuse attenuation + asymmetric low-beam vertical cut-off
    //    - Car-to-car bounding-sphere occlusion stops trailing headlights bleeding through intermediate cars!
    int n_lights = int(u.sky_color.w + 0.5);
    int n_cars_occ = int(u.sh_info.z + 0.5);
    if (u.flags.z > 0.5 && n_lights > 0) {
        uvec2 lmask = texelFetch(u_light_mask, ivec2(gl_FragCoord.xy) >> 5, 0).xy;
        if ((lmask.x | lmask.y) != 0u) {
        vec3 dyn_acc = vec3(0.0);
        vec3 diff_albedo = is_car_glass ? vec3(0.03)
                         : is_car_paint ? (albedo * 0.42)
                                        : mix(albedo, clamp(base_lin * 1.8, vec3(0.04), vec3(0.85)), 0.35);
        vec3 f0_car_base = mix(vec3(0.04), albedo, 0.72);
        float coat_w = clamp(alb_tex.a, 0.18, 1.0);

        for (int word = 0; word < 2; ++word) {
            uint bits = (word == 0) ? lmask.x : lmask.y;
            int base_i = word * 32;
            while (bits != 0u) {
                int bit = findLSB(bits);
                bits &= (bits - 1u);
                int i = base_i + bit;
                if (i >= n_lights) break;
            vec3 lpos = u.light_pos[i].xyz;
            float range = u.light_pos[i].w;
            vec3 to_l = lpos - world_pos;
            float d2 = dot(to_l, to_l);
            if (d2 >= range * range || d2 < 1e-4) continue;

            float d = sqrt(d2);
            vec3 L = to_l / d;
            float ndl = max(dot(N_world, L), 0.0);
            if (ndl <= 0.0) continue;

            float r_ratio = d / range;
            float win = clamp(1.0 - r_ratio * r_ratio, 0.0, 1.0);
            float cos_outer = u.light_dir[i].w;
            bool is_headlight = (cos_outer > 0.4);

            // Decouple road diffuse near-padding (prevents 2-4m dry asphalt whiteout) from crisp near-field car specular!
            float near_pad_diff = is_headlight ? 3.2 : 1.5;
            float att_diff = (win * win) / (d2 + near_pad_diff);
            float att_spec = is_headlight ? min((win * win) / (d2 + 0.55), 2.2) : att_diff;

            float spot_mult = 1.0;
            if (cos_outer > -1.5) {
                vec3 bdir = normalize(u.light_dir[i].xyz);
                float cos_ang = dot(-L, bdir);
                float spot = smoothstep(cos_outer, u.light_col[i].w, cos_ang);
                if (spot <= 0.001) continue;
                // Asymmetric low-beam headlight vertical cut-off: bright on road/diffuser/bumper, sharply cut above hood line!
                if (is_headlight) {
                    float up_excess = (-L.y) - bdir.y;
                    spot *= (1.0 - smoothstep(0.08, 0.34, up_excess));
                    if (spot <= 0.001) continue;
                }
                spot_mult = spot;
            }

            // Car-to-car bounding-sphere occlusion for directional headlights (stops Car C shining through Car B onto Car A!)
            float occ = 1.0;
            if (is_headlight && n_cars_occ > 0 && d > 3.2) {
                for (int c = 0; c < 6; ++c) {
                    if (c >= n_cars_occ) break;
                    vec3 oc = u.car_occ[c].xyz - world_pos;
                    float t = dot(oc, L);
                    // Strictly between receiver and emitter -> never self-occludes emitting or receiving car!
                    if (t > 1.35 && t < d - 1.35) {
                        float perp2 = dot(oc, oc) - t * t;
                        float r_out = u.car_occ[c].w;
                        if (perp2 < r_out * r_out) {
                            float r_in = r_out * 0.62;
                            occ *= smoothstep(r_in * r_in, r_out * r_out, perp2);
                            if (occ < 0.02) break;
                        }
                    }
                }
                if (occ < 0.02) continue;
            }

            float m = spot_mult * occ;
            vec3 rad_diff = u.light_col[i].rgb * (att_diff * m);
            vec3 rad_spec = u.light_col[i].rgb * (att_spec * m);
            // Physical lamp emitting radius (m): headlights 0.14m, brake/tail 0.10m, overhead streetlamps 0.28m
            float light_r = is_headlight ? 0.14 : ((cos_outer > -1.5) ? 0.10 : 0.28);

            vec3 diff = diff_albedo * (ndl / kPi);
            if (is_car_paint) {
                vec3 F_coat;
                vec3 s_coat = cook_torrance_spec_area(N_world, V_world, L, 0.055, vec3(0.045), light_r, d, F_coat) * coat_w;
                vec3 under = vec3(1.0) - F_coat * coat_w;
                vec3 unused_F;
                vec3 s_base = cook_torrance_spec_area(N_world, V_world, L, max(rough, 0.28), f0_car_base, light_r, d, unused_F);
                dyn_acc += under * diff * rad_diff + (under * s_base * 0.85 + s_coat * 1.15) * rad_spec;
            } else if (is_car_glass) {
                vec3 unused_F;
                vec3 s_glass = cook_torrance_spec_area(N_world, V_world, L, 0.05, vec3(0.06), light_r, d, unused_F);
                dyn_acc += diff * rad_diff + s_glass * 1.15 * rad_spec;
            } else if (is_road) {
                float road_spec_w = u.sun_dir_view.w > 0.5 ? 1.35 : 0.40;
                vec3 unused_F;
                vec3 s_road = cook_torrance_spec_area(N_world, V_world, L, rough, vec3(0.035), light_r, d, unused_F);
                dyn_acc += (diff + s_road * road_spec_w) * rad_diff;
            } else {
                // Matte plastic diffusers, barriers, walls, tires
                vec3 s_matte = cook_torrance_spec(N_world, V_world, L, max(rough, 0.65), vec3(0.025));
                dyn_acc += (diff + s_matte * 0.22) * rad_diff;
            }
            }
        }
        hdr += dyn_acc;
        }
    }

    o_hdr = vec4(max(hdr, vec3(0.0)), base_raw.a);
}
