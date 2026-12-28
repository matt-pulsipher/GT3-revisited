#include "app/overlay_draw.h"

#include "app/ui.h"
#include "formats/png_reader.h"

#include <algorithm>
#include <cmath>

namespace gt3r::overlay {
namespace {
// Renderer properties share its lifetime. SDL frees the remaining textures on renderer
// destruction. Retire stale ones here when mods are reloaded while the game is running.
struct CachedImage {
    std::weak_ptr<const PngImage> source;
    SDL_Texture* texture = nullptr;
};
using Images = std::vector<CachedImage>;
SDL_Texture* image_texture(SDL_Renderer* r, const std::shared_ptr<const PngImage>& image) {
    if (!image) return nullptr;
    const auto props = SDL_GetRendererProperties(r);
    constexpr char key[] = "gt3r.overlay.images";
    auto* images = static_cast<Images*>(SDL_GetPointerProperty(props, key, nullptr));
    if (!images) {
        images = new Images;
        if (!SDL_SetPointerPropertyWithCleanup(props, key, images, [](void*, void* p) { delete static_cast<Images*>(p); }, nullptr))
            return nullptr;
    }
    std::erase_if(*images, [](const auto& item) {
        if (!item.source.expired()) return false;
        SDL_DestroyTexture(item.texture);
        return true;
    });
    for (const auto& item : *images)
        if (item.source.lock() == image) return item.texture;
    SDL_Texture* texture = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, int(image->width), int(image->height));
    if (!texture) return nullptr;
    if (!SDL_UpdateTexture(texture, nullptr, image->rgba.data(), int(image->width * 4)) ||
        !SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND)) {
        SDL_DestroyTexture(texture);
        return nullptr;
    }
    images->push_back({image, texture});
    return texture;
}
void quad(SDL_Renderer* r, SDL_Texture* texture, SDL_FColor color, SDL_FPoint a, SDL_FPoint b, SDL_FPoint c, SDL_FPoint d) {
    const SDL_Vertex v[] = {{a, color, {0, 0}}, {b, color, {1, 0}}, {c, color, {1, 1}}, {d, color, {0, 1}}};
    constexpr int indices[] = {0, 1, 2, 0, 2, 3};
    SDL_RenderGeometry(r, texture, v, 4, indices, 6);
}
} // namespace

void render(Ui& ui, std::span<const Command> commands, Canvas canvas) {
    if (commands.empty() || canvas.opacity <= 0 || canvas.scale <= 0) return;
    SDL_Renderer* r = ui.renderer();
    SDL_BlendMode blend;
    SDL_GetRenderDrawBlendMode(r, &blend);
    SDL_FColor saved;
    SDL_GetRenderDrawColorFloat(r, &saved.r, &saved.g, &saved.b, &saved.a);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    const float scale = canvas.scale;
    for (const Command& cmd : commands) {
        const float x = canvas.x + cmd.x * scale, y = canvas.y + cmd.y * scale;
        const float w = cmd.w * scale, h = cmd.h * scale;
        const Color c{u8(cmd.color >> 24), u8(cmd.color >> 16), u8(cmd.color >> 8),
                      u8(std::clamp(canvas.opacity, 0.f, 1.f) * u8(cmd.color))};
        if (!c.a) continue;
        const SDL_FColor tint{c.r / 255.f, c.g / 255.f, c.b / 255.f, c.a / 255.f};
        switch (cmd.kind) {
        case Command::Rect: ui.fill(x, y, w, h, c); break;
        case Command::Circle: ui.fill_circle(x, y, w, c); break;
        case Command::Text:
            if (w > 0) ui.label({x, y - h, w, 2 * h}, cmd.text, h, c, cmd.angle);
            else ui.label({x - 2048, y - h, 4096, 2 * h}, cmd.text, h, c, .5f);
            break;
        case Command::Line: {
            const float x2 = canvas.x + w, y2 = canvas.y + h;
            const float dx = x2 - x, dy = y2 - y, length = std::hypot(dx, dy);
            if (length <= 0) break;
            const float k = .5f * cmd.angle * scale / length;
            const float sx = dy * k, sy = -dx * k;
            quad(r, nullptr, tint, {x + sx, y + sy}, {x2 + sx, y2 + sy}, {x2 - sx, y2 - sy}, {x - sx, y - sy});
            break;
        }
        case Command::Image:
            if (auto* texture = image_texture(r, cmd.image))
                quad(r, texture, tint, {x, y}, {x+w, y}, {x+w, y+h}, {x, y+h});
            break;
        case Command::Sprite: {
            const float cs = std::cos(cmd.angle), sn = std::sin(cmd.angle);
            auto point = [&](float a, float b) { return SDL_FPoint{x + a*w*cs - b*h*sn, y + a*w*sn + b*h*cs}; };
            SDL_Texture* texture = cmd.text == "gt4.tire_diagram_car" ? canvas.tire_diagram : nullptr;
            const float nose = texture ? .5f : .36f;
            quad(r, texture, tint, point(-nose, -.5f), point(nose, -.5f), point(.5f, .5f), point(-.5f, .5f));
            if (!texture)
                quad(r, nullptr, {0, 0, 0, tint.a * .65f}, point(-.32f, -.3f), point(.32f, -.3f), point(.36f, -.1f), point(-.36f, -.1f));
            break;
        }
        }
    }
    SDL_SetRenderDrawColorFloat(r, saved.r, saved.g, saved.b, saved.a);
    SDL_SetRenderDrawBlendMode(r, blend);
}

} // namespace gt3r::overlay
