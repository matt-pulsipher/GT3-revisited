#pragma once

// What differs between two scene models, field by field (tests that read a model back, or rebuild it from a file
// written again). Empty: nothing.

#include "scene/model.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace gt3r::test {

inline bool same(const float* a, const float* b, int n) { return std::memcmp(a, b, sizeof(float) * size_t(n)) == 0; }

// What differs between two primitives' draw state (empty: nothing).
inline std::string state_diff(const scene::Primitive& a, const scene::Primitive& b) {
    std::string d;
    if (a.flags != b.flags) d += " flags";
    if (a.alpha_ref != b.alpha_ref) d += " alpha_ref";
    const scene::Material &x = a.material, &y = b.material;
    if (x.valid != y.valid) d += " material.valid";
    if (x.valid && y.valid &&
        (!same(x.ambient, y.ambient, 3) || !same(x.diffuse, y.diffuse, 3) || !same(x.specular, y.specular, 3) ||
         !same(x.emission, y.emission, 3) || !same(x.lamp_emission, y.lamp_emission, 3) || x.shininess != y.shininess ||
         x.scale != y.scale || x.specular_local != y.specular_local))
        d += " material";
    if (a.env_rows != b.env_rows || !same(a.env_c0, b.env_c0, 3) || !same(a.env_c1, b.env_c1, 3) || a.env_kind != b.env_kind ||
        a.env_point != b.env_point || !same(a.env_point_pos, b.env_point_pos, 3) || !same(a.env_alpha, b.env_alpha, 2))
        d += " environment";
    if (a.under_ref != b.under_ref || a.under_alpha != b.under_alpha) d += " under";
    if (!same(a.uv_region, b.uv_region, 4)) d += " uv_region";
    if (a.fog_own != b.fog_own || (a.fog_own && !same(a.fog_rgb, b.fog_rgb, 3))) d += " fog";
    return d;
}

// What differs between a model and the one read back from its export (empty: nothing). The meshes compared are
// the source's meshes with vertices and a primitive of a triangle or more, and in each every such primitive.
inline std::string model_diff(const scene::Model& a, const scene::Model& b) {
    char buf[256];
    if (a.textures.size() != b.textures.size()) {
        std::snprintf(buf, sizeof buf, "textures %zu / %zu", a.textures.size(), b.textures.size());
        return buf;
    }
    for (size_t i = 0; i < a.textures.size(); ++i) {
        const scene::Texture &x = a.textures[i], &y = b.textures[i];
        const bool empty = x.width == 0 || x.height == 0 || x.rgba.size() < size_t(x.width) * x.height;
        if (x.name != y.name || x.clamp_u != y.clamp_u || x.clamp_v != y.clamp_v || x.nearest != y.nearest || x.no_mips != y.no_mips ||
            x.coverage_ref != y.coverage_ref ||
            (!empty && (x.width != y.width || x.height != y.height || !(x.rgba == y.rgba)))) {
            std::snprintf(buf, sizeof buf, "texture %zu (%s)", i, x.name.c_str());
            return buf;
        }
    }
    std::vector<const scene::Mesh*> meshes;
    for (const scene::Mesh& m : a.meshes) {
        bool any = false;
        for (const scene::Primitive& p : m.primitives) any |= p.index_count >= 3;
        if (any && !m.vertices.empty()) meshes.push_back(&m);
    }
    if (meshes.size() != b.meshes.size()) {
        std::snprintf(buf, sizeof buf, "meshes %zu / %zu", meshes.size(), b.meshes.size());
        return buf;
    }
    for (size_t i = 0; i < meshes.size(); ++i) {
        const scene::Mesh &x = *meshes[i], &y = b.meshes[i];
        std::string where = "mesh " + std::to_string(i) + " (" + x.name + ")";
        if (x.name != y.name || x.lod != y.lod || x.node != y.node || x.transform != y.transform) return where + " header";
        if (x.vertices.size() != y.vertices.size()) return where + " vertex count";
        for (size_t k = 0; k < x.vertices.size(); ++k) {
            const scene::Vertex &u = x.vertices[k], &v = y.vertices[k];
            if (!same(u.pos, v.pos, 3) || !same(u.uv, v.uv, 2) || u.color != v.color) return where + " vertex " + std::to_string(k);
            if (!same(u.normal, v.normal, 3)) return where + " normal " + std::to_string(k);
        }
        std::vector<const scene::Primitive*> prims;
        for (const scene::Primitive& p : x.primitives)
            if (p.index_count >= 3) prims.push_back(&p);
        if (prims.size() != y.primitives.size()) return where + " primitive count";
        for (size_t k = 0; k < prims.size(); ++k) {
            const scene::Primitive &p = *prims[k], &q = y.primitives[k];
            const std::string pw = where + " primitive " + std::to_string(k);
            if (p.index_count != q.index_count || p.texture != q.texture) return pw + " texture / count";
            if (!std::equal(x.indices.begin() + p.first_index, x.indices.begin() + p.first_index + p.index_count,
                            y.indices.begin() + q.first_index))
                return pw + " indices";
            if (const std::string d = state_diff(p, q); !d.empty()) return pw + ":" + d;
        }
    }
    return {};
}

} // namespace gt3r::test
