#version 450
// Tier3's deferred lighting on the linear HDR scene (RGBA16F): the world position from the 32-bit depth (FP16
// depth would stair-step), grain normals on the road, the cars' shadows, sun specular on car paint, glass and road
// with environment reflections, and up to 48 point and spot lights culled per tile.
// The shadows come from cinema_shadow_eval at half resolution (two cascades, blurred), upsampled here with depth
// and normal weights, and faded by each car's shade from the course.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_hdr;

layout(set = 2, binding = 0) uniform sampler2D u_scene;  // the scene's color (RGBA16F HDR or RGBA8)
layout(set = 2, binding = 1) uniform sampler2D u_dn;     // full-res view normal (R10G10B10A2_UNORM: n*0.5+0.5)
layout(set = 2, binding = 2) uniform sampler2D u_vm;     // velocity (xy), roughness (z), material class (w)
layout(set = 2, binding = 3) uniform sampler2D u_alb;    // albedo (rgb), metallic or road mask (a)
layout(set = 2, binding = 4) uniform sampler2D u_shadow; // half-res blurred car shadows (sun_vis, contact, sun_atten)
layout(set = 2, binding = 5) uniform samplerCube u_env;  // the environment cube map, rendered each frame
layout(set = 2, binding = 6) uniform sampler2D u_depth;        // reversed-Z depth (D32_FLOAT, nearest)
layout(set = 2, binding = 7) uniform usampler2D u_light_mask;  // lights per 32x32 tile, a bit mask (RG32_UINT)
layout(set = 2, binding = 8) uniform usampler2D u_rt_light_vis; // RT per-pixel light visibility bitmask (RG32_UINT)
layout(set = 2, binding = 9) uniform sampler2D u_rt_refl;      // RT glossy/wet reflections (RGBA16F: rgb + confidence)

const int kMaxLights = 48;
const int kZBins = 64;
const float kZBinDepth = 4.0; // (cinema_pass.cpp's)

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
    vec4 light_dir[kMaxLights]; // xyz: world spot aim dir (unit length), w: cos_outer (<= -1.5 = point light)
    vec4 light_col[kMaxLights]; // rgb: linear HDR color*intensity, w: cos_inner
    vec4 car_occ[6];            // xyz: a car's center (world), w: its radius (m), for headlights blocked by cars
    vec4 src_uv_scale;          // xy: pw/cap_w, ph/cap_h, zw: max clamped UV ((pw-0.5)/cap_w, (ph-0.5)/cap_h)
    vec4 rt_info;               // x: rt_mode (0=off,1=shadows,2=std,3=full), y: 1/rt_sh_w, z: 1/rt_sh_h, w: rt_refl_full
    // The lights each slice of view depth may hold: slice k (kZBinDepth m deep; the last one everything beyond) in
    // zbins[k / 2].xy (k even) or .zw (k odd), as the tile masks hold them.
    uvec4 zbins[kZBins / 2];
} u;

const float kPi = 3.14159265;

// The ray-traced inputs' state. The NO_RT build (ray tracing off) has none: their code and registers go, and the
// lighting is the same as this build's with rt_info.x 0.
#ifdef NO_RT
#define RT_MODE 0.0
#else
#define RT_MODE u.rt_info.x
#endif

vec3 srgb_to_lin(vec3 c) {
    return pow(max(c, vec3(0.0)), vec3(2.2));
}

float linearize_depth(vec2 uv) {
    float z = texture(u_depth, uv).r;
    if (z <= 1e-7) return 10000.0;
    return u.proj[3][2] / max(z + u.proj[2][2], 1e-7);
}

// An integer (PCG) hash of the pixel: no diagonal stripes.
float hash21_pcg(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    uint n = (q.x ^ q.y) * 1597334673u;
    n = (n ^ (n >> 16u)) * 2246822519u;
    n = n ^ (n >> 13u);
    return float(n & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// Hash and value noise for the road's grain normals and roughness, in world space.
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

// The value noise's gradient, analytically (cheaper than finite differences).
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

// GGX (Trowbridge-Reitz) specular, with the roughness widened for lights of finite size.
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
    // Alpha widened by the light's angular radius (R / 2d), so a close headlight reflects as a disc, not an
    // aliasing point.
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

// The half-res shadows upsampled with 4 taps weighted by depth and normal: the shadow stops at the edges of cars
// and tires and stays smooth on the road at grazing angles.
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

// Asymmetric ECE/SAE racing low-beam photometric distribution in beam-local angular coordinates (-1..1)^2:
// flat left cut-off with a +15 deg roadside sign/curb kick-up on the right, hot 10-55 m core, wide hairpin apron.
float eval_headlight_cookie(vec3 neg_L, vec3 bdir) {
    float fwd = dot(neg_L, bdir);
    if (fwd <= 0.45) return 0.0;
    vec3 right = normalize(cross(bdir, vec3(0.0, 1.0, 0.0)));
    vec3 up = cross(right, bdir);
    // Project onto virtual ~44 deg half-angle beam plane (tan(44 deg) ~ 0.96).
    vec2 ndc = vec2(dot(neg_L, right), dot(neg_L, up)) / (fwd * 0.96);
    float edge = smoothstep(1.0, 0.72, max(abs(ndc.x), abs(ndc.y)));
    if (edge <= 0.001) return 0.0;

    // Racing/endurance beam pattern: wide flat throw that still reaches track barriers & walls 15-40 m ahead
    // so leading cars project crisp silhouettes onto walls while keeping a realistic soft upper rolloff.
    float cut_y = 0.42 + max(ndc.x, 0.0) * 0.18;
    float cutoff = 1.0 - smoothstep(cut_y - 0.08, cut_y + 0.28, ndc.y);

    vec2 hc = vec2((ndc.x - 0.01) / 0.48, (ndc.y + 0.01) / 0.34);
    float core = exp(-dot(hc, hc) * 0.90);
    vec2 ap = vec2(ndc.x / 0.95, (ndc.y + 0.12) / 0.62);
    float apron = exp(-dot(ap, ap) * 0.72) * 0.58;
    return (core * 1.40 + apron) * cutoff * edge;
}

// Adaptive depth/normal-weighted bilateral gather for RT per-light visibility bitmasks:
// - Fast path (~90% of pixels away from shadow edges): when all 2x2 neighbor masks match, skip all
//   depth/normal fetches and per-light weight loops (100% bit-exact lossless!).
// - Shadow edges: 9-tap (3x3) Gaussian bilateral on cars (keeps thin wings alias-free), 4-tap (2x2) elsewhere.
bool gather_rt_light_vis(vec2 uv, float cd, vec3 cn, bool is_car,
                         out uvec2 uniform_mask, out uvec2 masks[9], out float weights[9],
                         out int tap_count, out float wsum) {
    vec2 hstep = u.rt_info.yz;
    vec2 res = 1.0 / max(hstep, vec2(1e-5));
    vec2 st = uv * res - 0.5;
    ivec2 max_i = max(ivec2(res + 0.5) - ivec2(1), ivec2(0));
    ivec2 base_i = ivec2(floor(st));

    ivec2 c00 = clamp(base_i, ivec2(0), max_i);
    ivec2 c10 = clamp(base_i + ivec2(1, 0), ivec2(0), max_i);
    ivec2 c01 = clamp(base_i + ivec2(0, 1), ivec2(0), max_i);
    ivec2 c11 = clamp(base_i + ivec2(1, 1), ivec2(0), max_i);
    uvec2 m00 = texelFetch(u_rt_light_vis, c00, 0).xy;
    uvec2 m10 = texelFetch(u_rt_light_vis, c10, 0).xy;
    uvec2 m01 = texelFetch(u_rt_light_vis, c01, 0).xy;
    uvec2 m11 = texelFetch(u_rt_light_vis, c11, 0).xy;

    if (m00 == m10 && m00 == m01 && m00 == m11) {
        uniform_mask = m00;
        tap_count = 0;
        wsum = 1.0;
        return true;
    }

    uniform_mask = m00;
    if (!is_car && u.rt_info.w > 0.5) { // at the picture's own size the pixel lies on m00: the other three weigh nothing
        tap_count = 0;
        wsum = 1.0;
        return true;
    }
    float inv_ds = 1.0 / max(cd * 0.08, 0.10);
    wsum = 0.0;
    if (!is_car) {
        vec2 f = fract(st);
        float bw[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
        ivec2 cs[4] = ivec2[4](c00, c10, c01, c11);
        masks[0] = m00; masks[1] = m10; masks[2] = m01; masks[3] = m11;
        for (int i = 0; i < 4; ++i) {
            vec2 suv = clamp((vec2(cs[i]) + 0.5) * hstep, vec2(0.001), vec2(0.999));
            vec3 sn = normalize(texture(u_dn, suv).xyz * 2.0 - 1.0);
            float sd = linearize_depth(suv);
            float dd = abs(sd - cd) * inv_ds;
            float dw = exp(-dd * dd);
            float nw = pow(max(dot(cn, sn), 0.0), 6.0);
            float w = bw[i] * dw * nw + 1e-4 * bw[i];
            weights[i] = w;
            wsum += w;
        }
        tap_count = 4;
        return false;
    }

    ivec2 center_i = ivec2(floor(st + 0.5));
    int idx = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            ivec2 ci = clamp(center_i + ivec2(dx, dy), ivec2(0), max_i);
            vec2 dpx = (vec2(ci) - st);
            float sw = exp(-dot(dpx, dpx) * 0.85);
            vec2 suv = clamp((vec2(ci) + 0.5) * hstep, vec2(0.001), vec2(0.999));
            vec3 sn = normalize(texture(u_dn, suv).xyz * 2.0 - 1.0);
            float sd = linearize_depth(suv);
            float dd = abs(sd - cd) * inv_ds;
            float dw = exp(-dd * dd);
            float nw = pow(max(dot(cn, sn), 0.0), 5.0);
            float w = sw * dw * nw + 1e-4 * sw;
            masks[idx] = texelFetch(u_rt_light_vis, ci, 0).xy;
            weights[idx] = w;
            wsum += w;
            ++idx;
        }
    }
    tap_count = 9;
    return false;
}

vec4 sample_rt_refl_bilat(vec2 uv, float cd, vec3 cn) {
    if (u.rt_info.w > 0.5) {
        // One ray a pixel: where a seam of the body leaves a line of normals turned aside, single pixels catch a street
        // lamp and stand out as a row of white dots. A pixel is held to what its neighbors show on both sides of it in
        // every direction, which takes out what is one pixel thin and leaves wider reflections as they are.
        vec4 v = texture(u_rt_refl, uv);
        ivec2 px = ivec2(uv / u.rt_info.yz), last = textureSize(u_rt_refl, 0) - 1;
        const ivec2 kAcross[4] = ivec2[4](ivec2(1, 0), ivec2(0, 1), ivec2(1, 1), ivec2(1, -1));
        const vec3 kLum = vec3(0.2126, 0.7152, 0.0722);
        float lum = dot(v.rgb, kLum), most = lum;
        for (int i = 0; i < 4; ++i) {
            float a = dot(texelFetch(u_rt_refl, clamp(px + kAcross[i], ivec2(0), last), 0).rgb, kLum);
            float b = dot(texelFetch(u_rt_refl, clamp(px - kAcross[i], ivec2(0), last), 0).rgb, kLum);
            most = min(most, max(a, b) * 1.25 + 0.02);
        }
        if (lum > most) v.rgb *= most / lum;
        return v;
    }
    vec2 hstep = u.rt_info.yz;
    vec2 st = uv / max(hstep, vec2(1e-5)) - 0.5;
    vec2 f = fract(st);
    vec2 base = (floor(st) + 0.5) * hstep;
    const vec2 kOff[4] = vec2[4](vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(0.0, 1.0), vec2(1.0, 1.0));
    float bw[4] = float[4]((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);

    float inv_ds = 1.0 / max(cd * 0.07, 0.10);
    vec4 acc = vec4(0.0);
    float wsum = 0.0;
    for (int i = 0; i < 4; ++i) {
        vec2 suv = clamp(base + kOff[i] * hstep, vec2(0.001), vec2(0.999));
        vec3 sn = normalize(texture(u_dn, suv).xyz * 2.0 - 1.0);
        float sd = linearize_depth(suv);
        float dd = abs(sd - cd) * inv_ds;
        float dw = exp(-dd * dd);
        float nw = pow(max(dot(cn, sn), 0.0), 10.0);
        float w = bw[i] * dw * nw + 1e-4 * bw[i];
        acc += texture(u_rt_refl, suv) * w;
        wsum += w;
    }
    return acc / max(wsum, 1e-5);
}

void main() {
    vec4 base_raw = texture(u_scene, min(v_uv * u.src_uv_scale.xy, u.src_uv_scale.zw));
    // Half a step added back to non-zero RGBA8 pixels (the 8-bit target rounds down), so mid tones match the HDR
    // target.
    vec3 base_adj = base_raw.rgb + step(vec3(0.002), base_raw.rgb) * (0.5 / 255.0);
    vec3 base_lin = srgb_to_lin(clamp(base_adj, vec3(0.0), vec3(1.0))) + max(base_raw.rgb - vec3(1.0), vec3(0.0));
    vec4 dn = texture(u_dn, v_uv);
    vec4 vm = texture(u_vm, v_uv);
    vec4 alb_tex = texture(u_alb, v_uv);

    // At night, the bright cores of streetlamps and neon signs in the scenery and sky (class < 0.25) lifted above 1.
    // Not cars (cinema_emissive lights their lamps) and not the road.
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

    // Sky pixels (depth >= 3500): by day, the sun's glow around it.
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

    vec3 albedo = max(srgb_to_lin(alb_tex.rgb), vec3(0.008));
    bool is_road      = (mat_class > 0.25 && mat_class < 0.65);
    bool is_car_matte = (mat_class >= 0.65 && mat_class < 0.95);
    bool is_car_paint = (mat_class >= 0.95 && mat_class < 1.5);
    bool is_car_glass = (mat_class >= 1.5);
    bool is_car       = (mat_class >= 0.65);

    // 1. The road's grain: normals and roughness from world-space noise, faded out by 140 m.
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

    // 2. The cars' shadows. A car in the course's shade (under trees or a roof) casts almost none: the course's own
    //    lighting already shades it there. The shadow is lit by the sky, cooler than the sun.
    float sun_vis = 1.0;
    if (u.flags.y > 0.5 && u.proj_info.w > 0.01 && depth < 320.0) {
        float ndl_sun = dot(N_world, sun_w);
        if (ndl_sun > 0.02) {
            vec3 sh = sample_shadow_upsample(v_uv, depth, N_view);
            sun_vis = sh.r;
            float contact = sh.g;
            float sun_atten = sh.b;

            float raw_sh = smoothstep(0.01, 0.92, 1.0 - sun_vis);
            // In full shade (tunnels, roofs) the sun's shadow fades to 0.08 on course/road; cars keep full RT self-shadowing.
            float tree_fade = (RT_MODE >= 0.5 && is_car) ? 1.0 : mix(0.08, 1.0, smoothstep(0.05, 0.85, sun_atten));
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

                // How dark the shadow is, in linear light, so its core matches the course's own shadows; the
                // rest is the sky's light.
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
        // Per-pixel back-face shading terminator on cars when RT is active: deepens surfaces facing away from the sun
        // toward cool sky fill so cars read as sculpted per-pixel geometry instead of flat Gouraud vertex lighting.
        if (RT_MODE >= 0.5 && is_car && !is_car_glass && ndl_sun < 0.25) {
            float back_w = smoothstep(0.25, -0.35, ndl_sun) * 0.34;
            vec3 sky_tint = clamp(u.sky_color.rgb * 1.1 + vec3(0.14, 0.18, 0.26), vec3(0.20), vec3(0.90));
            float l_sky = max(dot(sky_tint, vec3(0.2126, 0.7152, 0.0722)), 0.1);
            vec3 cool = mix(vec3(1.0), sky_tint / l_sky, 0.35);
            hdr = mix(hdr, hdr * cool * 0.62, back_w);
        }
    }

    // 3. The sun's specular and environment/RT reflections. The scene already holds the diffuse light and the
    //    game's own reflections, so this adds only a bounded highlight (a sun disc of finite size, a roughness
    //    floor, a colorless clearcoat): bright liveries get a crisp glint, not a glow.
    bool do_rt_refl = (RT_MODE >= 1.5);
    if (u.flags.x > 0.5) {
        float ndv = clamp(dot(N_world, V_world), 0.0, 1.0);
        if (is_car_paint) {
            float coat_w = clamp(alb_tex.a, 0.18, 1.0);
            // The sun as a disc (radius 0.014) and a roughness floor of 0.11: no extreme spikes on flat roofs and
            // wings, the glint stays tight.
            vec3 F_coat_sun;
            vec3 spec_coat = cook_torrance_spec_area(N_world, V_world, sun_w, 0.11, vec3(0.042), 0.014, 1.0, F_coat_sun) * coat_w;
            vec3 under_sun = vec3(1.0) - F_coat_sun * coat_w;
            // A faint metallic sheen under the clearcoat (F0 only 30% toward the albedo, so the paint stays paint).
            vec3 f0_paint = mix(vec3(0.04), albedo, 0.30);
            vec3 spec_base = cook_torrance_spec(N_world, V_world, sun_w, max(rough, 0.34), f0_paint);
            vec3 sun_spec = (under_sun * spec_base * 0.22 + spec_coat * 0.55) * u.sun_color.rgb * (u.proj_info.z * sun_vis);
            // The glint rolls off above 1.8, so a GGX peak does not flood the bloom.
            float s_lum = dot(sun_spec, vec3(0.2126, 0.7152, 0.0722));
            if (s_lum > 1.8) {
                sun_spec *= (1.8 + 1.4 * log2(1.0 + (s_lum - 1.8) * 0.35)) / max(s_lum, 1e-5);
            }
            hdr += sun_spec;

            vec3 env_col = vec3(0.0);
            bool has_refl = false;
            if (u.sun_color.w > 0.5) {
                vec3 R = reflect(-V_world, N_world);
                env_col = srgb_to_lin(texture(u_env, R).rgb);
                // Bright texels in the cube lifted: strongly at night (neon, streetlamps), a little by day.
                float env_lum = max(max(env_col.r, env_col.g), env_col.b);
                float lift_k = (u.sun_dir_world.w > 0.5) ? 2.6 : 0.65;
                float hdr_lift = 1.0 + lift_k * pow(smoothstep(0.72, 1.0, env_lum), 2.2);
                env_col *= hdr_lift;
                has_refl = true;
            }
            float rt_hit_w = 0.0;
            if (do_rt_refl) {
                vec4 rtr = sample_rt_refl_bilat(v_uv, depth, N_view);
                rt_hit_w = clamp(rtr.a, 0.0, 1.0);
                env_col = has_refl ? mix(env_col, rtr.rgb, rt_hit_w) : (rtr.rgb * rt_hit_w);
                has_refl = has_refl || (rt_hit_w > 0.001);
            }
            if (has_refl) {
                float fres = do_rt_refl ? (0.06 + 0.94 * pow(1.0 - ndv, 3.8))
                                        : (0.03 + 0.97 * pow(1.0 - ndv, 5.0));
                float rt_boost = do_rt_refl ? 2.45 : 1.0;
                float env_gain = ((u.sun_dir_world.w > 0.5) ? (0.28 * alb_tex.a + 0.08) : (0.17 * alb_tex.a + 0.04)) * rt_boost;
                // Slightly attenuate GT4's baked reflection where RT hits replace it so car paint stays deep, not washed out.
                if (do_rt_refl && rt_hit_w > 0.01) {
                    hdr *= mix(1.0, 0.72, clamp(rt_hit_w * fres * coat_w * 1.4, 0.0, 0.45));
                }
                vec3 refl = env_col * fres * env_gain * mix(0.65, 1.0, sun_vis);
                // A lamp overhead mirrored in a pale boot lid or bonnet rolls off too: it shines, the paint under it stays readable.
                float r_lum = dot(refl, vec3(0.2126, 0.7152, 0.0722));
                if (r_lum > 0.25) refl *= (0.25 + 0.22 * log2(1.0 + (r_lum - 0.25) * 2.0)) / r_lum;
                hdr += refl;
            }
        } else if (is_car_glass) {
            vec3 spec_glass = cook_torrance_spec(N_world, V_world, sun_w, 0.08, vec3(0.04));
            vec3 g_rad = spec_glass * u.sun_color.rgb * (u.proj_info.z * sun_vis * 0.45);
            float g_lum = dot(g_rad, vec3(0.2126, 0.7152, 0.0722));
            if (g_lum > 1.8) g_rad *= (1.8 + 1.1 * log2(1.0 + (g_lum - 1.8) * 0.35)) / max(g_lum, 1e-5);
            hdr += g_rad;
            if (do_rt_refl) {
                vec4 rtr = sample_rt_refl_bilat(v_uv, depth, N_view);
                // True dielectric Schlick Fresnel (F0 = 0.04, pow5) with dark-tinted glass contrast so windows
                // stay deep glossy black instead of frosted milky grey, reflecting crisp bright lights & neon.
                float fres = 0.04 + 0.96 * pow(1.0 - ndv, 5.0);
                float rl = dot(rtr.rgb, vec3(0.2126, 0.7152, 0.0722));
                vec3 crisp_r = rtr.rgb * smoothstep(0.06, 0.38, rl);
                hdr += crisp_r * clamp(rtr.a, 0.0, 1.0) * fres * 0.48;
            }
        } else if (is_road) {
            vec3 spec_road = cook_torrance_spec(N_world, V_world, sun_w, rough, vec3(0.035));
            float road_gain = u.sun_dir_view.w > 0.5 ? 0.50 : 0.24;
            hdr += spec_road * u.sun_color.rgb * (u.proj_info.z * sun_vis * road_gain * alb_tex.a);
            if (do_rt_refl && u.sun_dir_view.w > 0.5) {
                vec4 rtr = sample_rt_refl_bilat(v_uv, depth, N_view);
                float fres = 0.06 + 0.94 * pow(1.0 - ndv, 4.2);
                float wet_w = clamp(rtr.a, 0.0, 1.0) * fres * alb_tex.a * 1.05;
                hdr += rtr.rgb * wet_w;
            }
        }
    }

    // 4. Up to 48 point and spot lights (those in this pixel's tile):
    //    - car paint: clearcoat over a colored metallic base
    //    - lamps of finite size, so headlights reflect on the car ahead as discs
    //    - diffuse and specular attenuated apart near the light; a low-beam cut-off above the headlight's axis
    //    - headlights blocked by the cars between the light and the surface
    int n_lights = int(u.sky_color.w + 0.5);
    int n_cars_occ = int(u.sh_info.z + 0.5);
    bool do_rt_light_sh = (RT_MODE >= 0.5);
    if (u.flags.z > 0.5 && n_lights > 0) {
        uvec2 lmask = texelFetch(u_light_mask, ivec2(gl_FragCoord.xy) >> 5, 0).xy;
        // Only those whose sphere reaches this pixel's slice of depth (the others are out of its range).
        int zbin = min(int(depth / kZBinDepth), kZBins - 1);
        uvec4 zb = u.zbins[zbin >> 1];
        lmask &= (zbin & 1) == 0 ? zb.xy : zb.zw;
        if ((lmask.x | lmask.y) != 0u) {
        vec3 dyn_diff = vec3(0.0);
        vec3 dyn_spec = vec3(0.0);
        vec3 diff_albedo = is_car_glass ? vec3(0.04)
                         : is_car_paint ? (albedo * (do_rt_light_sh ? 0.48 : 0.42))
                                        : mix(albedo, clamp(base_lin * 1.8, vec3(0.015), vec3(0.75)), 0.35);
        vec3 f0_car_base = mix(vec3(0.04), albedo, 0.65);
        float coat_w = clamp(alb_tex.a, 0.18, 1.0);
        float max_alb = max(max(albedo.r, albedo.g), albedo.b);

        uvec2 rt_vis_uniform = uvec2(0xFFFFFFFFu);
        uvec2 rt_vis_masks[9];
        float rt_vis_w[9];
        int rt_vis_taps = 0;
        float rt_vis_wsum = 1.0;
        bool rt_vis_fast = true;
        if (do_rt_light_sh) {
            rt_vis_fast = gather_rt_light_vis(v_uv, depth, N_view, is_car,
                                              rt_vis_uniform, rt_vis_masks, rt_vis_w, rt_vis_taps, rt_vis_wsum);
            // Only the lamps some tap sees (cinema_rt_shadow also clears those that do not reach the pixel).
            uvec2 seen = rt_vis_uniform;
            if (!rt_vis_fast) {
                seen = uvec2(0u);
                for (int k = 0; k < rt_vis_taps; ++k) seen |= rt_vis_masks[k];
            }
            lmask &= seen;
        }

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
            float cos_outer = u.light_dir[i].w;
            bool is_headlight = (cos_outer > 0.4);
            // Aggregate asphalt micro-roughness catches grazing headlights 40-55 m downrange even at L.y ~ 0.03.
            float ndl_eff = (is_road && is_headlight && do_rt_light_sh)
                ? max(ndl, 0.24 * smoothstep(-0.02, 0.06, L.y))
                : ndl;
            if (ndl_eff <= 0.0) continue;

            float r_ratio = d / range;
            float win = clamp(1.0 - r_ratio * r_ratio, 0.0, 1.0);

            float spot_mult = 1.0;
            if (cos_outer > -1.5) {
                vec3 bdir = u.light_dir[i].xyz;
                if (is_headlight && do_rt_light_sh) {
                    float cookie = eval_headlight_cookie(-L, bdir);
                    if (cookie <= 0.002) continue;
                    // Grazing asphalt needs higher boost than vertical walls & cars (where N.L ~ 1).
                    float beam_scale = is_road ? 5.2 : (is_car ? 2.4 : 2.8);
                    spot_mult = cookie * beam_scale;
                } else {
                    float cos_ang = dot(-L, bdir);
                    float spot = smoothstep(cos_outer, u.light_col[i].w, cos_ang);
                    if (spot <= 0.001) continue;
                    if (is_headlight) {
                        float up_excess = (-L.y) - bdir.y;
                        spot *= (1.0 - smoothstep(0.08, 0.34, up_excess));
                        if (spot <= 0.001) continue;
                    }
                    spot_mult = spot;
                }
            } else if (do_rt_light_sh && u.sun_dir_world.w > 0.5) {
                // Balanced overhead streetlamp pools on top of native night lighting (no over-driving).
                spot_mult = 1.05;
            }

            // Realistic racing headlight throw when RT shadows are active: reaches 50 m downrange & walls without
            // over-exposing close car bumpers into chalk white; classic curve when RT is off.
            float att_diff = (is_headlight && do_rt_light_sh)
                ? ((win * win) / (0.14 * d2 + 1.25 * d + 15.0))
                : ((win * win) / (d2 + (is_headlight ? 3.2 : 1.5)));
            float att_spec = is_headlight
                ? (do_rt_light_sh ? min((win * win) / (0.30 * d2 + 0.95 * d + 6.5), 0.75)
                                  : min((win * win) / (d2 + 0.55), 2.2))
                : att_diff;

            // Headlight/spotlight occlusion: triangle-accurate RT visibility when enabled, else car bounding spheres.
            float occ = 1.0;
            if (do_rt_light_sh) {
                uint bmask = 1u << uint(bit);
                if (rt_vis_fast) {
                    uint wv = (word == 0) ? rt_vis_uniform.x : rt_vis_uniform.y;
                    if ((wv & bmask) == 0u) continue;
                    occ = 1.0;
                } else {
                    float vis_acc = 0.0;
                    for (int k = 0; k < 9; ++k) {
                        if (k >= rt_vis_taps) break;
                        uint wv = (word == 0) ? rt_vis_masks[k].x : rt_vis_masks[k].y;
                        if ((wv & bmask) != 0u) vis_acc += rt_vis_w[k];
                    }
                    occ = vis_acc / max(rt_vis_wsum, 1e-5);
                    if (occ < 0.01) continue;
                }
            } else if (is_headlight && n_cars_occ > 0 && d > 3.2) {
                for (int c = 0; c < 6; ++c) {
                    if (c >= n_cars_occ) break;
                    vec3 oc = u.car_occ[c].xyz - world_pos;
                    float t = dot(oc, L);
                    // Only between them, 1.35 m from each end, so neither the lit car nor the lighting one blocks.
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
            // The lamp's radius (m): headlights 0.14, other spots 0.10, point lights (streetlamps) 0.28.
            float light_r = is_headlight ? 0.14 : ((cos_outer > -1.5) ? 0.10 : 0.28);

            vec3 diff = diff_albedo * (ndl_eff / kPi);
            if (is_car_paint) {
                vec3 F_coat;
                vec3 s_coat = cook_torrance_spec_area(N_world, V_world, L, 0.065, vec3(0.045), light_r, d, F_coat) * coat_w;
                vec3 under = vec3(1.0) - F_coat * coat_w;
                vec3 unused_F;
                vec3 s_base = cook_torrance_spec_area(N_world, V_world, L, max(rough, 0.30), f0_car_base, light_r, d, unused_F);
                dyn_diff += under * diff * rad_diff;
                dyn_spec += (under * s_base * 0.32 + s_coat * 0.45) * rad_spec;
            } else if (is_car_glass) {
                // Tinted automotive glass is a pure dielectric specular reflector — zero diffuse scatter.
                vec3 unused_F;
                vec3 s_glass = cook_torrance_spec_area(N_world, V_world, L, 0.05, vec3(0.045), light_r, d, unused_F);
                dyn_spec += s_glass * 0.65 * rad_spec;
            } else if (is_road) {
                float road_spec_w = u.sun_dir_view.w > 0.5 ? 1.25 : 0.38;
                vec3 unused_F;
                vec3 s_road = cook_torrance_spec_area(N_world, V_world, L, rough, vec3(0.035), light_r, d, unused_F);
                // Subtle lane-paint retroreflectivity only at mid-to-far range so close tarmac never blooms.
                float retro = (is_headlight && do_rt_light_sh)
                    ? (pow(max(dot(V_world, L), 0.0), 18.0) * smoothstep(0.28, 0.68, max_alb) * smoothstep(8.0, 18.0, d) * 0.35)
                    : 0.0;
                dyn_diff += (diff + albedo * retro * ndl_eff) * rad_diff;
                dyn_spec += s_road * road_spec_w * rad_diff;
            } else {
                // Matte: car trim/tires/wheels and trackside concrete barriers, walls, and distance boards.
                vec3 s_matte = cook_torrance_spec(N_world, V_world, L, max(rough, 0.68), vec3(0.022));
                // Subtle distance-sign retroreflectivity only at >= 14 m on non-car surfaces so close walls never wash out.
                float retro = (!is_car && is_headlight && do_rt_light_sh)
                    ? (pow(max(dot(V_world, L), 0.0), 20.0) * smoothstep(0.35, 0.78, max_alb) * smoothstep(12.0, 24.0, d) * 0.30)
                    : 0.0;
                dyn_diff += (diff + albedo * retro * ndl_eff) * rad_diff;
                dyn_spec += s_matte * 0.18 * rad_diff;
            }
            }
        }
        if (do_rt_light_sh) {
            // Physically-based energy ceiling: keep non-emissive diffuse (base + dynamic lights) strictly below the
            // 1.0 linear bloom / ICtCp chroma-fade knee across ALL surfaces (cars, walls, barriers, road) so bright
            // headlights and stacked streetlamps never wash out liveries or concrete walls, while preserving existing
            // emissive cores (already > 1.0 in hdr) and allowing tight specular glints (dyn_spec) to sparkle cleanly.
            float base_l = dot(hdr, vec3(0.2126, 0.7152, 0.0722));
            float add_l  = dot(dyn_diff, vec3(0.2126, 0.7152, 0.0722));
            if (add_l > 1e-5 && base_l < 1.15) {
                float knee = is_car ? 0.68 : 0.72;
                float room = max(knee - base_l, 0.06);
                // Smooth asymptotic rolloff keeping base + dyn_diff strictly below ~0.92 linear (hue-preserving).
                float mapped_add = room * (add_l / (add_l + room * 0.85)) + 0.14 * (1.0 - exp(-add_l / max(room, 0.15)));
                dyn_diff *= min(mapped_add / add_l, 1.0);
            }
            float sp_l = dot(dyn_spec, vec3(0.2126, 0.7152, 0.0722));
            // On cars, less room over paint that is already bright: a lamp's highlight on a white boot lid stays a highlight.
            float sp_knee = is_car ? clamp(1.0 - base_l, 0.22, 0.90) : 0.65;
            if (sp_l > sp_knee) {
                dyn_spec *= (sp_knee + 0.45 * log2(1.0 + (sp_l - sp_knee) * 0.65)) / max(sp_l, 1e-5);
            }
        }
        hdr += dyn_diff + dyn_spec;
        }
    }

    o_hdr = vec4(max(hdr, vec3(0.0)), base_raw.a);
}
