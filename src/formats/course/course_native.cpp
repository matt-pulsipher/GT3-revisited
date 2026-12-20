#include "formats/course/course_native.h"

#include "base/parallel_for.h"
#include "formats/model/gltf_state.h"
#include "formats/tex1.h"
#include "formats/tex1_writer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <regex>
#include <thread>

namespace gt3r::course {

using json::Value;

namespace {

// The packet's vertex attributes, by name (gtm1::SourcePacket's).
constexpr const char* kAttributes[] = {"key1Position", "normal", "key1Normal", "color", "key1Color", "uv", "key1Uv", "envNormal"};

std::vector<bool> attributes_of(const gtm1::SourcePacket& p) {
    return {!p.pos1.empty(), !p.normals.empty(), !p.normals1.empty(), !p.colors.empty(),
            !p.colors1.empty(), !p.uv.empty(),     !p.uv1.empty(),      !p.env_normals.empty()};
}

Value number_list(const float* v, size_t n) {
    Value a;
    for (size_t i = 0; i < n; ++i) a.push(Value::of_number(double(v[i])));
    return a;
}

Value boolean(bool b) {
    // (json::Value has no boolean builder: 1 / 0, read with integer())
    return Value::of_number(b ? 1 : 0);
}

// The set table texture LOD 0 runs with (gtm1::Gtm1::texset_tables[0]).
const std::vector<u32>& lod0_table(const gtm1::Source& s) { return s.lod_tables.empty() ? s.texset_table : s.lod_tables[0]; }

// The render state a node is entered with (gtm1::Gtm1::run_at).
gtm1::Draw entry_state() { return gtm1::Draw{}; }

} // namespace

NativeJson native_json(ByteSpan block, const std::vector<gtm1::PacketRecipe>& recipes) {
    const gtm1::Gtm1 g = gtm1::Gtm1::parse(block);
    const gtm1::Source s = gtm1::source_of(g);
    const std::vector<u32>& table = lod0_table(s);
    NativeJson out;
    for (const gtm1::PacketRecipe& r : recipes) {
        const gtm1::Draw& d = r.draw;
        const gtm1::SourceChunk& c = s.chunks.at(d.chunk);
        const gtm1::SourcePacket& p = c.packets.at(r.packet);
        Value v = Value::empty_object();
        v.set("chunk", Value::of_number(c.flags));
        v.set("mat", Value::of_number(p.mat));
        Value gif;
        for (u32 w : p.gif) gif.push(Value::of_number(w));
        v.set("gif", std::move(gif));
        Value attrs;
        const std::vector<bool> has = attributes_of(p);
        for (size_t k = 0; k < has.size(); ++k)
            if (has[k]) attrs.push(Value::of_string(kAttributes[k]));
        v.set("attributes", attrs.is_null() ? Value() : std::move(attrs));
        const auto set = std::find(table.begin(), table.end(), d.texset);
        v.set("set", Value::of_number(set == table.end() ? -1 : double(set - table.begin())));
        Value alpha;
        alpha.push(Value::of_number(d.alpha_mode)), alpha.push(Value::of_number(d.alpha_fix));
        v.set("alpha", std::move(alpha));
        char mask[9]; // (8 hex digits: a whole number over 31 bits is no custom property of a 3D program's)
        std::snprintf(mask, sizeof mask, "%08X", unsigned(d.fb_mask));
        v.set("fbMask", Value::of_string(mask));
        Value test;
        test.push(boolean(d.alpha_test)), test.push(Value::of_number(d.alpha_test_method));
        test.push(Value::of_number(d.alpha_test_ref)), test.push(Value::of_number(d.alpha_fail));
        v.set("alphaTest", std::move(test));
        v.set("destAlphaTest", boolean(d.dest_alpha_test));
        v.set("depthWrite", boolean(d.depth_write));
        v.set("depthTest", boolean(d.depth_test));
        v.set("cull", boolean(d.cull));
        if (d.fog_rgb) v.set("fog", Value::of_number(*d.fog_rgb));
        v.set("envC0", number_list(d.env_c0.data(), 4));
        v.set("envC1", number_list(d.env_c1.data(), 4));
        if (d.pano_set) v.set("point", number_list(d.pano.data(), 3));
        out.recipes.push_back(v.dump());
    }
    Value l = Value::empty_object();
    l.set("nodes", Value::of_number(double(s.nodes.size())));
    Value mats, sets, base, lods;
    for (const Bytes& m : s.materials) mats.push(Value::of_string(gltf_state::base64(m.data(), m.size())));
    for (const Bytes& t : s.texsets) sets.push(Value::of_string(gltf_state::base64(t.data(), t.size())));
    for (u32 i : s.texset_table) base.push(Value::of_number(i));
    for (const std::vector<u32>& t : s.lod_tables) {
        Value x;
        for (u32 i : t) x.push(Value::of_number(i));
        lods.push(std::move(x));
    }
    l.set("materials", std::move(mats));
    l.set("texsets", std::move(sets));
    l.set("texsetTable", std::move(base));
    if (!s.lod_tables.empty()) l.set("lodTables", std::move(lods));
    // The moving parts' nodes as they are (their chunks come back from the parts), and the animators' targets.
    if (!s.animators.empty()) {
        Value moving = Value::empty_object(), programs, animators;
        for (u32 n : g.animated_nodes()) {
            Value node = Value::empty_object(), ops;
            node.set("node", Value::of_number(n));
            node.set("sphere", number_list(s.nodes[n].sphere.data(), 4));
            // (each op an object: a 3D program's custom properties hold no array of numbers and text)
            for (const gtm1::SourceOp& op : s.nodes[n].program) {
                Value o = Value::empty_object();
                o.set("code", Value::of_number(op.code));
                o.set("operands", Value::of_string(gltf_state::base64(op.operands.data(), op.operands.size())));
                o.set("skipTo", Value::of_number(double(op.skip_to)));
                ops.push(std::move(o));
            }
            node.set("program", std::move(ops));
            programs.push(std::move(node));
        }
        for (const gtm1::SourceAnimator& a : s.animators) {
            Value targets;
            for (const auto& [node, op] : a.targets) {
                Value t;
                t.push(Value::of_number(node)), t.push(Value::of_number(op));
                targets.push(std::move(t));
            }
            Value x = Value::empty_object();
            x.set("targets", std::move(targets));
            animators.push(std::move(x));
        }
        moving.set("nodes", std::move(programs));
        moving.set("animators", std::move(animators));
        l.set("moving", std::move(moving));
    }
    out.layer = l.dump();
    return out;
}

namespace {

// A GS colour byte for a scene colour byte (gtm1 expand_color's inverse): 0x80 = 255, or the byte as it is.
u8 gs_byte(u32 c, bool as_is) {
    if (as_is) return u8(c);
    u32 v = (c * 128 + 127) / 255;
    while (v > 0 && std::min<u32>(255, ((v - 1) * 255 + 64) / 128) >= c) --v; // the smallest that expands to c or past it
    while (v < 128 && std::min<u32>(255, (v * 255 + 64) / 128) < c) ++v;
    return u8(v);
}

void put_float(Bytes& b, float f) {
    u8 x[4];
    std::memcpy(x, &f, 4);
    b.insert(b.end(), x, x + 4);
}
void put_u32(Bytes& b, u32 v) {
    for (int k = 0; k < 4; ++k) b.push_back(u8(v >> (8 * k)));
}

// The ops that take the GS state from `from` to `to` (what a draw of `to` needs).
void state_ops(std::vector<gtm1::SourceOp>& prog, gtm1::Draw& from, const gtm1::Draw& to) {
    auto op = [&](u8 code, Bytes operands = {}) { prog.push_back(gtm1::SourceOp{code, std::move(operands), 0}); };
    if (from.alpha_mode != to.alpha_mode || from.alpha_fix != to.alpha_fix) op(0x20, {to.alpha_mode, to.alpha_fix});
    if (from.fb_mask != to.fb_mask) {
        Bytes b;
        put_u32(b, to.fb_mask);
        op(0x24, b);
    }
    if (from.alpha_test != to.alpha_test) op(to.alpha_test ? 0x1A : 0x1B);
    if (from.alpha_test_method != to.alpha_test_method || from.alpha_test_ref != to.alpha_test_ref)
        op(0x1C, {to.alpha_test_method, to.alpha_test_ref});
    if (from.alpha_fail != to.alpha_fail) op(0x2F, {to.alpha_fail});
    if (from.dest_alpha_test != to.dest_alpha_test) op(to.dest_alpha_test ? 0x1D : 0x1E);
    if (from.depth_write != to.depth_write) op(to.depth_write ? 0x26 : 0x25);
    if (from.depth_test != to.depth_test) op(to.depth_test ? 0x17 : 0x18);
    if (from.cull != to.cull) op(to.cull ? 0x2D : 0x2E);
    if (from.fog_rgb != to.fog_rgb) {
        if (!to.fog_rgb) {
            op(0x23); // the colour the node was entered with: none
        } else {
            Bytes b;
            put_u32(b, *to.fog_rgb);
            op(0x21, b);
        }
    }
    auto vec4 = [&](u8 code1, u8 code4, const std::array<float, 4>& v, float w) {
        Bytes b;
        if (v[0] == v[1] && v[1] == v[2] && v[3] == w) {
            put_float(b, v[0]);
            op(code1, b);
        } else {
            for (float f : v) put_float(b, f);
            op(code4, b);
        }
    };
    if (from.env_c0 != to.env_c0) vec4(0x36, 0x37, to.env_c0, 1);
    if (from.env_c1 != to.env_c1) vec4(0x32, 0x33, to.env_c1, 0);
    if (to.pano_set && (!from.pano_set || from.pano != to.pano)) {
        Bytes b;
        for (float f : to.pano) put_float(b, f);
        op(0x31, b);
    }
    const u32 chunk = from.chunk, texset = from.texset;
    from = to;
    from.chunk = chunk, from.texset = texset;
}

// The draw state of a recipe.
gtm1::Draw draw_of(const Value& r) {
    gtm1::Draw d;
    auto byte = [](const Value& v, u32 fallback) { return u8(std::clamp(v.integer(int(fallback)), 0, 255)); };
    d.alpha_mode = byte(r["alpha"][0], 0x44), d.alpha_fix = byte(r["alpha"][1], 0);
    const Value& mask = r["fbMask"]; // (8 hex digits, or a number)
    d.fb_mask = mask.is_string() ? u32(std::strtoul(mask.string().c_str(), nullptr, 16)) : u32(int64_t(mask.number(0)));
    d.alpha_test = r["alphaTest"][0].integer(1) != 0;
    d.alpha_test_method = byte(r["alphaTest"][1], 6) & 7, d.alpha_test_ref = byte(r["alphaTest"][2], 0x20);
    d.alpha_fail = byte(r["alphaTest"][3], 0) & 3;
    d.dest_alpha_test = r["destAlphaTest"].integer(0) != 0;
    d.depth_write = r["depthWrite"].integer(1) != 0;
    d.depth_test = r["depthTest"].integer(1) != 0;
    d.cull = r["cull"].integer(1) != 0;
    if (r.has("fog")) d.fog_rgb = u32(r["fog"].number(0)) & 0xFFFFFF;
    for (size_t k = 0; k < 4; ++k) {
        d.env_c0[k] = float(r["envC0"][k].number(d.env_c0[k]));
        d.env_c1[k] = float(r["envC1"][k].number(d.env_c1[k]));
    }
    if (r["point"].size() == 3) {
        d.pano_set = true;
        for (size_t k = 0; k < 3; ++k) d.pano[k] = float(r["point"][k].number(0));
    }
    return d;
}

// (blob, record) of a model texture named as gtm1::decode_texture_set names them ("set<blob>_<record>"), and its
// copies ("_cut", "_mask").
std::optional<std::array<u32, 2>> texture_source(const std::string& name) {
    static const std::regex re(R"(^set(\d+)_(\d+)(_cut|_mask)?$)");
    std::smatch m;
    if (!std::regex_match(name, m, re)) return std::nullopt;
    return std::array<u32, 2>{u32(std::stoul(m[1])), u32(std::stoul(m[2]))};
}

// Triangles (vertex indices into `v`, in drawing order) as strips: each triangle k of a strip is (s[k], s[k+1],
// s[k+2]), (s[k+1], s[k], s[k+2]) for odd k, as gtm1::build_model reads them, which leaves out the triangles with
// two corners at one position. A triangle that does not go on from the strip's last edge may go on through one
// such triangle (`bridge`: its third corner one of the next triangle's), as the disc's strips do; else it starts a
// strip. A strip at most `max` long.
std::vector<std::vector<u32>> strips_of(const std::vector<std::array<u32, 3>>& tris, const std::vector<scene::Vertex>& v,
                                        size_t max, bool bridge) {
    std::vector<std::vector<u32>> out;
    auto same = [](std::array<u32, 3> a, const std::array<u32, 3>& b) {
        for (int r = 0; r < 3; ++r) {
            if (a == b) return true;
            std::rotate(a.begin(), a.begin() + 1, a.end());
        }
        return false;
    };
    auto at = [&](u32 a, u32 b) { return std::memcmp(v.at(a).pos, v.at(b).pos, 12) == 0; };
    // The triangle a strip ending p, q makes with r as triangle k.
    auto next = [](size_t k, u32 p, u32 q, u32 r) { return k & 1 ? std::array<u32, 3>{q, p, r} : std::array<u32, 3>{p, q, r}; };
    for (const std::array<u32, 3>& t : tris) {
        if (!out.empty()) {
            std::vector<u32>& s = out.back();
            const size_t k = s.size() - 2;
            const u32 p = s[s.size() - 2], q = s[s.size() - 1];
            bool joined = false;
            if (s.size() + 1 <= max)
                for (u32 r : t)
                    if (same(next(k, p, q, r), t)) {
                        s.push_back(r);
                        joined = true;
                        break;
                    }
            if (!joined && bridge && s.size() + 2 <= max)
                for (u32 x : t) {
                    if (!(at(p, q) || at(q, x) || at(p, x))) continue; // (p, q, x) is left out
                    for (u32 r : t)
                        if (r != x && same(next(k + 1, q, x, r), t)) {
                            s.push_back(x), s.push_back(r);
                            joined = true;
                            break;
                        }
                    if (joined) break;
                }
            if (joined) continue;
        }
        out.push_back({t[0], t[1], t[2]});
    }
    return out;
}

} // namespace

namespace {

// The box a node's vertices span.
struct Box {
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    void add(const float* p) {
        for (int k = 0; k < 3; ++k) lo[k] = std::min(lo[k], p[k]), hi[k] = std::max(hi[k], p[k]);
    }
    bool empty() const { return lo[0] > hi[0]; }
};

// The packets of primitive `p` (indices into `key0`, `key1` its second key frame or null) drawn as recipe `r`, with
// the packet field `mat`.
std::vector<gtm1::SourcePacket> packets_of(const std::vector<scene::Vertex>& key0, const std::vector<scene::Vertex>* key1,
                                           const std::vector<u32>& indices, const scene::Primitive& p, const Value& r, u16 mat,
                                           Box& box) {
    std::array<u32, 3> gif{};
    for (size_t k = 0; k < 3; ++k) gif[k] = u32(r["gif"][k].number(0));
    std::vector<bool> has(std::size(kAttributes), false);
    for (const Value& a : r["attributes"].items())
        for (size_t k = 0; k < std::size(kAttributes); ++k) has[k] = has[k] || a.string() == kAttributes[k];
    const bool key = has[0] || has[2] || has[4] || has[6];
    if (key && !key1) throw FormatError("course primitive: a second key frame without one");
    // PRIM.TME: the tag's PRIM field is bits 47..57 (word 1 bits 15..25), TME its bit 4.
    const bool prelit_untextured = (r["chunk"].integer(0) & 0x1F) == 0 && !((gif[1] >> 19) & 1);
    const bool as_is = prelit_untextured || (p.flags & scene::kVertexColor2x);
    auto color = [&](u32 c) {
        return std::array<u8, 4>{gs_byte(c & 0xFF, as_is), gs_byte(c >> 8 & 0xFF, as_is), gs_byte(c >> 16 & 0xFF, as_is),
                                 gs_byte(c >> 24, false)};
    };
    std::vector<std::array<u32, 3>> tris;
    for (u32 i = 0; i + 2 < p.index_count; i += 3)
        tris.push_back({indices.at(p.first_index + i), indices.at(p.first_index + i + 1), indices.at(p.first_index + i + 2)});
    // At most 64 vertices a packet, 32 with a second key frame (its positions at 0x20).
    const size_t max = has[0] ? 32 : 64;
    std::vector<gtm1::SourcePacket> out;
    gtm1::SourcePacket pk;
    // (a triangle left out in one key frame is drawn in the other: no bridges with two)
    for (const std::vector<u32>& strip : strips_of(tris, key0, max, !key)) {
        if (pk.pos.size() + strip.size() > max) out.push_back(std::move(pk)), pk = {};
        pk.mat = mat, pk.gif = gif;
        pk.strips.push_back(u32(strip.size()));
        for (u32 vi : strip) {
            const scene::Vertex& v = key0.at(vi);
            pk.pos.push_back({v.pos[0], v.pos[1], v.pos[2]});
            box.add(v.pos);
            if (has[1]) pk.normals.push_back({v.normal[0], v.normal[1], v.normal[2]});
            if (has[7]) pk.env_normals.push_back({v.normal[0], v.normal[1], v.normal[2]});
            if (has[3]) pk.colors.push_back(color(v.color));
            if (has[5]) pk.uv.push_back({v.uv[0], v.uv[1]});
            if (key) {
                const scene::Vertex& w = key1->at(vi);
                if (has[0]) pk.pos1.push_back({w.pos[0], w.pos[1], w.pos[2]});
                if (has[2]) pk.normals1.push_back({w.normal[0], w.normal[1], w.normal[2]});
                if (has[4]) pk.colors1.push_back(color(w.color));
                if (has[6]) pk.uv1.push_back({w.uv[0], w.uv[1]});
            }
        }
    }
    if (!pk.pos.empty()) out.push_back(std::move(pk));
    return out;
}

// A primitive's packet field: the recipe's, the texture record from the primitive's texture when that names one of
// set `blob` ("set<blob>_<record>").
u16 mat_of(const scene::Model& model, const scene::Primitive& p, const Value& r, int* set_blob) {
    u16 mat = u16(r["mat"].integer(0));
    if (p.texture >= 0 && size_t(p.texture) < model.textures.size() && (mat & 0x1FF) != 0x1FF)
        if (const auto src = texture_source(model.textures[size_t(p.texture)].name)) {
            if (set_blob) *set_blob = int((*src)[0]);
            mat = u16((mat & ~0x1FFu) | ((*src)[1] + 1));
        }
    return mat;
}

const Value& recipe_of(const scene::Primitive& p, const std::vector<Value>& recipes, const std::string& where) {
    if (p.recipe < 0 || size_t(p.recipe) >= recipes.size()) throw FormatError("course " + where + ": a material without native data");
    return recipes[size_t(p.recipe)];
}

void push_draw(std::vector<gtm1::SourceOp>& prog, u32 c) {
    if (c < 0x100) prog.push_back({0x04, {u8(c)}, 0});
    else prog.push_back({0x05, {u8(c), u8(c >> 8)}, 0});
}

} // namespace

gtm1::Source native_source(const scene::Model& model, const std::vector<Value>& recipes, const Value& layer,
                           const gtm1::MovingParts* moving) {
    gtm1::Source s;
    auto blob = [](const Value& v) {
        Bytes b;
        if (!gltf_state::from_base64(v.string(), b)) throw FormatError("course native data: not base64");
        return b;
    };
    if (!layer.is_object()) throw FormatError("course layer without its native data");
    for (const Value& m : layer["materials"].items()) {
        s.materials.push_back(blob(m));
        if (s.materials.back().size() != 0x50) throw FormatError("course native data: a material record of 0x50 bytes");
    }
    for (const Value& t : layer["texsets"].items())
        s.texsets.push_back(edit_texture_set(blob(t), u32(s.texsets.size()), model));
    for (const Value& i : layer["texsetTable"].items()) s.texset_table.push_back(u32(i.number(gtm1::kNoTexset)));
    for (const Value& t : layer["lodTables"].items()) {
        std::vector<u32> x;
        for (const Value& i : t.items()) x.push_back(u32(i.number(gtm1::kNoTexset)));
        s.lod_tables.push_back(std::move(x));
    }
    const int node_count = layer["nodes"].integer(0);
    if (node_count <= 0 || node_count > 0xFFFF) throw FormatError("course native data: a node count");
    s.nodes.resize(size_t(node_count));
    for (gtm1::SourceNode& n : s.nodes) n.program = {gtm1::SourceOp{0x00, {}, 0}};
    const std::vector<u32>& table = lod0_table(s);

    std::vector<bool> made(s.nodes.size(), false);
    for (const scene::Mesh& mesh : model.meshes) {
        if (mesh.primitives.empty()) continue;
        if (mesh.node < 0 || mesh.node >= node_count) throw FormatError("course mesh \"" + mesh.name + "\" without a node");
        if (made[size_t(mesh.node)]) throw FormatError("course node " + std::to_string(mesh.node) + " in more than one mesh");
        made[size_t(mesh.node)] = true;
        gtm1::SourceNode& node = s.nodes[size_t(mesh.node)];
        std::vector<gtm1::SourceOp> prog;
        prog.push_back(gtm1::SourceOp{0x0A, {}, 0}); // its points and skip below
        gtm1::Draw state = entry_state();
        state.texset = 0; // the set number in force: the table's first
        Box box;
        for (const scene::Primitive& p : mesh.primitives) {
            if (p.index_count < 3) continue;
            const Value& r = recipe_of(p, recipes, "mesh \"" + mesh.name + "\"");
            int set = r["set"].integer(0), blob_index = -1;
            const u16 mat = mat_of(model, p, r, &blob_index);
            if (blob_index >= 0) {
                const auto k = std::find(table.begin(), table.end(), u32(blob_index));
                if (k == table.end()) throw FormatError("course texture set " + std::to_string(blob_index) + " is not in the set table");
                set = int(k - table.begin());
            }
            state_ops(prog, state, draw_of(r));
            if (set >= 0 && u32(set) != state.texset) {
                if (set < 0x100) prog.push_back({0x2B, {u8(set)}, 0});
                else prog.push_back({0x2C, {u8(set), u8(set >> 8)}, 0});
                state.texset = u32(set);
            }
            gtm1::SourceChunk chunk;
            chunk.flags = u16(r["chunk"].integer(0));
            chunk.packets = packets_of(mesh.vertices, nullptr, mesh.indices, p, r, mat, box);
            if (chunk.packets.empty()) continue;
            push_draw(prog, u32(s.chunks.size()));
            s.chunks.push_back(std::move(chunk));
        }
        // The box cull: the mesh's box corners, skipping to the op after the box's end (0x0B).
        if (box.empty()) continue;
        Bytes pts(1, 8); // eight points
        for (int k = 0; k < 8; ++k)
            for (int j = 0; j < 3; ++j) put_float(pts, (k >> j & 1) ? box.hi[j] : box.lo[j]);
        prog[0].operands = pts;
        prog.push_back({0x0B, {}, 0});
        prog[0].skip_to = prog.size();
        // Back to the entry state for the next node.
        gtm1::Draw back = entry_state();
        back.pano_set = state.pano_set, back.pano = state.pano;
        state_ops(prog, state, back);
        prog.push_back({0x00, {}, 0});
        node.program = std::move(prog);
        float r = 0;
        for (int j = 0; j < 3; ++j) r += (box.hi[j] - box.lo[j]) * (box.hi[j] - box.lo[j]);
        node.sphere = {(box.lo[0] + box.hi[0]) / 2, (box.lo[1] + box.hi[1]) / 2, (box.lo[2] + box.hi[2]) / 2, std::sqrt(r) / 2};
    }

    // The moving parts: their nodes' programs as they were, each chunk they draw made from its part.
    const Value& mv = layer["moving"];
    if (!mv.is_object()) return s;
    if (!moving) throw FormatError("course layer: its moving parts are missing");
    if (moving->animators.size() != mv["animators"].size()) throw FormatError("course moving parts: the animators do not match");
    struct Use {
        size_t node, op; // the draw op
        u32 chunk;       // the chunk number it draws (a range's first)
    };
    std::map<u32, const gtm1::MovingParts::Piece*> piece_of; // chunk number -> its part
    std::vector<std::pair<u32, std::vector<gtm1::SourceOp>>> programs;
    for (const Value& n : mv["nodes"].items()) {
        const u32 node = u32(n["node"].integer(-1));
        if (node >= s.nodes.size()) throw FormatError("course moving parts: a node out of range");
        if (made[node]) throw FormatError("course node " + std::to_string(node) + " is both moving and fixed");
        made[node] = true;
        std::vector<gtm1::SourceOp> prog;
        for (const Value& o : n["program"].items()) {
            gtm1::SourceOp op; // (an object, or an array [code, operands, skip to])
            const bool obj = o.is_object();
            op.code = u8((obj ? o["code"] : o[0]).integer(0));
            op.operands = blob(obj ? o["operands"] : o[1]);
            op.skip_to = size_t(std::max(0, (obj ? o["skipTo"] : o[2]).integer(0)));
            prog.push_back(std::move(op));
        }
        for (size_t k = 0; k < 4; ++k) s.nodes[node].sphere[k] = float(n["sphere"][k].number(0));
        const gtm1::MovingParts::Node* parts = nullptr;
        for (const gtm1::MovingParts::Node& x : moving->nodes)
            if (x.node == node && x.lod == 0) parts = &x;
        if (!parts) throw FormatError("course moving parts: node " + std::to_string(node) + " is missing");
        size_t draw = 0;
        float phase = 0; // op 0x34's, as gtm1::Gtm1::run reads it
        for (const gtm1::SourceOp& op : prog) {
            if (op.code == 0x34 && op.operands.size() == 4) {
                std::memcpy(&phase, op.operands.data(), 4);
                phase = std::clamp(phase, 0.0f, 1.0f);
            }
            if (op.code != 0x04 && op.code != 0x05 && op.code != 0x35) continue;
            if (draw >= parts->draws.size()) throw FormatError("course moving parts: node " + std::to_string(node) + " draws more");
            const gtm1::MovingParts::Draw& d = parts->draws[draw++];
            const u32 operand = op.code == 0x04 ? op.operands.at(0) : u32(op.operands.at(0) | op.operands.at(1) << 8);
            const bool flip = op.code == 0x05 && d.animator >= 0 && size_t(d.animator) < moving->animators.size() &&
                              moving->animators[size_t(d.animator)].type == 5;
            u32 first = flip ? d.base : operand;
            if (op.code == 0x35 && d.pieces.size() == 1) { // a range drawn at a fixed phase: the chunk it picks
                const u32 count = u32(op.operands.at(2) | op.operands.at(3) << 8);
                if (count) first += std::min(u32(phase * float(count)), count - 1);
            }
            for (size_t j = 0; j < d.pieces.size(); ++j)
                if (!d.pieces[j].primitives.empty()) piece_of.emplace(first + u32(j), &d.pieces[j]);
        }
        programs.push_back({node, std::move(prog)});
    }
    // Their chunks in a run of their own, in their order (a flip-book's are consecutive).
    u32 lo = ~0u, hi = 0;
    for (const auto& [c, piece] : piece_of) lo = std::min(lo, c), hi = std::max(hi, c);
    for (const gtm1::MovingParts::Animator& a : moving->animators)
        if (a.type == 5 && a.end > a.first) lo = std::min<u32>(lo, a.first), hi = std::max<u32>(hi, a.end - 1u);
    const u32 base = u32(s.chunks.size());
    auto renumber = [&](u32 c) {
        if (lo == ~0u || c < lo || c > hi) throw FormatError("course moving parts: a chunk without its part");
        return base + c - lo;
    };
    if (lo != ~0u)
        for (u32 c = lo; c <= hi; ++c) {
            gtm1::SourceChunk chunk;
            if (auto it = piece_of.find(c); it != piece_of.end()) {
                const gtm1::MovingParts::Piece& piece = *it->second;
                Box box;
                for (const scene::Primitive& p : piece.primitives) {
                    if (p.index_count < 3) continue;
                    const Value& r = recipe_of(p, recipes, "moving part");
                    chunk.flags = u16(r["chunk"].integer(0));
                    for (gtm1::SourcePacket& pk : packets_of(piece.key0, &piece.key1, piece.indices, p, r, mat_of(model, p, r, nullptr), box))
                        chunk.packets.push_back(std::move(pk));
                }
            }
            s.chunks.push_back(std::move(chunk));
        }
    for (auto& [node, prog] : programs) {
        for (gtm1::SourceOp& op : prog) {
            if (op.code == 0x04 || op.code == 0x05) {
                const u32 c = renumber(op.code == 0x04 ? op.operands.at(0) : u32(op.operands.at(0) | op.operands.at(1) << 8));
                op.code = c < 0x100 && op.code == 0x04 ? 0x04 : 0x05;
                op.operands = op.code == 0x04 ? Bytes{u8(c)} : Bytes{u8(c), u8(c >> 8)};
            } else if (op.code == 0x35) {
                const u32 c = renumber(u32(op.operands.at(0) | op.operands.at(1) << 8));
                op.operands[0] = u8(c), op.operands[1] = u8(c >> 8);
            }
        }
        s.nodes[node].program = std::move(prog);
    }
    for (size_t i = 0; i < moving->animators.size(); ++i) {
        const gtm1::MovingParts::Animator& a = moving->animators[i];
        gtm1::SourceAnimator sa;
        sa.animator.type = a.type, sa.animator.speed = a.speed, sa.animator.start = a.start;
        sa.animator.first = a.first, sa.animator.end = a.end;
        if (a.type == 5 && a.end > a.first) { // chunk numbers, its start value too
            sa.animator.first = u16(renumber(a.first)), sa.animator.end = u16(renumber(a.end - 1u) + 1);
            sa.animator.start = a.start + float(base) - float(lo);
        }
        for (const Value& t : mv["animators"][i]["targets"].items())
            sa.targets.push_back({u32(t[0].integer(0)), u32(t[1].integer(0))});
        s.animators.push_back(std::move(sa));
    }
    return s;
}

namespace {

// GIF tag word 1 bits of PRIM: TME (textured) and ABE (blended).
constexpr u32 kGifTextured = 1u << 19, kGifBlended = 1u << 21;

// How a material of a model made in a 3D program draws.
enum class PlainLook : u8 { Opaque, CutOut, Blended };
PlainLook look_of(const scene::Primitive& p) {
    if (p.flags & scene::kAlphaBlend) return PlainLook::Blended;
    return p.flags & scene::kAlphaTest ? PlainLook::CutOut : PlainLook::Opaque;
}

// Passes that only work over what the exported model drew before them (reflections, sheen, frame-alpha masks), copied
// with its faces into a model of one's own: left out.
bool pass_over_another(const scene::Primitive& p) {
    return (p.flags & (scene::kEnvironmentMap | scene::kMultiplyDest | scene::kAlphaOnly | scene::kDestAlphaAdd | scene::kDepthOnly)) != 0;
}

// The texture sets of a model made in a 3D program: one record per texture and whether its alpha counts, put into sets
// of at most `capacity` GS blocks (a texture larger than that has a set of its own).
struct PlainTextures {
    std::vector<Bytes> sets;
    std::map<std::pair<int, bool>, std::array<u32, 2>> at; // (model texture, alpha kept) -> set, record
};

PlainTextures plain_textures(const scene::Model& model, u32 capacity) {
    PlainTextures out;
    std::vector<std::pair<int, bool>> uses;
    for (const scene::Mesh& mesh : model.meshes)
        for (const scene::Primitive& p : mesh.primitives) {
            if (p.index_count < 3 || p.texture < 0 || size_t(p.texture) >= model.textures.size() || pass_over_another(p)) continue;
            const scene::Texture& t = model.textures[size_t(p.texture)];
            if (!t.width || !t.height || t.rgba.size() != size_t(t.width) * t.height) continue;
            const std::pair<int, bool> key{p.texture, look_of(p) != PlainLook::Opaque};
            if (std::find(uses.begin(), uses.end(), key) == uses.end()) uses.push_back(key);
        }
    std::vector<tex1::Source> made(uses.size());
    std::vector<u32> blocks(uses.size());
    std::vector<std::string> wrong(uses.size()); // (the work must not throw)
    parallel_for(uses.size(), std::clamp(std::thread::hardware_concurrency(), 1u, 4u), [&](size_t i) {
        try {
            const scene::Texture& pic = model.textures[size_t(uses[i].first)];
            std::vector<u32> rgba(pic.rgba.begin(), pic.rgba.end());
            if (!uses[i].second)
                for (u32& c : rgba) c |= 0xFF000000u; // (an opaque material shows no alpha)
            std::vector<u32> colors = rgba;
            std::sort(colors.begin(), colors.end());
            const bool few = std::unique(colors.begin(), colors.end()) - colors.begin() <= 16;
            tex1::Texture t;
            t.psm = u32(few ? Psm::T4 : Psm::T8);
            t.width = ps2_side(pic.width), t.height = ps2_side(pic.height);
            t.tex0 = u64(1) << 34 | u64(1) << 61;  // TCC: the texels' alpha; TFX 0: times the vertex color; CLD 1
            t.tex1 = pic.nearest ? 0 : 0x60;       // bilinear, no mipmaps (as the disc's scenery)
            if (pic.clamp_u) t.clamp |= u64(2) | u64(t.width - 1) << 14; // REGION_CLAMP to the whole texture
            if (pic.clamp_v) t.clamp |= u64(2) << 2 | u64(t.height - 1) << 34;
            encode_texture(t, made[i], rgba, pic.width, pic.height, t.width, t.height);
            made[i].textures.push_back(std::move(t));
            blocks[i] = tex1::set_blocks(tex1::write_tex1(made[i]));
        } catch (const std::exception& e) {
            wrong[i] = e.what()[0] ? e.what() : "cannot be written";
        }
    });
    for (size_t i = 0; i < uses.size(); ++i)
        if (!wrong[i].empty()) throw FormatError("course model: texture \"" + model.textures[size_t(uses[i].first)].name + "\": " + wrong[i]);
    std::vector<tex1::Source> sets;
    std::vector<u32> used;
    for (size_t i = 0; i < uses.size(); ++i) {
        size_t k = 0;
        while (k < sets.size() && (used[k] + blocks[i] > capacity || sets[k].textures.size() >= 0x1FE)) ++k;
        if (k == sets.size()) sets.emplace_back(), used.push_back(0);
        tex1::Source& set = sets[k];
        tex1::Texture& t = made[i].textures[0];
        for (u32& p : t.palettes) p += u32(set.palettes.size());
        set.palettes.insert(set.palettes.end(), made[i].palettes.begin(), made[i].palettes.end());
        out.at[uses[i]] = {u32(k), u32(set.textures.size())};
        set.textures.push_back(std::move(t));
        used[k] += blocks[i];
    }
    for (const tex1::Source& set : sets) out.sets.push_back(tex1::write_tex1(set));
    return out;
}

} // namespace

gtm1::Source plain_source(const scene::Model& model, ByteSpan like, std::vector<PlainTexture>* placed) {
    const gtm1::Source t = gtm1::source_of(gtm1::Gtm1::parse(like));
    // The template: a pre-lit packet, one without a texture if there is one (the two kinds differ in PRIM.TME and the
    // chunk's color scale bit 0x100: a textured packet's colors are times the texel, 0x80 = 1.0, the others' as they are).
    const gtm1::SourceChunk* chunk = nullptr;
    const gtm1::SourcePacket* packet = nullptr;
    for (const bool textured : {false, true}) {
        for (const gtm1::SourceChunk& c : t.chunks) {
            if (packet) break;
            if ((c.flags & 0x1F) != 0) continue;
            for (const gtm1::SourcePacket& p : c.packets)
                if (bool(p.gif[1] & kGifTextured) == textured && !p.colors.empty() && p.normals.empty() && p.pos1.empty() &&
                    p.env_normals.empty() && (textured ? !p.uv.empty() : (p.mat & 0x1FF) == 0)) {
                    chunk = &c, packet = &p;
                    break;
                }
        }
    }
    if (!packet) throw FormatError("course model without native data: the course it is made on has no pre-lit draw to take");
    const u16 material = u16(packet->mat & ~0x1FFu), flags = u16(chunk->flags & ~0x100u);
    gtm1::Source s;
    s.materials = t.materials;
    // Its texture sets: each at most as large as the course's largest.
    u32 capacity = 0;
    for (const Bytes& set : t.texsets)
        if (Tex1::is_tex1(set)) capacity = std::max(capacity, tex1::set_blocks(set));
    PlainTextures textures = plain_textures(model, capacity);
    s.texsets = std::move(textures.sets);
    for (u32 i = 0; i < s.texsets.size(); ++i) s.texset_table.push_back(i);
    if (!s.texsets.empty()) s.lod_tables.assign(t.lod_tables.size(), s.texset_table);
    if (placed)
        for (const auto& [use, where] : textures.at) placed->push_back({use.first, where[0], where[1]});

    // One node of a mesh's primitives: the blended ones, or the others.
    auto node_of = [&](const scene::Mesh& mesh, bool blended) {
        gtm1::SourceNode node;
        Box box;
        // Its points where the object stands; an object scaled by a negative factor has its faces turned round.
        const auto& m = mesh.transform;
        const bool mirrored = double(m[0]) * (double(m[5]) * m[10] - double(m[9]) * m[6]) - double(m[4]) * (double(m[1]) * m[10] - double(m[9]) * m[2]) +
                                  double(m[8]) * (double(m[1]) * m[6] - double(m[5]) * m[2]) < 0;
        std::vector<gtm1::SourceOp> prog;
        prog.push_back(gtm1::SourceOp{0x0A, {}, 0}); // its points and skip below
        gtm1::Draw state = entry_state();
        state.texset = 0; // the set number in force: the table's first
        for (const scene::Primitive& p : mesh.primitives) {
            const PlainLook look = look_of(p);
            if (p.index_count < 3 || pass_over_another(p) || (look == PlainLook::Blended) != blended) continue;
            const auto tex = textures.at.find({p.texture, look != PlainLook::Opaque});
            const bool textured = tex != textures.at.end();
            gtm1::Draw want = entry_state();
            want.cull = !(p.flags & scene::kDoubleSided); // (glTF doubleSided: both faces)
            if (look == PlainLook::CutOut) // (glTF: drawn where alpha >= the cutoff; the GS test: > its reference)
                want.alpha_test_ref = u8(std::clamp(int(std::ceil((p.alpha_ref < 0 ? 0.5f : p.alpha_ref) * 128)) - 1, 0, 0x7F));
            if (look == PlainLook::Blended) {
                want.alpha_test_ref = 0, want.depth_write = false;
                if (p.flags & scene::kAdditive) want.alpha_mode = 0x48; // Cs * As + Cd
                if (p.flags & scene::kAlphaFailBlend) // (foliage copied from the disc's: its solid texels write depth, its soft edges blend)
                    want.depth_write = !(p.flags & scene::kNoDepthWrite), want.alpha_fail = 3,
                    want.alpha_test_ref = u8(std::clamp(int(std::lround(p.alpha_ref * 128 - 0.5f)), 0, 0x7F));
            }
            std::vector<std::array<u32, 3>> tris;
            for (u32 i = 0; i + 2 < p.index_count; i += 3) {
                tris.push_back({mesh.indices.at(p.first_index + i), mesh.indices.at(p.first_index + i + 1),
                                mesh.indices.at(p.first_index + i + 2)});
                if (mirrored) std::swap(tris.back()[1], tris.back()[2]);
            }
            // (a flat color is the GS's as it is, 0xFF full; a color times a texel 0x80 = 1.0)
            const bool as_is = !textured || (p.flags & scene::kVertexColor2x);
            gtm1::SourceChunk c;
            c.flags = textured ? flags : u16(flags | 0x100);
            std::array<u32, 3> gif = packet->gif;
            gif[1] = (gif[1] & ~(kGifTextured | kGifBlended)) | (textured ? kGifTextured : 0) | (blended ? kGifBlended : 0);
            gtm1::SourcePacket pk;
            for (const std::vector<u32>& strip : strips_of(tris, mesh.vertices, 64, true)) {
                if (pk.pos.size() + strip.size() > 64) c.packets.push_back(std::move(pk)), pk = {};
                pk.mat = u16(material | (textured ? tex->second[1] + 1 : 0)), pk.gif = gif;
                pk.strips.push_back(u32(strip.size()));
                for (u32 vi : strip) {
                    const scene::Vertex& v = mesh.vertices.at(vi);
                    const std::array<float, 3> at{m[0] * v.pos[0] + m[4] * v.pos[1] + m[8] * v.pos[2] + m[12],
                                                  m[1] * v.pos[0] + m[5] * v.pos[1] + m[9] * v.pos[2] + m[13],
                                                  m[2] * v.pos[0] + m[6] * v.pos[1] + m[10] * v.pos[2] + m[14]};
                    if (!std::isfinite(at[0]) || !std::isfinite(at[1]) || !std::isfinite(at[2]))
                        throw FormatError("course model: \"" + mesh.name + "\" has a point that is no number");
                    pk.pos.push_back({at[0], at[1], at[2]});
                    box.add(at.data());
                    pk.colors.push_back({gs_byte(v.color & 0xFF, as_is), gs_byte(v.color >> 8 & 0xFF, as_is), gs_byte(v.color >> 16 & 0xFF, as_is),
                                         look == PlainLook::Opaque ? u8(0x80) : gs_byte(v.color >> 24, false)});
                    pk.uv.push_back({v.uv[0], v.uv[1]});
                }
            }
            if (!pk.pos.empty()) c.packets.push_back(std::move(pk));
            if (c.packets.empty()) continue;
            state_ops(prog, state, want);
            if (textured && tex->second[0] != state.texset) {
                const u32 set = tex->second[0];
                if (set < 0x100) prog.push_back({0x2B, {u8(set)}, 0});
                else prog.push_back({0x2C, {u8(set), u8(set >> 8)}, 0});
                state.texset = set;
            }
            push_draw(prog, u32(s.chunks.size()));
            s.chunks.push_back(std::move(c));
        }
        if (box.empty()) {
            node.program = {gtm1::SourceOp{0x00, {}, 0}};
        } else {
            Bytes pts(1, 8); // eight points
            for (int k = 0; k < 8; ++k)
                for (int j = 0; j < 3; ++j) put_float(pts, (k >> j & 1) ? box.hi[j] : box.lo[j]);
            prog[0].operands = pts;
            prog.push_back({0x0B, {}, 0});
            prog[0].skip_to = prog.size();
            state_ops(prog, state, entry_state()); // (back to the entry state for the next node)
            prog.push_back({0x00, {}, 0});
            node.program = std::move(prog);
            float r = 0;
            for (int j = 0; j < 3; ++j) r += (box.hi[j] - box.lo[j]) * (box.hi[j] - box.lo[j]);
            node.sphere = {(box.lo[0] + box.hi[0]) / 2, (box.lo[1] + box.hi[1]) / 2, (box.lo[2] + box.hi[2]) / 2, std::sqrt(r) / 2};
        }
        return node;
    };
    for (const scene::Mesh& mesh : model.meshes) s.nodes.push_back(node_of(mesh, false));
    // The see-through faces after everything solid, so what stands behind them is drawn already.
    for (const scene::Mesh& mesh : model.meshes)
        if (std::any_of(mesh.primitives.begin(), mesh.primitives.end(), [](const scene::Primitive& p) { return look_of(p) == PlainLook::Blended && !pass_over_another(p); }))
            s.nodes.push_back(node_of(mesh, true));
    if (s.nodes.empty() || s.nodes.size() > 0xFFFF) throw FormatError("course model without native data: no meshes, or too many");
    if (s.chunks.size() > 0xFFFF) throw FormatError("course model without native data: too many meshes and materials");
    return s;
}

} // namespace gt3r::course
