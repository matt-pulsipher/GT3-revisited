#pragma once

// How a primitive's draw state is written into a glTF material and read back (gltf_export.cpp,
// gltf.cpp; docs/formats/gltf.md). Shared by the exporter and the loaders so the two stay in step.

#include "scene/model.h"

#include <cmath>

namespace gt3r::gltf_state {

// Every scene::PrimitiveFlags bit by the name the material's extras ("gt3r" -> "flags") list it under.
struct FlagName {
    u32 flag;
    const char* name;
};
inline constexpr FlagName kFlagNames[] = {
    {scene::kAlphaBlend, "alphaBlend"},
    {scene::kAdditive, "add"},
    {scene::kAlphaTest, "alphaTest"},
    {scene::kDoubleSided, "doubleSided"},
    {scene::kEnvironmentMap, "environmentMap"},
    {scene::kUnlit, "unlit"},
    {scene::kNoDepthWrite, "noDepthWrite"},
    {scene::kTintable, "paint"},
    {scene::kAlphaFailBlend, "blendBelowCutoff"},
    {scene::kMultiplyDest, "multiplyBehind"},
    {scene::kAlphaOnly, "frameAlphaOnly"},
    {scene::kKeepAlpha, "keepFrameAlpha"},
    {scene::kDestAlphaAdd, "addByFrameAlpha"},
    {scene::kVertexColor2x, "vertexColor2x"},
    {scene::kDepthOnly, "depthOnly"},
    {scene::kDestAlphaTest, "belowFrameAlpha"},
    {scene::kGlass, "glass"},
    {scene::kCoplanarOverlay, "overlay"},
    {scene::kClampU, "clampU"},
    {scene::kClampV, "clampV"},
};

// The blend bits glTF's alphaMode stands for: BLEND when any is set.
inline constexpr u32 kBlendFlags = scene::kAlphaBlend | scene::kAdditive;

// A texture drawn by kVertexColor2x primitives, whose vertex colours count 0x80 as 1.0, is written
// with its colours times this (as seen with a vertex colour of 0x80) when every texel fits.
inline constexpr float kTexelScale = 255.0f / 128.0f;

// Blinn-Phong exponent <-> glTF roughness: the GGX alpha (roughness squared) whose lobe matches the
// exponent's, exponent = 2 / alpha^2 - 2. Exponent 0 is roughness 1.
inline float roughness_of_shininess(float s) {
    if (!(s > 0)) return 1.0f;
    return float(std::pow(2.0 / (double(s) + 2.0), 0.25));
}
inline float shininess_of_roughness(float r) {
    if (!(r < 1)) return 0.0f;
    const double a = std::max(double(r) * double(r), 1e-4);
    return float(2.0 / (a * a) - 2.0);
}

} // namespace gt3r::gltf_state
