#include "test_framework.h"

#include "render/block_compress.h"
#include "render/gpu_context.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

using namespace gt3r;
using namespace gt3r::render;

namespace {

inline u32 pack_rgba(int r, int g, int b, int a) {
    return u32(r & 0xFF) | (u32(g & 0xFF) << 8) | (u32(b & 0xFF) << 16) | (u32(a & 0xFF) << 24);
}

inline u32 get_bits(const u8 block[16], int pos, int n) {
    u32 v = 0;
    for (int b = 0; b < n; ++b) {
        const int p = pos + b;
        v |= u32((block[p >> 3] >> (p & 7)) & 1u) << b;
    }
    return v;
}

// Independent spec-exact decoder for BC7 Mode 6.
bool decode_bc7_mode6(const u8 block[16], u32 out[16]) {
    if (get_bits(block, 0, 7) != 0x40u) return false;
    static constexpr int kW4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
    int e0[4], e1[4];
    e0[0] = int(get_bits(block, 7, 7));
    e1[0] = int(get_bits(block, 14, 7));
    e0[1] = int(get_bits(block, 21, 7));
    e1[1] = int(get_bits(block, 28, 7));
    e0[2] = int(get_bits(block, 35, 7));
    e1[2] = int(get_bits(block, 42, 7));
    e0[3] = int(get_bits(block, 49, 7));
    e1[3] = int(get_bits(block, 56, 7));
    const int p0 = int(get_bits(block, 63, 1));
    const int p1 = int(get_bits(block, 64, 1));
    for (int c = 0; c < 4; ++c) {
        e0[c] = (e0[c] << 1) | p0;
        e1[c] = (e1[c] << 1) | p1;
    }
    for (int i = 0; i < 16; ++i) {
        const int idx = i == 0 ? int(get_bits(block, 65, 3)) : int(get_bits(block, 68 + 4 * (i - 1), 4));
        const int w = kW4[idx];
        int ch[4];
        for (int c = 0; c < 4; ++c) ch[c] = ((64 - w) * e0[c] + w * e1[c] + 32) >> 6;
        out[i] = pack_rgba(ch[0], ch[1], ch[2], ch[3]);
    }
    return true;
}

// Independent spec-exact decoder for the ASTC 4x4 LDR modes we emit (Void-Extent, CEM 8 3-bit, CEM 12 2-bit).
bool decode_astc_4x4(const u8 block[16], u32 out[16]) {
    if (get_bits(block, 0, 9) == 0x1FCu) {
        // Void-Extent 2D LDR
        if (get_bits(block, 9, 1) != 0 || get_bits(block, 10, 2) != 3) return false;
        const int r = int(get_bits(block, 64, 16) >> 8);
        const int g = int(get_bits(block, 80, 16) >> 8);
        const int b = int(get_bits(block, 96, 16) >> 8);
        const int a = int(get_bits(block, 112, 16) >> 8);
        const u32 c = pack_rgba(r, g, b, a);
        for (int i = 0; i < 16; ++i) out[i] = c;
        return true;
    }
    const u32 bm = get_bits(block, 0, 11);
    const u32 parts = get_bits(block, 11, 2);
    const u32 cem = get_bits(block, 13, 4);
    if (parts != 0) return false;
    auto get_rev = [&](int& rev_pos, int n) -> u32 {
        u32 v = 0;
        for (int b = 0; b < n; ++b) {
            const int p = 127 - rev_pos++;
            v |= u32((block[p >> 3] >> (p & 7)) & 1u) << b;
        }
        return v;
    };
    if (bm == 0x053u && cem == 8u) {
        static constexpr int kW3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
        int e0[3] = {int(get_bits(block, 17, 8)), int(get_bits(block, 33, 8)), int(get_bits(block, 49, 8))};
        int e1[3] = {int(get_bits(block, 25, 8)), int(get_bits(block, 41, 8)), int(get_bits(block, 57, 8))};
        if (e0[0] + e0[1] + e0[2] > e1[0] + e1[1] + e1[2]) return false; // blue-contraction should never trigger
        int rev = 0;
        for (int i = 0; i < 16; ++i) {
            const int w = kW3[get_rev(rev, 3)];
            int ch[3];
            for (int c = 0; c < 3; ++c) ch[c] = ((64 - w) * e0[c] + w * e1[c] + 32) >> 6;
            out[i] = pack_rgba(ch[0], ch[1], ch[2], 255);
        }
        return true;
    }
    if (bm == 0x042u && cem == 12u) {
        static constexpr int kW2[4] = {0, 21, 43, 64};
        int e0[4] = {int(get_bits(block, 17, 8)), int(get_bits(block, 33, 8)), int(get_bits(block, 49, 8)), int(get_bits(block, 65, 8))};
        int e1[4] = {int(get_bits(block, 25, 8)), int(get_bits(block, 41, 8)), int(get_bits(block, 57, 8)), int(get_bits(block, 73, 8))};
        if (e0[0] + e0[1] + e0[2] > e1[0] + e1[1] + e1[2]) return false;
        int rev = 0;
        for (int i = 0; i < 16; ++i) {
            const int w = kW2[get_rev(rev, 2)];
            int ch[4];
            for (int c = 0; c < 4; ++c) ch[c] = ((64 - w) * e0[c] + w * e1[c] + 32) >> 6;
            out[i] = pack_rgba(ch[0], ch[1], ch[2], ch[3]);
        }
        return true;
    }
    return false;
}

// Independent spec-exact decoder for BC3 / DXT5.
void decode_bc3(const u8 block[16], u32 out[16]) {
    const int a0 = block[0], a1 = block[1];
    int apal[8] = {a0, a1, 0, 0, 0, 0, 0, 0};
    if (a0 > a1) {
        for (int k = 1; k <= 6; ++k) apal[k + 1] = ((7 - k) * a0 + k * a1) / 7;
    } else {
        for (int k = 1; k <= 4; ++k) apal[k + 1] = ((5 - k) * a0 + k * a1) / 5;
        apal[6] = 0, apal[7] = 255;
    }
    u64 abits = 0;
    std::memcpy(&abits, block, 8);
    abits >>= 16;

    const u16 c0 = u16(block[8] | (block[9] << 8));
    const u16 c1 = u16(block[10] | (block[11] << 8));
    auto up = [](u16 c, int rgb[3]) {
        const int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
        rgb[0] = (r << 3) | (r >> 2);
        rgb[1] = (g << 2) | (g >> 4);
        rgb[2] = (b << 3) | (b >> 2);
    };
    int cpal[4][3];
    up(c0, cpal[0]);
    up(c1, cpal[1]);
    for (int k = 0; k < 3; ++k) {
        cpal[2][k] = (2 * cpal[0][k] + cpal[1][k]) / 3;
        cpal[3][k] = (cpal[0][k] + 2 * cpal[1][k]) / 3;
    }
    u32 cbits = 0;
    std::memcpy(&cbits, block + 12, 4);
    for (int i = 0; i < 16; ++i) {
        const int ai = int((abits >> (3 * i)) & 7u);
        const int ci = int((cbits >> (2 * i)) & 3u);
        out[i] = pack_rgba(cpal[ci][0], cpal[ci][1], cpal[ci][2], apal[ai]);
    }
}

double image_psnr(const std::vector<u32>& a, const std::vector<u32>& b) {
    double sq = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            const int d = int((a[i] >> (8 * c)) & 0xFFu) - int((b[i] >> (8 * c)) & 0xFFu);
            sq += double(d * d);
        }
    }
    const double mse = sq / double(a.size() * 4);
    return mse == 0.0 ? 999.0 : 10.0 * std::log10((255.0 * 255.0) / mse);
}

} // namespace

TEST(block_compress_round_trip_quality) {
    // 1. Constant block accuracy
    u32 solid[16];
    for (int i = 0; i < 16; ++i) solid[i] = pack_rgba(181, 42, 97, 255);
    u8 enc[16];
    u32 dec[16];

    encode_bc7_mode6_block(solid, enc);
    CHECK(decode_bc7_mode6(enc, dec));
    for (int i = 0; i < 16; ++i) {
        for (int c = 0; c < 4; ++c) {
            const int d = std::abs(int((solid[i] >> (8 * c)) & 0xFFu) - int((dec[i] >> (8 * c)) & 0xFFu));
            CHECK(d <= 1);
        }
    }

    encode_astc_4x4_block(solid, enc);
    CHECK(decode_astc_4x4(enc, dec));
    for (int i = 0; i < 16; ++i) CHECK(dec[i] == solid[i]); // Void-Extent is bit-exact

    // 2. Smooth 64x64 car-paint & decal gradient + alpha ramp
    constexpr u32 kW = 64, kH = 64;
    std::vector<u32> opaque_img(kW * kH), alpha_img(kW * kH);
    for (u32 y = 0; y < kH; ++y) {
        for (u32 x = 0; x < kW; ++x) {
            const int r = int((x * 255) / (kW - 1));
            const int g = int((y * 200) / (kH - 1));
            const int b = int(((x + y) * 120) / (kW + kH - 2));
            const int a = (x < 32) ? 255 : int(((x - 32) * 255) / 31);
            opaque_img[y * kW + x] = pack_rgba(r, g, b, 255);
            alpha_img[y * kW + x] = pack_rgba(r, g, b, a);
        }
    }

    auto test_img = [&](BlockFormat fmt, const std::vector<u32>& img, double min_psnr) {
        std::vector<u8> bytes;
        compress_rgba_blocks(fmt, img.data(), kW, kH, bytes);
        CHECK(bytes.size() == block_compressed_size(kW, kH));
        CHECK(bytes.size() == img.size()); // 4x smaller than RGBA8 (4 bytes/px -> 1 byte/px)
        std::vector<u32> recon(kW * kH);
        const u32 bw = kW / 4, bh = kH / 4;
        for (u32 by = 0; by < bh; ++by) {
            for (u32 bx = 0; bx < bw; ++bx) {
                const u8* blk = bytes.data() + size_t(by * bw + bx) * 16;
                u32 tile[16];
                if (fmt == BlockFormat::BC7) CHECK(decode_bc7_mode6(blk, tile));
                else if (fmt == BlockFormat::ASTC_4x4) CHECK(decode_astc_4x4(blk, tile));
                else decode_bc3(blk, tile);
                for (u32 ty = 0; ty < 4; ++ty)
                    for (u32 tx = 0; tx < 4; ++tx) recon[(by * 4 + ty) * kW + (bx * 4 + tx)] = tile[ty * 4 + tx];
            }
        }
        const double psnr = image_psnr(img, recon);
        CHECK(psnr >= min_psnr);
    };

    test_img(BlockFormat::BC7, opaque_img, 41.5);
    test_img(BlockFormat::BC7, alpha_img, 41.5);
    test_img(BlockFormat::ASTC_4x4, opaque_img, 41.5);
    test_img(BlockFormat::ASTC_4x4, alpha_img, 41.0);
    test_img(BlockFormat::BC3, opaque_img, 39.0);
    test_img(BlockFormat::BC3, alpha_img, 39.0);

    // 2b. Linear gradient along one axis: BC7 Mode 6 should exceed 50 dB.
    std::vector<u32> linear_img(kW * kH);
    for (u32 y = 0; y < kH; ++y)
        for (u32 x = 0; x < kW; ++x)
            linear_img[y * kW + x] = pack_rgba(int(x * 4), int(x * 3), int(255 - x * 3), 255);
    test_img(BlockFormat::BC7, linear_img, 50.0);
    test_img(BlockFormat::ASTC_4x4, linear_img, 47.0);
    test_img(BlockFormat::BC3, linear_img, 42.0);

    // 3. Mip-tail dimensions (< 4x4)
    for (u32 dim : {1u, 2u, 3u}) {
        std::vector<u32> tiny(dim * dim, pack_rgba(120, 180, 240, 255));
        std::vector<u8> bytes;
        compress_rgba_blocks(BlockFormat::BC7, tiny.data(), dim, dim, bytes);
        CHECK(bytes.size() == 16);
        CHECK(decode_bc7_mode6(bytes.data(), dec));
        compress_rgba_blocks(BlockFormat::ASTC_4x4, tiny.data(), dim, dim, bytes);
        CHECK(bytes.size() == 16);
        CHECK(decode_astc_4x4(bytes.data(), dec));
        CHECK(dec[0] == tiny[0]);
    }
}

TEST(block_compress_keeps_opaque_and_clear) {
    // The renderer compares alpha with exact values: an opaque block stays 255 and a clear one 0, whatever its colors.
    u32 seed = 1;
    const auto next = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    for (int n = 0; n < 4000; ++n)
        for (u32 alpha : {0u, 255u}) {
            u32 block[16], dec[16];
            const u32 base = next();
            for (u32& c : block) c = ((n % 4 == 0 ? base : next()) & 0xFFFFFFu) | (alpha << 24);
            u8 enc[16];
            bool ok = true;
            const auto same = [&] {
                for (u32 c : dec) ok &= (c >> 24) == alpha;
            };
            encode_bc7_mode6_block(block, enc), ok &= decode_bc7_mode6(enc, dec), same();
            encode_astc_4x4_block(block, enc), ok &= decode_astc_4x4(enc, dec), same();
            encode_bc3_block(block, enc), decode_bc3(enc, dec), same();
            CHECK(ok);
        }
    const u32 solid[3] = {0xFF000000u, 0xFFFFFFFFu, 0xFF123456u}, cut[3] = {0xFF000000u, 0xFEFFFFFFu, 0xFF123456u};
    CHECK(opaque_texels(solid, 3));
    CHECK(!opaque_texels(cut, 3));
}

TEST(block_compress_gpu_check) {
    // The check a GPU passes before its compressed textures are used, on the decoders above in the GPU's place.
    std::vector<std::vector<u32>> levels{check_picture()};
    CHECK(opaque_texels(levels[0].data(), levels[0].size()));
    for (u32 side = kCheckSide; side > 1; side /= 2) levels.push_back(half_size(levels.back().data(), side, side));
    enum class Fault { None, Shifted, Swapped, Level, Black, Alpha };
    for (BlockFormat f : {BlockFormat::BC7, BlockFormat::ASTC_4x4, BlockFormat::BC3})
        for (Fault fault : {Fault::None, Fault::Shifted, Fault::Swapped, Fault::Level, Fault::Black, Fault::Alpha}) {
            std::vector<u32> drawn;
            for (size_t l = 0; l < levels.size(); ++l) {
                const u32 side = kCheckSide >> l, blocks = (side + 3) / 4;
                std::vector<u8> bytes;
                compress_rgba_blocks(f, levels[l].data(), side, side, bytes);
                for (u32 y = 0; y < kCheckTile; ++y)
                    for (u32 x = 0; x < kCheckTile; ++x) {
                        const u32 tx = check_texel(x, side), ty = check_texel(y, side);
                        // (Shifted: one level's blocks read from a row further on)
                        const u32 by = fault == Fault::Shifted && l == 2 ? (ty / 4 + 1) % blocks : ty / 4;
                        const u8* block = bytes.data() + size_t(by * blocks + tx / 4) * 16;
                        u32 dec[16];
                        if (f == BlockFormat::BC7) CHECK(decode_bc7_mode6(block, dec));
                        else if (f == BlockFormat::ASTC_4x4) CHECK(decode_astc_4x4(block, dec));
                        else decode_bc3(block, dec);
                        u32 c = dec[(ty % 4) * 4 + tx % 4];
                        if (fault == Fault::Swapped) c = (c & 0xFF00FF00u) | (c & 0xFF) << 16 | (c >> 16 & 0xFF);
                        if (fault == Fault::Level && l == 8) c = levels[0][0];
                        if (fault == Fault::Black && l == 9) c = 0xFF000000u;
                        if (fault == Fault::Alpha) c &= 0xFEFFFFFFu;
                        drawn.push_back(c);
                    }
            }
            const CheckResult r = check_drawn(drawn, levels);
            CHECK(r.ok == (fault == Fault::None));
            if (fault == Fault::None) std::printf("  %s: off by %d at most (level %d)\n", block_format_name(f), r.worst, r.worst_level);
        }
    CHECK(!check_drawn({}, levels).ok);
}
