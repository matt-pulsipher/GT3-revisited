#version 450
#ifdef AUX_OPAQUE
layout(early_fragment_tests) in;
#endif
// The aux G-buffer, three targets:
//   o_dn  (R10G10B10A2_UNORM): the view-space unit normal * 0.5 + 0.5
//   o_vm  (RGBA16F): xy the screen-space velocity in UV units, z roughness, w the material class (0 scenery,
//         0.5 road, 0.85 car matte parts, 1 car paint, 2 car glass)
//   o_alb (RGBA8): rgb the texture's albedo, a the metallic or clearcoat mask
layout(location = 0) in vec3 v_view_pos;
layout(location = 1) in vec3 v_view_normal;
layout(location = 2) in vec2 v_uv;
layout(location = 3) in vec4 v_prev_clip;
layout(location = 4) in vec2 v_clip_info;
layout(location = 5) in float v_color_a;

layout(set = 2, binding = 0) uniform sampler2D u_tex;

layout(set = 3, binding = 0) uniform AuxFragUniforms {
    vec4 params;   // x: alpha reference (<= 0: off), y: roughness, z: material class (as o_vm.w), w: 1 = has prev_mvp
    vec4 view_up;  // xyz: world +Y in view space; w: on cars the clearcoat/metal mask, on scenery 1 = wet road
    vec4 inv_res;  // xy: 1/w, 1/h; zw: the projection's jitter (UV, CinemaOptions::temporal_aa), left out of the velocity
    vec4 mat_diff; // rgb: diffuse tint (the car's paint); w: 1 = clearcoat mask from tex.a * v_color_a
} u;

layout(location = 0) out vec4 o_dn;
layout(location = 1) out vec4 o_vm;
layout(location = 2) out vec4 o_alb;

void main() {
#ifndef AUX_OPAQUE
    if (v_clip_info.x > 0.0 || v_clip_info.y > 0.0) discard;
#endif
    vec4 tex = texture(u_tex, v_uv);
#ifndef AUX_OPAQUE
    if (u.params.x > 0.0) {
        if (tex.a * v_color_a <= u.params.x) discard;
    }
#endif

    vec3 n = v_view_normal;
    float nlen = length(n);
    if (nlen > 1e-4) {
        n /= nlen;
    } else {
        vec3 dx = dFdx(v_view_pos);
        vec3 dy = dFdy(v_view_pos);
        vec3 fn = cross(dx, dy);
        float fl = length(fn);
        n = fl > 1e-6 ? (fn / fl) : vec3(0.0, 0.0, 1.0);
    }
    vec3 view_dir = normalize(-v_view_pos);
    if (dot(n, view_dir) < 0.0) n = -n;

    float lin_depth = max(-v_view_pos.z, 0.01);

    // The velocity per pixel, from the undivided previous clip position (no matrix in the fragment shader).
    vec2 vel = vec2(0.0);
    if (u.params.w > 0.5 && v_prev_clip.w > 0.05) {
        vec2 cur_uv = gl_FragCoord.xy * u.inv_res.xy - u.inv_res.zw;
        vec2 prev_ndc = v_prev_clip.xy / v_prev_clip.w;
        vec2 prev_uv = vec2(prev_ndc.x * 0.5 + 0.5, 0.5 - prev_ndc.y * 0.5);
        vel = clamp(cur_uv - prev_uv, vec2(-0.20), vec2(0.20));
    }

    float mat_class = u.params.z;
    float roughness = u.params.y;
    float metal_mask = u.view_up.w;

    // Car bodies with kFrameAlpha keep their reflectivity per pixel in tex.a * v_color_a. The GS's TEST.DATE
    // (DATM 0) skips the reflection where the frame alpha is 0x80 (1.0), and alpha 0 reflects nothing, so both
    // (below 0.10 or above 0.98) are matte: plastic, diffusers, vents, plates.
    if (mat_class > 0.75 && mat_class < 1.5 && u.mat_diff.w > 0.5) {
        float gloss = clamp(tex.a * v_color_a, 0.0, 1.0);
        if (gloss < 0.10 || gloss > 0.98) {
            mat_class = 0.85; // a car's matte part
            roughness = 0.84;
            metal_mask = 0.0;
        } else {
            metal_mask = smoothstep(0.10, 0.72, gloss);
            roughness = mix(0.32, 0.18, metal_mask);
        }
    }

    // Flat, gray, not green scenery is road (class 0.5): only it gets the road's grain normals.
    if (mat_class < 0.25 && u.params.z < 0.25) {
        float up = dot(n, normalize(u.view_up.xyz));
        float flat_road = smoothstep(0.91, 0.985, up);
        float green_dom = clamp((tex.g - max(tex.r, tex.b)) * 6.0, 0.0, 1.0);
        float sat = max(max(tex.r, tex.g), tex.b) - min(min(tex.r, tex.g), tex.b);
        float asphalt = flat_road * (1.0 - green_dom) * (1.0 - smoothstep(0.22, 0.42, sat));
        if (asphalt > 0.35) {
            mat_class = 0.5;
            roughness = u.view_up.w > 0.5 ? 0.30 : 0.62;
            metal_mask = asphalt;
        } else {
            roughness = 0.88;
            metal_mask = 0.0;
        }
    }

    vec3 surf_alb = clamp(tex.rgb * u.mat_diff.rgb, vec3(0.0), vec3(1.0));
    // R10G10B10A2_UNORM: 4 bytes a pixel, half of RGBA16F.
    o_dn = vec4(n * 0.5 + 0.5, 1.0);
    o_vm = vec4(vel, roughness, mat_class);
    o_alb = vec4(surf_alb, clamp(metal_mask, 0.0, 1.0));
}
