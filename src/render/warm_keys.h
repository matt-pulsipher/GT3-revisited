#pragma once

// The 3D pipelines built ahead at start (GpuContext::warm_pipelines), so that no race or menu builds one on its drawing
// thread, where each stalls the frame (35-200 ms on phones). View3D makes a draw's PipelineKey in two steps: what the pass
// is (its blend, depth and alpha writes, stencil, the picture it goes to), then how that pass is drawn this frame (clipped
// at the guard band, with or without the alpha test, on which fast path, its cut-outs smoothed or not). The second changes
// with the camera and the settings, so a list names the passes and add_draw_variants adds every way to draw each.

#include "render/gpu_context.h"

#include <vector>

namespace gt3r::render {

// What the device and its sample count leave of the keys.
struct WarmDevice {
    bool multisampled = false; // more than one sample a pixel
    bool stencil = false;      // GpuContext::stencil()
    bool spin_copies = false;  // GpuContext::spin_copies()
    bool half_samples = false; // GpuContext::half_samples()
};

// The key of the same pipeline without what makes no difference to it: the fields the device or the target ignores, and the
// blend and alpha writes of a pass that writes no color. Keys that build equal pipelines become one.
PipelineKey canonical_key(PipelineKey key, const WarmDevice& device);

// Which of a pass's variants its draws can take.
struct DrawVariants {
    bool clipped = false;    // the guard band's corners (DrawItem::guard_band: courses)
    bool depth_bias = false; // the coplanar overlays (scene::kCoplanarOverlay)
};

// `pass` as View3D's plain draws can have it (PipelineKey::plain, fast_plain, fast_uvr, no_discard, alpha_coverage), with
// the variants asked for. The pass's own plain, fast and discard fields are not read.
void add_draw_variants(std::vector<PipelineKey>& keys, const PipelineKey& pass, const DrawVariants& variants, const WarmDevice& device);

// Every pipeline races and menus draw with, each once and canonical: the races' first, then those only the
// pictures over a transparent clear draw with (the menus' cars, a race's gap pop-ups and results bar).
std::vector<PipelineKey> warm_keys(const WarmDevice& device);

} // namespace gt3r::render
