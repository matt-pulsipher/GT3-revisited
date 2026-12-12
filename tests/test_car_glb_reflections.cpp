// A disc car exported as glTF (gt3tool model --gltf, the car viewer's export) and loaded back as a mod car's body
// keeps the car's own reflection passes: the same passes, with the same weights (weight rows, vertex colours), over
// the same surfaces. Without them the loader makes passes of its own, at its own weights, and only for materials
// named paint, glass or chrome, which a disc car's are not.

#include "test_framework.h"

#include "disc/disc.h"
#include "formats/model/car_model.h"
#include "formats/model/gltf.h"
#include "formats/model/gltf_export.h"
#include "game/data/car_database.h"
#include "vfs/vfs.h"

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <tuple>

using namespace gt3r;

namespace {

// A reflection pass's draw state (the key) and how much it draws: its indices and the sum of its vertex colours.
using PassKey = std::tuple<u32, bool, int, std::string>;
struct PassSum {
    size_t indices = 0;
    u64 color = 0;
};

std::map<PassKey, PassSum> reflection_passes(const scene::Model& m) {
    std::map<PassKey, PassSum> out;
    for (const scene::Mesh& mesh : m.meshes) {
        if (mesh.lod != 0 || mesh.name.rfind("wheel_", 0) == 0) continue;
        for (const scene::Primitive& p : mesh.primitives) {
            if (!(p.flags & scene::kEnvironmentMap) || p.index_count < 3) continue;
            char rows[96];
            std::snprintf(rows, sizeof rows, "%g %g %g / %g %g %g", p.env_c0[0], p.env_c0[1], p.env_c0[2], p.env_c1[0],
                          p.env_c1[1], p.env_c1[2]);
            PassSum& s = out[{p.flags, p.env_rows, int(p.env_kind), rows}];
            s.indices += p.index_count;
            for (u32 i = p.first_index; i < p.first_index + p.index_count; ++i) {
                const u32 c = mesh.vertices[mesh.indices[i]].color;
                s.color += (c & 0xFF) + ((c >> 8) & 0xFF) + ((c >> 16) & 0xFF) + (c >> 24);
            }
        }
    }
    return out;
}

} // namespace

TEST(car_glb_export_keeps_reflections_disc) {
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
        if (cars++ % 15 != 0) continue; // (a spread of the disc's cars)
        CarModelOptions opt;
        opt.wheels = false;
        const scene::Model native = load_car_model(*file, opt, model);
        GlbExportOptions eo;
        eo.reflections = true;
        const scene::Model back = load_glb(export_glb(native, eo), {}, model);
        const auto want = reflection_passes(native), got = reflection_passes(back);
        ++checked;
        if (want.empty() || want.size() != got.size() || !std::equal(want.begin(), want.end(), got.begin(), [](const auto& a, const auto& b) {
                return a.first == b.first && a.second.indices == b.second.indices && a.second.color == b.second.color;
            })) {
            if (++bad <= 5)
                std::printf("  %s: %zu reflection pass states on the disc, %zu loaded back\n", model.c_str(), want.size(),
                            got.size());
        }
    }
    std::printf("  %zu cars, %zu exported and loaded back, %zu with other reflections\n", cars, checked, bad);
    CHECK(checked > 10);
    CHECK(bad == 0);
}
