// A disc car exported as glTF (gt3tool model --gltf, the car viewer's export) and loaded back as a mod car's body is
// the same car: every triangle of every LOD-0 mesh, with the same draw state (flags, material lighting, reflection
// pass rows and weights), the same texture, and the same positions, normals, UVs and vertex colours. That covers the
// car's own reflection passes and depth-only passes, the body standing at the same height (the export stands it on
// the ground, the mod body's frame height lowers it again), untextured passes staying untextured, and the exported
// wheels being left to the car's own wheel models.

#include "test_framework.h"

#include "disc/disc.h"
#include "formats/model/car_model.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "formats/model/wheel_spec.h"
#include "game/data/car_database.h"
#include "vfs/vfs.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>

using namespace gt3r;

namespace {

u64 texture_hash(const scene::Model& m, int t) {
    if (t < 0 || size_t(t) >= m.textures.size()) return 0;
    const scene::Texture& x = m.textures[size_t(t)];
    u64 h = 1469598103934665603ull ^ (u64(x.width) << 32 | x.height);
    for (u32 p : x.rgba) h = (h ^ p) * 1099511628211ull;
    return h ^ (x.clamp_u ? 1 : 0) ^ (x.clamp_v ? 2 : 0) ^ (x.no_mips ? 4 : 0) ^ (x.nearest ? 8 : 0);
}

std::string draw_state(const scene::Model& model, const scene::Primitive& p) {
    const scene::Material& m = p.material;
    char b[640];
    std::snprintf(b, sizeof b,
                  "f%x ar%g mv%d a%g,%g,%g d%g,%g,%g s%g,%g,%g e%g,%g,%g l%g,%g,%g n%g sc%g sl%d er%d ek%d "
                  "c0%g,%g,%g c1%g,%g,%g ea%g,%g ur%g ua%g uv%g,%g,%g,%g fog%d t%llx",
                  p.flags, p.alpha_ref, m.valid, m.ambient[0], m.ambient[1], m.ambient[2], m.diffuse[0], m.diffuse[1],
                  m.diffuse[2], m.specular[0], m.specular[1], m.specular[2], m.emission[0], m.emission[1], m.emission[2],
                  m.lamp_emission[0], m.lamp_emission[1], m.lamp_emission[2], m.shininess, m.scale, m.specular_local,
                  p.env_rows, p.env_kind, p.env_c0[0], p.env_c0[1], p.env_c0[2], p.env_c1[0], p.env_c1[1], p.env_c1[2],
                  p.env_alpha[0], p.env_alpha[1], p.under_ref, p.under_alpha, p.uv_region[0], p.uv_region[1],
                  p.uv_region[2], p.uv_region[3], p.fog_own, (unsigned long long)texture_hash(model, p.texture));
    return b;
}

// Every LOD-0 triangle (positions after its mesh's transform) with its draw state, counted, and the mesh it is in.
std::map<std::string, int> triangles(const scene::Model& m, std::map<std::string, std::string>& mesh_of) {
    std::map<std::string, int> out;
    for (const scene::Mesh& mesh : m.meshes) {
        if (mesh.lod > 0) continue;
        const auto& T = mesh.transform;
        for (const scene::Primitive& p : mesh.primitives) {
            const std::string state = draw_state(m, p);
            for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count; i += 3) {
                std::string k = state;
                for (u32 j = 0; j < 3; ++j) {
                    const scene::Vertex& v = mesh.vertices[mesh.indices[i + j]];
                    float w[3];
                    for (size_t a = 0; a < 3; ++a)
                        w[a] = T[a] * v.pos[0] + T[4 + a] * v.pos[1] + T[8 + a] * v.pos[2] + T[12 + a];
                    // Millimetres and hundredths, rounded (the export stands the body on the ground and the
                    // load lowers it again, which leaves points on the ground a float rounding either side of 0).
                    char b[160];
                    std::snprintf(b, sizeof b, " |%ld %ld %ld n%ld %ld %ld uv%.4f %.4f c%08x", std::lround(w[0] * 1000),
                                  std::lround(w[1] * 1000), std::lround(w[2] * 1000), std::lround(v.normal[0] * 100),
                                  std::lround(v.normal[1] * 100), std::lround(v.normal[2] * 100), v.uv[0], v.uv[1],
                                  v.color);
                    k += b;
                }
                ++out[k];
                mesh_of[k] = mesh.name;
            }
        }
    }
    return out;
}

} // namespace

TEST(car_glb_export_round_trip_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    data::CarDatabase db;
    CHECK(db.load(vfs));
    std::set<std::string> seen;
    size_t cars = 0, checked = 0, bad = 0;
    for (const data::Car& c : db.cars()) {
        const std::string model = db.model_of(c);
        if (!seen.insert(model).second) continue;
        std::optional<Bytes> file = vfs.read("cars/day/" + model);
        if (!file || file->empty() || !CarFile::is_car(*file)) continue;
        if (cars++ % 4 != 0) continue; // (a spread of the disc's cars)
        CarModelOptions opt;
        opt.lod = 0;
        opt.wheel_spec = wheel_spec_from_database(db, model).value_or(WheelSpec{});
        const scene::Model native = load_car_model(*file, opt, model);

        // Exported the way gt3tool and the car viewer export it: standing on the ground, with every pass.
        scene::Model standing = native;
        const float frame = body_frame_height(db, c.label);
        stand_on_ground(standing, frame);
        GlbExportOptions eo;
        eo.passes = true;
        CarModelOptions mo = opt;
        mo.body_mod.glb = std::make_shared<const Bytes>(export_glb(standing, eo));
        mo.body_mod.glb_ground = frame;
        const scene::Model back = load_car_model(*file, mo, model);

        std::map<std::string, std::string> mesh_a, mesh_b;
        const auto want = triangles(native, mesh_a), got = triangles(back, mesh_b);
        std::map<std::string, int> lost, gained; // differing triangles by mesh
        for (const auto& [k, n] : want) {
            const auto it = got.find(k);
            if (const int d = n - (it == got.end() ? 0 : it->second); d > 0) lost[mesh_a[k]] += d;
        }
        for (const auto& [k, n] : got) {
            const auto it = want.find(k);
            if (const int d = n - (it == want.end() ? 0 : it->second); d > 0) gained[mesh_b[k]] += d;
        }
        ++checked;
        if (want.empty() || !lost.empty() || !gained.empty()) {
            if (++bad <= 5) {
                std::printf("  %s (%zu triangles):", model.c_str(), want.size());
                for (const auto& [m, n] : lost) std::printf(" %s -%d", m.c_str(), n);
                for (const auto& [m, n] : gained) std::printf(" %s +%d", m.c_str(), n);
                std::printf("\n");
            }
        }
    }
    std::printf("  %zu cars, %zu exported and loaded back, %zu changed\n", cars, checked, bad);
    CHECK(checked > 20);
    CHECK(bad == 0);
}
