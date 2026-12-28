// Course .glb files through Blender (tools/blender_course_round_trip.py): opt-in, with GT3R_BLENDER naming the
// Blender program (and GT3R_DISC a disc). GT3R_BLENDER_COURSES: the courses (labels, comma-separated; default trialmt).
#include "test_framework.h"
#include "model_diff.h"
#include "formats/course/course_file.h"
#include "formats/course/course_glb.h"
#include "formats/course/course_model.h"
#include "formats/model/gltf.h"
#include "formats/model/gtm1.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <array>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#endif

using namespace gt3r;

namespace {

std::string run(std::string cmd, int& status) {
    cmd += " 2>&1";
#ifdef _WIN32
    FILE* pipe = _popen(("\"" + cmd + "\"").c_str(), "rb");
#else
    FILE* pipe = popen(cmd.c_str(), "r");
#endif
    std::string text;
    status = -1;
    if (!pipe) return text;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, pipe)) > 0;) text.append(buf, n);
#ifdef _WIN32
    status = _pclose(pipe);
#else
    const int st = pclose(pipe);
    status = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
#endif
    return text;
}

bool write_file(const std::string& path, ByteSpan d) {
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(d.data()), std::streamsize(d.size()));
    return bool(f);
}

Bytes read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

// A model slot's triangles as the course file draws them, whatever their layout: per triangle its draw state, texture
// (its texels), node and corners (world place to 1 mm, normal to 0.01, texture coordinates to 1e-4; colors apart, as GS bytes),
// started at its least corner. Counted, as two courses' multisets.
using Corner = std::tuple<long, long, long, long, long>; // place, texture coordinates
using Triangle = std::tuple<std::string, std::array<Corner, 3>>;
using Colors = std::array<int, 22>; // the corners' RGBA GS bytes, their normals in thousandths, kCoplanarOverlay
using Triangles = std::map<Triangle, std::vector<Colors>>;

Triangles course_triangles(const Bytes& course, int slot) {
    course::CourseModelOptions o;
    o.scenery = slot == course::kSlotScenery, o.scenery2 = slot == course::kSlotScenery2;
    o.course_line = slot == course::kSlotCourseLine, o.backdrop = slot == course::kSlotBackdrop;
    o.sky = slot == course::kSlotSky, o.sky_low = slot == course::kSlotSky2, o.sky_object = slot == course::kSlotSkyObject;
    o.road_reflection = slot == 9, o.road_reflection_mask = slot == 13;
    o.reflections = o.frame_alpha = true;
    const scene::Model m = course::build_course_model(course, o, "x");
    Triangles out;
    auto q = [](float v, float step) { return long(std::lround(double(v) / step)); };
    for (const scene::Mesh& mesh : m.meshes)
        for (const scene::Primitive& p : mesh.primitives) {
            // (the clamp flags and the UV region are worked out per packet from its UVs' box: a matter of layout)
            // (and kVertexColor2x per packet from its colors: the colors are compared as the GS bytes either way; and
            // kCoplanarOverlay, counted apart: coplanar_overlays)
            const u32 layout_flags = scene::kClampU | scene::kClampV | scene::kVertexColor2x | scene::kCoplanarOverlay;
            std::string state = std::to_string(p.flags & ~layout_flags) + " " + std::to_string(p.alpha_ref) + " node " + std::to_string(mesh.node);
            if (p.texture >= 0 && size_t(p.texture) < m.textures.size()) {
                const scene::Texture& t = m.textures[size_t(p.texture)];
                u64 h = 1469598103934665603ull;
                for (u32 x : t.rgba) h = (h ^ x) * 1099511628211ull;
                state += " texture " + std::to_string(t.width) + "x" + std::to_string(t.height) + " " + std::to_string(h) +
                         (t.clamp_u ? " cu" : "") + (t.clamp_v ? " cv" : "") + (t.nearest ? " n" : "") + (t.no_mips ? " nm" : "");
            }
            scene::Primitive base, mine = p;
            std::fill(std::begin(mine.uv_region), std::end(mine.uv_region), 0.0f);
            state += test::state_diff(mine, base) + " env " + std::to_string(p.env_kind) + " fog " + std::to_string(p.fog_own) + " " +
                     std::to_string(p.fog_rgb[0]) + std::to_string(p.fog_rgb[1]) + std::to_string(p.fog_rgb[2]);
            if (p.material.valid)
                state += " mat " + std::to_string(p.material.diffuse[0]) + std::to_string(p.material.ambient[0]) +
                         std::to_string(p.material.specular[0]) + std::to_string(p.material.shininess);
            for (u32 i = p.first_index; i + 2 < p.first_index + p.index_count; i += 3) {
                std::array<Corner, 3> t;
                std::array<u32, 3> color{};
                std::array<int, 9> normal{};
                for (int k = 0; k < 3; ++k) {
                    const scene::Vertex& v = mesh.vertices[mesh.indices[i + u32(k)]];
                    const float* x = mesh.transform.data();
                    const float w[3] = {x[0] * v.pos[0] + x[4] * v.pos[1] + x[8] * v.pos[2] + x[12],
                                        x[1] * v.pos[0] + x[5] * v.pos[1] + x[9] * v.pos[2] + x[13],
                                        x[2] * v.pos[0] + x[6] * v.pos[1] + x[10] * v.pos[2] + x[14]};
                    t[size_t(k)] = {q(w[0], 1e-3f), q(w[1], 1e-3f), q(w[2], 1e-3f), q(v.uv[0], 1e-4f), q(v.uv[1], 1e-4f)};
                    color[size_t(k)] = v.color;
                    for (int j = 0; j < 3; ++j) normal[size_t(k * 3 + j)] = int(q(v.normal[j], 1e-3f));
                }
                const size_t lo = size_t(std::min_element(t.begin(), t.end()) - t.begin());
                std::rotate(t.begin(), t.begin() + long(lo), t.end());
                std::rotate(color.begin(), color.begin() + long(lo), color.end());
                std::rotate(normal.begin(), normal.begin() + long(lo * 3), normal.end());
                Colors c;
                for (size_t k = 0; k < 12; ++k) { // (the GS byte: 0x80 = 255 unless kVertexColor2x, alpha always)
                    const int v = int((color[k / 4] >> (8 * (k % 4))) & 0xFF);
                    c[k] = (p.flags & scene::kVertexColor2x) && k % 4 != 3 ? v : (v * 128 + 127) / 255;
                }
                std::copy(normal.begin(), normal.end(), c.begin() + 12);
                c[21] = (p.flags & scene::kCoplanarOverlay) != 0;
                out[{state, t}].push_back(c);
            }
        }
    return out;
}

// What differs between two course files' triangles of a model slot (empty: nothing): triangles of one not in the
// other, colors more than `tolerance` GS steps apart (`max_color`: the largest difference of the matched ones) and normals
// more than 0.02. `overlays`: the triangles kCoplanarOverlay marks in one and not the other (packets' layout).
std::string course_model_triangles_diff(const Bytes& a, const Bytes& b, int slot, int tolerance, int& max_color, long& overlays) {
    Triangles x = course_triangles(a, slot), y = course_triangles(b, slot);
    long only_a = 0, only_b = 0, total = 0, colors = 0, normals = 0;
    overlays = 0;
    max_color = 0;
    for (auto& [t, cx] : x) {
        total += long(cx.size());
        auto it = y.find(t);
        if (it == y.end()) {
            only_a += long(cx.size());
            continue;
        }
        std::vector<Colors>& cy = it->second;
        only_a += std::max(0L, long(cx.size()) - long(cy.size()));
        std::sort(cx.begin(), cx.end()), std::sort(cy.begin(), cy.end());
        for (size_t i = 0; i < std::min(cx.size(), cy.size()); ++i) {
            int d = 0, n = 0;
            for (size_t k = 0; k < 12; ++k) d = std::max(d, std::abs(cx[i][k] - cy[i][k]));
            for (size_t k = 12; k < 21; ++k) n = std::max(n, std::abs(cx[i][k] - cy[i][k]));
            max_color = std::max(max_color, d);
            colors += d > tolerance;
            normals += n > 20; // (0.02)
            overlays += cx[i][21] != cy[i][21];
        }
    }
    for (const auto& [t, cy] : y) {
        const auto it = x.find(t);
        only_b += std::max(0L, long(cy.size()) - long(it == x.end() ? 0 : it->second.size()));
    }
    if (!only_a && !only_b && !colors && !normals) return {};
    return std::to_string(only_a) + " of " + std::to_string(total) + " triangles not read back, " + std::to_string(only_b) +
           " others, " + std::to_string(colors) + " with colors more than " + std::to_string(tolerance) + " GS steps off, " +
           std::to_string(normals) + " with normals more than 0.02 off";
}

} // namespace

TEST(blender_course_round_trip_disc) {
    const char* blender = std::getenv("GT3R_BLENDER");
    if (!blender || !*blender) SKIP("needs GT3R_BLENDER (the Blender program)");
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    std::vector<std::string> courses;
    {
        const char* list = std::getenv("GT3R_BLENDER_COURSES");
        const std::string s = list ? list : "";
        for (size_t at = 0; at <= s.size();) {
            const size_t comma = std::min(s.find(',', at), s.size());
            if (comma > at) courses.push_back(s.substr(at, comma - at));
            at = comma + 1;
        }
        if (courses.empty()) courses.push_back("trialmt"); // (no course named)
    }
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "gt3r-blender-round-trip";
    std::filesystem::create_directories(dir);
    const std::string script = std::string(GT3R_SOURCE_DIR) + "/tools/blender_course_round_trip.py";
    for (const std::string& label : courses) {
        const Volume::Entry* e = nullptr;
        for (const Volume::Entry& x : disc->volume().entries())
            if (x.path.size() > label.size() && x.path.rfind("courses/", 0) == 0 &&
                x.path.compare(x.path.size() - label.size() - 1, std::string::npos, "/" + label) == 0)
                e = &x;
        if (!e) {
            std::printf("  %s: not on the disc\n", label.c_str());
            CHECK(false);
            continue;
        }
        const Bytes data = disc->volume().read(*e);
        const Bytes glb = course::export_course_glb(data, label);
        for (const std::string& x : glb_extras_problems(glb)) std::printf("  %s: %s\n", label.c_str(), x.c_str());
        CHECK(glb_extras_problems(glb).empty());
        const std::string in = (dir / (label + ".glb")).string(), out = (dir / (label + "_blender.glb")).string();
        CHECK(write_file(in, glb));
        int status = 0;
        const std::string log = run("\"" + std::string(blender) + "\" -b --python \"" + script + "\" -- \"" + in + "\" \"" + out + "\"", status);
        if (status != 0 || log.find("EXTRAS SAME") == std::string::npos) std::printf("%s\n", log.c_str());
        CHECK(status == 0);
        const Bytes back = read_file(out);
        std::filesystem::remove(in), std::filesystem::remove(out);
        if (back.empty()) {
            CHECK(false);
            continue;
        }
        // Read back: every section the same as the import of the exported file, and those carried as they are the disc's.
        const std::array<Bytes, course::kSlotCount> want = course::course_sections_from_glb(glb);
        const std::array<Bytes, course::kSlotCount> got = course::course_sections_from_glb(back);
        const course::CourseFile file = course::CourseFile::parse(data);
        const Bytes a = course::write_course_file(want), b = course::write_course_file(got);
        for (size_t s = 0; s < course::kSlotCount; ++s) {
            const bool model = std::any_of(std::begin(course::kCourseLayers), std::end(course::kCourseLayers),
                                           [&](const course::CourseLayer& l) { return size_t(l.slot) == s; });
            if (!model) {
                if (want[s] != got[s]) std::printf("  %s: section %zu differs\n", label.c_str(), s);
                CHECK(want[s] == got[s]);
                const ByteSpan disc_section = file.section(data, int(s));
                if (want[s] != Bytes(disc_section.begin(), disc_section.end())) std::printf("  %s: section %zu is not the disc's\n", label.c_str(), s);
                CHECK(want[s] == Bytes(disc_section.begin(), disc_section.end()));
                continue;
            }
            // A model: the bytes the import of the exported file has; when not, what differs in what it draws.
            CHECK(want[s] == got[s]);
            if (want[s] == got[s] || want[s].empty() || got[s].empty()) continue;
            int max_color = 0;
            long overlays = 0;
            const std::string d = course_model_triangles_diff(a, b, int(s), 0, max_color, overlays);
            std::printf("  %s: section %zu differs: %s; %ld triangles with the coplanar bias in one and not the other\n",
                        label.c_str(), s, d.empty() ? "the same triangles" : d.c_str(), overlays);
        }
        std::printf("  %s: through Blender\n", label.c_str());
    }
}
