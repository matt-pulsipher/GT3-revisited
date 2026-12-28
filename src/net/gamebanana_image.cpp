#include "net/gamebanana.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 2048
#define STB_IMAGE_STATIC
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#include "../../third_party/stb/stb_image.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace gt3r::gb {
std::shared_ptr<Picture> decode(ByteSpan data) {
    int w, h, c;
    if (data.empty() || data.size() > 2 << 20 || !stbi_info_from_memory(data.data(), int(data.size()), &w, &h, &c) || w <= 0 ||
        h <= 0 || w > 1600 || h > 1600 || w * h > 1500000)
        return {};
    std::unique_ptr<u8, decltype(&stbi_image_free)> pixels(stbi_load_from_memory(data.data(), int(data.size()), &w, &h, &c, 4),
                                                           stbi_image_free);
    if (!pixels) return {};
    return std::make_shared<Picture>(Picture{w, h, Bytes(pixels.get(), pixels.get() + size_t(w) * h * 4)});
}
} // namespace gt3r::gb
