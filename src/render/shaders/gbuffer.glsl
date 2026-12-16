// The lighting passes' G-buffer (render/cinema_pass.h), one pixel's three values: written by cinema_aux.frag in a pass of
// its own, or by model.frag's GBUF variants in the scene's own pass (View3D::draw), from the same code here.
//   dn  (R10G10B10A2_UNORM): the view-space unit normal * 0.5 + 0.5
//   vm  (RGBA16F): xy the screen-space velocity in UV units, z roughness, w the material class (0 scenery, 0.5 road, 0.85
//       a car's matte parts, 1 car paint, 2 car glass)
//   alb (RGBA8): rgb the texture's albedo, a the metallic or clearcoat mask
//
// The uniforms (one block, set per primitive by the caller):
//   params:   x the alpha reference (cinema_aux.frag's; <= 0: off), y roughness, z the material class (as vm.w),
//             w 1 = the previous frame's positions are valid
//   view_up:  xyz the world's +Y in view space; w on cars the clearcoat / metal mask, on the scenery 1 = a wet road
//   inv_res:  xy 1 / the picture's size; zw the projection's jitter (UV, CinemaOptions::temporal_aa), left out of the
//             velocity
//   mat_diff: rgb the diffuse tint (a car's paint); w 1 = the clearcoat mask from tex.a * the vertex alpha

// The value each target is cleared to: what a pixel nothing wrote holds.
const vec4 kGbufClearDn = vec4(0.5, 0.5, 1.0, 1.0);
const vec4 kGbufClearVm = vec4(0.0, 0.0, 0.9, 0.0);
const vec4 kGbufClearAlb = vec4(0.0);

void gbuffer_values(vec4 tex, vec3 view_pos, vec3 view_normal, vec4 prev_clip, float color_a, vec4 frag_coord,
                    vec4 g_params, vec4 g_view_up, vec4 g_inv_res, vec4 g_mat_diff,
                    out vec4 o_dn, out vec4 o_vm, out vec4 o_alb) {
    vec3 n = view_normal;
    float nlen = length(n);
    if (nlen > 1e-4) {
        n /= nlen;
    } else {
        vec3 dx = dFdx(view_pos);
        vec3 dy = dFdy(view_pos);
        vec3 fn = cross(dx, dy);
        float fl = length(fn);
        n = fl > 1e-6 ? (fn / fl) : vec3(0.0, 0.0, 1.0);
    }
    vec3 view_dir = normalize(-view_pos);
    if (dot(n, view_dir) < 0.0) n = -n;

    // The velocity per pixel, from the undivided previous clip position (no matrix here).
    vec2 vel = vec2(0.0);
    if (g_params.w > 0.5 && prev_clip.w > 0.05) {
        vec2 cur_uv = frag_coord.xy * g_inv_res.xy - g_inv_res.zw;
        vec2 prev_ndc = prev_clip.xy / prev_clip.w;
        vec2 prev_uv = vec2(prev_ndc.x * 0.5 + 0.5, 0.5 - prev_ndc.y * 0.5);
        vel = clamp(cur_uv - prev_uv, vec2(-0.20), vec2(0.20));
    }

    float mat_class = g_params.z;
    float roughness = g_params.y;
    float metal_mask = g_view_up.w;

    // Car bodies with kFrameAlpha keep their reflectivity per pixel in tex.a * the vertex alpha. The GS's TEST.DATE
    // (DATM 0) skips the reflection where the frame alpha is 0x80 (1.0), and alpha 0 reflects nothing, so both
    // (below 0.10 or above 0.98) are matte: plastic, diffusers, vents, plates.
    if (mat_class > 0.75 && mat_class < 1.5 && g_mat_diff.w > 0.5) {
        float gloss = clamp(tex.a * color_a, 0.0, 1.0);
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
    if (mat_class < 0.25 && g_params.z < 0.25) {
        float up = dot(n, normalize(g_view_up.xyz));
        float flat_road = smoothstep(0.91, 0.985, up);
        float green_dom = clamp((tex.g - max(tex.r, tex.b)) * 6.0, 0.0, 1.0);
        float sat = max(max(tex.r, tex.g), tex.b) - min(min(tex.r, tex.g), tex.b);
        float asphalt = flat_road * (1.0 - green_dom) * (1.0 - smoothstep(0.22, 0.42, sat));
        if (asphalt > 0.35) {
            mat_class = 0.5;
            roughness = g_view_up.w > 0.5 ? 0.30 : 0.62;
            metal_mask = asphalt;
        } else {
            roughness = 0.88;
            metal_mask = 0.0;
        }
    }

    vec3 surf_alb = clamp(tex.rgb * g_mat_diff.rgb, vec3(0.0), vec3(1.0));
    o_dn = vec4(n * 0.5 + 0.5, 1.0);
    o_vm = vec4(vel, roughness, mat_class);
    o_alb = vec4(surf_alb, clamp(metal_mask, 0.0, 1.0));
}
