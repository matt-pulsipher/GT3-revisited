#pragma once

// A scene::Model uploaded to the GPU: one vertex and one index buffer for
// all meshes, one texture per scene::Texture (with mipmaps; identical texels
// share one texture across models, GpuContext::acquire_texture), and a line
// index list per mesh for wireframe display.

#include "render/gpu_context.h"
#include "render/math3d.h"
#include "scene/model.h"

#include <array>
#include <memory>
#include <optional>
#include <vector>

namespace gt3r::render {

struct RtModelSource;
struct RtModelBlas;
struct RtBlasBuild;

struct ModelStats {
    size_t meshes = 0, primitives = 0, vertices = 0, triangles = 0, textures = 0;
    int max_lod = 0;
};
// CPU-side statistics; `lod` < 0 counts every mesh, otherwise only that LOD.
ModelStats model_stats(const scene::Model& model, int lod = -1);

class GpuModel {
public:
    // `keep_geometry`: also keep the vertices and indices on the CPU (geometry()), for the
    // triangles GT3 clips at the guard band (DrawItem::guard_band).
    // `wireframe`: also build a unique-edge line index list per mesh (ModelViewer wireframe).
    GpuModel(GpuContext& ctx, const scene::Model& model, bool keep_geometry = false, bool wireframe = false);
    // A model whose geometry changes (update_geometry), drawn with `textures`' textures (shared:
    // that model must outlive this one; texture indices are its). Empty until the first update.
    GpuModel(GpuContext& ctx, const GpuModel& textures);
    ~GpuModel();
    GpuModel(const GpuModel&) = delete;
    GpuModel& operator=(const GpuModel&) = delete;

    bool valid() const { return vertices_ != nullptr && indices_ != nullptr; }
    // Rewrites the vertex buffer (same layout and count as at construction, meshes in
    // order), e.g. camera-facing billboards. Returns false on a size mismatch.
    bool update_vertices(const std::vector<scene::Vertex>& all);
    // One contiguous slice `[first_vertex, first_vertex + count)` of the vertex buffer.
    struct VertexRange {
        const scene::Vertex* data = nullptr;
        u32 first_vertex = 0;
        u32 count = 0;
    };
    // Rewrites one or more slices of the vertex buffer in a single staging map, copy pass,
    // and command buffer submission. Set `discard_rest` when no vertices outside `ranges`
    // will be drawn, allowing the driver to cycle the buffer on the first copy instead of
    // synchronizing with prior draws. Preserves `scene_still()` unchanged-data skipping.
    bool update_vertex_ranges(const VertexRange* ranges, size_t range_count, bool discard_rest = false);
    // Convenience wrapper for a single contiguous slice.
    bool update_vertex_range(const scene::Vertex* data, u32 first_vertex, u32 count, bool discard_rest = false);
    // Updates the active index slice drawn for one primitive without rebuilding the index buffer.
    void set_primitive_range(size_t mesh_index, size_t prim_index, u32 first_index, u32 index_count);
    // Updates the active index count drawn for one primitive without rebuilding the index buffer.
    void set_primitive_index_count(size_t mesh_index, size_t prim_index, u32 index_count);
    // Updates a mesh's bounding sphere after in-place vertex deformation (e.g. skeletal skinning).
    // When `clear_primitive_spheres` is true, drops stale per-primitive spheres so guard-band
    // clipping falls back to the updated mesh sphere.
    void set_mesh_bounds(size_t mesh_index, const Vec3& center, float radius, bool clear_primitive_spheres = false);
    // Replaces textures' texels (RGBA8, the size they were uploaded with) and rebuilds their
    // mipmaps, e.g. textures recoloured by CLUT animations; a texture other models share
    // becomes this model's own first. Returns false when one is skipped (unknown index, size
    // mismatch) or the upload fails.
    struct TextureUpdate {
        size_t index = 0;
        const std::vector<u32>* rgba = nullptr;
    };
    bool update_textures(const std::vector<TextureUpdate>& updates);
    // Texture `index`'s texels as palette indices (one byte each, its width x height), for update_palettes.
    void index_texture(size_t index, std::vector<u8> texels);
    // New colors for textures given to index_texture, once per drawn frame, before anything of the frame is drawn: as
    // update_textures with those colors, for the textures sampled since their last upload. The others are uploaded when
    // something next samples them (sampled_texture), with the colors they have by then. For a headset, all are uploaded here.
    struct PaletteUpdate {
        size_t index = 0;
        u32 colors[256] = {}; // RGBA8 by palette index
    };
    bool update_palettes(const std::vector<PaletteUpdate>& updates);
    // Replaces the geometry: the meshes and the vertex and index buffers (grown when needed);
    // no wireframe lines. E.g. the course's animated nodes, every frame.
    bool update_geometry(const std::vector<scene::Mesh>& meshes);
    // The same for meshes the caller keeps between the calls: of a list of the same Mesh objects as the last call's only
    // those marked `changed` are read, and nothing is uploaded when none is.
    struct MeshUpdate {
        const scene::Mesh* mesh;
        bool changed;
    };
    bool update_geometry(const std::vector<MeshUpdate>& meshes);
    size_t vertex_count() const { return vertex_count_; }
    // The buffers' contents on the CPU (MeshInfo::vertex_offset / index_offset into them), when
    // kept: the constructor's keep_geometry, or keep_geometry() before update_geometry.
    struct Geometry {
        std::vector<scene::Vertex> vertices;
        std::vector<u32> indices;
        // The vertices' positions in three runs (every x, then every y, then every z): all that
        // the guard band's clipping reads of them (View3D::upload_clipped), a third of the bytes.
        // Made by GpuModel with every change of `vertices` (fill_positions).
        std::vector<float> positions{};
        void fill_positions();
    };
    const Geometry* geometry() const { return keep_ ? &geometry_ : nullptr; }
    void keep_geometry() { keep_ = true; }

    struct MeshInfo {
        Mat4 transform;
        int lod = 0;
        int node = -1;         // scene::Mesh::node
        s32 vertex_offset = 0; // its first vertex in the shared buffer (a draw takes draw_vertex_offset)
        u32 index_offset = 0;  // first triangle index in the shared buffer
        u32 line_first = 0, line_count = 0;
        std::vector<scene::Primitive> primitives; // first_index relative to index_offset
        // Bounding sphere of the mesh's vertices in mesh space (before `transform`),
        // used for frustum culling, draw distance and transparency sorting.
        Vec3 center;
        float radius = 0;
        // Each primitive's own sphere (the vertices of its triangles), in the same space: the
        // guard band's clipping skips the primitives it cannot cut (View3D::upload_clipped).
        struct Sphere {
            Vec3 center;
            float radius = 0;
            Vec3 half; // the box about the same centre: half its sides
            bool operator==(const Sphere&) const = default;
        };
        std::vector<Sphere> primitive_spheres; // parallel to `primitives`
        std::vector<u8> primitive_min_alpha;   // parallel to `primitives`: minimum vertex alpha byte (0..255)
        std::vector<u8> primitive_tex_min_alpha; // parallel to `primitives`: minimum texel alpha in uv_region (empty: use TextureInfo::min_alpha)
        bool operator==(const MeshInfo&) const = default;
    };
    struct TextureInfo {
        bool has_texture() const { return texture != nullptr; } // (the texture itself: sampled_texture)
        bool clamp_u = false, clamp_v = false;
        bool no_mips = false;    // scene::Texture::no_mips
        u8 coverage_ref = 0;     // scene::Texture::coverage_ref
        bool compressed = false; // made in GpuContext::compressed_format()
        bool dynamic = false;    // modified via update_textures() or update_palettes() (CLUT animation)
        u32 width = 0, height = 0;
        u8 min_alpha = 0;        // minimum texel alpha byte (0..255; 255 when fully opaque)
    private:
        friend class GpuModel;
        SDL_GPUTexture* texture = nullptr;
    };

    // A model made ready for the GPU off its thread (prepare): its buffers' contents and its textures' levels, so that
    // GpuModel(ctx, Prepared) only creates and fills the GPU's buffers and textures (a showroom car's mip levels, made
    // on the thread that draws, held a phone's frame for tens of ms).
    struct Prepared {
        std::vector<scene::Vertex> vertices;
        std::vector<u32> indices; // (none when index16)
        std::vector<u16> indices16;
        bool index16 = false;
        std::vector<MeshInfo> meshes;
        std::vector<scene::Texture> textures; // the model's (the texels shared)
        std::vector<PreparedTexture> levels;  // parallel to `textures`; width 0: one not uploaded
        std::vector<u8> min_alphas;           // parallel to `textures`: minimum texel alpha byte
        // The ray tracing tree's build, queued by prepare(ctx) with ray tracing chosen (rt_blas); else null.
        std::shared_ptr<RtBlasBuild> rt_build;
    };
    // Any thread: of `ctx` only its settings are read (compressed_format(), ray_tracing()). `wireframe`: as the
    // constructor's.
    static Prepared prepare(const GpuContext& ctx, const scene::Model& model, bool wireframe = false);
    // The same for textures made in block format `format` (GpuContext::compressed_format()).
    static Prepared prepare(BlockFormat format, const scene::Model& model, bool wireframe = false);
    // On the thread that draws: the buffers and textures are made and filled here (or by step()) even with a
    // DeferredUploads installed. `in_steps`: nothing sent yet; step() sends it a piece at a time (the buffers, then a
    // texture a step: creating a texture costs a submit of its own on Vulkan, a millisecond or more on a phone), and the
    // model is drawn only once step() has said it is done. Otherwise it is all sent here.
    GpuModel(GpuContext& ctx, Prepared prepared, bool in_steps = false);
    // One piece of an `in_steps` model's upload; true once it is all sent (and for any other model). The copies of the
    // pieces are submitted a quarter MB at a time: the caller flush()es after its last step() of a frame.
    bool step();
    // Submits the copies an `in_steps` upload has staged so far. A texture is shared from the step that creates it
    // (GpuContext::acquire_prepared), so another model may draw it this frame: its texels must be on their way first.
    // Destroying a model part way through its upload flushes it too.
    void flush();

    const std::vector<MeshInfo>& meshes() const { return meshes_; }
    MeshInfo* mutable_mesh(size_t mesh_index) {
        note_gpu_change(); // (what the caller does with it is not seen)
        return mesh_index < meshes_.size() ? &meshes_[mesh_index] : nullptr;
    }
    // Replaces geometry from already-flattened buffers and precomputed MeshInfos (skips assemble() and sqrt() bounds).
    bool update_geometry_raw(const std::vector<scene::Vertex>& verts, const std::vector<u32>& indices,
                             std::vector<MeshInfo>&& meshes);
    // Conservatively pads a mesh's and its primitives' bounding spheres (e.g. morph-target animations).
    void expand_bounds(size_t mesh_index, float pad) {
        if (pad <= 0.0f || mesh_index >= meshes_.size()) return;
        note_gpu_change();
        meshes_[mesh_index].radius += pad;
        for (auto& s : meshes_[mesh_index].primitive_spheres) s.radius += pad, s.half = s.half + Vec3{pad, pad, pad};
    }
    // The meshes of GTM1 node `node` (MeshInfo::node) as indices into meshes(), in model order
    // (DrawItem::nodes); empty when it has none.
    struct MeshRange {
        const u32* first = nullptr;
        const u32* last = nullptr;
        const u32* begin() const { return first; }
        const u32* end() const { return last; }
    };
    MeshRange node_meshes(u32 node) const {
        if (size_t(node) + 1 >= node_start_.size()) return {};
        return {node_meshes_.data() + node_start_[node], node_meshes_.data() + node_start_[size_t(node) + 1]};
    }
    // What is known of the textures, all but the textures themselves: sampled_texture() is the only way to one.
    const std::vector<TextureInfo>& textures() const { return texture_source_ ? texture_source_->textures_ : textures_; }
    // Texture `index` (null: none) for a draw of this frame, to be asked for again in the next: its latest colors are
    // uploaded first when they are not there yet, in a command buffer submitted ahead of the one the draw is recorded in (at
    // once, or with the frame's: GpuContext::gather_uploads). On the thread that draws.
    SDL_GPUTexture* sampled_texture(size_t index) const {
        const GpuModel& m = texture_source_ ? *texture_source_ : *this;
        if (index < m.indexed_.size() && m.indexed_[index]) m.sample_indexed(index);
        return m.textures_[index].texture;
    }
    // False while an index_texture has colors that are not uploaded (nothing sampled it since).
    bool texture_current(size_t index) const {
        const GpuModel& m = texture_source_ ? *texture_source_ : *this;
        return index >= m.indexed_.size() || !m.indexed_[index] || !m.indexed_[index]->stale;
    }
    SDL_GPUBuffer* vertex_buffer() const { return vertices_; }
    SDL_GPUBuffer* index_buffer() const { return indices_; }
    SDL_GPUIndexElementSize index_element_size() const {
        return index16_ ? SDL_GPU_INDEXELEMENTSIZE_16BIT : SDL_GPU_INDEXELEMENTSIZE_32BIT;
    }
    // True when the GPU indices already include each mesh's vertex_offset (enables cross-mesh draw merging).
    bool index_baked() const { return index_baked_; }
    // The vertex offset a draw of one of this model's meshes takes: 0 when the indices include it. Every indexed
    // draw of a model passes this, never MeshInfo::vertex_offset itself.
    s32 draw_vertex_offset(const MeshInfo& mesh) const { return index_baked_ ? 0 : mesh.vertex_offset; }

    // The model's ray tracing tree: built on a worker thread from the triangles taken when the model loads with
    // ray tracing chosen (GpuContext::ray_tracing). Null while it is being built (rt_blas_pending), when the model
    // has no triangles to trace, and when ray tracing was not chosen.
    const RtModelBlas* rt_blas() const;
    bool rt_blas_pending() const;

private:
    // The constructor's GPU part (deferred on a thread with a DeferredUploads installed).
    void upload(const std::vector<scene::Vertex>& vertices, const std::vector<u32>& indices,
                const std::vector<scene::Texture>& textures);

    // One write into a GPU buffer for stage().
    struct Upload {
        SDL_GPUBuffer* buffer;
        const void* data;
        u32 size;
        u32 offset = 0;
        bool cycle = true;
    };
    // Copies the uploads into their buffers through staging_ in one command buffer.
    bool stage(const Upload* uploads, int count);
    // While the scene stands still (GpuContext::scene_still): true when the update writes what the last one wrote, so
    // that there is nothing to upload and the model has not changed. Otherwise the change is counted (note_gpu_change).
    bool same_update(const std::vector<scene::Vertex>& vertices, const std::vector<u32>* indices = nullptr,
                     const std::vector<MeshInfo>* before = nullptr);
    bool same_range_update(const VertexRange* ranges, size_t range_count);
    // Mesh `i` made again in scratch_verts_ / scratch_indices_ and meshes_, the ones after it moved along.
    void replace_mesh(size_t i, const scene::Mesh& mesh);
    // Fills node_start_ / node_meshes_ from meshes_.
    void index_nodes();
    // update_geometry's and update_geometry_raw's upload of the new meshes_' vertices and u32 indices. `before` is the
    // meshes they replace, for same_update.
    bool upload_geometry(const std::vector<scene::Vertex>& verts, const std::vector<u32>& indices,
                         const std::vector<MeshInfo>& before);
    // A texture of index_texture.
    struct IndexedTexture {
        std::vector<u8> texels;
        bool used[256] = {}; // the palette indices among `texels`
        u32 colors[256] = {}; // the latest
        bool stale = false;   // `colors` are not uploaded yet
        bool sampled = false; // by a draw, since the last upload
        std::vector<u32> rgba() const;
    };
    void sample_indexed(size_t index) const;

    GpuContext* ctx_;
    SDL_GPUDevice* device_;
    SDL_GPUBuffer* vertices_ = nullptr;
    SDL_GPUBuffer* indices_ = nullptr;
    std::vector<MeshInfo> meshes_;
    // node_meshes(n) = node_meshes_[node_start_[n], node_start_[n + 1]).
    std::vector<u32> node_start_, node_meshes_;
    std::vector<TextureInfo> textures_;
    std::vector<std::unique_ptr<IndexedTexture>> indexed_; // by texture index; null for the others
    const GpuModel* texture_source_ = nullptr; // the model whose textures this one draws with
    u32 vertex_capacity_ = 0, index_capacity_ = 0; // update_geometry's buffers (bytes)
    size_t vertex_count_ = 0;
    bool index16_ = false; // indices_ holds u16 (when every mesh's local vertex count <= 65535)
    bool index_baked_ = false; // the GPU index buffer has mesh.vertex_offset baked in (draw vertex_offset = 0)
    std::vector<scene::Vertex> scratch_verts_; // reused across update_geometry() calls
    std::vector<u32> scratch_indices_;
    std::vector<const scene::Mesh*> updated_meshes_; // update_geometry(MeshUpdate)'s last list
    bool scratch_current_ = false; // that list's are in scratch_verts_, scratch_indices_ and meshes_
    std::vector<scene::Vertex> mesh_verts_; // replace_mesh's, reused
    std::vector<u32> mesh_indices_;
    std::vector<MeshInfo> mesh_info_;
    // The updates' transfer buffer, kept between them (mapped with cycling: one an upload still
    // reads is set aside, so after a few frames none is created). A new one per update allocated
    // device memory every frame, ~7% of a Hiby R4's frame on Trial Mountain.
    SDL_GPUTransferBuffer* staging_ = nullptr;
    u32 staging_capacity_ = 0;
    std::vector<u32> uploaded_indices_; // update_geometry: the index buffer's contents
    std::optional<std::array<u64, 2>> updated_; // same_update: the vertices and indices last written, scene still
    bool keep_ = false;
    Geometry geometry_;
    // The ray tracing tree's build (rt_blas), shared with the worker building it.
    std::shared_ptr<RtBlasBuild> rt_build_;
    // While the upload is left for DeferredUploads::run(): gone with the model, so a model destroyed before
    // run() is skipped.
    std::shared_ptr<char> pending_;
    // An `in_steps` upload under way.
    struct Steps;
    std::unique_ptr<Steps> steps_;
};

} // namespace gt3r::render
