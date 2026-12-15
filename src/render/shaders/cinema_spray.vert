#version 450
// The spray's particles (tier4), read from the particle buffer through the list cinema_part_step wrote; dead or
// off-screen particles become degenerate triangles. Two draws:
//   - drops, snowflakes and gravel: short streaks along the velocity, a few pixels long (cinema_spray_drop)
//   - mist, dust, snow powder and smoke: puffs that grow with age (cinema_spray, weighted blended OIT)
// Each particle is lit once per vertex.

struct GpuParticle {
    vec4 pos_age;   // xyz = world position, w = age (< 0 = dead)
    vec4 vel_life;  // xyz = world velocity (m/s), w = lifetime (s)
    vec4 col_alpha; // rgb = linear scatter albedo, w = base peak alpha
    vec4 phys;      // x = base radius (m), y = drag toward the fluid, z = ground_y, w = kind + 16 * car slot
};

layout(set = 0, binding = 0, std430) readonly buffer ParticleBuf {
    GpuParticle particles[];
};
layout(set = 0, binding = 1, std430) readonly buffer AliveIdsBuf {
    uint alive_ids[]; // [0..131071] = the live mist, [131072..262143] = the live drops
};

const int MAX_SPRAY_LIGHTS = 16;

layout(set = 1, binding = 0) uniform SprayRenderUBO {
    mat4 view_proj;
    vec4 cam_right;   // xyz = camera right, w = 1/width
    vec4 cam_up;      // xyz = camera up, w = 1/height
    vec4 cam_eye;     // xyz = eye pos, w = frame_dt
    vec4 sun_dir;     // xyz = sun dir, w = light_count
    vec4 sun_color;   // rgb = linear sun radiance, w = time
    vec4 sky_color;   // rgb = sky ambient, w = pass (0: mist, 1: drops)
    vec4 horizon_col; // rgb = horizon/ground bounce, w = night_flag
    vec4 light_pos[MAX_SPRAY_LIGHTS]; // xyz = pos, w = range
    vec4 light_dir[MAX_SPRAY_LIGHTS]; // xyz = dir, w = cos_outer
    vec4 light_col[MAX_SPRAY_LIGHTS]; // rgb = hdr color, w = cos_inner
} u;

layout(location = 0) out vec2 v_uv;
layout(location = 1) out vec4 v_radiance; // rgb = lit HDR radiance, a = particle alpha
layout(location = 2) out vec4 v_meta;     // x = ndc_z (reversed-Z), y = soft_depth_m, z = kind, w = seed

const vec2 QUAD_OFF[6] = vec2[6](
    vec2(-1.0, -1.0), vec2( 1.0, -1.0), vec2( 1.0,  1.0),
    vec2(-1.0, -1.0), vec2( 1.0,  1.0), vec2(-1.0,  1.0)
);

void main() {
    bool want_drops = (u.sky_color.w >= 0.5);
    uint pid = alive_ids[(want_drops ? 131072u : 0u) + uint(gl_InstanceIndex)];
    GpuParticle p = particles[pid];

    float age = p.pos_age.w;
    float life = p.vel_life.w;
    if (age < 0.0 || life <= 1e-4 || age >= life) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        v_uv = vec2(0.0);
        v_radiance = vec4(0.0);
        v_meta = vec4(0.0);
        return;
    }

    vec3 pos = p.pos_age.xyz;
    vec4 clip = u.view_proj * vec4(pos, 1.0);
    // Off-screen or too near: culled here, before any fragment work.
    if (clip.w <= 0.25 || abs(clip.x) > clip.w * 1.25 || abs(clip.y) > clip.w * 1.25) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        v_uv = vec2(0.0);
        v_radiance = vec4(0.0);
        v_meta = vec4(0.0);
        return;
    }

    float t_norm = clamp(age / life, 0.0, 1.0);
    float kind = mod(p.phys.w, 16.0);
    bool is_mist = (kind == 2.0 || kind == 4.0 || kind == 6.0 || kind == 7.0);
    if (want_drops == is_mist) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        v_uv = vec2(0.0);
        v_radiance = vec4(0.0);
        v_meta = vec4(0.0);
        return;
    }
    vec3 vel = p.vel_life.xyz;
    float spd = length(vel);

    // Fades in quickly and out slowly over the particle's life.
    float fade_in = smoothstep(0.0, is_mist ? 0.08 : 0.04, t_norm);
    float fade_out = is_mist ? pow(1.0 - t_norm, 1.55) : pow(1.0 - t_norm, 1.15);
    float alpha = p.col_alpha.w * fade_in * fade_out;

    // Faded near the camera, so particles passing over the lens do not flash.
    float cam_dist = length(pos - u.cam_eye.xyz);
    alpha *= smoothstep(0.6, 2.2, cam_dist);
    if (alpha < 0.0015) {
        gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
        v_uv = vec2(0.0);
        v_radiance = vec4(0.0);
        v_meta = vec4(0.0);
        return;
    }

    // Size and orientation.
    float base_r = p.phys.x;
    vec3 ax_r = u.cam_right.xyz;
    vec3 ax_u = u.cam_up.xyz;
    float half_w = base_r;
    float half_h = base_r;

    // At least about a pixel wide (in meters at this distance), so small particles do not shimmer.
    float px_world = clip.w * max(u.cam_right.w, u.cam_up.w) * 1.15;

    if (!is_mist) {
        // Drops, snow flecks and clods: a short streak along the velocity (at most 0.095 m).
        half_w = max(base_r, px_world * (kind == 0.0 ? 0.75 : 0.95));
        float streak_m = clamp(spd * clamp(u.cam_eye.w, 0.006, 0.016) * (kind == 1.0 ? 0.38 : 0.45), 0.0, 0.095);
        half_h = half_w + streak_m * 0.5;

        vec3 view_dir = normalize(u.cam_eye.xyz - pos);
        vec3 vel_perp = vel - view_dir * dot(vel, view_dir);
        float vp_len = length(vel_perp);
        if (vp_len > 0.4) {
            ax_u = vel_perp / vp_len;
            ax_r = normalize(cross(ax_u, view_dir));
        }
    } else {
        // Puffs grow with age: snow powder (kind 4) most, then dust (6), wet mist (2) and smoke.
        float grow = (kind == 4.0) ? (1.0 + 4.7 * sqrt(t_norm))
                                   : ((kind == 6.0) ? (1.0 + 4.2 * sqrt(t_norm))
                                                    : ((kind == 2.0) ? (1.0 + 3.8 * sqrt(t_norm)) : (1.0 + 3.0 * sqrt(t_norm))));
        float r_now = base_r * grow;

        // Overdraw: puffs large on screen are thinned out (a fixed subset per particle ID, more opaque to make up
        // for it) and capped in size, so a camera inside a dust cloud or a pack of cars in the wet stays cheap.
        float approx_ndc_r = r_now / max(clip.w, 0.5);
        const float kLodStart = 0.036; // about 7% of the screen's height: smaller puffs all draw
        const float kMaxNdcR = 0.135;  // a puff at most about 27% of the screen's height
        if (approx_ndc_r > kLodStart) {
            float keep_p = clamp(pow(kLodStart / approx_ndc_r, 1.65), 0.075, 1.0);
            float h_lod = fract(float(pid) * 0.7548776662); // fixed per particle, so no flicker
            float lod_fade = smoothstep(h_lod, h_lod + 0.06, keep_p);
            if (lod_fade <= 0.001) {
                gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
                v_uv = vec2(0.0);
                v_radiance = vec4(0.0);
                v_meta = vec4(0.0);
                return;
            }
            // More opaque by 1 / sqrt(keep_p) (at most 2.8x), so the cloud looks as thick with fewer puffs.
            alpha = min(alpha * lod_fade * clamp(1.0 / sqrt(keep_p), 1.0, 2.8), 0.55);
            if (approx_ndc_r > kMaxNdcR) {
                r_now *= (kMaxNdcR / approx_ndc_r);
            }
        }

        // Stretched along fast motion, rounder as it slows.
        float stretch = 1.0 + clamp(spd * 0.014, 0.0, 0.36);
        half_w = max(r_now, px_world * 1.4);
        half_h = half_w * stretch;

        // Aligned with the flow, or slowly turning when it is slow.
        float seed = fract(float(pid) * 0.61803399);
        float ang = seed * 6.283185 + age * (seed - 0.5) * 3.5;
        float ca = cos(ang), sa = sin(ang);
        vec3 view_dir = normalize(u.cam_eye.xyz - pos);
        vec3 vel_perp = vel - view_dir * dot(vel, view_dir);
        if (length(vel_perp) > 1.5) {
            vec3 fu = normalize(vel_perp);
            vec3 fr = normalize(cross(fu, view_dir));
            ax_u = fu;
            ax_r = fr;
        } else {
            ax_r = u.cam_right.xyz * ca - u.cam_up.xyz * sa;
            ax_u = u.cam_right.xyz * sa + u.cam_up.xyz * ca;
        }
    }

    vec2 q = QUAD_OFF[gl_VertexIndex];
    vec3 wpos = pos + ax_r * (q.x * half_w) + ax_u * (q.y * half_h);
    vec4 vclip = u.view_proj * vec4(wpos, 1.0);
    gl_Position = vclip;
    v_uv = q;

    // The lighting, per vertex:
    //   - the sky and the ground's bounce, darker near the ground
    //   - the sun with Henyey-Greenstein forward scattering: water and mist glow when lit from behind
    //   - up to 16 lights (headlights, brake lights)
    vec3 V = normalize(pos - u.cam_eye.xyz);
    float cos_th = dot(V, normalize(u.sun_dir.xyz));
    float g = (kind == 0.0 || kind == 1.0 || kind == 2.0) ? 0.58 : (kind == 5.0 || kind == 6.0 ? 0.25 : 0.45);
    float hg = (1.0 - g * g) / max(4.0 * 3.14159265 * pow(max(1.0 + g * g - 2.0 * g * cos_th, 0.04), 1.5), 0.02);
    float forward_scatter = 0.28 + 0.72 * clamp(hg, 0.0, 2.4);

    float h_above = clamp((pos.y - p.phys.z) / 1.4, 0.0, 1.0);
    // Lighter higher up, so plumes show their volume.
    float top_shade = 0.78 + 0.30 * h_above;
    vec3 lit;
    if (kind == 5.0 || kind == 6.0) {
        // Dirt: mostly the sun and the warm ground's bounce, with world-space billows (lit crests, shaded hollows)
        // on the dust.
        float sky_luma = dot(u.sky_color.rgb, vec3(0.2126, 0.7152, 0.0722));
        vec3 neutral_sky = mix(vec3(sky_luma), u.sky_color.rgb, 0.22);
        vec3 warm_amb = mix(u.horizon_col.rgb * 1.10, neutral_sky * 0.85, 0.25 + 0.35 * h_above);
        vec3 sp = pos * 0.65;
        float billow_3d = 0.5 + 0.5 * (sin(sp.x + cos(sp.z * 1.3 + sp.y * 0.9)) * cos(sp.z * 0.9 - sin(sp.x * 1.1)));
        float sun_sculpt = (kind == 6.0) ? (0.72 + 0.52 * billow_3d) : 1.0;
        vec3 sun_lit = u.sun_color.rgb * (0.95 * sun_sculpt * (0.58 + 0.42 * forward_scatter));
        lit = p.col_alpha.rgb * (warm_amb * top_shade + sun_lit);
    } else if (kind == 3.0 || kind == 4.0) {
        // Snow: bright, with a cool bluish ambient and world-space billows on the powder.
        float sun_luma = max(dot(u.sun_color.rgb, vec3(0.2126, 0.7152, 0.0722)), 0.35);
        vec3 snow_bounce = vec3(0.76, 0.83, 0.93) * max(sun_luma, 0.58);
        vec3 snow_sky = max(u.sky_color.rgb * 1.35, vec3(0.55, 0.63, 0.75));
        vec3 snow_amb = mix(snow_bounce, snow_sky, 0.22 + 0.32 * h_above);
        vec3 sp = pos * 0.70;
        float billow_3d = 0.5 + 0.5 * (sin(sp.x + cos(sp.z * 1.3 + sp.y * 0.9)) * cos(sp.z * 0.9 - sin(sp.x * 1.1)));
        float sun_sculpt = (kind == 4.0) ? (0.80 + 0.38 * billow_3d) : 1.0;
        vec3 snow_sun = u.sun_color.rgb * (0.95 * sun_sculpt * (0.55 + 0.45 * forward_scatter));
        lit = p.col_alpha.rgb * (snow_amb * (0.86 + 0.20 * h_above) + snow_sun);
    } else {
        // Wet spray and smoke: the sky and the sun's forward scattering.
        float sky_luma = dot(u.sky_color.rgb, vec3(0.2126, 0.7152, 0.0722));
        vec3 soft_sky = mix(vec3(sky_luma), u.sky_color.rgb, 0.45);
        vec3 amb = mix(u.horizon_col.rgb * 0.75, soft_sky * 1.05, 0.35 + 0.55 * h_above);
        lit = p.col_alpha.rgb * (amb * top_shade + u.sun_color.rgb * (0.42 * forward_scatter));
    }

    // A glint on water drops and snow flecks.
    if (kind == 0.0 || kind == 1.0) {
        lit += u.sun_color.rgb * (0.55 * clamp(hg, 0.0, 3.0)) * p.col_alpha.rgb;
    } else if (kind == 3.0) {
        lit += u.sun_color.rgb * (0.35 * clamp(hg, 0.0, 2.5)) * p.col_alpha.rgb;
    }

    // The lights glow in the spray.
    int n_lights = int(u.sun_dir.w + 0.5);
    for (int i = 0; i < n_lights; ++i) {
        vec3 Lvec = u.light_pos[i].xyz - pos;
        float dist2 = dot(Lvec, Lvec);
        float rng = u.light_pos[i].w;
        if (dist2 >= rng * rng) continue;
        float dist = sqrt(dist2);
        vec3 L = Lvec / max(dist, 0.001);
        float spot = 1.0;
        if (u.light_dir[i].w > -1.5) {
            float c = dot(-L, u.light_dir[i].xyz);
            spot = smoothstep(u.light_dir[i].w, u.light_col[i].w, c);
            if (spot <= 0.001) continue;
        }
        float att = spot * pow(clamp(1.0 - dist / rng, 0.0, 1.0), 1.8) / (dist2 + 2.2);
        float l_cos = dot(V, -L);
        float l_phase = 0.50 + 0.70 * pow(max(0.0, l_cos * 0.5 + 0.5), 2.5);
        // Faint by day, strong at night.
        float light_gain = (u.horizon_col.w > 0.5) ? 1.10 : 0.42;
        lit += p.col_alpha.rgb * u.light_col[i].rgb * (att * l_phase * light_gain);
    }

    // The soft-particle fade distance (m), from the puff's size.
    float soft_m = is_mist ? clamp(half_w * 1.45, 0.14, 0.55) : 0.06;
    v_radiance = vec4(lit, alpha);
    v_meta = vec4(vclip.z / max(vclip.w, 1e-5), soft_m, kind, fract(float(pid) * 0.3719));
}
