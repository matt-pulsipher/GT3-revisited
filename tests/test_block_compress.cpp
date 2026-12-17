#include "test_framework.h"

#include "render/block_cache.h"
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

// `fmt` blocks of a picture `blocks_x` x `blocks_y` blocks, decoded whole (the partial blocks' texels too): BC7 and
// BC3 by the decoders above, ASTC by astcenc's own.
std::vector<u32> decode_blocks(BlockFormat fmt, const std::vector<u8>& bytes, u32 blocks_x, u32 blocks_y) {
    const u32 side = block_side(fmt), w = blocks_x * side, h = blocks_y * side;
    std::vector<u32> out(size_t(w) * h);
    if (is_astc(fmt)) {
        CHECK(decompress_astc_blocks(fmt, bytes.data(), bytes.size(), w, h, out));
        return out;
    }
    for (u32 by = 0; by < blocks_y; ++by)
        for (u32 bx = 0; bx < blocks_x; ++bx) {
            const u8* blk = bytes.data() + size_t(by * blocks_x + bx) * 16;
            u32 tile[16];
            if (fmt == BlockFormat::BC7) CHECK(decode_bc7_mode6(blk, tile));
            else decode_bc3(blk, tile);
            for (u32 ty = 0; ty < 4; ++ty)
                for (u32 tx = 0; tx < 4; ++tx) out[size_t(by * 4 + ty) * w + bx * 4 + tx] = tile[ty * 4 + tx];
        }
    return out;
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

    for (BlockFormat f : {BlockFormat::ASTC_4x4, BlockFormat::ASTC_6x6}) {
        // (a constant block is a void-extent one: exact)
        const std::vector<u32> flat(36, solid[0]);
        std::vector<u8> bytes;
        compress_rgba_blocks(f, flat.data(), 6, 6, bytes);
        CHECK(bytes.size() == block_compressed_size(f, 6, 6));
        std::vector<u32> back;
        CHECK(decompress_astc_blocks(f, bytes.data(), bytes.size(), 6, 6, back));
        for (u32 c : back) CHECK(c == solid[0]);
    }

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
        CHECK(bytes.size() == block_compressed_size(fmt, kW, kH));
        if (block_side(fmt) == 4) CHECK(bytes.size() == img.size()); // 4x smaller than RGBA8 (4 bytes/px -> 1 byte/px)
        const u32 side = block_side(fmt), bw = (kW + side - 1) / side, bh = (kH + side - 1) / side;
        const std::vector<u32> padded = decode_blocks(fmt, bytes, bw, bh);
        std::vector<u32> recon(kW * kH);
        for (u32 y = 0; y < kH; ++y)
            for (u32 x = 0; x < kW; ++x) recon[y * kW + x] = padded[size_t(y) * bw * side + x];
        const double psnr = image_psnr(img, recon);
        std::printf("  %s: %.1f dB\n", block_format_name(fmt), psnr);
        CHECK(psnr >= min_psnr);
    };

    test_img(BlockFormat::BC7, opaque_img, 41.5);
    test_img(BlockFormat::BC7, alpha_img, 41.5);
    test_img(BlockFormat::ASTC_4x4, opaque_img, 44.5);
    test_img(BlockFormat::ASTC_4x4, alpha_img, 43.0);
    test_img(BlockFormat::ASTC_6x6, opaque_img, 38.5);
    test_img(BlockFormat::ASTC_6x6, alpha_img, 37.5);
    test_img(BlockFormat::BC3, opaque_img, 39.0);
    test_img(BlockFormat::BC3, alpha_img, 39.0);

    // 2b. Linear gradient along one axis: BC7 Mode 6 should exceed 50 dB.
    std::vector<u32> linear_img(kW * kH);
    for (u32 y = 0; y < kH; ++y)
        for (u32 x = 0; x < kW; ++x)
            linear_img[y * kW + x] = pack_rgba(int(x * 4), int(x * 3), int(255 - x * 3), 255);
    test_img(BlockFormat::BC7, linear_img, 50.0);
    test_img(BlockFormat::ASTC_4x4, linear_img, 60.0);
    test_img(BlockFormat::ASTC_6x6, linear_img, 44.0);
    test_img(BlockFormat::BC3, linear_img, 42.0);

    // 3. Mip-tail dimensions (< 4x4)
    for (u32 dim : {1u, 2u, 3u}) {
        std::vector<u32> tiny(dim * dim, pack_rgba(120, 180, 240, 255));
        std::vector<u8> bytes;
        compress_rgba_blocks(BlockFormat::BC7, tiny.data(), dim, dim, bytes);
        CHECK(bytes.size() == 16);
        CHECK(decode_bc7_mode6(bytes.data(), dec));
        for (BlockFormat f : {BlockFormat::ASTC_4x4, BlockFormat::ASTC_6x6}) {
            compress_rgba_blocks(f, tiny.data(), dim, dim, bytes);
            CHECK(bytes.size() == 16);
            std::vector<u32> back;
            CHECK(decompress_astc_blocks(f, bytes.data(), bytes.size(), dim, dim, back));
            CHECK(back[0] == tiny[0]);
        }
    }
}

TEST(block_compress_keeps_opaque_and_clear) {
    // The renderer compares alpha with exact values: an opaque block stays 255 and a clear one 0, whatever its colors.
    u32 seed = 1;
    const auto next = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    constexpr int kBlocks = 4000;
    for (u32 alpha : {0u, 255u}) {
        // Blocks of 4x4 in a row (and the same texels as 6x6 blocks): one in four of a single color and three others.
        std::vector<u32> row(size_t(kBlocks) * 16);
        for (int n = 0; n < kBlocks; ++n) {
            const u32 base = next();
            for (u32 y = 0; y < 4; ++y)
                for (u32 x = 0; x < 4; ++x) row[size_t(y) * kBlocks * 4 + n * 4 + x] = ((n % 4 == 0 ? base : next()) & 0xFFFFFFu) | (alpha << 24);
        }
        bool ok = true;
        for (int n = 0; n < kBlocks; ++n) {
            u32 block[16], dec[16];
            for (u32 i = 0; i < 16; ++i) block[i] = row[size_t(i / 4) * kBlocks * 4 + n * 4 + i % 4];
            u8 enc[16];
            encode_bc7_mode6_block(block, enc), ok &= decode_bc7_mode6(enc, dec);
            for (u32 c : dec) ok &= (c >> 24) == alpha;
            encode_bc3_block(block, enc), decode_bc3(enc, dec);
            for (u32 c : dec) ok &= (c >> 24) == alpha;
        }
        for (BlockFormat f : {BlockFormat::ASTC_4x4, BlockFormat::ASTC_6x6}) {
            std::vector<u8> bytes;
            std::vector<u32> back;
            compress_rgba_blocks(f, row.data(), kBlocks * 4, 4, bytes);
            ok &= decompress_astc_blocks(f, bytes.data(), bytes.size(), kBlocks * 4, 4, back);
            for (u32 c : back) ok &= (c >> 24) == alpha;
        }
        CHECK(ok);
    }
    const u32 solid[3] = {0xFF000000u, 0xFFFFFFFFu, 0xFF123456u}, cut[3] = {0xFF000000u, 0xFEFFFFFFu, 0xFF123456u};
    CHECK(opaque_texels(solid, 3));
    CHECK(!opaque_texels(cut, 3));
    // A texture pack's picture with its alpha (resampled: 254 where the disc had 255) goes to ASTC, not to BC7, and not
    // a cut-out of 0 and 255 only (its mip levels keep its coverage). The disc's own keep the opaque rule.
    const u32 binary[3] = {0x00000000u, 0xFFFFFFFFu, 0xFF123456u};
    for (BlockFormat f : {BlockFormat::ASTC_4x4, BlockFormat::ASTC_6x6, BlockFormat::BC7}) {
        CHECK(block_encodable(f, solid, 3, false) && block_encodable(f, solid, 3, true));
        CHECK(!block_encodable(f, cut, 3, false));
        CHECK(block_encodable(f, cut, 3, true) == is_astc(f));
        CHECK(!block_encodable(f, binary, 3, true));
    }
}

TEST(block_compress_gpu_check) {
    // The check a GPU passes before its compressed textures are used, on the decoders above in the GPU's place.
    std::vector<std::vector<u32>> levels{check_picture()};
    CHECK(opaque_texels(levels[0].data(), levels[0].size()));
    for (u32 side = kCheckSide; side > 1; side /= 2) levels.push_back(half_size(levels.back().data(), side, side));
    enum class Fault { None, Shifted, Swapped, Level, Black, Alpha };
    for (BlockFormat f : {BlockFormat::BC7, BlockFormat::ASTC_4x4, BlockFormat::BC3, BlockFormat::ASTC_6x6}) {
        const u32 bs = block_side(f);
        std::vector<std::vector<u32>> decoded; // each level's blocks, decoded whole
        for (size_t l = 0; l < levels.size(); ++l) {
            const u32 side = kCheckSide >> l, blocks = (side + bs - 1) / bs;
            std::vector<u8> bytes;
            compress_rgba_blocks(f, levels[l].data(), side, side, bytes);
            decoded.push_back(decode_blocks(f, bytes, blocks, blocks));
        }
        for (Fault fault : {Fault::None, Fault::Shifted, Fault::Swapped, Fault::Level, Fault::Black, Fault::Alpha}) {
            std::vector<u32> drawn;
            for (size_t l = 0; l < levels.size(); ++l) {
                const u32 side = kCheckSide >> l, blocks = (side + bs - 1) / bs;
                for (u32 y = 0; y < kCheckTile; ++y)
                    for (u32 x = 0; x < kCheckTile; ++x) {
                        const u32 tx = check_texel(x, side), ty = check_texel(y, side);
                        // (Shifted: one level's blocks read from a row further on)
                        const u32 by = fault == Fault::Shifted && l == 2 ? (ty / bs + 1) % blocks : ty / bs;
                        u32 c = decoded[l][size_t(by * bs + ty % bs) * blocks * bs + tx];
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
    }
    CHECK(!check_drawn({}, levels).ok);
}

TEST(block_compress_disk_cache) {
    // A texture's encoded levels kept on disk come back the same; another size, format or encoder tag is not found.
    const std::string dir = test::temp_dir("block_cache").string() + "/";
    set_block_cache_dir(dir);
    std::vector<u32> picture(size_t(20) * 12);
    for (size_t i = 0; i < picture.size(); ++i) picture[i] = 0xFF000000u | u32(i * 2654435761u >> 8);
    const std::array<u64, 2> hash{0x1234, 0x5678};
    std::vector<std::vector<u8>> levels, back;
    for (u32 w = 20, h = 12;; w = std::max(1u, w / 2), h = std::max(1u, h / 2)) {
        levels.emplace_back();
        compress_rgba_blocks(BlockFormat::ASTC_6x6, picture.data(), w, h, levels.back()); // (the texels do not matter here)
        if (w == 1 && h == 1) break;
    }
    CHECK(!load_cached_blocks(BlockFormat::ASTC_6x6, 20, 12, hash, back));
    store_cached_blocks(BlockFormat::ASTC_6x6, 20, 12, hash, levels);
    CHECK(load_cached_blocks(BlockFormat::ASTC_6x6, 20, 12, hash, back) && back == levels);
    CHECK(!load_cached_blocks(BlockFormat::ASTC_4x4, 20, 12, hash, back));
    CHECK(!load_cached_blocks(BlockFormat::ASTC_6x6, 12, 20, hash, back));
    const float quality = astc_quality();
    set_astc_quality(quality + 10.0f);
    CHECK(!load_cached_blocks(BlockFormat::ASTC_6x6, 20, 12, hash, back));
    set_astc_quality(quality);
    levels.pop_back(); // (a level short: not kept)
    const std::array<u64, 2> other{1, 2};
    store_cached_blocks(BlockFormat::ASTC_6x6, 20, 12, other, levels);
    CHECK(!load_cached_blocks(BlockFormat::ASTC_6x6, 20, 12, other, back));
    set_block_cache_dir("");
    CHECK(!load_cached_blocks(BlockFormat::ASTC_6x6, 20, 12, hash, back));
}
