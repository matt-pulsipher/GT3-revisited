#include "render/block_compress.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace gt3r::render {

namespace {

inline void unpack_rgba(u32 p, int out[4]) {
    out[0] = int(p & 0xFFu);
    out[1] = int((p >> 8) & 0xFFu);
    out[2] = int((p >> 16) & 0xFFu);
    out[3] = int((p >> 24) & 0xFFu);
}

inline int clamp255(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }

// Finds a principal axis in `C` channels (3 = RGB, 4 = RGBA) using the bounding-box diagonal
// plus one covariance power-iteration step, then computes extremal endpoints along that axis.
template <int C>
void fit_endpoints(const int px[16][4], float e0[4], float e1[4]) {
    float mean[4] = {0, 0, 0, 0};
    int lo[4] = {255, 255, 255, 255}, hi[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < C; ++c) {
            mean[c] += float(px[i][c]);
            if (px[i][c] < lo[c]) lo[c] = px[i][c];
            if (px[i][c] > hi[c]) hi[c] = px[i][c];
        }
    }
    for (int c = 0; c < C; ++c) mean[c] *= (1.0f / 16.0f);

    float dir[4] = {0, 0, 0, 0};
    float len2 = 0.0f;
    for (int c = 0; c < C; ++c) {
        dir[c] = float(hi[c] - lo[c]);
        len2 += dir[c] * dir[c];
    }
    if (len2 < 1e-6f) {
        for (int c = 0; c < C; ++c) e0[c] = e1[c] = mean[c];
        return;
    }

    // One covariance power-iteration step to orient the axis along anti-correlated channels.
    float ndir[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; ++i) {
        float d[4];
        float dot = 0.0f;
        for (int c = 0; c < C; ++c) {
            d[c] = float(px[i][c]) - mean[c];
            dot += d[c] * dir[c];
        }
        for (int c = 0; c < C; ++c) ndir[c] += d[c] * dot;
    }
    float nlen2 = 0.0f;
    for (int c = 0; c < C; ++c) nlen2 += ndir[c] * ndir[c];
    if (nlen2 > 1e-6f) {
        for (int c = 0; c < C; ++c) dir[c] = ndir[c];
    }

    float min_t = 1e30f, max_t = -1e30f;
    int min_i = 0, max_i = 0;
    for (int i = 0; i < 16; ++i) {
        float t = 0.0f;
        for (int c = 0; c < C; ++c) t += (float(px[i][c]) - mean[c]) * dir[c];
        if (t < min_t) min_t = t, min_i = i;
        if (t > max_t) max_t = t, max_i = i;
    }
    for (int c = 0; c < C; ++c) {
        e0[c] = float(px[min_i][c]);
        e1[c] = float(px[max_i][c]);
    }
}

// One closed-form least-squares refinement of endpoints (e0, e1) given normalized weights in [0, 1].
template <int C>
void refine_endpoints_lsq(const int px[16][4], const float w[16], float e0[4], float e1[4]) {
    float a00 = 0.0f, a01 = 0.0f, a11 = 0.0f;
    float b0[4] = {0, 0, 0, 0}, b1[4] = {0, 0, 0, 0};
    for (int i = 0; i < 16; ++i) {
        const float wi = w[i], om = 1.0f - wi;
        a00 += om * om;
        a01 += om * wi;
        a11 += wi * wi;
        for (int c = 0; c < C; ++c) {
            const float v = float(px[i][c]);
            b0[c] += om * v;
            b1[c] += wi * v;
        }
    }
    const float det = a00 * a11 - a01 * a01;
    if (std::fabs(det) < 1e-4f) return;
    const float inv = 1.0f / det;
    for (int c = 0; c < C; ++c) {
        e0[c] = std::clamp((a11 * b0[c] - a01 * b1[c]) * inv, 0.0f, 255.0f);
        e1[c] = std::clamp((a00 * b1[c] - a01 * b0[c]) * inv, 0.0f, 255.0f);
    }
}

inline void store_le64(u8* dst, u64 v) { std::memcpy(dst, &v, 8); }

// Extract a 4x4 pixel tile from (bx*4, by*4), clamping at image edges for < 4x4 mip tails.
inline void fetch_tile(const u32* rgba, u32 w, u32 h, u32 bx, u32 by, u32 tile[16]) {
    const u32 x0 = bx * 4, y0 = by * 4;
    if (x0 + 4 <= w && y0 + 4 <= h) {
        for (u32 y = 0; y < 4; ++y) std::memcpy(tile + y * 4, rgba + size_t(y0 + y) * w + x0, 16);
    } else {
        for (u32 y = 0; y < 4; ++y) {
            const u32 sy = std::min(y0 + y, h - 1);
            for (u32 x = 0; x < 4; ++x) tile[y * 4 + x] = rgba[size_t(sy) * w + std::min(x0 + x, w - 1)];
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// BC7 Mode 6 (1 subset, 7-bit RGBA endpoints + unique p-bits, 4-bit weights)
// ---------------------------------------------------------------------------
void encode_bc7_mode6_block(const u32 block[16], u8 out[16]) {
    static constexpr int kW4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

    // Fast path: constant block (all 16 texels identical).
    bool same = true;
    for (int i = 1; i < 16; ++i) {
        if (block[i] != block[0]) {
            same = false;
            break;
        }
    }
    if (same) {
        int c[4];
        unpack_rgba(block[0], c);
        const int ones = (c[0] & 1) + (c[1] & 1) + (c[2] & 1) + (c[3] & 1);
        const int p0 = c[3] == 255 ? 1 : c[3] == 0 ? 0 : ones >= 2 ? 1 : 0; // (opaque and clear stay exactly so)
        u32 q0[4];
        for (int k = 0; k < 4; ++k) q0[k] = u32(std::clamp((c[k] - p0 + 1) >> 1, 0, 127));
        u64 lo = 0x40uLL;
        int bit = 7;
        auto put = [&](u64 val, int n) {
            lo |= (val << bit);
            bit += n;
        };
        for (int k = 0; k < 4; ++k) {
            put(q0[k], 7);
            put(q0[k], 7);
        }
        put(u64(p0), 1); // bit 63
        const u64 hi = u64(p0); // bit 64 = P1; indices 65..127 are 0
        store_le64(out, lo);
        store_le64(out + 8, hi);
        return;
    }

    int px[16][4];
    for (int i = 0; i < 16; ++i) unpack_rgba(block[i], px[i]);

    float e0[4], e1[4];
    fit_endpoints<4>(px, e0, e1);

    auto project = [&](const float a[4], const float b[4], u8 idx[16], float wf[16]) {
        float dir[4], len2 = 0.0f;
        for (int c = 0; c < 4; ++c) {
            dir[c] = b[c] - a[c];
            len2 += dir[c] * dir[c];
        }
        if (len2 < 1e-6f) {
            for (int i = 0; i < 16; ++i) idx[i] = 0, wf[i] = 0.0f;
            return;
        }
        const float inv = 15.0f / len2;
        for (int i = 0; i < 16; ++i) {
            float dot = 0.0f;
            for (int c = 0; c < 4; ++c) dot += (float(px[i][c]) - a[c]) * dir[c];
            const int q = std::clamp(int(std::lround(dot * inv)), 0, 15);
            idx[i] = u8(q);
            wf[i] = float(kW4[q]) * (1.0f / 64.0f);
        }
    };

    u8 idx[16];
    float wf[16];
    project(e0, e1, idx, wf);
    refine_endpoints_lsq<4>(px, wf, e0, e1);

    // The endpoints' lowest bit is one for all four channels: an opaque block keeps alpha 255 with it set, a clear one 0
    // with it clear.
    int alpha_lo = 255, alpha_hi = 0;
    for (int i = 0; i < 16; ++i) alpha_lo = std::min(alpha_lo, px[i][3]), alpha_hi = std::max(alpha_hi, px[i][3]);
    const int p_first = alpha_lo == 255 ? 1 : 0, p_last = alpha_hi == 0 ? 0 : 1;
    int q0[4], q1[4], p0 = 0, p1 = 0;
    auto quant_ep = [&](const float ef[4], int q[4], int& pbit) {
        int best_err = 1 << 30;
        for (int p = p_first; p <= p_last; ++p) {
            int err = 0, cand[4];
            for (int c = 0; c < 4; ++c) {
                const int v = int(std::lround(ef[c]));
                const int qc = std::clamp((v - p + 1) >> 1, 0, 127);
                const int recon = (qc << 1) | p;
                const int d = v - recon;
                err += d * d;
                cand[c] = qc;
            }
            if (err < best_err) {
                best_err = err;
                pbit = p;
                for (int c = 0; c < 4; ++c) q[c] = cand[c];
            }
        }
    };
    quant_ep(e0, q0, p0);
    quant_ep(e1, q1, p1);

    float rf0[4], rf1[4];
    for (int c = 0; c < 4; ++c) {
        rf0[c] = float((q0[c] << 1) | p0);
        rf1[c] = float((q1[c] << 1) | p1);
    }
    project(rf0, rf1, idx, wf);

    // Anchor index 0 must have MSB == 0 (idx[0] < 8); swap endpoints & invert indices if needed.
    if (idx[0] >= 8) {
        for (int c = 0; c < 4; ++c) std::swap(q0[c], q1[c]);
        std::swap(p0, p1);
        for (int i = 0; i < 16; ++i) idx[i] = u8(15 - idx[i]);
    }

    // Pack BC7 Mode 6 into 128 bits:
    //   bits  0..6  : 0x40 (mode 6)
    //   bits  7..62 : R0,R1,G0,G1,B0,B1,A0,A1 (7 bits each)
    //   bit  63     : P0
    //   bit  64     : P1
    //   bits 65..67 : idx[0] (3 bits, MSB implicitly 0)
    //   bits 68..127: idx[1..15] (4 bits each)
    u64 lo = 0x40uLL;
    lo |= u64(q0[0]) << 7;
    lo |= u64(q1[0]) << 14;
    lo |= u64(q0[1]) << 21;
    lo |= u64(q1[1]) << 28;
    lo |= u64(q0[2]) << 35;
    lo |= u64(q1[2]) << 42;
    lo |= u64(q0[3]) << 49;
    lo |= u64(q1[3]) << 56;
    lo |= u64(p0) << 63;

    u64 hi = u64(p1);
    hi |= u64(idx[0] & 7u) << 1;
    for (int i = 1; i < 16; ++i) hi |= u64(idx[i] & 15u) << (4 * i);

    store_le64(out, lo);
    store_le64(out + 8, hi);
}

// ---------------------------------------------------------------------------
// ASTC 4x4 LDR (Void-Extent for constant blocks; 1-partition CEM 8 + 3-bit
// weights for opaque blocks; 1-partition CEM 12 + 2-bit weights for alpha)
// ---------------------------------------------------------------------------
void encode_astc_4x4_block(const u32 block[16], u8 out[16]) {
    bool same = true;
    bool opaque = ((block[0] >> 24) == 255u);
    for (int i = 1; i < 16; ++i) {
        if (block[i] != block[0]) same = false;
        if ((block[i] >> 24) != 255u) opaque = false;
    }
    if (same) {
        // Bit-exact LDR 2D Void-Extent block.
        int c[4];
        unpack_rgba(block[0], c);
        const u64 lo = 0xFFFFFFFFFFFFFDFCuLL;
        const u64 hi = u64(c[0] * 257) | (u64(c[1] * 257) << 16) | (u64(c[2] * 257) << 32) | (u64(c[3] * 257) << 48);
        store_le64(out, lo);
        store_le64(out + 8, hi);
        return;
    }

    int px[16][4];
    for (int i = 0; i < 16; ++i) unpack_rgba(block[i], px[i]);

    u8 bytes[16]{};
    auto put_bits = [&](int pos, u32 val, int n) {
        for (int b = 0; b < n; ++b) {
            if ((val >> b) & 1u) {
                const int p = pos + b;
                bytes[p >> 3] |= u8(1u << (p & 7));
            }
        }
    };
    auto put_weight_bits_rev = [&](int& rev_pos, u32 val, int n) {
        // ASTC stores the weight bitstream in reverse bit order starting at bit 127 down.
        for (int b = 0; b < n; ++b) {
            if ((val >> b) & 1u) {
                const int p = 127 - rev_pos;
                bytes[p >> 3] |= u8(1u << (p & 7));
            }
            ++rev_pos;
        }
    };

    if (opaque) {
        // Opaque block: CEM = 8 (LDR RGB Direct, 6 x 8-bit endpoints = 48 bits),
        // 4x4 weight grid with 3-bit weights (0..7, 48 bits).
        // block_mode: D=0, H=0, B=0 (W=4), A=2 (H=4), R=0b111 (3-bit) -> 0x053.
        static constexpr int kW3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
        float e0[4], e1[4];
        fit_endpoints<3>(px, e0, e1);
        auto project3 = [&](const float a[4], const float b[4], u8 idx[16], float wf[16]) {
            float dir[3], len2 = 0.0f;
            for (int c = 0; c < 3; ++c) dir[c] = b[c] - a[c], len2 += dir[c] * dir[c];
            if (len2 < 1e-6f) {
                for (int i = 0; i < 16; ++i) idx[i] = 0, wf[i] = 0.0f;
                return;
            }
            const float inv = 7.0f / len2;
            for (int i = 0; i < 16; ++i) {
                float dot = 0.0f;
                for (int c = 0; c < 3; ++c) dot += (float(px[i][c]) - a[c]) * dir[c];
                const int q = std::clamp(int(std::lround(dot * inv)), 0, 7);
                idx[i] = u8(q);
                wf[i] = float(kW3[q]) * (1.0f / 64.0f);
            }
        };
        u8 idx[16];
        float wf[16];
        project3(e0, e1, idx, wf);
        refine_endpoints_lsq<3>(px, wf, e0, e1);
        u32 ep0[3], ep1[3];
        float rf0[4], rf1[4];
        for (int c = 0; c < 3; ++c) {
            ep0[c] = u32(clamp255(int(std::lround(e0[c]))));
            ep1[c] = u32(clamp255(int(std::lround(e1[c]))));
            rf0[c] = float(ep0[c]);
            rf1[c] = float(ep1[c]);
        }
        project3(rf0, rf1, idx, wf);

        // CEM 8 blue-contraction rule: ensure sum(RGB0) <= sum(RGB1) for direct RGB decoding.
        if (ep0[0] + ep0[1] + ep0[2] > ep1[0] + ep1[1] + ep1[2]) {
            for (int c = 0; c < 3; ++c) std::swap(ep0[c], ep1[c]);
            for (int i = 0; i < 16; ++i) idx[i] = u8(7 - idx[i]);
        }

        put_bits(0, 0x053u, 11);
        put_bits(11, 0u, 2);  // 1 partition
        put_bits(13, 8u, 4);  // CEM 8 = LDR RGB Direct
        put_bits(17, ep0[0], 8);
        put_bits(25, ep1[0], 8);
        put_bits(33, ep0[1], 8);
        put_bits(41, ep1[1], 8);
        put_bits(49, ep0[2], 8);
        put_bits(57, ep1[2], 8);
        int rev = 0;
        for (int i = 0; i < 16; ++i) put_weight_bits_rev(rev, idx[i], 3);
    } else {
        // Alpha block: CEM = 12 (LDR RGBA Direct, 8 x 8-bit endpoints = 64 bits),
        // 4x4 weight grid with 2-bit weights (0..3, 32 bits).
        // block_mode: D=0, H=0, B=0 (W=4), A=2 (H=4), R=0b100 (2-bit) -> 0x042.
        static constexpr int kW2[4] = {0, 21, 43, 64};
        float e0[4], e1[4];
        fit_endpoints<4>(px, e0, e1);
        auto project2 = [&](const float a[4], const float b[4], u8 idx[16], float wf[16]) {
            float dir[4], len2 = 0.0f;
            for (int c = 0; c < 4; ++c) dir[c] = b[c] - a[c], len2 += dir[c] * dir[c];
            if (len2 < 1e-6f) {
                for (int i = 0; i < 16; ++i) idx[i] = 0, wf[i] = 0.0f;
                return;
            }
            const float inv = 3.0f / len2;
            for (int i = 0; i < 16; ++i) {
                float dot = 0.0f;
                for (int c = 0; c < 4; ++c) dot += (float(px[i][c]) - a[c]) * dir[c];
                const int q = std::clamp(int(std::lround(dot * inv)), 0, 3);
                idx[i] = u8(q);
                wf[i] = float(kW2[q]) * (1.0f / 64.0f);
            }
        };
        u8 idx[16];
        float wf[16];
        project2(e0, e1, idx, wf);
        refine_endpoints_lsq<4>(px, wf, e0, e1);
        u32 ep0[4], ep1[4];
        float rf0[4], rf1[4];
        for (int c = 0; c < 4; ++c) {
            ep0[c] = u32(clamp255(int(std::lround(e0[c]))));
            ep1[c] = u32(clamp255(int(std::lround(e1[c]))));
            rf0[c] = float(ep0[c]);
            rf1[c] = float(ep1[c]);
        }
        project2(rf0, rf1, idx, wf);

        // CEM 12 blue-contraction rule: ensure sum(RGB0) <= sum(RGB1) for direct RGBA decoding.
        if (ep0[0] + ep0[1] + ep0[2] > ep1[0] + ep1[1] + ep1[2]) {
            for (int c = 0; c < 4; ++c) std::swap(ep0[c], ep1[c]);
            for (int i = 0; i < 16; ++i) idx[i] = u8(3 - idx[i]);
        }

        put_bits(0, 0x042u, 11);
        put_bits(11, 0u, 2);  // 1 partition
        put_bits(13, 12u, 4); // CEM 12 = LDR RGBA Direct
        put_bits(17, ep0[0], 8);
        put_bits(25, ep1[0], 8);
        put_bits(33, ep0[1], 8);
        put_bits(41, ep1[1], 8);
        put_bits(49, ep0[2], 8);
        put_bits(57, ep1[2], 8);
        put_bits(65, ep0[3], 8);
        put_bits(73, ep1[3], 8);
        int rev = 0;
        for (int i = 0; i < 16; ++i) put_weight_bits_rev(rev, idx[i], 2);
    }

    std::memcpy(out, bytes, 16);
}

// ---------------------------------------------------------------------------
// BC3 / DXT5 (8-byte BC4 alpha + 8-byte BC1 4-color RGB565)
// ---------------------------------------------------------------------------
void encode_bc3_block(const u32 block[16], u8 out[16]) {
    int px[16][4];
    int amin = 255, amax = 0;
    for (int i = 0; i < 16; ++i) {
        unpack_rgba(block[i], px[i]);
        if (px[i][3] < amin) amin = px[i][3];
        if (px[i][3] > amax) amax = px[i][3];
    }

    u64 abits = 0;
    if (amin == amax) {
        abits = u64(amax) | (u64(amax) << 8);
    } else {
        const u32 a0 = u32(amax), a1 = u32(amin);
        abits = u64(a0) | (u64(a1) << 8);
        const float span = float(amax - amin);
        static constexpr u8 kMap[8] = {1, 7, 6, 5, 4, 3, 2, 0};
        for (int i = 0; i < 16; ++i) {
            const int q = std::clamp(int(std::lround(float(px[i][3] - amin) * (7.0f / span))), 0, 7);
            abits |= u64(kMap[q]) << (16 + 3 * i);
        }
    }
    store_le64(out, abits);

    auto pack565 = [](int r, int g, int b) -> u16 {
        return u16(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
    };
    auto unpack565 = [](u16 c, float rgb[3]) {
        const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
        rgb[0] = float((r << 3) | (r >> 2));
        rgb[1] = float((g << 2) | (g >> 4));
        rgb[2] = float((b << 3) | (b >> 2));
    };

    float e0[4], e1[4];
    fit_endpoints<3>(px, e0, e1);
    auto project_bc1 = [&](const float a[3], const float b[3], u8 idx[16], float wf[16]) {
        static constexpr float kW[4] = {0.0f, 1.0f / 3.0f, 2.0f / 3.0f, 1.0f};
        float dir[3], len2 = 0.0f;
        for (int c = 0; c < 3; ++c) dir[c] = b[c] - a[c], len2 += dir[c] * dir[c];
        if (len2 < 1e-6f) {
            for (int i = 0; i < 16; ++i) idx[i] = 0, wf[i] = 0.0f;
            return;
        }
        const float inv = 3.0f / len2;
        for (int i = 0; i < 16; ++i) {
            float dot = 0.0f;
            for (int c = 0; c < 3; ++c) dot += (float(px[i][c]) - a[c]) * dir[c];
            const int q = std::clamp(int(std::lround(dot * inv)), 0, 3);
            idx[i] = u8(q);
            wf[i] = kW[q];
        }
    };
    u8 idx[16];
    float wf[16];
    project_bc1(e0, e1, idx, wf);
    refine_endpoints_lsq<3>(px, wf, e0, e1);

    u16 c0 = pack565(clamp255(int(std::lround(e0[0]))), clamp255(int(std::lround(e0[1]))), clamp255(int(std::lround(e0[2]))));
    u16 c1 = pack565(clamp255(int(std::lround(e1[0]))), clamp255(int(std::lround(e1[1]))), clamp255(int(std::lround(e1[2]))));
    if (c0 < c1) std::swap(c0, c1);
    u32 cbits = 0;
    if (c0 != c1) {
        float r0[3], r1[3];
        unpack565(c0, r0);
        unpack565(c1, r1);
        project_bc1(r0, r1, idx, wf);
        static constexpr u32 kBc1[4] = {0, 2, 3, 1};
        for (int i = 0; i < 16; ++i) cbits |= kBc1[idx[i]] << (2 * i);
    }
    const u64 col = u64(c0) | (u64(c1) << 16) | (u64(cbits) << 32);
    store_le64(out + 8, col);
}

const char* block_format_name(BlockFormat fmt) {
    switch (fmt) {
    case BlockFormat::BC7: return "BC7";
    case BlockFormat::ASTC_4x4: return "ASTC 4x4";
    case BlockFormat::BC3: return "BC3";
    case BlockFormat::None: break;
    }
    return "none";
}

bool opaque_texels(const u32* rgba, size_t count) {
    return std::all_of(rgba, rgba + count, [](u32 c) { return (c >> 24) == 255; });
}

std::vector<u32> check_picture() {
    std::vector<u32> out(size_t(kCheckSide) * kCheckSide);
    for (u32 y = 0; y < kCheckSide; ++y)
        for (u32 x = 0; x < kCheckSide; ++x) {
            u32 h = (x / 8) * 0x9E3779B1u ^ (y / 8) * 0x85EBCA77u;
            h = (h ^ (h >> 15)) * 0xC2B2AE3Du;
            out[size_t(y) * kCheckSide + x] = (h >> 31) ? 0xFF28C8E6u : 0xFFD25014u; // (R, G, B: 230, 200, 40 and 20, 80, 210)
        }
    return out;
}

CheckResult check_drawn(const std::vector<u32>& drawn, const std::vector<std::vector<u32>>& levels) {
    // A block's texels lie up to a sixth of its colors' distance from its four steps (BC3): 35 of 210. A wrong one is off
    // by most of the distance.
    constexpr int kAllowed = 56;
    CheckResult r;
    const size_t tile = size_t(kCheckTile) * kCheckTile;
    if (levels.empty() || drawn.size() != tile * levels.size()) return r;
    bool opaque = true;
    for (size_t l = 0; l < levels.size(); ++l) {
        const u32 side = std::max(1u, kCheckSide >> l);
        if (levels[l].size() != size_t(side) * side) return r;
        for (u32 y = 0; y < kCheckTile; ++y)
            for (u32 x = 0; x < kCheckTile; ++x) {
                const u32 want = levels[l][size_t(check_texel(y, side)) * side + check_texel(x, side)];
                const u32 got = drawn[tile * l + size_t(y) * kCheckTile + x];
                for (int c = 0; c < 32; c += 8) {
                    const int d = std::abs(int((want >> c) & 255) - int((got >> c) & 255));
                    if (d > r.worst) r.worst = d, r.worst_level = int(l);
                }
                opaque &= (got >> 24) == 255;
            }
    }
    r.ok = opaque && r.worst <= kAllowed;
    return r;
}

void compress_rgba_blocks(BlockFormat fmt, const u32* rgba, u32 w, u32 h, std::vector<u8>& out) {
    if (fmt == BlockFormat::None || w == 0 || h == 0) {
        out.clear();
        return;
    }
    const u32 bw = (w + 3) / 4;
    const u32 bh = (h + 3) / 4;
    out.resize(size_t(bw) * bh * 16);

    auto encode_rows = [&](u32 y0, u32 y1) {
        u32 tile[16];
        for (u32 by = y0; by < y1; ++by) {
            u8* row_out = out.data() + size_t(by) * bw * 16;
            for (u32 bx = 0; bx < bw; ++bx) {
                fetch_tile(rgba, w, h, bx, by, tile);
                u8* dst = row_out + size_t(bx) * 16;
                switch (fmt) {
                case BlockFormat::BC7: encode_bc7_mode6_block(tile, dst); break;
                case BlockFormat::ASTC_4x4: encode_astc_4x4_block(tile, dst); break;
                case BlockFormat::BC3: encode_bc3_block(tile, dst); break;
                case BlockFormat::None: break;
                }
            }
        }
    };

    const size_t total_blocks = size_t(bw) * bh;
    const unsigned hw = std::min<unsigned>(std::max<unsigned>(1, std::thread::hardware_concurrency()), 8);
    if (total_blocks >= 4096 && hw > 1 && bh >= 8) {
        const unsigned threads = std::min<unsigned>(hw, bh / 4);
        std::vector<std::thread> pool;
        pool.reserve(threads - 1);
        for (unsigned t = 1; t < threads; ++t) {
            const u32 y0 = u32((size_t(bh) * t) / threads);
            const u32 y1 = u32((size_t(bh) * (t + 1)) / threads);
            pool.emplace_back(encode_rows, y0, y1);
        }
        encode_rows(0, u32(size_t(bh) / threads));
        for (std::thread& th : pool) th.join();
    } else {
        encode_rows(0, bh);
    }
}

} // namespace gt3r::render
