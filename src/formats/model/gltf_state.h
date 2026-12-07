#pragma once

// How a primitive's draw state is written into a glTF material and read back (gltf_export.cpp,
// gltf.cpp; docs/formats/gltf.md). Shared by the exporter and the loaders so the two stay in step.

#include "scene/model.h"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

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

// Base64 (RFC 4648, padded): data a 3D program keeps as text in custom properties (a color animation's texels).
inline std::string base64(const void* data, size_t size) {
    static const char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const u8* p = static_cast<const u8*>(data);
    std::string out;
    for (size_t i = 0; i < size; i += 3) {
        const u32 v = u32(p[i]) << 16 | (i + 1 < size ? u32(p[i + 1]) << 8 : 0) | (i + 2 < size ? u32(p[i + 2]) : 0);
        out += kDigits[(v >> 18) & 63];
        out += kDigits[(v >> 12) & 63];
        out += i + 1 < size ? kDigits[(v >> 6) & 63] : '=';
        out += i + 2 < size ? kDigits[v & 63] : '=';
    }
    return out;
}
// False for text that is not base64.
inline bool from_base64(const std::string& s, std::vector<u8>& out) {
    out.clear();
    u32 v = 0;
    int bits = 0;
    for (char c : s) {
        int d;
        if (c >= 'A' && c <= 'Z') d = c - 'A';
        else if (c >= 'a' && c <= 'z') d = c - 'a' + 26;
        else if (c >= '0' && c <= '9') d = c - '0' + 52;
        else if (c == '+') d = 62;
        else if (c == '/') d = 63;
        else if (c == '=') break;
        else return false;
        v = (v << 6) | u32(d), bits += 6;
        if (bits >= 8) bits -= 8, out.push_back(u8(v >> bits));
    }
    return true;
}

// The length of one cycle of a moving part's animator (gtm1::MovingParts::Animator), in seconds: a spin's full
// turn, a flip-book's run through its chunks, a wave's phase from 0 to 1; 0 when it does not cycle.
inline float animator_period(u16 type, float speed, u16 first, u16 end) {
    const float s = std::fabs(speed);
    if (!(s > 0)) return 0;
    if (type >= 1 && type <= 4) return 360.0f / s;
    if (type == 5) return end > first ? float(end - first) / s : 0.0f;
    if (type == 7) return 1.0f / s;
    return 0;
}

// A file's moving parts are one glTF animation (a 3D program such as Blender plays one at a time), as long as
// the longest cycle of its animators, at most this; each part's keys repeat their own cycle until its end. One
// read back lasting otherwise scales every animator's speed (the animation made faster or slower).
inline constexpr float kMaxAnimationSeconds = 60.0f;

} // namespace gt3r::gltf_state
