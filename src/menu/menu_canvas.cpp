#include "menu/menu_canvas.h"

#include "menu/menu_scene.h"

#include <algorithm>

namespace gt3r::menu {

void MenuCanvas::release() {
    if (picture_) SDL_DestroyTexture(picture_);
    if (layer_) SDL_DestroyTexture(layer_);
    if (blur_) SDL_DestroyTexture(blur_);
    picture_ = layer_ = shown_ = blur_ = nullptr;
    w_ = h_ = 0;
}

void MenuCanvas::begin(SDL_Renderer* r, SDL_Texture* page, int w, int h) {
    page_ = page;
    shown_ = nullptr;
    drawn_ = false;
    if (w <= int(kMenuWidth) || h <= int(kMenuHeight)) w = h = 0;
    if (w != w_ || h != h_) release();
    if (w <= 0) return;
    if (!picture_) {
        picture_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, w, h);
        // Shown pixel for pixel, also where the screen area starts between two pixels.
        if (picture_) SDL_SetTextureScaleMode(picture_, SDL_SCALEMODE_NEAREST);
    }
    if (!layer_) {
        layer_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, int(kMenuWidth), int(kMenuHeight));
        if (layer_) {
            SDL_SetTextureScaleMode(layer_, SDL_SCALEMODE_LINEAR);
            SDL_SetTextureBlendMode(layer_, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
        }
    }
    if (!picture_ || !layer_) {
        release();
        return;
    }
    w_ = w, h_ = h;
}

void MenuCanvas::end(SDL_Renderer* r) {
    if (!drawn_) return;
    SDL_SetRenderTarget(r, picture_);
    SDL_RenderTexture(r, layer_, nullptr, nullptr);
    shown_ = picture_;
    SDL_SetRenderTarget(r, page_);
    SDL_SetRenderClipRect(r, nullptr); // (MenuRenderer's: it ended on the layer)
}

void MenuCanvas::model_begin(SDL_Renderer* r) {
    SDL_Texture* art = drawn_ ? layer_ : page_;
    SDL_SetRenderTarget(r, picture_);
    // (An explicit clip: SDL's GPU renderer can keep the scissor of a smaller target.)
    const SDL_Rect whole{0, 0, w_, h_};
    SDL_SetRenderClipRect(r, &whole);
    SDL_RenderTexture(r, art, nullptr, nullptr);
    drawn_ = true;
}

void MenuCanvas::model_end(SDL_Renderer* r) {
    SDL_SetRenderTarget(r, layer_);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 0);
    SDL_RenderClear(r);
}

void MenuCanvas::blur(SDL_Renderer* r, float radius) {
    if (radius <= 0 || !page_) return;
    // Blur2D's offsets (0x3372B0, NTSC-U; units of the radius): x evenly spaced, y shuffled.
    static const float kOffsets[8][2] = {{-0.875f, 0.875f},  {-0.625f, -0.375f}, {-0.375f, 0.375f},
                                         {-0.125f, -0.875f}, {0.125f, -0.125f},  {0.375f, 0.625f},
                                         {0.625f, -0.625f},  {0.875f, 0.125f}};
    // The work picture: the menu's own 640 x 448, as the original's (the copies are averaged at
    // the page's size whatever the screen's, then laid back over it scaled up). Made before
    // anything changes, so a failure leaves the page as it was.
    if (!blur_) {
        blur_ = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, int(kMenuWidth),
                                  int(kMenuHeight));
        if (!blur_) return;
        SDL_SetTextureScaleMode(blur_, SDL_SCALEMODE_LINEAR);
        SDL_SetTextureBlendMode(blur_, SDL_BLENDMODE_NONE);
    }
    // (Explicit clips: SDL's GPU renderer can keep the scissor of a smaller target.)
    const auto whole = [r](SDL_Texture* t) {
        float tw = 0, th = 0;
        SDL_GetTextureSize(t, &tw, &th);
        const SDL_Rect all{0, 0, int(tw), int(th)};
        SDL_SetRenderClipRect(r, &all);
    };
    // What is on the page so far: the picture once a model is in it (the art since then laid on
    // first), else the page.
    SDL_Texture* src = page_;
    if (drawn_) {
        src = picture_;
        SDL_SetRenderTarget(r, picture_);
        whole(picture_);
        SDL_RenderTexture(r, layer_, nullptr, nullptr);
    }
    // Each copy adds an eighth of its colour to opaque black: the mean of the 8, opaque. Like the
    // original's sprites, a copy is moved whole, so the edges it leaves get the others' share only.
    SDL_ScaleMode old_scale = SDL_SCALEMODE_LINEAR;
    SDL_GetTextureScaleMode(src, &old_scale);
    SDL_BlendMode old_blend = SDL_BLENDMODE_NONE;
    SDL_GetTextureBlendMode(src, &old_blend);
    float old_alpha = 1;
    SDL_GetTextureAlphaModFloat(src, &old_alpha);
    SDL_SetTextureScaleMode(src, SDL_SCALEMODE_LINEAR); // fractional offsets while the radius grows
    SDL_SetTextureBlendMode(src, SDL_BLENDMODE_ADD);
    SDL_SetTextureAlphaModFloat(src, 1.0f / 8.0f);
    SDL_SetRenderTarget(r, blur_);
    whole(blur_);
    SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
    SDL_RenderClear(r);
    // The original's frame is a 640 x 224 buffer drawn at 448 lines, and its blur is stronger down:
    // in PCSX2 radius 2 fits as 4 menu pixels down and 2 to 3 across (menus §5). Here: 2 x down.
    for (const auto& o : kOffsets) {
        const SDL_FRect d{o[0] * radius, o[1] * radius * 2.0f, kMenuWidth, kMenuHeight}; // (y down, as the GS's)
        SDL_RenderTexture(r, src, nullptr, &d);
    }
    SDL_SetTextureScaleMode(src, old_scale);
    SDL_SetTextureBlendMode(src, old_blend);
    SDL_SetTextureAlphaModFloat(src, old_alpha);
    // Back over what it blurred. Over the larger picture the 640 x 448 result also costs the model
    // its screen-resolution detail, so it fades in with the radius (fully there at Blur2D's 2):
    // the sharp car softens as the blur grows instead of dropping to the page's size in one frame.
    SDL_SetRenderTarget(r, src);
    whole(src);
    const float weight = src == page_ ? 1.0f : std::min(1.0f, radius / 2.0f);
    if (weight < 1.0f) {
        SDL_SetTextureBlendMode(blur_, SDL_BLENDMODE_BLEND);
        SDL_SetTextureAlphaModFloat(blur_, weight);
    }
    SDL_RenderTexture(r, blur_, nullptr, nullptr);
    SDL_SetTextureBlendMode(blur_, SDL_BLENDMODE_NONE);
    SDL_SetTextureAlphaModFloat(blur_, 1.0f);
    // The art after it: on the page, or on a fresh layer over the picture.
    if (drawn_) model_end(r);
}

SDL_FRect MenuCanvas::to_picture(const SDL_FRect& box) const {
    const float sx = scale_x(), sy = scale_y();
    return {box.x * sx, box.y * sy, box.w * sx, box.h * sy};
}

} // namespace gt3r::menu
