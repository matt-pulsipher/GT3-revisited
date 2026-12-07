#include "formats/model/gtm1_writer.h"

#include "formats/ps2/vif.h"
#include "formats/tex1.h"

#include <algorithm>
#include <cstring>
#include <map>

namespace gt3r::gtm1 {

namespace {

void put16(Bytes& b, size_t o, u32 v) { b[o] = u8(v), b[o + 1] = u8(v >> 8); }
void put32(Bytes& b, size_t o, u32 v) {
    for (int k = 0; k < 4; ++k) b[o + size_t(k)] = u8(v >> (8 * k));
}
void add32(Bytes& b, u32 v) {
    b.resize(b.size() + 4);
    put32(b, b.size() - 4, v);
}
void addf(Bytes& b, float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    add32(b, v);
}
void align(Bytes& b, size_t a) { b.resize((b.size() + a - 1) / a * a, 0); }

// The program of the node at `start`, op by op, with each op's offset (and the end: the offset past op 0x00).
std::vector<SourceOp> parse_program(ByteSpan d, size_t start, std::vector<size_t>& at) {
    std::vector<SourceOp> ops;
    std::vector<size_t> skips; // per op 0x0A: the offset it jumps to
    size_t pc = start;
    for (;;) {
        if (pc >= d.size()) throw FormatError("GTM1 program runs off the end");
        SourceOp op;
        op.code = d[pc];
        at.push_back(pc);
        size_t a = pc + 1;
        if (op.code == 0x00) {
            ops.push_back(std::move(op));
            at.push_back(a);
            break;
        }
        size_t n = 0;
        if (op.code == 0x0A) {
            n = 1 + 12 * size_t(d[a]);
            const size_t f = a + n;
            skips.push_back(f + size_t(s32(s16(rd16(d, f)))));
            op.skip_to = skips.size() - 1; // resolved below
            op.operands.assign(d.begin() + ptrdiff_t(a), d.begin() + ptrdiff_t(a + n));
            ops.push_back(std::move(op));
            pc = a + n + 2;
            continue;
        }
        const int fixed = fixed_operand_bytes(op.code);
        if (fixed < 0) throw FormatError("GTM1 program op not written: branches and calls"); // 0x06-0x09, unknown
        n = size_t(fixed);
        if (a + n > d.size()) throw FormatError("GTM1 program runs off the end");
        op.operands.assign(d.begin() + ptrdiff_t(a), d.begin() + ptrdiff_t(a + n));
        ops.push_back(std::move(op));
        pc = a + n;
    }
    for (SourceOp& op : ops)
        if (op.code == 0x0A) {
            const size_t target = skips[op.skip_to];
            auto it = std::find(at.begin(), at.end(), target);
            if (it == at.end()) throw FormatError("GTM1 box cull jumps into an op");
            op.skip_to = size_t(it - at.begin()); // (the end: ops.size())
        }
    return ops;
}

template <typename T, size_t N> void floats_of(const ps2::VifUnpack& u, std::vector<std::array<T, N>>& out) {
    for (const std::array<float, 4>& v : ps2::unpack_floats(u)) {
        std::array<T, N> a{};
        for (size_t k = 0; k < N; ++k) a[k] = v[k];
        out.push_back(a);
    }
}

SourcePacket packet_of(const Gtm1& g, const Packet& pk) {
    SourcePacket p;
    p.mat = pk.mat;
    for (const ps2::VifCommand& c : ps2::parse_vif(g.data.subspan(pk.offset, size_t(pk.qwc) * 16))) {
        if (!c.is_unpack()) continue;
        const ps2::VifUnpack u = c.unpack();
        const bool v3 = u.vn == 2 && u.vl == 0, v2 = u.vn == 1 && u.vl == 0, c8 = u.vn == 3 && u.vl == 2;
        if (u.addr == 0xC0 && u.count == 1) {
            for (size_t k = 0; k < 3; ++k) p.gif[k] = rd32(u.data, 4 * k);
            p.gif[0] &= ~0x7FFFu; // (NLOOP: the vertex count)
        } else if (u.addr == 0x00 && v3) floats_of(u, p.pos);
        else if (u.addr == 0x20 && v3) floats_of(u, p.pos1);
        else if (u.addr == 0x40 && u.vn == 0 && u.vl == 2) {
            const std::vector<std::array<u32, 4>> w = ps2::unpack_words(u);
            for (size_t i = 1; !w.empty() && i <= w[0][0] && i < w.size(); ++i) p.strips.push_back(w[i][0] / 3 + 2);
        } else if (u.addr == 0x80 && v3) floats_of(u, p.normals);
        else if (u.addr == 0xA0 && v3) floats_of(u, p.normals1);
        else if ((u.addr == 0x80 || u.addr == 0xA0) && c8) {
            for (size_t i = 0; i < u.count; ++i) {
                std::array<u8, 4> col{};
                std::copy_n(u.data.begin() + ptrdiff_t(4 * i), 4, col.begin());
                (u.addr == 0x80 ? p.colors : p.colors1).push_back(col);
            }
        } else if (u.addr == 0x40 && v2) floats_of(u, p.uv);
        else if (u.addr == 0x60 && v2) floats_of(u, p.uv1);
        else if (u.addr == 0x40 && v3) floats_of(u, p.env_normals);
        else throw FormatError("GTM1 packet: an UNPACK not written");
    }
    return p;
}

// The size of the set at `off`: a Tex1's own, else (a set without textures) its 0x80-byte header.
size_t texset_size(ByteSpan d, u32 off) {
    const size_t n = Tex1::is_tex1(d.subspan(off)) ? rd32(d, off + 0xC) : 0x80;
    return std::min(n, d.size() - off);
}

// The VIF code of an UNPACK (usn and flg set, as every course packet's).
u32 unpack_code(u32 vn, u32 vl, u32 count, u32 addr, bool masked) {
    return (0x60u | (masked ? 0x10u : 0u) | vn << 2 | vl) << 24 | (count & 0xFF) << 16 | addr | 1u << 14 | 1u << 15;
}

Bytes packet_bytes(const SourcePacket& p) {
    const size_t n = p.vertex_count();
    if (n == 0 || n > 255) throw FormatError("GTM1 packet: 1 to 255 vertices");
    Bytes b;
    auto check = [&](size_t sz) {
        if (sz && sz != n) throw FormatError("GTM1 packet: attribute counts differ");
    };
    check(p.pos1.size()), check(p.normals.size()), check(p.normals1.size()), check(p.colors.size());
    check(p.colors1.size()), check(p.uv.size()), check(p.uv1.size()), check(p.env_normals.size());
    auto v3 = [&](u32 addr, const std::vector<std::array<float, 3>>& v, bool masked) {
        if (v.empty()) return;
        add32(b, unpack_code(2, 0, u32(n), addr, masked));
        for (const auto& x : v)
            for (float f : x) addf(b, f);
    };
    auto v2 = [&](u32 addr, const std::vector<std::array<float, 2>>& v) {
        if (v.empty()) return;
        add32(b, unpack_code(1, 0, u32(n), addr, true));
        for (const auto& x : v)
            for (float f : x) addf(b, f);
    };
    auto c8 = [&](u32 addr, const std::vector<std::array<u8, 4>>& v) {
        if (v.empty()) return;
        add32(b, unpack_code(3, 2, u32(n), addr, false));
        for (const auto& x : v) b.insert(b.end(), x.begin(), x.end());
    };
    add32(b, unpack_code(2, 0, 1, 0xC0, false));
    add32(b, (p.gif[0] & ~0x7FFFu) | u32(n));
    add32(b, p.gif[1]), add32(b, p.gif[2]);
    v3(0x00, p.pos, false);
    v3(0x20, p.pos1, false);
    // The strip table: the count, then (vertices - 2) x 3 per strip.
    size_t total = 0;
    for (u32 s : p.strips) {
        if (s < 3 || s > 87) throw FormatError("GTM1 packet: a strip of 3 to 87 vertices");
        total += s;
    }
    if (total != n || p.strips.size() > 254) throw FormatError("GTM1 packet: strips do not cover the vertices");
    add32(b, unpack_code(0, 2, u32(p.strips.size() + 1), 0x40, false));
    b.push_back(u8(p.strips.size()));
    for (u32 s : p.strips) b.push_back(u8((s - 2) * 3));
    align(b, 4);
    v3(0x80, p.normals, false);
    c8(0x80, p.colors);
    v3(0xA0, p.normals1, false);
    c8(0xA0, p.colors1);
    v2(0x40, p.uv);
    v3(0x40, p.env_normals, true);
    v2(0x60, p.uv1);
    align(b, 16); // NOP padding (code 0)
    return b;
}

} // namespace

void append_op(Bytes& out, const SourceOp& op, s16 skip) {
    out.push_back(op.code);
    out.insert(out.end(), op.operands.begin(), op.operands.end());
    if (op.code == 0x0A) out.push_back(u8(u16(skip))), out.push_back(u8(u16(skip) >> 8));
}

Source source_of(const Gtm1& g) {
    const ByteSpan d = g.data;
    if (!g.inverse_bind.empty() || !g.paint_materials.empty()) throw FormatError("GTM1: skinned and painted models not written");
    Source s;
    std::vector<std::vector<size_t>> at(g.nodes.size());
    for (size_t i = 0; i < g.nodes.size(); ++i) {
        SourceNode n;
        n.sphere = g.spheres[i];
        n.program = parse_program(d, g.nodes[i], at[i]);
        s.nodes.push_back(std::move(n));
    }
    for (const Chunk& c : g.chunks) {
        SourceChunk sc;
        sc.flags = c.flags;
        for (const Packet& p : c.packets) sc.packets.push_back(packet_of(g, p));
        s.chunks.push_back(std::move(sc));
    }
    for (u32 i = 0, tab = rd32(d, 0x28); tab && i < rd16(d, 0x14); ++i)
        s.materials.emplace_back(d.begin() + ptrdiff_t(tab + 0x50 * i), d.begin() + ptrdiff_t(tab + 0x50 * (i + 1)));
    // Texture sets: each distinct offset once.
    std::map<u32, u32> set_at;
    auto set_index = [&](u32 off) -> u32 {
        if (off == 0) return kNoTexset;
        auto [it, added] = set_at.emplace(off, u32(s.texsets.size()));
        if (added) {
            const size_t n = texset_size(d, off);
            s.texsets.emplace_back(d.begin() + ptrdiff_t(off), d.begin() + ptrdiff_t(off + n));
        }
        return it->second;
    };
    const u32 sets = rd16(d, 0x16);
    for (u32 i = 0, tab = rd32(d, 0x2C); i < sets; ++i) s.texset_table.push_back(set_index(rd32(d, tab + 4 * i)));
    if (const u32 lod = rd32(d, 0x34))
        for (u32 v = 0; v < rd16(d, 0x18); ++v) {
            std::vector<u32> t;
            for (u32 i = 0, tab = rd32(d, lod + 4 * v); i < sets; ++i) t.push_back(set_index(rd32(d, tab + 4 * i)));
            s.lod_tables.push_back(std::move(t));
        }
    // Animator targets: the op whose operand each writes.
    for (const Gtm1::Animator& a : g.animators) {
        SourceAnimator sa;
        sa.animator = a;
        sa.animator.targets.clear();
        for (u32 t : a.targets) {
            bool found = false;
            for (size_t n = 0; n < at.size() && !found; ++n)
                for (size_t k = 0; k + 1 < at[n].size(); ++k)
                    if (at[n][k] + 1 == t) {
                        sa.targets.push_back({u32(n), u32(k)});
                        found = true;
                        break;
                    }
            if (!found) throw FormatError("GTM1 animator target is not an op's operand");
        }
        s.animators.push_back(std::move(sa));
    }
    return s;
}

Bytes write_gtm1(const Source& s) {
    Bytes b(0x50, 0);
    std::memcpy(b.data(), "GTM1", 4);
    put16(b, 0x10, u32(s.nodes.size()));
    put16(b, 0x12, u32(s.chunks.size()));
    put16(b, 0x14, u32(s.materials.size()));
    put16(b, 0x16, u32(s.texset_table.size()));
    put16(b, 0x18, u32(s.lod_tables.size()));
    if (!s.materials.empty()) {
        put32(b, 0x28, u32(b.size()));
        for (const Bytes& m : s.materials) {
            if (m.size() != 0x50) throw FormatError("GTM1 material: 0x50 bytes");
            b.insert(b.end(), m.begin(), m.end());
        }
    }
    const size_t node_tab = b.size();
    put32(b, 0x20, u32(node_tab));
    b.resize(b.size() + 4 * s.nodes.size(), 0);
    const size_t chunk_tab = b.size();
    put32(b, 0x24, u32(chunk_tab));
    b.resize(b.size() + 4 * s.chunks.size(), 0);
    put32(b, 0x30, u32(b.size()));
    for (const SourceNode& n : s.nodes)
        for (float f : n.sphere) addf(b, f);
    // Programs: each op's offset kept for the animators' targets.
    std::vector<std::vector<size_t>> op_at(s.nodes.size());
    for (size_t i = 0; i < s.nodes.size(); ++i) {
        const std::vector<SourceOp>& prog = s.nodes[i].program;
        if (prog.empty() || prog.back().code != 0x00) throw FormatError("GTM1 program: ends with op 0x00");
        put32(b, node_tab + 4 * i, u32(b.size()));
        std::vector<size_t>& at = op_at[i];
        size_t o = b.size();
        for (const SourceOp& op : prog) {
            at.push_back(o);
            o += 1 + op.operands.size() + (op.code == 0x0A ? 2 : 0);
        }
        at.push_back(o);
        for (size_t k = 0; k < prog.size(); ++k) {
            const SourceOp& op = prog[k];
            s16 skip = 0;
            if (op.code == 0x0A) {
                if (op.skip_to > prog.size()) throw FormatError("GTM1 box cull jumps past the program");
                const size_t field = at[k] + 1 + op.operands.size();
                skip = s16(ptrdiff_t(at[op.skip_to]) - ptrdiff_t(field));
            }
            append_op(b, op, skip);
        }
    }
    // Chunks.
    for (size_t i = 0; i < s.chunks.size(); ++i) {
        const SourceChunk& c = s.chunks[i];
        align(b, 16);
        const size_t at = b.size();
        put32(b, chunk_tab + 4 * i, u32(at));
        b.resize(b.size() + 16 + 8 * c.packets.size(), 0);
        u32 verts = 0, tris = 0;
        for (size_t k = 0; k < c.packets.size(); ++k) {
            align(b, 16);
            const Bytes pk = packet_bytes(c.packets[k]);
            put32(b, at + 16 + 8 * k, u32(b.size() - at));
            put16(b, at + 20 + 8 * k, u32(pk.size() / 16));
            put16(b, at + 22 + 8 * k, c.packets[k].mat);
            b.insert(b.end(), pk.begin(), pk.end());
            verts += u32(c.packets[k].vertex_count());
            for (u32 n : c.packets[k].strips) tris += n - 2;
        }
        put16(b, at + 8, c.flags);
        put16(b, at + 10, u32(c.packets.size()));
        put16(b, at + 12, verts);
        put16(b, at + 14, tris);
    }
    // Animators: u32 count, u32 entry offsets[count], the entries.
    if (!s.animators.empty()) {
        align(b, 16);
        const size_t list = b.size();
        put32(b, 0x3C, u32(list));
        add32(b, u32(s.animators.size()));
        b.resize(b.size() + 4 * s.animators.size(), 0);
        for (size_t i = 0; i < s.animators.size(); ++i) {
            const SourceAnimator& sa = s.animators[i];
            const Gtm1::Animator& a = sa.animator;
            put32(b, list + 4 + 4 * i, u32(b.size()));
            add32(b, u32(a.type) | u32(sa.targets.size()) << 16);
            addf(b, a.speed);
            if (a.type == 5) add32(b, u32(a.first) | u32(a.end) << 16);
            addf(b, a.start);
            addf(b, a.start); // the run-time value
            for (auto [node, op] : sa.targets) {
                if (node >= op_at.size() || op + 1 >= op_at[node].size()) throw FormatError("GTM1 animator target out of range");
                add32(b, u32(op_at[node][op] + 1));
            }
        }
    }
    // Texture-LOD tables, the set table, the sets.
    std::vector<size_t> set_fields; // (where each set's offset goes, set index)
    std::vector<u32> set_of;
    auto table = [&](const std::vector<u32>& t) {
        for (u32 x : t) {
            set_fields.push_back(b.size()), set_of.push_back(x);
            add32(b, 0);
        }
    };
    if (!s.lod_tables.empty()) {
        align(b, 16);
        const size_t lod = b.size();
        put32(b, 0x34, u32(lod));
        b.resize(b.size() + 4 * s.lod_tables.size(), 0);
        for (size_t v = 0; v < s.lod_tables.size(); ++v) {
            if (s.lod_tables[v].size() != s.texset_table.size()) throw FormatError("GTM1 texture-LOD table: one entry per set");
            put32(b, lod + 4 * v, u32(b.size()));
            table(s.lod_tables[v]);
        }
    }
    put32(b, 0x2C, u32(b.size()));
    table(s.texset_table);
    std::vector<u32> set_at(s.texsets.size());
    for (size_t i = 0; i < s.texsets.size(); ++i) {
        align(b, 64);
        set_at[i] = u32(b.size());
        b.insert(b.end(), s.texsets[i].begin(), s.texsets[i].end());
    }
    for (size_t k = 0; k < set_fields.size(); ++k) {
        if (set_of[k] == kNoTexset) continue;
        if (set_of[k] >= set_at.size()) throw FormatError("GTM1 texture set table names no set");
        put32(b, set_fields[k], set_at[set_of[k]]);
    }
    align(b, 16);
    return b;
}

} // namespace gt3r::gtm1
