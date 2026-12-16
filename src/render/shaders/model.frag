#version 450
#extension GL_GOOGLE_include_directive : enable
// Model fragment shader. SDL_GPU binding rules for SPIR-V fragment shaders:
// sampled textures in set 2, uniform buffers in set 3.

layout(set = 2, binding = 0) uniform sampler2D u_tex;

// Alpha-to-coverage's alpha (PipelineKey::alpha_coverage) about the test's threshold `ref`. Where the texture is drawn at
// its size or larger, a ramp half the alpha's range wide about the threshold (a soft fringe of about half a texel, however
// enlarged), its foot over half the threshold (a texture's clear texels, a little alpha kept, cover nothing: its polygon
// unseen). Further off,
// where a level of the mipmaps spreads a texel over the pixel: with 4 samples or more (`samples`) the alpha's whole range,
// none at 0, half at the threshold, all at 1 (a distant fence part covered, as thick as the photo mode's); with 2, a ramp
// a pixel wide 0.1 over the threshold (the pixels whole or empty but along the outline: part covering most pixels
// shimmered with two samples; the higher threshold a distant fence thinner, its wires' cores).
float coverage_alpha(float a, float ref, vec2 uv, float samples) {
    vec2 size = vec2(textureSize(u_tex, 0));
    vec2 dx = dFdx(uv) * size, dy = dFdy(uv) * size;
    float level = 0.5 * log2(max(max(dot(dx, dx), dot(dy, dy)), 1e-8));
    float r = clamp(ref, 0.01, 0.99), fw = max(fwidth(a), 1e-4);
    float ramp = max(fw, min(0.5, min(r, 2.0 * (1.0 - r))));
    float near = clamp((a - r) / ramp + 0.5, 0.0, 1.0);
    float far = samples > 3.5 ? (a < r ? 0.5 * a / r : 0.5 + 0.5 * (a - r) / (1.0 - r))
                              : clamp((a - min(r + 0.1, 0.99)) / fw + 0.5, 0.0, 1.0);
    return mix(near, far, clamp(level, 0.0, 1.0));
}

#ifdef FAST
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec4 v_color_in;
layout(location = 4) in vec3 v_lit_w;
layout(location = 5) in vec2 v_fog_w;


layout(set = 3, binding = 0) uniform FastFragmentUniforms {
    vec4 params;    // x: alpha test ref (<0 = off, >= 2: inverted, ref + 2, >= 4: alpha-to-coverage, ref + 4), y: unlit, z: guard_band,
                    // w: with alpha-to-coverage, the view's samples
    vec4 fog_color; // rgb: fog colour * 255, w: 1 = fog enabled
    vec4 picture;   // x: (1 + picture_x) / 255, y: picture_y, z: sampler anisotropy (FAST_UVR)
#ifdef FAST_UVR
    vec4 uv_region; // min u, min v, max u, max v
    vec4 tex_size;  // xy: texture size in texels, zw: 1 / texture size
#endif
} u;

layout(location = 0) out vec4 o_color;

#ifdef GBUF
#include "gbuffer_out.glsl"
#endif

#ifdef FAST_UVR
vec2 region_uv_fast(vec2 uv, vec2 duv_dx, vec2 duv_dy) {
    vec4 r = u.uv_region;
    bvec2 on = greaterThan(r.zw, r.xy);
    vec2 size = u.tex_size.xy;
    vec2 dx = duv_dx * size, dy = duv_dy * size;
    float lx = length(dx), ly = length(dy);
    float major = max(lx, ly), minor = min(lx, ly);
    float taps = clamp(major / max(minor, 1e-6), 1.0, max(u.picture.z, 1.0));
    float level = u.picture.z < 0.5 ? 1.0 : exp2(ceil(log2(max(major / taps, 1.0))));
    vec2 along = taps > 1.0 ? abs(lx >= ly ? dx : dy) * (1.0 - 1.0 / ceil(taps)) : vec2(0.0);
    vec2 inset = (0.5 * level + 0.5 * along) * u.tex_size.zw;
    bvec2 lo_in = greaterThan(r.xy, vec2(0.0));
    bvec2 hi_in = lessThan(r.zw, vec2(1.0));
    vec2 mid = 0.5 * (r.xy + r.zw);
    vec2 lo = vec2(lo_in.x ? min(r.x + inset.x, hi_in.x ? mid.x : r.z) : r.x,
                   lo_in.y ? min(r.y + inset.y, hi_in.y ? mid.y : r.w) : r.y);
    vec2 hi = vec2(hi_in.x ? max(r.z - inset.x, lo_in.x ? mid.x : r.x) : r.z,
                   hi_in.y ? max(r.w - inset.y, lo_in.y ? mid.y : r.y) : r.w);
    vec2 c = clamp(uv, lo, hi);
    return vec2(on.x ? c.x : uv.x, on.y ? c.y : uv.y);
}
#endif


void main() {
#ifndef NO_DISCARD
    if (v_fog_w.y > 0.0) discard;
#endif
    float inv_w = gl_FragCoord.w;
    vec4 vc = u.params.z > 0.5 ? v_color_in * inv_w : v_color_in;
#ifdef FAST_UVR
    vec2 duv_dx = dFdx(v_uv), duv_dy = dFdy(v_uv);
    vec4 t = textureGrad(u_tex, region_uv_fast(v_uv, duv_dx, duv_dy), duv_dx, duv_dy);
#else
    vec4 t = texture(u_tex, v_uv);
#endif
    float a = t.a * vc.a;
#ifndef NO_DISCARD
    if (u.params.x >= 4.0) a = coverage_alpha(a, u.params.x - 4.0, v_uv, u.params.w); // (a uniform's branch: its derivatives sound)
    else if (u.params.x >= 0.0 && (u.params.x < 2.0 ? a <= u.params.x : a > u.params.x - 2.0)) discard;
#endif
    vec3 c = floor(t.rgb * 255.0 + 0.05) * vc.rgb;
    if (u.params.y < 0.5) c *= (v_lit_w * inv_w);
    c = min(floor(c + 1e-3), 255.0);
    if (u.fog_color.w > 0.0) {
        vec3 f = u.fog_color.rgb;
        c = floor(f + (c - f) * ((255.0 / 256.0) * (1.0 - v_fog_w.x * inv_w)) + 1e-3);
    }
    vec3 rgb = c * u.picture.x - u.picture.y;
    o_color = vec4(rgb, a);
#ifdef GBUF
    gbuffer_write();
#endif
}
#else

layout(location = 0) in vec3 v_normal;
layout(location = 1) in vec2 v_uv;
layout(location = 2) in vec4 v_color_in;
layout(location = 3) in vec3 v_world;
// GT3's lighting factor and fog amount per vertex, times the clip w (model.vert): with
// gl_FragCoord.w (1 / w), interpolated linearly in screen space like the GS. v_fog_w.y > 0: the
// triangle is drawn by the other draw (GT3's guard band: model.vert), or the point lies past GT3's
// far plane.
layout(location = 4) in vec3 v_lit_w;
layout(location = 5) in vec2 v_fog_w;
vec4 v_color; // the vertex colour (u.output_mode.y = 1: it came times the clip w, as v_lit_w)
#ifdef SPIN_COPIES
layout(location = 6) flat in int v_copy; // the copy (model.vert's instance)
#endif
vec3 v_lit;
float v_fog;

layout(set = 2, binding = 1) uniform samplerCube u_env; // car reflections (env_ground.w = 1: valid)
layout(set = 2, binding = 2) uniform sampler2D u_sphere; // car reflections, eye-space sphere map (env_ground.w = 3)

layout(set = 3, binding = 0) uniform FragmentUniforms {
    vec4 light_dir;   // xyz: direction towards the light (world), w: ambient
    vec4 camera_pos;  // xyz: eye position (world)
    vec4 params;      // x: alpha test ref (<0 = off, >= 2: inverted, ref + 2), y: unlit, z: env map / sheen strength,
                      // w: 1 = flat colour override, 2 = specular sheen layer (additive),
                      //    3 = environment reflection layer (additive, untextured: car paint/glass)
                      //    4 = sphere map from the bound texture (prize scenes)
                      //    5 = the post pass (View3D: a picture over the frame, gt3_grade)
                      //    (the depth of field's resampling, View3D::encode_dof: the RESAMPLE
                      //    variant, dof_sample; "params.w = 6" below; its z: 1 the result into linear
                      //    light, 2 out of it, View3D::Resample::transfer)
    vec4 flat_color;  // used when params.w > 0 (wireframe overlay); params.w = 6: xy the taps' Gaussian
                      // spreads; params.w = 5: w = 1 the haze lens at the field's size (view_row0/1)
    vec4 fog_color;   // rgb: fog colour, w: 1 = fog enabled for this draw
    vec4 fog_params;  // x: start distance, y: 1 / (end - start), z: max fog amount
    vec4 tint;        // multiplies the final colour (DrawItem::alpha for ghosts)
    vec4 view_row0;   // view matrix rows 0 and 1 (world -> view x / y), for params.w = 4;
    vec4 view_row1;   // params.w = 6: the texture coordinates v_uv x row0.xy + row0.zw, clamped
                      // to the rectangle row1 (min xy, max zw)
    vec4 grade;       // the post pass's grade (params.w = 5): rgb curve g per channel, w saturation;
                      // params.w = 6: xy taps across / down, zw their spacing (texture units)
    vec4 light_ambient; // rgb; w = 1: GT3 car lighting (texel x min(ambient + diffuse N.L, 2))
    vec4 light_diffuse; // rgb
    vec4 env_sky;       // environment for car reflections: rgb above the horizon; w = Fresnel C1
    vec4 env_horizon;
    vec4 env_ground;    // w = 1: sample u_env instead of the gradient (2: GT3's lookup), 3: u_sphere
    vec4 light_specular; // rgb
    vec4 mat_ambient;    // scene::Material (w = 1: valid; then the GT3 fixed-function formula)
    vec4 mat_diffuse;    // w: scale (1, or 255/128)
    vec4 mat_specular;   // w: exponent (0 = no specular term)
    vec4 mat_emission;   // w: colour factor after the clamp (1, or 128/255 untextured)
    // Extra directional lights for the GT3 lighting (showroom fills): xyz towards the
    // light (world), w = 1 enabled; their diffuse / specular colours.
    vec4 light2_dir;
    vec4 light2_diffuse;
    vec4 light2_specular;
    vec4 light3_dir;
    vec4 light3_diffuse;
    vec4 light3_specular;
    vec4 light4_dir;
    vec4 light4_diffuse;
    vec4 light4_specular;
    vec4 grade2;         // the post pass: x black, y white (levels), z 1 = grade on;
                         // w 1 = write alpha 1 (coverage) for this opaque primitive
    vec4 env_c0;         // GT3 reflection weight rows: c0 + c1 min(V.N, 0) per channel;
    vec4 env_c1;         // env_c0.w = 1: valid (else the scalar env_sky.w term); w: a car reflection's
                         // weight where the pass under it failed its alpha test (params.x: its ref)
    vec4 output_mode;    // x = 1: store 5 bits per channel (GT3's PSMCT16 reflection map);
                         // y = 1: the vertex colour is linear in screen space (GT3's guard band);
                         // z = 1: the texture filtered as the GS does (gs_bilinear below);
                         // w = 1: a car reflection pass with GS TEST.DATE (drawn where Ad < 0x80)
    // GT3's wheel spin blurs (DrawItem::wheel_blur; wheel_texture below): x 1 = the tyre's tread,
    // 2 = the rim; y the rim's mip level; z > 0: DrawItem::fade, the share of pixels drawn. wheel_steps: the tread's three S shifts / the rim's
    // four angles. The SPIN_COPIES variant: w the copies' cells (DrawItem::spin_turn).
    vec4 wheel_blur;
    vec4 wheel_steps; // DrawItem::gs_bilinear: xy the texture's size
    // scene::Primitive::uv_region: the part of the texture the primitive shows (min u, min v,
    // max u, max v); an axis with max <= min: none (region_uv).
    vec4 uv_region;
    // DrawOptions::picture_scale: the colour c leaves as c + c x picture.x - picture.y (0, 0: as it is).
    // z: the sampler's anisotropic taps at most (1: none; 0: the base level only), for region_uv;
    // on the HDR target's lamp billboards (w 3), 1 / the bulb's pass count instead.
    // w: the HDR target (cinema tier1): 0 off; 1 unclamped color with emissive car lamps; 2 an
    // additive car glow; 3 a streetlamp bulb or sun billboard.
    // The RESAMPLE variant: y, w the off-screen particles' outlines (dof_sample).
    vec4 picture;
} u;

// A pixel the fade's dither drops (main: faded_out()), for shade's alpha-to-coverage.
bool g_faded = false;

// The texture coordinates kept inside the primitive's region of its texture (u.uv_region), in from
// interior edges by as far as the filter reaches along each axis: filtering never takes in a
// picture packed beside it. An edge on the texture's own border (0 or 1) needs no inset (the
// sampler clamps there); a region narrower than its interior insets collapses toward the border
// edge (or its middle when both edges are interior). The filter: half a texel of the mip level it
// reads, which anisotropic filtering (u.picture.z taps at most) picks by max(minor, major /
// u.picture.z) as the Vulkan spec picks it, plus half the tap spread (1 - 1 / ceil(taps)) along
// the major axis only. The caller samples with the unclamped derivatives (textureGrad) so clamping
// near an edge does not zero the gradient and drop to the base mip level.
vec2 region_uv(vec2 uv, vec2 duv_dx, vec2 duv_dy) {
    vec4 r = u.uv_region;
    bvec2 on = greaterThan(r.zw, r.xy);
    vec2 size = vec2(textureSize(u_tex, 0));
    vec2 dx = duv_dx * size, dy = duv_dy * size;
    float lx = length(dx), ly = length(dy);
    float major = max(lx, ly), minor = min(lx, ly);
    float taps = clamp(major / max(minor, 1e-6), 1.0, max(u.picture.z, 1.0));
    float level = u.picture.z < 0.5 ? 1.0 : exp2(ceil(log2(max(major / taps, 1.0))));
    vec2 along = taps > 1.0 ? abs(lx >= ly ? dx : dy) * (1.0 - 1.0 / ceil(taps)) : vec2(0.0);
    vec2 inset = (0.5 * level + 0.5 * along) / size;
    bvec2 lo_in = greaterThan(r.xy, vec2(0.0));
    bvec2 hi_in = lessThan(r.zw, vec2(1.0));
    vec2 mid = 0.5 * (r.xy + r.zw);
    vec2 lo = vec2(lo_in.x ? min(r.x + inset.x, hi_in.x ? mid.x : r.z) : r.x,
                   lo_in.y ? min(r.y + inset.y, hi_in.y ? mid.y : r.w) : r.y);
    vec2 hi = vec2(hi_in.x ? max(r.z - inset.x, lo_in.x ? mid.x : r.x) : r.z,
                   hi_in.y ? max(r.w - inset.y, lo_in.y ? mid.y : r.y) : r.w);
    vec2 c = clamp(uv, lo, hi);
    return vec2(on.x ? c.x : uv.x, on.y ? c.y : uv.y);
}

// GT3's per-vertex reflection weight (VU kernel): C0 + C1 min(V.N, 0), V the unit vector
// from the eye. Without decoded rows: 1 + C1 min(V.N, 0) with the scalar C1 in env_sky.w.
vec3 env_weight(vec3 view, vec3 n) {
    float vn = min(dot(view, n), 0.0);
    if (u.env_c0.w > 0.5) return u.env_c0.rgb + u.env_c1.rgb * vn;
    return vec3(1.0 + u.env_sky.w * vn);
}

layout(location = 0) out vec4 o_color;

#ifdef GBUF
#include "gbuffer_out.glsl"
#endif

#if defined(FX) || defined(GS_FILTER)
// The texture as the GS filters it (DrawItem::gs_bilinear; wheel_steps.xy its size): the four
// texels around uv (clamped) weighted by the 4-bit fractions of its position, across then down,
// each lerp truncated to a whole 8-bit level, a + ((b - a) f >> 4). The texture holds whole levels
// (an offscreen buffer); these draws blend on the frame's alpha, so its own is not filtered.
vec4 gs_bilinear(vec2 uv) {
    ivec2 size = ivec2(u.wheel_steps.xy);
    vec2 t = uv * vec2(size) - 0.5, i = floor(t);
    vec2 f = min(floor((t - i) * 16.0 + 1e-3), vec2(15.0));
    ivec2 p0 = clamp(ivec2(i), ivec2(0), size - 1), p1 = clamp(ivec2(i) + 1, ivec2(0), size - 1);
    vec3 a = floor(texelFetch(u_tex, p0, 0).rgb * 255.0 + 0.5), b = floor(texelFetch(u_tex, ivec2(p1.x, p0.y), 0).rgb * 255.0 + 0.5);
    vec3 c = floor(texelFetch(u_tex, ivec2(p0.x, p1.y), 0).rgb * 255.0 + 0.5), d = floor(texelFetch(u_tex, p1, 0).rgb * 255.0 + 0.5);
    vec3 top = a + floor((b - a) * f.x / 16.0), bottom = c + floor((d - c) * f.x / 16.0);
    return vec4((top + floor((bottom - top) * f.y / 16.0)) / 255.0, 1.0);
}
#endif

#ifdef FX
// ---- GT3's wheel spin blurs (race/wheel_fx.h) ----
// GT3 redraws a spinning wheel's texture in a work buffer as the mean of copies of itself, each
// pass blending the buffer at 50 % with a copy shifted (the tyre) or turned (the rim) by half the
// last pass's amount. The result is the mean over every sum of a subset of the passes' amounts,
// which these taps read directly. Tread: 8 copies shifted along S. Rim: 16 copies turned about the
// image centre (the GS draws copy k turned by a_k, so it shows the image at R(-a_k)), read at the
// mip level of GT3's square of min(width, 64) texels.
vec2 rim_turn(vec2 r, int k, int bit, float a) {
    if ((k & bit) == 0) return r;
    float c = cos(a), s = sin(a);
    return vec2(r.x * c - r.y * s, r.x * s + r.y * c);
}

vec4 wheel_texture(vec2 uv) {
    if (u.output_mode.z > 0.5) return gs_bilinear(uv);
    if (u.wheel_blur.x < 0.5) return texture(u_tex, uv);
    vec4 sum = vec4(0.0);
    if (u.wheel_blur.x < 1.5) {
        for (int k = 0; k < 8; ++k) {
            float s = ((k & 1) != 0 ? u.wheel_steps.x : 0.0) + ((k & 2) != 0 ? u.wheel_steps.y : 0.0) +
                      ((k & 4) != 0 ? u.wheel_steps.z : 0.0);
            sum += texture(u_tex, vec2(uv.x + s, uv.y));
        }
        return sum * 0.125;
    }
    vec2 d = uv - vec2(0.5);
    for (int k = 0; k < 16; ++k) {
        vec2 r = vec2(1.0, 0.0); // (cos, sin) of the copy's angle
        r = rim_turn(r, k, 1, u.wheel_steps.x);
        r = rim_turn(r, k, 2, u.wheel_steps.y);
        r = rim_turn(r, k, 4, u.wheel_steps.z);
        r = rim_turn(r, k, 8, u.wheel_steps.w);
        sum += textureLod(u_tex, vec2(0.5) + vec2(d.x * r.x + d.y * r.y, d.y * r.x - d.x * r.y), u.wheel_blur.y);
    }
    return sum * 0.0625;
}
// ---- end of the wheel spin blurs ----
#elif defined(GS_FILTER)
vec4 wheel_texture(vec2 uv) { return gs_bilinear(uv); }
#else
vec4 wheel_texture(vec2 uv) { return texture(u_tex, uv); }
#endif

// Environment for the car reflection passes: a sky / horizon / ground gradient (the
// renderer's stand-in for GT3's per-frame sphere map of the course around the car).
vec3 env_color(vec3 dir) {
    float t = clamp(dir.y * 0.5 + 0.5, 0.0, 1.0);
    return t < 0.5 ? mix(u.env_ground.rgb, u.env_horizon.rgb, t * 2.0)
                   : mix(u.env_horizon.rgb, u.env_sky.rgb, t * 2.0 - 1.0);
}

// Fog amount at distance d. fog_params.w < 0.5: linear (x start, y 1/(end-start), z max);
// otherwise GT3's curve (course Env0), v_fog from model.vert: visibility = b + (1 - b) min(1, A / W)
// per vertex, W the view depth, i.e. no fog up to A, then a 1/W approach to 1 - b.
// GT3's grade pass over the finished picture (presentation §G6), in its 8-bit arithmetic. A
// 256-entry table per output channel c: t = clamp((i / 255 - black) / (white - black), 0, 1)
// (entry 0 unclamped), L_c[i] = trunc(255 (t^2 + 2 g_c t (1 - t))) clamped; a saturation
// matrix M[c][k] = trunc(s' + m w_k) for c = k, trunc(m w_k) otherwise (s' = min(128 s, 255),
// m = max(128 - s', 0), w = 0.30 0.59 0.11); out_c = min(255, sum_k (L_c[in_k] M[c][k]) >> 7). With
// grade2.z 2 the tables are the app's own (DrawOptions::PostGrade::table, texture u_sphere).
vec3 grade_table(float i, float inv) {
    // An app's own table (grade2.z 2): the three levels for input i, texel i of u_sphere.
    if (u.grade2.z > 1.5) return floor(texelFetch(u_sphere, ivec2(int(i), 0), 0).rgb * 255.0 + 0.5);
    float t = (i / 255.0 - u.grade2.x) * inv;
    if (i > 0.5) t = clamp(t, 0.0, 1.0);
    vec3 g = clamp(u.grade.rgb, 0.0, 1.0);
    return floor(clamp(255.0 * (t * t + 2.0 * g * t * (1.0 - t)), 0.0, 255.0));
}

vec3 gt3_grade(vec3 c) {
    vec3 b = floor(clamp(c, 0.0, 1.0) * 255.0 + 0.5);
    float d = u.grade2.y - u.grade2.x;
    float inv = d == 0.0 ? 0.0 : 1.0 / d;
    vec3 lr = grade_table(b.r, inv), lg = grade_table(b.g, inv), lb = grade_table(b.b, inv);
    float sp = min(128.0 * u.grade.w, 255.0);
    float m = max(128.0 - sp, 0.0);
    vec3 w = vec3(0.30, 0.59, 0.11);
    vec3 off = floor(m * w), diag = floor(clamp(sp + m * w, 0.0, 255.0));
    // Lane k (input channel k) weights output c by diag_k when c == k, else off_k.
    vec3 r = floor(lr * vec3(diag.r, off.r, off.r) / 128.0);
    vec3 gg = floor(lg * vec3(off.g, diag.g, off.g) / 128.0);
    vec3 bb = floor(lb * vec3(off.b, off.b, diag.b) / 128.0);
    return min(r + gg + bb, vec3(255.0)) / 255.0;
}

#ifdef RESAMPLE
// The depth of field (presentation §G17): one texel of a downsampled picture, or one pixel of a
// blurred picture laid over the frame. The mean of grade.x x grade.y bilinear taps spaced
// grade.zw apart around v_uv x view_row0.xy + view_row0.zw (one tap: the plain bilinear sample),
// every tap clamped to view_row1 (the used part of the texture, half a texel in from its edges: a
// clamp to its edge), at the weight tint.a. flat_color.z = 1 (View3D::spin_resolve): u_sphere is a
// mask, black where the taps count; each tap weighs by its coverage (1 - the mask), and the result
// by the pixel's own (none: left as it is). flat_color.w > 0 (the glow): each tap less it, held to 0;
// the mean times tint.rgb. picture.x > 0 (the off-screen particles' composite, View3D::encode_osp_composite): u_sphere is
// a guide (the particles' transmittance) read first at the four diagonal taps; where those differ by less than picture.x
// (no edge), the plain bilinear sample at the middle instead, and the taps are not read.
vec4 dof_sample() {
    vec2 uv = v_uv * u.view_row0.xy + u.view_row0.zw;
    vec2 n = max(u.grade.xy, vec2(1.0));
    // flat_color.xy > 0: the taps weighted by a Gaussian of that spread (in taps) per axis; < 0: by
    // a tent reaching nothing at -flat_color.xy taps out; else equally (a box mean).
    vec2 s = u.flat_color.xy;
    bool masked = u.flat_color.z > 0.5;
    // picture.w = 1 (View3D's off-screen particles' outlines): the gradients of their opacity (u_sphere, the
    // transmittance) and of u_tex's brightness (their colour, in the quad adding it), the larger, from 4 bilinear taps a
    // texel out diagonally each (a smoothed Sobel filter), per texel of a step; flagged from picture.y, in full from twice
    // it. The taps' blur weighted by the flag over the plain sample, which alone is read where it is 0.
    float flag = 0.0;
    if (!masked && u.picture.w > 0.5) {
        vec2 lo_c = u.view_row1.xy, hi_c = u.view_row1.zw, d = u.grade.zw;
        vec3 third = vec3(1.0 / 3.0);
        float a = dot(texture(u_sphere, clamp(uv + vec2(-d.x, -d.y), lo_c, hi_c)).rgb, third);
        float b = dot(texture(u_sphere, clamp(uv + vec2(d.x, -d.y), lo_c, hi_c)).rgb, third);
        float c = dot(texture(u_sphere, clamp(uv + vec2(-d.x, d.y), lo_c, hi_c)).rgb, third);
        float e = dot(texture(u_sphere, clamp(uv + vec2(d.x, d.y), lo_c, hi_c)).rgb, third);
        float g = 0.5 * length(vec2(b + e - a - c, c + e - a - b));
        a = dot(texture(u_tex, clamp(uv + vec2(-d.x, -d.y), lo_c, hi_c)).rgb, third);
        b = dot(texture(u_tex, clamp(uv + vec2(d.x, -d.y), lo_c, hi_c)).rgb, third);
        c = dot(texture(u_tex, clamp(uv + vec2(-d.x, d.y), lo_c, hi_c)).rgb, third);
        e = dot(texture(u_tex, clamp(uv + vec2(d.x, d.y), lo_c, hi_c)).rgb, third);
        g = max(g, 0.5 * length(vec2(b + e - a - c, c + e - a - b)));
        flag = smoothstep(u.picture.y, 2.0 * u.picture.y, g);
        if (flag < 1.0 / 64.0) return vec4(texture(u_tex, clamp(uv, lo_c, hi_c)).rgb * u.tint.rgb, u.tint.a);
    }
    vec3 sum = vec3(0.0);
    float total = 0.0;
    for (float j = 0.0; j < n.y; j += 1.0)
        for (float i = 0.0; i < n.x; i += 1.0) {
            vec2 k = vec2(i, j) - 0.5 * (n - 1.0);
            vec2 g = vec2(s.x > 0.0 ? exp(-0.5 * k.x * k.x / (s.x * s.x)) : s.x < 0.0 ? max(1.0 + abs(k.x) / s.x, 0.0) : 1.0,
                          s.y > 0.0 ? exp(-0.5 * k.y * k.y / (s.y * s.y)) : s.y < 0.0 ? max(1.0 + abs(k.y) / s.y, 0.0) : 1.0);
            float w = g.x * g.y;
            vec2 t = clamp(uv + k * u.grade.zw, u.view_row1.xy, u.view_row1.zw);
            if (masked) w *= 1.0 - texture(u_sphere, t).r;
            vec3 c = texture(u_tex, t).rgb;
            if (u.flat_color.w > 0.0) c = max(c - u.flat_color.w, vec3(0.0)); // (the glow's threshold)
            sum += w * c;
            total += w;
        }
    if (!masked && flag > 0.0)
        return vec4(mix(texture(u_tex, clamp(uv, u.view_row1.xy, u.view_row1.zw)).rgb, sum / total, flag) * u.tint.rgb, u.tint.a);
    if (!masked) return vec4(sum / total * u.tint.rgb, u.tint.a);
    float own = 1.0 - texture(u_sphere, clamp(uv, u.view_row1.xy, u.view_row1.zw)).r;
    if (own <= 0.0 || total <= 0.0) return vec4(0.0);
    return vec4(sum / total * u.tint.rgb, u.tint.a * own);
}

#endif

float fog_amount() {
#ifndef PLAIN
    if (u.fog_params.w < 0.5) {
        float d = length(v_world - u.camera_pos.xyz);
        return clamp((d - u.fog_params.x) * u.fog_params.y, 0.0, 1.0) * u.fog_params.z;
    }
#endif
    return v_fog; // GT3: per vertex from the view depth (model.vert)
}

// The GS's 8-bit colour arithmetic (presentation §M7), which truncates where a GPU rounds: the
// texel as the GS filters it (the bilinear result truncated to 8 bits), MODULATE
// (texel x colour) >> 7 clamped to 255, and fog (F C + (256 - F) FOGCOL) >> 8 with the fog
// coefficient F = 255 (1 - amount) (255: no fog, which still takes C past FOGCOL down a level).
// Each leaves a whole 8-bit level, which the frame buffer stores as it is.
vec3 gs_texel(vec3 t) { return floor(t * 255.0 + 0.05) / 255.0; }
vec3 gs_color(vec3 c) { return min(floor(c * 255.0 + 1e-3), 255.0) / 255.0; }
vec3 gs_fog(vec3 c, vec3 fog, float amount) {
    vec3 f = fog * 255.0;
    return floor(f + (c * 255.0 - f) * ((255.0 / 256.0) * (1.0 - amount)) + 1e-3) / 255.0;
}

void shade() {
#ifndef PLAIN // (the plain draws, PipelineKey::plain: the texel, its lighting and the sheen)
    if (u.params.w > 4.5) {
        // The post pass (View3D): a finished picture drawn over the frame, graded when asked,
        // at the weight tint.a (the dissolve's frozen picture, the trail's previous one).
        vec3 c = texture(u_tex, v_uv).rgb;
#ifdef FX
        if (u.flat_color.w > 0.5) {
            // The heat haze above the original's resolution (View3D::encode_screen): the lens's
            // texel in the picture at the original field's size (u_sphere), plus this pixel's
            // detail finer than that (the picture here minus its field-sized copy here). v_world
            // is the fragment's place in the picture (clip x, y; the screen batch's model is the
            // identity).
            vec2 s = vec2(0.5 + 0.5 * v_world.x, 0.5 - 0.5 * v_world.y);
            c = texture(u_sphere, v_uv * u.view_row1.xy).rgb + texture(u_tex, s * u.view_row0.xy).rgb -
                texture(u_sphere, s * u.view_row0.zw).rgb;
        }
#endif
        if (u.grade2.z > 0.5) c = gt3_grade(c);
        o_color = vec4(c, u.tint.a);
        return;
    }
    if (u.params.w > 0.5 && u.params.w < 1.5) {
        o_color = u.flat_color;
        return;
    }
    if (u.params.w > 3.5) {
        // Sphere map stored with the model (prize scenes), GT3's reflection kernel: the
        // reflected view vector in view space, s = 0.5 + 0.5 Rx / m, t = 0.5 - 0.5 Ry / m,
        // m = |R + (0, 0, 1)|.
        vec3 n = normalize(v_normal);
        if (!gl_FrontFacing) n = -n;
        vec3 view = normalize(v_world - u.camera_pos.xyz);
        vec3 rw = reflect(view, n);
        vec3 r = vec3(dot(u.view_row0.xyz, rw), dot(u.view_row1.xyz, rw),
                      dot(cross(u.view_row0.xyz, u.view_row1.xyz), rw));
        float m = max(length(r + vec3(0.0, 0.0, 1.0)), 1e-4);
        vec2 uv = vec2(0.5 + 0.5 * r.x / m, 0.5 - 0.5 * r.y / m);
        // Vertex colour x the reflection weight, an 8-bit GS colour (<= 255/128); then PS2
        // MODULATE: texture x colour (0x80 = 1.0, already expanded by the decoder).
        vec4 vc = vec4(min(v_color.rgb * env_weight(view, n), vec3(255.0 / 128.0)), v_color.a);
        vec4 t = texture(u_tex, uv);
        vec4 c = vec4(gs_color(gs_texel(t.rgb) * vc.rgb), t.a * vc.a) * u.tint;
        if (u.params.z > 0.5) c.a = v_color.a * u.tint.a; // additive layer: full weight (Ad = 1)
        o_color = c;
        if (u.grade2.w > 0.5) o_color.a = 1.0;
        return;
    }
    if (u.params.w > 2.5) {
        // Car reflection pass (PS2 ALPHA Cs*Ad + Cd): environment colour times the
        // pass colour, weighted through SRC_ALPHA blending by the reflectivity Ad = the
        // base pass's texel alpha (bound texture; white when none) x vertex alpha.
        // Texels at or below params.x (scene::Primitive::under_ref) failed that pass's alpha test
        // and wrote nothing: the alpha under it (env_c1.w) stays there.
        // params.x >= 2: only those failing texels (ref = params.x - 2), the pass's hole, which
        // View3D draws before the items after the car body (its wheels).
        float ta = wheel_texture(v_uv).a;
        float under_ref = u.params.x >= 2.0 ? u.params.x - 2.0 : u.params.x;
        if (under_ref >= 0.0 && ta <= under_ref) ta = u.env_c1.w;
        else if (u.params.x >= 2.0) discard;
        float ad = v_color.a * ta;
        // GS TEST.DATE with DATM 0: only where Ad < 0x80 (0x80 = 1.0 here), not on texels at full
        // reflectivity. (The 0x80 an earlier reflection pass leaves: the decoder drops the
        // triangles such a pass repeats.)
        if (u.output_mode.w > 0.5 && ad > 254.0 / 255.0) discard;
        vec3 n = normalize(v_normal);
        if (!gl_FrontFacing) n = -n;
        vec3 view = normalize(v_world - u.camera_pos.xyz);
        // GT3's per-vertex weight C0 + C1 min(V.N, 0): e.g. 1 - 0.8 cos for car paint.
        vec3 w = env_weight(view, n);
        vec3 r = reflect(view, n);
        if (u.env_ground.w > 1.5 && u.env_ground.w < 2.5) {
            // GT3's sphere-map lookup in eye space: compressed angle, 15 degree tilt.
            vec3 x = u.view_row0.xyz, y = u.view_row1.xyz, z = cross(x, y);
            vec3 e = vec3(dot(x, r), dot(y, r), dot(z, r));
            float th = acos(clamp(e.z, -1.0, 1.0)), ph = atan(e.y, e.x);
            float th2 = 2.0 * asin(0.9 * sin(0.5 * th));
            vec3 d = vec3(sin(th2) * cos(ph), sin(th2) * sin(ph), cos(th2));
            d = vec3(d.x, 0.966 * d.y + 0.259 * d.z, -0.259 * d.y + 0.966 * d.z);
            r = x * d.x + y * d.y + z * d.z;
        }
        // GT3's map is PSMCT16: the cube holds 5-bit texels (output_mode, set while the map is
        // rendered) and the lookup filters between them, as the GS does.
        vec3 env = u.env_ground.w > 0.5 ? texture(u_env, r).rgb : env_color(r);
        if (u.env_ground.w > 2.5) {
            // A fixed sphere map in eye space (menu showrooms): GT3's reflection kernel.
            vec3 x = u.view_row0.xyz, y = u.view_row1.xyz;
            vec3 e = vec3(dot(x, r), dot(y, r), dot(cross(x, y), r));
            float m = max(length(e + vec3(0.0, 0.0, 1.0)), 1e-4);
            env = texture(u_sphere, vec2(0.5 + 0.5 * e.x / m, 0.5 - 0.5 * e.y / m)).rgb;
        }
        vec3 env_raw = gs_texel(env) * min(v_color.rgb * w, vec3(255.0 / 128.0)) * u.params.z;
        vec3 rgb = u.picture.w > 0.5 ? max(env_raw, vec3(0.0)) : gs_color(env_raw);
        if (u.fog_color.w > 0.0) rgb = u.picture.w > 0.5 ? rgb * (1.0 - fog_amount()) : gs_fog(rgb, vec3(0.0), fog_amount());
        o_color = vec4(rgb, ad * u.tint.a);
        return;
    }
#endif // PLAIN
    // (Only the model's own textures carry a region: never the GS filter's items or the spin blurs,
    // which sample a texture of their own or around the wheel.)
#ifdef GS_FILTER
    vec4 t = wheel_texture(v_uv);
#else
    vec4 t;
    if (any(greaterThan(u.uv_region.zw, u.uv_region.xy))) {
        vec2 duv_dx = dFdx(v_uv), duv_dy = dFdy(v_uv);
        t = textureGrad(u_tex, region_uv(v_uv, duv_dx, duv_dy), duv_dx, duv_dy);
    } else {
        t = wheel_texture(v_uv);
    }
#endif
    vec4 c = vec4(gs_texel(t.rgb), t.a) * v_color;
    if (u.params.w > 1.5) {
        // Road sheen: the texel modulated by its VU program's lit colour (model.vert), fogged
        // to black (the node program sets the fog colour to 0 for this pass); added weighted by
        // the frame-buffer alpha (Cs * Ad + Cd) or, without one, by its own alpha.
        vec3 sheen_raw = gs_texel(t.rgb) * v_lit;
        c.rgb = u.picture.w > 0.5 ? max(sheen_raw, vec3(0.0)) : gs_color(sheen_raw);
        if (u.fog_color.w > 0.0) c.rgb = u.picture.w > 0.5 ? c.rgb * (1.0 - fog_amount()) : gs_fog(c.rgb, vec3(0.0), fog_amount());
        o_color = c;
        return;
    }
#ifndef NO_DISCARD
    // Alpha test: discard alpha <= x; x >= 2: the inverse (keep only alpha <= x - 2), the
    // second half of a GS AFAIL = RGB_ONLY primitive.
    // params.x >= 4: alpha-to-coverage (PipelineKey::alpha_coverage), ref + 4 with 2 samples, ref + 8 with 4 or more; a
    // pixel the fade's dither drops (g_faded) covers nothing, rather than discarded (the derivatives sound).
    if (u.params.x >= 4.0) {
        float samples = u.params.x >= 8.0 ? 4.0 : 2.0;
        c.a = g_faded ? 0.0 : coverage_alpha(c.a, u.params.x - 2.0 * samples, v_uv, samples);
    } else if (u.params.x >= 0.0 && (u.params.x < 2.0 ? c.a <= u.params.x : c.a > u.params.x - 2.0)) discard;
#endif
#ifdef PLAIN
    if (u.params.y < 0.5) c.rgb *= v_lit; // GT3's VU lighting, as below
#else
    if (u.params.y < 0.5) {
        vec3 n = normalize(v_normal);
        if (!gl_FrontFacing) n = -n;
        vec3 L = normalize(u.light_dir.xyz);
        float diffuse = max(dot(n, L), 0.0);
        if (u.mat_ambient.w > 0.5) {
            // GT3 VU lighting, computed per vertex (model.vert) and interpolated as the GS does.
            c.rgb *= v_lit;
        } else if (u.light_ambient.w > 0.5) {
            vec3 lit = u.light_ambient.rgb + u.light_diffuse.rgb * diffuse;
            if (u.light2_dir.w > 0.5) lit += u.light2_diffuse.rgb * max(dot(n, normalize(u.light2_dir.xyz)), 0.0);
            if (u.light3_dir.w > 0.5) lit += u.light3_diffuse.rgb * max(dot(n, normalize(u.light3_dir.xyz)), 0.0);
            if (u.light4_dir.w > 0.5) lit += u.light4_diffuse.rgb * max(dot(n, normalize(u.light4_dir.xyz)), 0.0);
            c.rgb *= min(lit, vec3(2.0));
        }
        else
            c.rgb *= u.light_dir.w + (1.0 - u.light_dir.w) * diffuse;
        if (u.params.z > 0.0) {
            vec3 view = normalize(v_world - u.camera_pos.xyz);
            vec3 r = reflect(view, n);
            c.rgb = mix(c.rgb, env_color(r), u.params.z);
        }
    }
#endif
#ifdef NO_DISCARD
    c.rgb = gs_color(c.rgb);
    if (u.fog_color.w > 0.0) c.rgb = gs_fog(c.rgb, u.fog_color.rgb, fog_amount());
#elif defined(PLAIN)
    // Non-HDR plain draws: View3D clears PipelineKey::plain when hdr_active_ is on, so the
    // HDR lamp-glow path stays out of PLAIN (keeping v_normal and v_world dead there).
    c.rgb = gs_color(c.rgb);
    if (u.fog_color.w > 0.0) c.rgb = gs_fog(c.rgb, u.fog_color.rgb, fog_amount());
#else
    if (u.picture.w > 0.5) {
        // The RGBA16F HDR target: the color unclamped, emissive car lamps lifted above 1.
        c.rgb = max(c.rgb, vec3(0.0));
        float em_str = (u.mat_ambient.w > 0.5) ? max(max(u.mat_emission.r, u.mat_emission.g), u.mat_emission.b) : 0.0;
        if (em_str > 0.15) {
            vec3 n_em = normalize(v_normal);
            if (!gl_FrontFacing) n_em = -n_em;
            vec3 to_cam = normalize(u.camera_pos.xyz - v_world);
            float facing = max(dot(n_em, to_cam), 0.0);
            vec3 lens = max(t.rgb * u.mat_emission.rgb, vec3(0.0));
            float is_red = clamp((lens.r - max(lens.g, lens.b)) * 3.0, 0.0, 1.0);
            // Headlights (white lenses): a narrow lobe around the surface normal, brightest head-on.
            // Tail and brake lights (red lenses): a wider, dimmer lobe. Divided by 1 + u.picture.x.
            float hdr_mul = mix(2.5 + 24.0 * pow(facing, 1.8), 2.2 + 6.5 * pow(facing, 0.8), is_red);
            float inv_scale = 1.0 / max(1.0 + u.picture.x, 1.0);
            c.rgb += pow(lens, vec3(1.5)) * (hdr_mul * inv_scale);
        } else if (u.picture.w > 2.5) {
            // Streetlamp bulb and sun billboards: only the bright core (above 0.5) is lifted, scaled by
            // 1 / the pass count (u.picture.z) so a bulb drawn in several additive passes stays its size.
            float mx = max(max(c.r, c.g), c.b);
            float core = smoothstep(0.50, 1.0, mx);
            float inv_passes = u.picture.z > 0.01 ? u.picture.z : 1.0;
            c.rgb *= (1.0 + 1.55 * core * core * inv_passes);
        } else if (u.picture.w > 1.5) {
            // Additive car glows (brake rotors, exhaust flames).
            c.rgb *= 6.5;
        }
        if (u.fog_color.w > 0.0) c.rgb = mix(c.rgb, u.fog_color.rgb, fog_amount());
    } else {
        c.rgb = gs_color(c.rgb);
        if (u.fog_color.w > 0.0) c.rgb = gs_fog(c.rgb, u.fog_color.rgb, fog_amount());
    }
#endif
    o_color = c * u.tint;
    if (u.grade2.w > 0.5) o_color.a = 1.0;
}

#ifdef SPIN_COPIES
// One of a modelled rim's turned copies (DrawItem::spin_turn; render::spin_copy_at is this rule on
// the CPU): each copy draws only its share of the picture's samples, so a pixel resolves to the
// mean of the copies it holds, and each copy's own depth keeps whatever lies behind its spokes (the
// brake parts) sharp. A pixel's samples hold one copy each; the cells of a 4 x 4 ordered pattern
// share out the rest, so a pixel's copies spread over the whole turn. Without sample masks (OpenGL
// ES 3.0) the copies come one to a pixel (as many as cells). No cells (View3D's mask of the copies,
// PipelineKey::spin_mask): every copy on every sample, the area the turn sweeps.
const int kSpinCells[16] = int[16](0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5);

void spin_copy_samples() {
    int copy = v_copy;
    int cells = int(u.wheel_blur.w + 0.5);
    if (cells <= 0) {
#ifndef NO_SAMPLE_MASK
        gl_SampleMask[0] = -1; // (an output: left unset it would be undefined)
#endif
        return;
    }
    ivec2 p = ivec2(gl_FragCoord.xy) & 3;
    if (kSpinCells[p.y * 4 + p.x] * cells / 16 != copy % cells) discard;
#ifndef NO_SAMPLE_MASK
    gl_SampleMask[0] = 1 << (copy / cells);
#endif
}
#endif

#ifndef NO_DISCARD
// DrawItem::fade: a pixel is drawn when its 4 x 4 ordered-dither threshold lies below the share; with
// DrawItem::fade_leaving (the share negative here) when it lies at or above 1 - the share, the pixels the
// other share leaves, so a node fading out and one fading in at the same time cover every pixel between them.
const float kDither[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0, 15.0, 7.0, 13.0, 5.0);
bool faded_out() {
    if (u.wheel_blur.z == 0.0) return false;
    ivec2 p = ivec2(gl_FragCoord.xy) & 3;
    float t = (kDither[p.y * 4 + p.x] + 0.5) / 16.0;
    return u.wheel_blur.z > 0.0 ? t >= u.wheel_blur.z : t < 1.0 + u.wheel_blur.z;
}
#endif

#ifdef RESAMPLE
// The sRGB curve (IEC 61966-2-1), each way: the running mean's pictures into linear light and the mean back (params.z 1
// and 2, View3D::Resample::transfer).
vec3 srgb_to_linear(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}
vec3 linear_to_srgb(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}
#endif

void main() {
#ifdef RESAMPLE
    o_color = dof_sample();
    if (u.params.z > 0.5) o_color.rgb = u.params.z < 1.5 ? srgb_to_linear(o_color.rgb) : linear_to_srgb(o_color.rgb);
#elif defined(POST)
    // The post pass (View3D::encode_post, PipelineKey::post): the finished picture graded by
    // gt3_grade at tint.a, without model.frag's scene shading code.
    vec3 c = texture(u_tex, v_uv).rgb;
    if (u.grade2.z > 0.5) c = gt3_grade(c);
    o_color = vec4(c, u.tint.a);
#elif defined(GS_FILTER)
    // Wet-road blur and composite (DrawItem::gs_bilinear, PipelineKey::gs_filter):
    // unlit, no uv_region, no sheen, no fade, no alpha test, no guard-band discard.
    float inv_w = gl_FragCoord.w;
    vec4 vc = u.output_mode.y > 0.5 ? v_color_in * inv_w : v_color_in;
    vec4 t = gs_bilinear(v_uv);
    vec3 rgb = gs_texel(t.rgb) * vc.rgb;
    if (u.picture.w > 0.5) rgb = max(rgb, vec3(0.0));
    else rgb = gs_color(rgb);
    if (u.fog_color.w > 0.0) {
        if (u.picture.w > 0.5) rgb = mix(rgb, u.fog_color.rgb, v_fog_w.x * inv_w);
        else rgb = gs_fog(rgb, u.fog_color.rgb, v_fog_w.x * inv_w);
    }
    rgb = rgb * u.tint.rgb;
    rgb = rgb + rgb * u.picture.x - u.picture.y;
    o_color = vec4(rgb, t.a * vc.a * u.tint.a);
#elif defined(ENV_REFL)
    // Dedicated car reflection pass (PipelineKey::env_refl, params.w == 3, non-HDR, non-fade,
    // GT3 fog): identical math to shade()'s params.w > 2.5 branch without the rest of model.frag.
    if (v_fog_w.y > 0.0) discard;
    float inv_w = gl_FragCoord.w;
    v_color = u.output_mode.y > 0.5 ? v_color_in * inv_w : v_color_in;
    v_fog = v_fog_w.x * inv_w;
    float ta = texture(u_tex, v_uv).a;
    float under_ref = u.params.x >= 2.0 ? u.params.x - 2.0 : u.params.x;
    if (under_ref >= 0.0 && ta <= under_ref) ta = u.env_c1.w;
    else if (u.params.x >= 2.0) discard;
    float ad = v_color.a * ta;
    if (u.output_mode.w > 0.5 && ad > 254.0 / 255.0) discard;
    vec3 n = normalize(v_normal);
    if (!gl_FrontFacing) n = -n;
    vec3 view = normalize(v_world - u.camera_pos.xyz);
    vec3 w = env_weight(view, n);
    vec3 r = reflect(view, n);
    if (u.env_ground.w > 1.5 && u.env_ground.w < 2.5) {
        vec3 x = u.view_row0.xyz, y = u.view_row1.xyz, z = cross(x, y);
        vec3 e = vec3(dot(x, r), dot(y, r), dot(z, r));
        // Exact algebraic equivalent of th = acos(e.z), th2 = 2 * asin(0.9 * sin(0.5 * th)),
        // ph = atan(e.y, e.x), d = (sin(th2) * cos(ph), sin(th2) * sin(ph), cos(th2)).
        float s2 = 0.405 * (1.0 - clamp(e.z, -1.0, 1.0));
        float sin_th2 = 2.0 * sqrt(max(s2 * (1.0 - s2), 0.0));
        float r_xy = length(e.xy);
        vec2 d_xy = r_xy > 1e-6 ? e.xy * (sin_th2 / r_xy) : vec2(sin_th2, 0.0);
        vec3 d = vec3(d_xy, 1.0 - 2.0 * s2);
        d = vec3(d.x, 0.966 * d.y + 0.259 * d.z, -0.259 * d.y + 0.966 * d.z);
        r = x * d.x + y * d.y + z * d.z;
    }
    vec3 env = u.env_ground.w > 0.5 ? texture(u_env, r).rgb : env_color(r);
    if (u.env_ground.w > 2.5) {
        vec3 x = u.view_row0.xyz, y = u.view_row1.xyz;
        vec3 e = vec3(dot(x, r), dot(y, r), dot(cross(x, y), r));
        float m = max(length(e + vec3(0.0, 0.0, 1.0)), 1e-4);
        env = texture(u_sphere, vec2(0.5 + 0.5 * e.x / m, 0.5 - 0.5 * e.y / m)).rgb;
    }
    vec3 env_raw = gs_texel(env) * min(v_color.rgb * w, vec3(255.0 / 128.0)) * u.params.z;
    vec3 rgb = gs_color(env_raw);
    if (u.fog_color.w > 0.0) rgb = gs_fog(rgb, vec3(0.0), v_fog);
    rgb = rgb + rgb * u.picture.x - u.picture.y;
    o_color = vec4(rgb, ad * u.tint.a);
#else
#ifdef SPIN_COPIES
    spin_copy_samples();
#endif
#if defined(HALF_SAMPLES) && !defined(NO_SAMPLE_MASK)
    // DrawItem::half_samples: the samples View3D chose (wheel_blur.w), depth test and writes on those alone.
    gl_SampleMask[0] = int(u.wheel_blur.w + 0.5);
#endif
#ifndef NO_DISCARD
    g_faded = faded_out();
    if (v_fog_w.y > 0.0 || (g_faded && u.params.x < 4.0)) discard;
#endif
    v_color = u.output_mode.y > 0.5 ? v_color_in * gl_FragCoord.w : v_color_in;
    v_lit = v_lit_w * gl_FragCoord.w;
    v_fog = v_fog_w.x * gl_FragCoord.w;
    shade();
    o_color.rgb = o_color.rgb + o_color.rgb * u.picture.x - u.picture.y;
    // GT3's reflection map is a PSMCT16 frame buffer: each write keeps c8 >> 3 (read back as
    // c5 << 3).
    if (u.output_mode.x > 0.5) o_color.rgb = floor(clamp(o_color.rgb, 0.0, 1.0) * (255.0 / 8.0) + 1e-4) * (8.0 / 255.0);
#ifdef GBUF
    gbuffer_write();
#endif
#endif
}
#endif
