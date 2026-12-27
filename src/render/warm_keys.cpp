#include "render/warm_keys.h"

#include <unordered_set>

namespace gt3r::render {

namespace {

constexpr CullMode kCulls[] = {CullMode::Back, CullMode::None, CullMode::Front}; // (Front: a mirrored view's)

PipelineKey pass(BlendMode blend, CullMode cull, bool depth_write, AlphaWrite alpha = AlphaWrite::Keep, u8 stencil = 0) {
    PipelineKey k;
    k.blend = blend, k.cull = cull, k.depth_write = depth_write, k.alpha = alpha, k.stencil = stencil;
    return k;
}

// The blends with the depth and frame-alpha writes scenes and cars have them with.
std::vector<PipelineKey> main_passes(CullMode cull) {
    std::vector<PipelineKey> v;
    for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha})
        for (bool depth_write : {true, false})
            for (AlphaWrite a : {AlphaWrite::Keep, AlphaWrite::Write}) v.push_back(pass(b, cull, depth_write, a));
    for (AlphaWrite a : {AlphaWrite::Keep, AlphaWrite::Write}) v.push_back(pass(BlendMode::Additive, cull, false, a));
    v.push_back(pass(BlendMode::DestAlphaAdd, cull, false));
    v.push_back(pass(BlendMode::Opaque, cull, false, AlphaWrite::Only));
    for (BlendMode b : {BlendMode::MultiplyDest, BlendMode::DestAlphaLerp}) v.push_back(pass(b, cull, false));
    return v;
}

// Whether a pass draws in the plain variant at all (the destination-alpha lerp is the wet road's, with its own filter).
bool draws_plain(const PipelineKey& p) { return p.blend != BlendMode::DestAlphaLerp; }

// The same in a picture over a transparent clear (no frame alpha).
std::vector<PipelineKey> picture_passes(CullMode cull, bool transmission) {
    std::vector<PipelineKey> v;
    for (const PipelineKey& p : main_passes(cull)) {
        if (p.alpha != AlphaWrite::Keep) continue;
        if (transmission && (p.blend == BlendMode::DestAlphaAdd || p.blend == BlendMode::DestAlphaLerp)) continue;
        v.push_back(p);
        v.back().coverage = true, v.back().transmission = transmission;
    }
    return v;
}

// The races' passes: the courses' and cars', as they are, then clipped at the guard band and as coplanar overlays.
void add_race_passes(std::vector<PipelineKey>& keys, const WarmDevice& device) {
    for (CullMode c : kCulls)
        for (const PipelineKey& p : main_passes(c))
            if (draws_plain(p)) add_draw_variants(keys, p, {}, device);
    // The cars' passes that set or clear the frame alpha's full bit, and the wet road's masks, course faces among them.
    for (CullMode c : kCulls)
        for (u8 stencil : {u8(1), u8(2)}) {
            add_draw_variants(keys, pass(BlendMode::Opaque, c, true, AlphaWrite::Write, stencil), {}, device);
            add_draw_variants(keys, pass(BlendMode::Opaque, c, false, AlphaWrite::Only, stencil), {.clipped = true}, device);
        }
    for (CullMode c : kCulls) add_draw_variants(keys, pass(BlendMode::Alpha, c, false, AlphaWrite::Keep, 2), {.clipped = true}, device);
    // The car reflections (PipelineKey::env_refl).
    for (CullMode c : kCulls) {
        for (u8 stencil : {u8(0), u8(2), u8(3)})
            for (AlphaWrite a : {AlphaWrite::Keep, AlphaWrite::Write}) {
                if (!stencil && a != AlphaWrite::Keep) continue;
                keys.push_back(pass(BlendMode::DestAlphaAdd, c, false, a, stencil));
                keys.back().env_refl = true;
            }
        keys.push_back(pass(BlendMode::Additive, c, false));
        keys.back().env_refl = true;
    }
    for (CullMode c : kCulls)
        for (PipelineKey p : main_passes(c)) {
            if (!draws_plain(p)) continue;
            if (p.blend != BlendMode::MultiplyDest) {
                add_draw_variants(keys, p, {.clipped = true, .depth_bias = true}, device);
                continue;
            }
            p.plain = true;
            for (bool clipped : {true, false})
                for (bool depth_bias : {true, false}) {
                    p.clipped = clipped, p.depth_bias = depth_bias;
                    keys.push_back(p);
                }
        }
    // The general variant (PipelineKey::plain off): the passes that sample the frame alpha or an environment, and faces
    // with neither a material nor a light of their own.
    for (CullMode c : kCulls)
        for (PipelineKey p : main_passes(c)) {
            const bool blended = p.blend != BlendMode::Opaque && p.blend != BlendMode::Alpha;
            if (p.alpha == AlphaWrite::Write) continue;
            keys.push_back(p);
            if (!blended && p.alpha != AlphaWrite::Only) continue;
            p.clipped = true;
            keys.push_back(p);
            if (p.blend != BlendMode::DestAlphaAdd) continue;
            p.depth_bias = true;
            keys.push_back(p);
            p.clipped = false;
            keys.push_back(p);
        }
}

// The cars on the frame alpha (scene::kFrameAlpha), each pass by what it leaves in the stencil (PipelineKey::stencil), their
// modelled rims' turned copies among them: in a race and its mirror, then in the pictures over a transparent clear (a
// showroom's, the race's gap pop-ups) and the transmission pictures (the GT Mode screens' cars), where the cover bit is
// set too.
void add_frame_alpha_passes(std::vector<PipelineKey>& keys, const WarmDevice& device) {
    // As the plain variants, or in the general one (a reflection); and the rims'.
    const auto add = [&](PipelineKey p, bool plain, bool general) {
        if (plain) add_draw_variants(keys, p, {}, device);
        if (general) keys.push_back(p);
        p.spin_copy = true;
        keys.push_back(p);
    };
    for (CullMode c : kCulls) {
        for (u8 stencil : {u8(1), u8(2)})
            for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha}) {
                add(pass(b, c, true, AlphaWrite::Write, stencil), true, false);
                // (Gran Turismo 4's wheel blur: the face of a turning wheel)
                keys.push_back(pass(b, c, true, AlphaWrite::Write, stencil));
                keys.back().fx = true;
            }
        for (u8 stencil : {u8(1), u8(2)}) // (blended over the car without its depth)
            add_draw_variants(keys, pass(BlendMode::Alpha, c, false, AlphaWrite::Write, stencil), {}, device);
        add_draw_variants(keys, pass(BlendMode::DestAlphaAdd, c, false, AlphaWrite::Write, 1), {}, device);
        add(pass(BlendMode::DestAlphaAdd, c, false, AlphaWrite::Write, 2), true, true); // (the glints, the reflections)
        add(pass(BlendMode::DestAlphaAdd, c, false, AlphaWrite::Write, 3), false, true);
        PipelineKey full = pass(BlendMode::Opaque, c, false, AlphaWrite::Keep, 2); // (a pass's full alpha into the stencil)
        full.depth_only = true;
        add(full, false, true);
        full.fx = true;
        keys.push_back(full);
    }
    // The pictures: over a transparent clear, then the transmission pictures (DrawOptions::transmission, canonical_key
    // gives them coverage).
    for (bool transmission : {false, true})
        for (CullMode c : kCulls) {
            const auto picture = [&](PipelineKey p, bool plain, bool general) {
                p.transmission = transmission;
                add(p, plain, general);
            };
            for (u8 stencil : {u8(1), u8(2)}) {
                PipelineKey body = pass(BlendMode::Opaque, c, true, AlphaWrite::Write, stencil);
                body.cover = true;
                picture(body, true, false);
            }
            PipelineKey kept = pass(BlendMode::Opaque, c, false); // (over the body, its alpha and depth kept)
            kept.cover = true, kept.transmission = transmission;
            add_draw_variants(keys, kept, {}, device);
            picture(pass(BlendMode::DestAlphaAdd, c, false, AlphaWrite::Keep, 1), true, false);
            picture(pass(BlendMode::DestAlphaAdd, c, false, AlphaWrite::Keep, 2), true, true);
            picture(pass(BlendMode::DestAlphaAdd, c, false, AlphaWrite::Keep, 3), false, true);
            // The glass where its alpha is full (as it is: add_picture_passes), and its coverage laid again at the end.
            PipelineKey full = pass(BlendMode::Opaque, c, false);
            full.cover = full.depth_only = true;
            keys.push_back(full);
            for (u8 lay : {u8(1), u8(2)}) {
                PipelineKey k = pass(BlendMode::Alpha, c, false, AlphaWrite::Keep, 5);
                k.coverage = true, k.cover_alpha = lay, k.transmission = transmission;
                add_draw_variants(keys, k, {}, device);
            }
            if (!transmission) continue;
            // There also the alpha-only passes that set or clear the full bit, the reflections, and the glass's first
            // pass, which writes its alpha outside the transmission (stencil by its alpha test, as View3D sets it).
            for (u8 stencil : {u8(1), u8(2)}) picture(pass(BlendMode::Opaque, c, false, AlphaWrite::Only, stencil), true, false);
            for (u8 stencil : {u8(2), u8(3)}) {
                PipelineKey refl = pass(BlendMode::DestAlphaAdd, c, false, AlphaWrite::Keep, stencil);
                refl.env_refl = true;
                picture(refl, false, true);
            }
            for (u8 stencil : {u8(1), u8(2), u8(3)}) {
                PipelineKey glass = pass(BlendMode::Alpha, c, false, AlphaWrite::Write, stencil);
                glass.coverage = true;
                add_draw_variants(keys, glass, {}, device);
            }
        }
}

// The menus' and pop-ups' pictures: car models over the 2D frame.
void add_picture_passes(std::vector<PipelineKey>& keys, const WarmDevice& device) {
    for (bool transmission : {false, true})
        for (CullMode c : kCulls)
            for (PipelineKey p : picture_passes(c, transmission)) {
                const bool overlay = !transmission && (p.blend == BlendMode::Alpha || (p.blend == BlendMode::Opaque && p.depth_write));
                if (draws_plain(p)) add_draw_variants(keys, p, {.depth_bias = overlay}, device);
                if (p.blend == BlendMode::Alpha && !transmission) { // a glass's fragments at full alpha (PipelineKey::cover)
                    p.cover = true;
                    add_draw_variants(keys, p, {}, device);
                    p.cover = false;
                }
                keys.push_back(p);
                if (p.blend == BlendMode::Additive || p.blend == BlendMode::DestAlphaAdd) {
                    p.env_refl = true;
                    keys.push_back(p);
                }
            }
}

// The passes with a fragment shader of their own.
void add_special_passes(std::vector<PipelineKey>& keys) {
    // The rare sampling (PipelineKey::fx): the wheels' spin blurs in the main views' blends and frame-alpha modes.
    for (CullMode c : {CullMode::Back, CullMode::None})
        for (PipelineKey p : main_passes(c)) {
            if (p.alpha == AlphaWrite::Only || p.blend == BlendMode::MultiplyDest) continue;
            p.fx = true;
            keys.push_back(p);
        }
    // The wet road's blur into its own picture and its composite (PipelineKey::gs_filter).
    PipelineKey wet = pass(BlendMode::Opaque, CullMode::None, false);
    wet.plain = wet.gs_filter = wet.coverage = true;
    keys.push_back(wet);
    wet.coverage = false;
    for (BlendMode b : {BlendMode::DestAlphaLerp, BlendMode::DestAlphaAdd})
        for (u8 stencil : {u8(0), u8(6)}) {
            wet.blend = b, wet.stencil = stencil;
            keys.push_back(wet);
        }
    // Its frame-alpha clear quad (alpha_zero_frag).
    for (u8 stencil : {u8(0), u8(1)}) {
        keys.push_back(pass(BlendMode::Opaque, CullMode::None, false, AlphaWrite::Only, stencil));
        keys.back().alpha_zero = true;
    }
    // The modelled rims' turned copies (DrawItem::spin_turn): every pass of a car, then their mask (View3D::spin_resolve).
    for (CullMode c : kCulls)
        for (const std::vector<PipelineKey>& passes : {main_passes(c), picture_passes(c, false), picture_passes(c, true)})
            for (PipelineKey p : passes) {
                if (p.alpha == AlphaWrite::Only || p.blend == BlendMode::MultiplyDest || p.blend == BlendMode::DestAlphaLerp) continue;
                p.spin_copy = true;
                keys.push_back(p);
            }
    for (CullMode c : kCulls) {
        keys.push_back(pass(BlendMode::Opaque, c, false));
        keys.back().spin_copy = keys.back().spin_mask = true;
    }
    // The depth alone: the cars' passes (scene::kDepthOnly) and their pre-pass (DrawItem::depth_prepass).
    for (CullMode c : kCulls) {
        for (bool no_discard : {false, true}) {
            keys.push_back(pass(BlendMode::Opaque, c, true));
            keys.back().depth_only = true, keys.back().no_discard = no_discard;
        }
        keys.push_back(pass(BlendMode::Opaque, c, true));
        keys.back().depth_only = keys.back().prepass = true;
    }
    // The depth reset after the course backdrop (DrawItem::depth_reset).
    keys.push_back(pass(BlendMode::Opaque, CullMode::None, false));
    keys.back().depth_reset = true;
    // The full-screen quads: the post passes (View3D::encode_post), the depth of field's pictures and layers and the spin
    // copies' filter (View3D::encode_resample).
    for (bool single : {true, false})
        for (BlendMode b : {BlendMode::Opaque, BlendMode::Alpha, BlendMode::Additive}) {
            PipelineKey k = pass(b, CullMode::None, false);
            k.single = single;
            if (b != BlendMode::Additive) {
                k.post = true;
                keys.push_back(k);
                k.post = false;
            }
            k.resample = true;
            keys.push_back(k);
        }
    // Frame-alpha fill quads (View3D::alpha_quad), and a transmission picture's (alpha 0 where the cover bit is set).
    for (u8 stencil : {u8(2), u8(4)}) {
        keys.push_back(pass(BlendMode::Opaque, CullMode::None, false, AlphaWrite::Only, stencil));
        keys.back().alpha_fill = true;
    }
    keys.push_back(pass(BlendMode::Opaque, CullMode::None, false, AlphaWrite::Only, 4));
    keys.back().alpha_zero = true;
}

// The ghost car's passes in half of each pixel's samples (DrawItem::half_samples; without MSAA it draws by the dither, in
// the general keys): the opaque body, its blended passes with and without depth writes (glass, lamps, reflections), the
// additive glows; culled, double-sided and mirrored (the rear-view mirror).
void add_ghost_passes(std::vector<PipelineKey>& keys) {
    for (CullMode c : kCulls)
        for (const PipelineKey& p : {pass(BlendMode::Opaque, c, true), pass(BlendMode::Alpha, c, true),
                                     pass(BlendMode::Alpha, c, false), pass(BlendMode::Additive, c, false)}) {
            keys.push_back(p);
            keys.back().half_samples = true;
        }
}

// The smaller targets of one sample (PipelineKey::offscreen): the off-screen particles (the scene's depth, their color and
// transmittance, the composite), and in a multisampled view the reflection cube's faces and the menus' smaller pictures.
void add_offscreen_passes(std::vector<PipelineKey>& keys, const WarmDevice& device) {
    for (CullMode c : {CullMode::Back, CullMode::None}) {
        for (bool depth_bias : {false, true}) {
            PipelineKey k = pass(BlendMode::Opaque, c, true);
            k.offscreen = 1, k.depth_bias = depth_bias;
            for (int path = 0; path < 3; ++path) { // the faces with an alpha test; the others are the depth alone
                k.plain = true, k.fast_plain = path >= 1, k.fast_uvr = path == 2;
                keys.push_back(k);
            }
            k.plain = k.fast_plain = k.fast_uvr = false;
            keys.push_back(k);
            k.depth_only = k.no_discard = true;
            keys.push_back(k);
        }
        PipelineKey prepass = pass(BlendMode::Opaque, c, true);
        prepass.offscreen = 1, prepass.depth_only = prepass.prepass = true;
        keys.push_back(prepass);
        for (BlendMode b : {BlendMode::Alpha, BlendMode::Additive})
            for (u8 target : {u8(2), u8(3)}) {
                if (target == 3 && b == BlendMode::Additive) continue; // (nothing to let through)
                PipelineKey k = pass(b, c, false);
                k.offscreen = target;
                add_draw_variants(keys, k, {}, device);
                keys.push_back(k);
            }
    }
    keys.push_back(pass(BlendMode::Opaque, CullMode::None, false));
    keys.back().depth_reset = true, keys.back().offscreen = 1;
    keys.push_back(pass(BlendMode::Opaque, CullMode::None, false));
    keys.back().resample = true, keys.back().offscreen = 4;
    if (!device.multisampled) return;
    for (CullMode c : kCulls) {
        for (PipelineKey p : main_passes(c)) {
            if (p.alpha != AlphaWrite::Keep) continue;
            p.offscreen = 5;
            const bool overlay = p.blend == BlendMode::Alpha || (p.blend == BlendMode::Opaque && p.depth_write);
            if (draws_plain(p)) add_draw_variants(keys, p, {.depth_bias = overlay}, device);
            if (p.blend == BlendMode::Additive || p.blend == BlendMode::DestAlphaAdd) {
                keys.push_back(p);
                p.env_refl = true;
                keys.push_back(p);
            }
        }
        for (u8 stencil : {u8(1), u8(2)}) {
            PipelineKey p = pass(BlendMode::Opaque, c, true, AlphaWrite::Write, stencil);
            p.offscreen = 5;
            add_draw_variants(keys, p, {}, device);
        }
        PipelineKey glass = pass(BlendMode::Alpha, c, false);
        glass.offscreen = 5, glass.coverage = true;
        add_draw_variants(keys, glass, {}, device);
        for (bool no_discard : {false, true}) {
            PipelineKey k = pass(BlendMode::Opaque, c, true);
            k.depth_only = true, k.no_discard = no_discard, k.offscreen = 5;
            keys.push_back(k);
        }
    }
    keys.push_back(pass(BlendMode::Opaque, CullMode::None, false));
    keys.back().depth_reset = true, keys.back().offscreen = 5;
}

} // namespace

PipelineKey canonical_key(PipelineKey k, const WarmDevice& device) {
    if (!device.multisampled && k.offscreen == 5) k.offscreen = 0; // (the view's own targets have one sample too)
    if (!device.multisampled || k.single || k.offscreen) k.alpha_coverage = false;
    const bool no_stencil = !device.stencil || k.single || (k.offscreen >= 1 && k.offscreen <= 3);
    if (no_stencil) k.stencil = 0, k.cover = false;
    if (k.depth_only || k.depth_reset || k.offscreen == 1)
        k.blend = BlendMode::Opaque, k.alpha = AlphaWrite::Keep, k.coverage = k.transmission = false, k.cover_alpha = 0;
    if (k.transmission) k.coverage = true; // (the alpha is written either way)
    return k;
}

void add_draw_variants(std::vector<PipelineKey>& keys, const PipelineKey& pass, const DrawVariants& variants, const WarmDevice& device) {
    const bool alpha_only = pass.alpha == AlphaWrite::Only;
    const bool cut_outs = device.multisampled && !pass.offscreen && !pass.coverage && pass.blend == BlendMode::Opaque && !alpha_only;
    for (bool depth_bias : {false, true}) {
        if (depth_bias && !variants.depth_bias) continue;
        for (int path = 0; path < 3; ++path) { // plain, fast, fast with a texture region
            PipelineKey k = pass;
            k.plain = true, k.fast_plain = path >= 1, k.fast_uvr = path == 2;
            k.depth_bias = depth_bias, k.clipped = k.no_discard = k.alpha_coverage = false;
            for (bool clipped : {false, true}) {
                if (clipped && !variants.clipped) continue;
                k.clipped = clipped;
                keys.push_back(k);
                if (cut_outs) {
                    k.alpha_coverage = true;
                    keys.push_back(k);
                    k.alpha_coverage = false;
                }
            }
            k.clipped = false;
            if (alpha_only) continue; // (always with the alpha test's shader)
            k.no_discard = true;
            keys.push_back(k);
        }
    }
}

std::vector<PipelineKey> warm_keys(const WarmDevice& device) {
    std::vector<PipelineKey> all;
    add_race_passes(all, device);
    add_frame_alpha_passes(all, device);
    add_special_passes(all);
    if (device.half_samples) add_ghost_passes(all);
    add_offscreen_passes(all, device);
    add_picture_passes(all, device);

    std::vector<PipelineKey> keys;
    std::unordered_set<u64> seen;
    for (const PipelineKey& k : all) {
        if (k.spin_copy && !device.spin_copies) continue;
        if (k.stencil && !device.stencil) continue; // (the passes that test or write it draw without: main_passes has them)
        const PipelineKey c = canonical_key(k, device);
        if (seen.insert(c.pack()).second) keys.push_back(c);
    }
    return keys;
}

} // namespace gt3r::render
