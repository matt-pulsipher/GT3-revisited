#include "render/gpu_model.h"

#include "base/log.h"
#include "base/texel_hash.h"
#include "render/deferred_uploads.h"
#include "render/rt_bvh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <span>

namespace gt3r::render {

ModelStats model_stats(const scene::Model& model, int lod) {
    ModelStats s;
    s.textures = model.textures.size();
    for (const scene::Mesh& m : model.meshes) {
        s.max_lod = std::max(s.max_lod, m.lod);
        if (lod >= 0 && m.lod != lod) continue;
        ++s.meshes;
        s.vertices += m.vertices.size();
        s.primitives += m.primitives.size();
        for (const scene::Primitive& p : m.primitives) s.triangles += p.index_count / 3;
    }
    return s;
}

namespace {

// Meshes -> one vertex and one index list, per-mesh draw info; `lines`: wireframe edge lists.
void assemble(std::span<const scene::Mesh> meshes, size_t texture_count, bool lines,
              std::vector<scene::Vertex>& vertices, std::vector<u32>& indices, std::vector<GpuModel::MeshInfo>& out) {
    size_t total_verts = 0, total_idx = 0;
    for (const scene::Mesh& m : meshes) total_verts += m.vertices.size(), total_idx += m.indices.size();
    vertices.reserve(vertices.size() + total_verts);
    indices.reserve(indices.size() + (lines ? total_idx * 2 : total_idx));
    out.reserve(out.size() + meshes.size());
    for (const scene::Mesh& m : meshes) {
        GpuModel::MeshInfo info;
        info.transform = Mat4::from(m.transform);
        info.lod = m.lod;
        info.node = m.node;
        info.vertex_offset = s32(vertices.size());
        info.index_offset = u32(indices.size());
        vertices.insert(vertices.end(), m.vertices.begin(), m.vertices.end());
        if (!m.vertices.empty()) {
            float lo[3], hi[3];
            for (int k = 0; k < 3; ++k) lo[k] = hi[k] = m.vertices[0].pos[k];
            for (const scene::Vertex& v : m.vertices)
                for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], v.pos[k]), hi[k] = std::max(hi[k], v.pos[k]);
            info.center = {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f};
            float r2 = 0;
            for (const scene::Vertex& v : m.vertices) {
                Vec3 d = Vec3{v.pos[0], v.pos[1], v.pos[2]} - info.center;
                r2 = std::max(r2, dot(d, d));
            }
            info.radius = std::sqrt(r2);
        }
        u32 nv = u32(m.vertices.size());
        // Drop out-of-range indices instead of letting the GPU read garbage.
        for (const scene::Primitive& p : m.primitives) {
            scene::Primitive q = p;
            q.first_index = u32(indices.size()) - info.index_offset;
            u32 end = std::min<u32>(p.first_index + p.index_count, u32(m.indices.size()));
            u32 tri_end = p.first_index + (end > p.first_index ? (end - p.first_index) / 3 * 3 : 0);
            for (u32 i = p.first_index; i < tri_end; i += 3) {
                u32 a = m.indices[i], b = m.indices[i + 1], c = m.indices[i + 2];
                if (a >= nv || b >= nv || c >= nv) continue;
                indices.insert(indices.end(), {a, b, c});
            }
            q.index_count = u32(indices.size()) - info.index_offset - q.first_index;
            if (q.texture >= int(texture_count)) q.texture = -1;
            if (!q.index_count) continue;
            info.primitives.push_back(q);
            // Its sphere: the box centre, the farthest vertex.
            const u32* idx = indices.data() + info.index_offset + q.first_index;
            float lo[3], hi[3];
            for (int k = 0; k < 3; ++k) lo[k] = hi[k] = m.vertices[idx[0]].pos[k];
            for (u32 i = 0; i < q.index_count; ++i)
                for (int k = 0; k < 3; ++k)
                    lo[k] = std::min(lo[k], m.vertices[idx[i]].pos[k]), hi[k] = std::max(hi[k], m.vertices[idx[i]].pos[k]);
            GpuModel::MeshInfo::Sphere sp;
            sp.center = {(lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f};
            sp.half = {(hi[0] - lo[0]) * 0.5f, (hi[1] - lo[1]) * 0.5f, (hi[2] - lo[2]) * 0.5f};
            float r2 = 0;
            u8 min_a = 255;
            for (u32 i = 0; i < q.index_count; ++i) {
                const scene::Vertex& vtx = m.vertices[idx[i]];
                const Vec3 d = Vec3{vtx.pos[0], vtx.pos[1], vtx.pos[2]} - sp.center;
                r2 = std::max(r2, dot(d, d));
                min_a = std::min(min_a, u8(vtx.color >> 24));
            }
            sp.radius = std::sqrt(r2);
            info.primitive_spheres.push_back(sp);
            info.primitive_min_alpha.push_back(min_a);
        }
        // Unique edges for the wireframe view.
        info.line_first = u32(indices.size()) - info.index_offset;
        if (lines) {
            // The mesh's edges, each once, in the order the triangles first name them, through an open-addressing
            // table (an unordered_set allocated a node per edge). A mesh has no more edges than indices, so the
            // table, at least 1.5 slots per index, is never more than two thirds full.
            const size_t index_count = indices.size() - info.index_offset;
            int bits = 4;
            while ((size_t(1) << bits) < index_count + index_count / 2 + 16) ++bits;
            std::vector<u64> table(size_t(1) << bits, ~u64(0)); // ~0: empty (no edge joins vertex 0xFFFFFFFF to itself)
            const size_t mask = table.size() - 1;
            for (size_t i = info.index_offset; i < info.index_offset + index_count; i += 3)
                for (int e = 0; e < 3; ++e) {
                    u32 a = indices[i + e], b = indices[i + (e + 1) % 3];
                    if (a > b) std::swap(a, b);
                    const u64 key = (u64(a) << 32) | b;
                    size_t h = size_t((key * 0x9E3779B97F4A7C15ull) >> (64 - bits));
                    while (table[h] != ~u64(0) && table[h] != key) h = (h + 1) & mask;
                    if (table[h] == key) continue;
                    table[h] = key;
                    indices.insert(indices.end(), {a, b});
                }
        }
        info.line_count = u32(indices.size()) - info.index_offset - info.line_first;
        out.push_back(std::move(info));
    }
}

// `with` in place of the `count` elements of `v` from `at`.
template <class T>
void splice(std::vector<T>& v, size_t at, size_t count, const std::vector<T>& with) {
    const size_t same = std::min(count, with.size());
    std::copy_n(with.begin(), same, v.begin() + std::ptrdiff_t(at));
    const auto rest = v.begin() + std::ptrdiff_t(at + same);
    if (same < count) v.erase(rest, rest + std::ptrdiff_t(count - same));
    else v.insert(rest, with.begin() + std::ptrdiff_t(same), with.end());
}

// Makes `buffer` hold at least `size` bytes, creating it or replacing it with one twice the size
// (contents lost). True when it is now a new buffer.
bool ensure_buffer(SDL_GPUDevice* device, SDL_GPUBufferUsageFlags usage, SDL_GPUBuffer*& buffer, u32& capacity,
                   u32 size, bool& ok) {
    ok = true;
    if (buffer && capacity >= size) return false;
    if (buffer) SDL_ReleaseGPUBuffer(device, buffer);
    SDL_GPUBufferCreateInfo bi{};
    bi.usage = usage;
    bi.size = std::max(size, capacity * 2);
    buffer = SDL_CreateGPUBuffer(device, &bi);
    capacity = buffer ? bi.size : 0;
    ok = buffer != nullptr;
    return true;
}

// The least alpha byte of a run of texels, all of them read (without a way out in the middle the compiler reads several at
// a time). Alpha is a texel's top byte, so the least texel has the least alpha.
u8 run_min_alpha(const u32* rgba, size_t count) {
    u32 least = ~u32(0);
    for (size_t i = 0; i < count; ++i) least = std::min(least, rgba[i]);
    return u8(least >> 24);
}

u8 texture_min_alpha(const u32* rgba, size_t count) {
    constexpr size_t kRun = 256;
    u8 m = 255;
    for (size_t i = 0; i < count && m > 0; i += kRun) m = std::min(m, run_min_alpha(rgba + i, std::min(kRun, count - i)));
    return m;
}

// The least alpha in the texture's region `uvr`. `whole`: the whole texture's, which ends the search where it is met.
u8 texture_region_min_alpha(const scene::Texture& t, const float uvr[4], u8 whole) {
    const int w = int(t.width), h = int(t.height);
    if (w <= 0 || h <= 0 || t.rgba.size() < size_t(w) * size_t(h)) return 255;
    const bool has_u = uvr[2] > uvr[0], has_v = uvr[3] > uvr[1];
    const int x0 = has_u ? std::clamp(int(std::floor(uvr[0] * float(w))), 0, w - 1) : 0;
    const int x1 = has_u ? std::clamp(int(std::ceil(uvr[2] * float(w))), x0 + 1, w) : w;
    const int y0 = has_v ? std::clamp(int(std::floor(uvr[1] * float(h))), 0, h - 1) : 0;
    const int y1 = has_v ? std::clamp(int(std::ceil(uvr[3] * float(h))), y0 + 1, h) : h;
    u8 m = 255;
    for (int y = y0; y < y1 && m > whole; ++y)
        m = std::min(m, run_min_alpha(t.rgba.data() + size_t(y) * size_t(w) + size_t(x0), size_t(x1 - x0)));
    return m;
}

// Whether a model's indices can be u16: each mesh's own fit (65535 vertices or fewer).
bool fits_u16(const std::vector<scene::Mesh>& meshes, const std::vector<u32>& indices) {
    bool fits16 = !indices.empty();
    for (const scene::Mesh& m : meshes)
        if (m.vertices.size() > 65535) fits16 = false;
    return fits16;
}

// out[j] = in[j] plus its mesh's vertex offset, over each mesh's index range (`out` may be `in`).
template <class T>
void bake_indices(const std::vector<GpuModel::MeshInfo>& meshes, const std::vector<u32>& in, std::vector<T>& out) {
    for (size_t mi = 0; mi < meshes.size(); ++mi) {
        const u32 start = meshes[mi].index_offset;
        const u32 end = mi + 1 < meshes.size() ? meshes[mi + 1].index_offset : u32(in.size());
        const u32 vo = u32(meshes[mi].vertex_offset);
        for (u32 j = start; j < end; ++j) out[j] = T(in[j] + vo);
    }
}

void compute_primitive_tex_min_alphas(std::vector<GpuModel::MeshInfo>& meshes, const std::vector<scene::Texture>& textures) {
    std::vector<u8> whole(textures.size(), 255);
    for (size_t k = 0; k < textures.size(); ++k) {
        const scene::Texture& t = textures[k];
        if (t.width && t.height && t.rgba.size() >= size_t(t.width) * t.height)
            whole[k] = texture_min_alpha(t.rgba.data(), size_t(t.width) * t.height);
    }
    for (GpuModel::MeshInfo& m : meshes) {
        m.primitive_tex_min_alpha.resize(m.primitives.size(), 255);
        for (size_t pi = 0; pi < m.primitives.size(); ++pi) {
            const scene::Primitive& p = m.primitives[pi];
            if (p.texture < 0 || size_t(p.texture) >= textures.size()) continue;
            if (whole[size_t(p.texture)] == 255) continue;
            if (p.uv_region[2] > p.uv_region[0] || p.uv_region[3] > p.uv_region[1])
                m.primitive_tex_min_alpha[pi] =
                    texture_region_min_alpha(textures[size_t(p.texture)], p.uv_region, whole[size_t(p.texture)]);
            else
                m.primitive_tex_min_alpha[pi] = whole[size_t(p.texture)];
        }
    }
}

// The model's ray tracing tree, queued for the worker, with ray tracing chosen; null when there is nothing to trace.
std::shared_ptr<RtBlasBuild> start_rt_build(const GpuContext& ctx, const scene::Model& model) {
    if (!ctx.ray_tracing() || !ctx.cinema_supported()) return nullptr;
    std::unique_ptr<RtModelSource> source = build_rt_source(model);
    if (!source || source->tris.empty()) return nullptr;
    auto build = std::make_shared<RtBlasBuild>();
    build->source = std::move(source);
    build_rt_blas_async(build);
    return build;
}

} // namespace

GpuModel::GpuModel(GpuContext& ctx, const scene::Model& model, bool keep_geometry, bool wireframe)
    : ctx_(&ctx), device_(ctx.device()), keep_(keep_geometry) {
    std::vector<scene::Vertex> vertices;
    std::vector<u32> indices;
    assemble(model.meshes, model.textures.size(), wireframe, vertices, indices, meshes_);
    compute_primitive_tex_min_alphas(meshes_, model.textures);
    index_nodes();
    vertex_count_ = vertices.size();
    index16_ = fits_u16(model.meshes, indices);
    for (const scene::Texture& t : model.textures) {
        TextureInfo ti;
        ti.clamp_u = t.clamp_u;
        ti.clamp_v = t.clamp_v;
        ti.no_mips = t.no_mips;
        textures_.push_back(ti);
    }
    rt_build_ = start_rt_build(ctx, model);
    if (DeferredUploads* d = DeferredUploads::current()) { // (uploaded later, by run() on the GPU's thread)
        if (keep_) geometry_ = {vertices, indices}, geometry_.fill_positions();
        pending_ = std::make_shared<char>();
        d->add([this, alive = std::weak_ptr<char>(pending_), v = std::move(vertices), i = std::move(indices),
                t = model.textures] {
            if (alive.expired()) return; // (the model is gone)
            pending_.reset();
            upload(v, i, t);
        });
        return;
    }
    upload(vertices, indices, model.textures);
    if (keep_) geometry_ = {std::move(vertices), std::move(indices)}, geometry_.fill_positions();
}

GpuModel::Prepared GpuModel::prepare(const GpuContext& ctx, const scene::Model& model, bool wireframe) {
    Prepared p = prepare(ctx.compressed_format(), model, wireframe);
    p.rt_build = start_rt_build(ctx, model);
    return p;
}

GpuModel::Prepared GpuModel::prepare(BlockFormat format, const scene::Model& model, bool wireframe) {
    Prepared p;
    assemble(model.meshes, model.textures.size(), wireframe, p.vertices, p.indices, p.meshes);
    compute_primitive_tex_min_alphas(p.meshes, model.textures);
    p.index16 = fits_u16(model.meshes, p.indices);
    if (p.index16) {
        p.indices16.resize(p.indices.size());
        if (p.vertices.size() <= 65535) {
            bake_indices(p.meshes, p.indices, p.indices16);
        } else {
            for (size_t i = 0; i < p.indices.size(); ++i) p.indices16[i] = u16(p.indices[i]);
        }
        p.indices = {};
    } else if (!p.indices.empty()) {
        bake_indices(p.meshes, p.indices, p.indices);
    }
    p.textures = model.textures;
    p.levels.resize(model.textures.size());
    p.min_alphas.assign(model.textures.size(), 255);
    for (size_t k = 0; k < model.textures.size(); ++k) {
        const scene::Texture& t = model.textures[k];
        if (!t.width || !t.height || t.rgba.size() < size_t(t.width) * t.height) continue;
        const size_t n = size_t(t.width) * t.height;
        p.min_alphas[k] = texture_min_alpha(t.rgba.data(), n);
        const std::array<u64, 2> hash = t.rgba.size() == n ? t.rgba.hash() : texel_hash(t.rgba.data(), n);
        p.levels[k] = prepare_texture(format, t.width, t.height, t.rgba.data(), hash, !t.no_mips && !t.nearest, t.coverage_ref);
    }
    return p;
}

constexpr size_t kStepCopyBytes = 256 * 1024;

struct GpuModel::Steps {
    Prepared p;
    Uploader up;
    bool buffers = false; // sent
    size_t next = 0;      // the next texture
};

GpuModel::GpuModel(GpuContext& ctx, Prepared p, bool in_steps) : ctx_(&ctx), device_(ctx.device()) {
    meshes_ = std::move(p.meshes);
    rt_build_ = std::move(p.rt_build);
    index_nodes();
    vertex_count_ = p.vertices.size();
    index16_ = p.index16;
    index_baked_ = (!p.index16 && !p.indices.empty()) || (p.index16 && !p.indices16.empty() && p.vertices.size() <= 65535);
    for (size_t k = 0; k < p.textures.size(); ++k) {
        const scene::Texture& t = p.textures[k];
        TextureInfo ti;
        ti.clamp_u = t.clamp_u;
        ti.clamp_v = t.clamp_v;
        ti.no_mips = t.no_mips;
        ti.coverage_ref = t.coverage_ref;
        ti.min_alpha = k < p.min_alphas.size() ? p.min_alphas[k] : u8(0);
        textures_.push_back(ti);
    }
    steps_ = std::make_unique<Steps>(Steps{std::move(p), Uploader(device_, ctx_->compressed_format())});
    if (!in_steps)
        while (!step()) {
        }
}

bool GpuModel::step() {
    if (!steps_) return true;
    Steps& s = *steps_;
    Prepared& p = s.p;
    if (!s.buffers) {
        s.buffers = true;
        if (!p.vertices.empty() && (p.index16 ? !p.indices16.empty() : !p.indices.empty())) {
            vertices_ = s.up.buffer(SDL_GPU_BUFFERUSAGE_VERTEX, p.vertices.data(), u32(p.vertices.size() * sizeof(scene::Vertex)));
            indices_ = p.index16 ? s.up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, p.indices16.data(), u32(p.indices16.size() * sizeof(u16)))
                                 : s.up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, p.indices.data(), u32(p.indices.size() * sizeof(u32)));
        }
        return false;
    }
    if (s.next < p.textures.size()) {
        const size_t k = s.next++;
        const scene::Texture& t = p.textures[k]; // (const: its texels read where they are)
        TextureInfo& ti = textures_[k];
        if (k < p.levels.size() && p.levels[k].width) {
            ti.texture = ctx_->acquire_prepared(s.up, p.levels[k], t.rgba.data(), !t.no_mips && !t.nearest, &ti.compressed);
            ti.width = t.width, ti.height = t.height;
        }
        if (!ti.texture) LOG_WARN("Texture '%s' (%ux%u) not uploaded", t.name.c_str(), t.width, t.height);
        // The copies sent a quarter MB at a time (a model's at once was several MB, some ms to stage and submit; a submit
        // a texture, a millisecond or so each on a phone).
        if (s.up.staged_bytes() >= kStepCopyBytes && !s.up.submit()) LOG_WARN("Model upload failed: %s", SDL_GetError());
        return false;
    }
    if (!s.up.submit()) LOG_WARN("Model upload failed: %s", SDL_GetError());
    steps_.reset();
    return true;
}

void GpuModel::flush() {
    if (steps_ && steps_->up.staged_bytes() && !steps_->up.submit()) LOG_WARN("Model upload failed: %s", SDL_GetError());
}

void GpuModel::upload(const std::vector<scene::Vertex>& vertices, const std::vector<u32>& indices,
                      const std::vector<scene::Texture>& textures) {
    Uploader up(device_, ctx_->compressed_format());
    if (!vertices.empty() && !indices.empty()) {
        vertices_ = up.buffer(SDL_GPU_BUFFERUSAGE_VERTEX, vertices.data(), u32(vertices.size() * sizeof(scene::Vertex)));
        if (index16_) {
            std::vector<u16> idx16(indices.size());
            if (vertices.size() <= 65535) {
                bake_indices(meshes_, indices, idx16);
                indices_ = up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, idx16.data(), u32(idx16.size() * sizeof(u16)));
                index_baked_ = indices_ != nullptr;
            } else {
                for (size_t i = 0; i < indices.size(); ++i) idx16[i] = u16(indices[i]);
                indices_ = up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, idx16.data(), u32(idx16.size() * sizeof(u16)));
            }
        } else {
            std::vector<u32> baked(indices);
            bake_indices(meshes_, baked, baked);
            indices_ = up.buffer(SDL_GPU_BUFFERUSAGE_INDEX, baked.data(), u32(baked.size() * sizeof(u32)));
            index_baked_ = indices_ != nullptr;
        }
    }
    for (size_t k = 0; k < textures.size(); ++k) {
        const scene::Texture& t = textures[k];
        if (t.width && t.height && t.rgba.size() >= size_t(t.width) * t.height) {
            const size_t n = size_t(t.width) * t.height;
            textures_[k].min_alpha = texture_min_alpha(t.rgba.data(), n);
            // (texels that are exactly the picture: their hash, made once for every model sharing them)
            const std::array<u64, 2> hash = t.rgba.size() == n ? t.rgba.hash()
                                                               : texel_hash(t.rgba.data(), n);
            const bool want_compress = !t.no_mips && !t.nearest;
            textures_[k].texture = ctx_->acquire_texture(up, t.width, t.height, t.rgba.data(), &hash, want_compress,
                                                         &textures_[k].compressed, t.coverage_ref);
            textures_[k].width = t.width, textures_[k].height = t.height;
        }
        if (!textures_[k].texture) LOG_WARN("Texture '%s' (%ux%u) not uploaded", t.name.c_str(), t.width, t.height);
    }
    if (!up.submit()) LOG_WARN("Model upload failed: %s", SDL_GetError());
}

// Each upload goes through staging_ (grown when too small), at 16-byte aligned offsets, into its
// buffer at `offset` (with cycling when requested so frames still drawing keep the old contents).
bool GpuModel::stage(const Upload* uploads, int count) {
    auto aligned = [](u32 v) { return (v + 15u) & ~15u; };
    u32 total = 0;
    for (int i = 0; i < count; ++i) total += aligned(uploads[i].size);
    if (total == 0) return true;
    if (!staging_ || staging_capacity_ < total) {
        if (staging_) SDL_ReleaseGPUTransferBuffer(device_, staging_);
        SDL_GPUTransferBufferCreateInfo ti{};
        ti.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
        ti.size = std::max(total, staging_capacity_ * 2);
        staging_ = SDL_CreateGPUTransferBuffer(device_, &ti);
        staging_capacity_ = staging_ ? ti.size : 0;
        if (!staging_) return false;
    }
    auto* p = static_cast<u8*>(SDL_MapGPUTransferBuffer(device_, staging_, true));
    if (!p) return false;
    for (int i = 0, at = 0; i < count; at += int(aligned(uploads[i].size)), ++i)
        std::memcpy(p + at, uploads[i].data, uploads[i].size);
    SDL_UnmapGPUTransferBuffer(device_, staging_);
    SDL_GPUCopyPass* const gathered = ctx_->upload_pass();
    SDL_GPUCommandBuffer* cmd = gathered ? nullptr : SDL_AcquireGPUCommandBuffer(device_);
    if (!gathered && !cmd) return false;
    SDL_GPUCopyPass* cp = gathered ? gathered : SDL_BeginGPUCopyPass(cmd);
    for (int i = 0, at = 0; i < count; at += int(aligned(uploads[i].size)), ++i) {
        if (!uploads[i].size) continue;
        SDL_GPUTransferBufferLocation src{staging_, u32(at)};
        SDL_GPUBufferRegion dst{uploads[i].buffer, uploads[i].offset, uploads[i].size};
        SDL_UploadToGPUBuffer(cp, &src, &dst, uploads[i].cycle);
    }
    if (gathered) return true;
    SDL_EndGPUCopyPass(cp);
    if (!SDL_SubmitGPUCommandBuffer(cmd)) return false;
    note_gpu_submits(device_, 1); // staging_ is this model's own: no new transfer buffer
    return true;
}

void GpuModel::Geometry::fill_positions() {
    const size_t n = vertices.size();
    positions.resize(3 * n);
    float* x = positions.data();
    for (size_t i = 0; i < n; ++i) {
        const float* q = vertices[i].pos;
        x[i] = q[0], x[n + i] = q[1], x[2 * n + i] = q[2];
    }
}

bool GpuModel::same_update(const std::vector<scene::Vertex>& vertices, const std::vector<u32>* indices,
                           const std::vector<MeshInfo>* before) {
    scratch_current_ = false; // (update_geometry(MeshUpdate) sets it again after its own)
    if (ctx_->scene_still()) {
        std::array<u64, 2> now = content_hash(vertices.data(), vertices.size() * sizeof(scene::Vertex));
        if (indices) {
            const std::array<u64, 2> i = content_hash(indices->data(), indices->size() * sizeof(u32));
            now = content_hash(std::array{now, i}.data(), 2 * sizeof now);
        }
        const bool same = updated_ == now && (!before || *before == meshes_);
        updated_ = now;
        if (same) return true;
    } else {
        updated_.reset();
    }
    note_gpu_change();
    return false;
}

bool GpuModel::update_vertices(const std::vector<scene::Vertex>& all) {
    if (!vertices_ || all.size() != vertex_count_) return false;
    if (same_update(all)) return true;
    const Upload u{vertices_, all.data(), u32(all.size() * sizeof(scene::Vertex))};
    if (keep_) geometry_.vertices = all, geometry_.fill_positions();
    const bool ok = stage(&u, 1);
    if (!ok) updated_.reset();
    return ok;
}

bool GpuModel::same_range_update(const VertexRange* ranges, size_t range_count) {
    scratch_current_ = false;
    if (ctx_->scene_still()) {
        struct RangeDigest {
            u32 first;
            u32 count;
            std::array<u64, 2> hash;
        };
        static_assert(sizeof(RangeDigest) == 24);
        RangeDigest stack[16];
        std::vector<RangeDigest> heap;
        RangeDigest* digests = range_count <= 16 ? stack : (heap.resize(range_count), heap.data());
        for (size_t i = 0; i < range_count; ++i) {
            digests[i].first = ranges[i].first_vertex;
            digests[i].count = ranges[i].count;
            digests[i].hash = content_hash(ranges[i].data, size_t(ranges[i].count) * sizeof(scene::Vertex));
        }
        const std::array<u64, 2> body = content_hash(digests, range_count * sizeof(RangeDigest));
        const u64 tagged[4] = {0x52414E4745533031ull, u64(range_count), body[0], body[1]};
        const std::array<u64, 2> now = content_hash(tagged, sizeof(tagged));
        const bool same = updated_ == now;
        updated_ = now;
        if (same) return true;
    } else {
        updated_.reset();
    }
    note_gpu_change();
    return false;
}

bool GpuModel::update_vertex_ranges(const VertexRange* ranges, size_t range_count, bool discard_rest) {
    if (!vertices_ || (range_count > 0 && !ranges)) return false;
    if (range_count == 0) return true;
    for (size_t i = 0; i < range_count; ++i) {
        const VertexRange& r = ranges[i];
        if (!r.data || r.count == 0 || r.first_vertex > vertex_count_ || r.count > vertex_count_ - r.first_vertex)
            return false;
    }
    if (same_range_update(ranges, range_count)) return true;
    if (keep_ && geometry_.vertices.size() >= vertex_count_) {
        const size_t n = geometry_.vertices.size();
        const bool has_pos = geometry_.positions.size() == 3 * n;
        for (size_t i = 0; i < range_count; ++i) {
            const VertexRange& r = ranges[i];
            std::memcpy(geometry_.vertices.data() + r.first_vertex, r.data, size_t(r.count) * sizeof(scene::Vertex));
            if (has_pos) {
                float* x = geometry_.positions.data();
                for (u32 j = 0; j < r.count; ++j) {
                    const size_t idx = size_t(r.first_vertex) + j;
                    x[idx] = r.data[j].pos[0], x[n + idx] = r.data[j].pos[1], x[2 * n + idx] = r.data[j].pos[2];
                }
            }
        }
        if (!has_pos) geometry_.fill_positions();
    }
    Upload stack[16];
    std::vector<Upload> heap;
    Upload* uploads = range_count <= 16 ? stack : (heap.resize(range_count), heap.data());
    const bool full_cover = (range_count == 1 && ranges[0].first_vertex == 0 && ranges[0].count == vertex_count_);
    for (size_t i = 0; i < range_count; ++i) {
        const VertexRange& r = ranges[i];
        // Cycle only on the first upload when replacing all drawn data: subsequent uploads in the
        // same copy pass must target the freshly cycled buffer rather than cycling it again.
        const bool cycle = (i == 0) && (discard_rest || full_cover);
        uploads[i] = Upload{vertices_, r.data, u32(r.count * sizeof(scene::Vertex)),
                            u32(r.first_vertex * sizeof(scene::Vertex)), cycle};
    }
    const bool ok = stage(uploads, int(range_count));
    if (!ok) updated_.reset();
    return ok;
}

bool GpuModel::update_vertex_range(const scene::Vertex* data, u32 first_vertex, u32 count, bool discard_rest) {
    const VertexRange r{data, first_vertex, count};
    return update_vertex_ranges(&r, 1, discard_rest);
}

void GpuModel::set_primitive_range(size_t mesh_index, size_t prim_index, u32 first_index, u32 index_count) {
    if (mesh_index >= meshes_.size() || prim_index >= meshes_[mesh_index].primitives.size()) return;
    scene::Primitive& p = meshes_[mesh_index].primitives[prim_index];
    if (p.first_index == first_index && p.index_count == index_count) return;
    updated_.reset();
    note_gpu_change();
    scratch_current_ = false;
    p.first_index = first_index;
    p.index_count = index_count;
}

void GpuModel::set_primitive_index_count(size_t mesh_index, size_t prim_index, u32 index_count) {
    if (mesh_index >= meshes_.size() || prim_index >= meshes_[mesh_index].primitives.size()) return;
    set_primitive_range(mesh_index, prim_index, meshes_[mesh_index].primitives[prim_index].first_index, index_count);
}

void GpuModel::set_mesh_bounds(size_t mesh_index, const Vec3& center, float radius, bool clear_primitive_spheres) {
    if (mesh_index >= meshes_.size()) return;
    MeshInfo& m = meshes_[mesh_index];
    const bool clearing = clear_primitive_spheres && !m.primitive_spheres.empty();
    if (m.center.x == center.x && m.center.y == center.y && m.center.z == center.z &&
        m.radius == radius && !clearing)
        return;
    updated_.reset();
    note_gpu_change();
    scratch_current_ = false;
    m.center = center;
    m.radius = radius;
    if (clearing) m.primitive_spheres.clear();
}

bool GpuModel::update_textures(const std::vector<TextureUpdate>& updates) {
    bool ok = true;
    Uploader up(*ctx_);
    for (const TextureUpdate& u : updates) {
        TextureInfo* t = u.index < textures_.size() ? &textures_[u.index] : nullptr;
        if (!t || !t->texture || !u.rgba || u.rgba->size() != size_t(t->width) * t->height) {
            ok = false;
            continue;
        }
        if (!t->compressed && ctx_->take_texture(t->texture)) {
            up.update_rgba(t->texture, t->width, t->height, u.rgba->data(), true, true, t->coverage_ref);
        } else if (SDL_GPUTexture* own = up.texture_rgba(t->width, t->height, u.rgba->data(), true, false, nullptr, t->coverage_ref)) {
            ctx_->release_texture(t->texture); // other models keep drawing the shared texels
            t->texture = own;
            t->compressed = false;
        } else {
            ok = false;
            continue;
        }
        t->min_alpha = texture_min_alpha(u.rgba->data(), u.rgba->size());
        t->dynamic = true;
    }
    return up.submit() && ok;
}

void GpuModel::index_texture(size_t index, std::vector<u8> texels) {
    if (index >= textures_.size()) return; // (its size is checked when it is uploaded: DeferredUploads may not have made it yet)
    if (indexed_.size() < textures_.size()) indexed_.resize(textures_.size());
    auto t = std::make_unique<IndexedTexture>();
    for (u8 i : texels) t->used[i] = true;
    t->texels = std::move(texels);
    indexed_[index] = std::move(t);
}

std::vector<u32> GpuModel::IndexedTexture::rgba() const {
    std::vector<u32> out(texels.size());
    for (size_t i = 0; i < texels.size(); ++i) out[i] = colors[texels[i]];
    return out;
}

bool GpuModel::update_palettes(const std::vector<PaletteUpdate>& updates) {
#if GT3R_XR
    // (A headset's device has no window, and SDL's Vulkan backend may then move textures in memory at any submit: none in
    // the middle of its frames.)
    const bool all_now = ctx_->xr();
#else
    constexpr bool all_now = false;
#endif
    bool ok = true;
    std::vector<std::vector<u32>> rgba;
    std::vector<TextureUpdate> now;
    rgba.reserve(updates.size()); // (`now` points into it)
    for (const PaletteUpdate& u : updates) {
        IndexedTexture* t = u.index < indexed_.size() ? indexed_[u.index].get() : nullptr;
        if (!t) {
            ok = false;
            continue;
        }
        std::copy(std::begin(u.colors), std::end(u.colors), t->colors);
        TextureInfo& info = textures_[u.index];
        // (The first upload makes the texture this model's own, so a later one, in the middle of a frame, keeps it.)
        if (t->sampled || !info.dynamic || all_now) {
            rgba.push_back(t->rgba());
            now.push_back({u.index, &rgba.back()});
            t->sampled = t->stale = false;
            continue;
        }
        t->stale = true;
        // What a draw asks before it samples: the smallest alpha of the texels as they will be.
        info.min_alpha = 255;
        for (size_t i = 0; i < 256; ++i)
            if (t->used[i]) info.min_alpha = std::min(info.min_alpha, u8(t->colors[i] >> 24));
    }
    return (now.empty() || update_textures(now)) && ok;
}

void GpuModel::sample_indexed(size_t index) const {
    IndexedTexture& t = *indexed_[index];
    t.sampled = true;
    if (!t.stale) return;
    t.stale = false;
    const TextureInfo& info = textures_[index];
    Uploader up(*ctx_);
    up.update_rgba(info.texture, info.width, info.height, t.rgba().data(), true, true, info.coverage_ref);
    if (!up.submit()) LOG_WARN("Texture upload failed: %s", SDL_GetError());
}

GpuModel::GpuModel(GpuContext& ctx, const GpuModel& textures)
    : ctx_(&ctx), device_(ctx.device()), texture_source_(&textures) {}

bool GpuModel::update_geometry(const std::vector<MeshUpdate>& meshes) {
    std::vector<MeshInfo> before; // (for same_update)
    if (ctx_->scene_still()) before = meshes_;
    bool changed = !scratch_current_ || !std::ranges::equal(meshes, updated_meshes_, {}, &MeshUpdate::mesh);
    if (changed) {
        scratch_verts_.clear(), scratch_indices_.clear(), meshes_.clear();
        index_baked_ = false;
        index16_ = false; // (as below)
        updated_meshes_.clear();
        for (const MeshUpdate& m : meshes) updated_meshes_.push_back(m.mesh);
        for (const MeshUpdate& m : meshes) assemble({m.mesh, 1}, textures().size(), false, scratch_verts_, scratch_indices_, meshes_);
    } else {
        for (size_t i = 0; i < meshes.size(); ++i)
            if (meshes[i].changed) replace_mesh(i, *meshes[i].mesh), changed = true;
        if (!changed) return true;
    }
    return scratch_current_ = upload_geometry(scratch_verts_, scratch_indices_, before);
}

void GpuModel::replace_mesh(size_t i, const scene::Mesh& mesh) {
    mesh_verts_.clear(), mesh_indices_.clear(), mesh_info_.clear();
    assemble({&mesh, 1}, textures().size(), false, mesh_verts_, mesh_indices_, mesh_info_);
    MeshInfo& info = mesh_info_[0];
    const bool last = i + 1 == meshes_.size();
    const s32 verts = s32(last ? scratch_verts_.size() : size_t(meshes_[i + 1].vertex_offset)) - meshes_[i].vertex_offset;
    const u32 indices = (last ? u32(scratch_indices_.size()) : meshes_[i + 1].index_offset) - meshes_[i].index_offset;
    info.vertex_offset = meshes_[i].vertex_offset, info.index_offset = meshes_[i].index_offset;
    splice(scratch_verts_, size_t(info.vertex_offset), size_t(verts), mesh_verts_);
    splice(scratch_indices_, info.index_offset, indices, mesh_indices_);
    meshes_[i] = std::move(info);
    for (size_t k = i + 1; k < meshes_.size(); ++k) { // (a mesh's indices count from its own first vertex)
        meshes_[k].vertex_offset += s32(mesh_verts_.size()) - verts;
        meshes_[k].index_offset += u32(mesh_indices_.size()) - indices;
    }
}

bool GpuModel::update_geometry(const std::vector<scene::Mesh>& meshes) {
    scratch_current_ = false;
    scratch_verts_.clear();
    scratch_indices_.clear();
    std::vector<MeshInfo> before; // (for same_update)
    if (ctx_->scene_still()) before.swap(meshes_);
    meshes_.clear();
    index_baked_ = false;
    index16_ = false; // (these buffers hold u32 indices, whatever the model was built with)
    assemble(meshes, textures().size(), false, scratch_verts_, scratch_indices_, meshes_);
    return upload_geometry(scratch_verts_, scratch_indices_, before);
}

bool GpuModel::update_geometry_raw(const std::vector<scene::Vertex>& verts, const std::vector<u32>& indices,
                                   std::vector<MeshInfo>&& meshes) {
    scratch_current_ = false;
    std::vector<MeshInfo> before; // (for same_update)
    if (ctx_->scene_still()) before.swap(meshes_);
    meshes_ = std::move(meshes);
    index_baked_ = false;
    index16_ = false; // (u32 indices, as update_geometry)
    return upload_geometry(verts, indices, before);
}

bool GpuModel::upload_geometry(const std::vector<scene::Vertex>& verts, const std::vector<u32>& indices,
                               const std::vector<MeshInfo>& before) {
    index_nodes();
    if (same_update(verts, &indices, &before)) return true;
    vertex_count_ = verts.size();
    const u32 vsize = u32(verts.size() * sizeof(scene::Vertex));
    const u32 isize = u32(indices.size() * sizeof(u32));
    if (vsize == 0 || isize == 0) return true; // (nothing drawn)
    bool vok = true, iok = true;
    ensure_buffer(device_, SDL_GPU_BUFFERUSAGE_VERTEX, vertices_, vertex_capacity_, vsize, vok);
    // The index buffer only when its contents change (the animated nodes' usually don't).
    if (ensure_buffer(device_, SDL_GPU_BUFFERUSAGE_INDEX, indices_, index_capacity_, isize, iok))
        uploaded_indices_.clear();
    Upload uploads[2] = {{vertices_, verts.data(), vsize}, {indices_, indices.data(), isize}};
    const bool same_indices = indices == uploaded_indices_;
    bool ok = vok && iok && stage(uploads, same_indices ? 1 : 2);
    if (ok && keep_) geometry_ = {verts, indices}, geometry_.fill_positions();
    if (ok && !same_indices) uploaded_indices_ = indices;
    if (!ok) meshes_.clear(), node_start_.clear(), node_meshes_.clear(), uploaded_indices_.clear(), geometry_ = {}, updated_.reset();
    return ok;
}

void GpuModel::index_nodes() {
    node_start_.clear(), node_meshes_.clear();
    int top = -1;
    for (const MeshInfo& m : meshes_) top = std::max(top, m.node);
    if (top < 0) return;
    // A counting sort: the meshes of each node, in model order.
    node_start_.assign(size_t(top) + 2, 0);
    for (const MeshInfo& m : meshes_)
        if (m.node >= 0) ++node_start_[size_t(m.node) + 1];
    for (size_t n = 1; n < node_start_.size(); ++n) node_start_[n] += node_start_[n - 1];
    node_meshes_.resize(node_start_.back());
    std::vector<u32> next(node_start_.begin(), node_start_.end() - 1);
    for (size_t i = 0; i < meshes_.size(); ++i)
        if (meshes_[i].node >= 0) node_meshes_[next[size_t(meshes_[i].node)]++] = u32(i);
}

const RtModelBlas* GpuModel::rt_blas() const {
    return rt_build_ && rt_build_->done.load(std::memory_order_acquire) ? rt_build_->blas.get() : nullptr;
}

bool GpuModel::rt_blas_pending() const {
    return rt_build_ && !rt_build_->done.load(std::memory_order_acquire);
}

GpuModel::~GpuModel() {
    flush(); // (the textures it has made may be shared already)
    if (staging_) SDL_ReleaseGPUTransferBuffer(device_, staging_);
    if (vertices_) SDL_ReleaseGPUBuffer(device_, vertices_);
    if (indices_) SDL_ReleaseGPUBuffer(device_, indices_);
    for (TextureInfo& t : textures_) ctx_->release_texture(t.texture);
}

} // namespace gt3r::render
