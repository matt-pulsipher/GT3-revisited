#include "menu/menu_canvas.h"

#include "menu/menu_scene.h"

#include <algorithm>
#include <cmath>

namespace gt3r::menu {

void MenuCanvas::release() {
    if (picture_) SDL_DestroyTexture(picture_);
    if (layer_) SDL_DestroyTexture(layer_);
    if (blur_) SDL_DestroyTexture(blur_);
    if (blur_small_) SDL_DestroyTexture(blur_small_);
    picture_ = layer_ = shown_ = blur_ = blur_small_ = nullptr;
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
    // What is on the page so far: the picture once a model is in it (the art since then laid on
    // first), else the page.
    SDL_Texture* src = drawn_ ? picture_ : page_;
    float tw = 0, th = 0;
    SDL_GetTextureSize(src, &tw, &th);
    // The blur works at half the picture's size (a blurred picture has nothing finer to lose, and
    // a quarter of the pixels is what a weak phone's GPU can afford), never below the page's.
    const float f = std::min(1.0f, std::max(0.5f, kMenuWidth / tw));
    const int ww = int(std::lround(tw * f)), wh = int(std::lround(th * f));
    // The work pictures. Made before anything changes, so a failure leaves the page as it was.
    const auto work = [&](SDL_Texture*& t) {
        float w = 0, h = 0;
        if (t) SDL_GetTextureSize(t, &w, &h);
        if (t && (int(w) != ww || int(h) != wh)) {
            SDL_DestroyTexture(t);
            t = nullptr;
        }
        if (!t) {
            t = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, ww, wh);
            if (t) SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR);
        }
        return t != nullptr;
    };
    if (!work(blur_) || (f < 1.0f && !work(blur_small_))) return;
    // (Explicit clips: SDL's GPU renderer can keep the scissor of a smaller target.)
    const auto target = [r](SDL_Texture* t) {
        SDL_SetRenderTarget(r, t);
        float w = 0, h = 0;
        SDL_GetTextureSize(t, &w, &h);
        const SDL_Rect all{0, 0, int(w), int(h)};
        SDL_SetRenderClipRect(r, &all);
    };
    // A plain copy, scaled to the target.
    const auto copy = [&](SDL_Texture* from, SDL_Texture* to) {
        SDL_BlendMode old_blend = SDL_BLENDMODE_NONE;
        SDL_GetTextureBlendMode(from, &old_blend);
        SDL_ScaleMode old_scale = SDL_SCALEMODE_LINEAR;
        SDL_GetTextureScaleMode(from, &old_scale);
        SDL_SetTextureBlendMode(from, SDL_BLENDMODE_NONE);
        SDL_SetTextureScaleMode(from, SDL_SCALEMODE_LINEAR);
        target(to);
        SDL_RenderTexture(r, from, nullptr, nullptr);
        SDL_SetTextureBlendMode(from, old_blend);
        SDL_SetTextureScaleMode(from, old_scale);
    };
    if (drawn_) {
        target(picture_);
        SDL_RenderTexture(r, layer_, nullptr, nullptr);
    }
    // At half size each work pixel is exactly the mean of 4 of the picture's (linear filtering at
    // the centre of each 2 x 2).
    SDL_Texture* in = src;
    if (f < 1.0f) {
        copy(src, blur_small_);
        in = blur_small_;
    }
    // The original's frame is a 640 x 224 buffer drawn at 448 lines, and its blur is stronger down:
    // in PCSX2 radius 2 fits as 4 menu pixels down and 2 to 3 across (menus §5). Here: 2 x down.
    // In work pixels:
    const float rx = radius * float(ww) / kMenuWidth, ry = 2.0f * radius * float(wh) / kMenuHeight;
    // One pass: `to` (cleared to opaque black) gets the 8 copies of `from`, each adding an eighth of
    // its colour: the mean of the 8, opaque. Like the original's sprites, a copy is moved whole, so
    // the edges it leaves get the others' share only.
    const auto pass = [&](SDL_Texture* from, SDL_Texture* to, float sx, float sy) {
        SDL_ScaleMode old_scale = SDL_SCALEMODE_LINEAR;
        SDL_GetTextureScaleMode(from, &old_scale);
        SDL_BlendMode old_blend = SDL_BLENDMODE_NONE;
        SDL_GetTextureBlendMode(from, &old_blend);
        float old_alpha = 1;
        SDL_GetTextureAlphaModFloat(from, &old_alpha);
        SDL_SetTextureScaleMode(from, SDL_SCALEMODE_LINEAR); // fractional offsets while the radius grows
        SDL_SetTextureBlendMode(from, SDL_BLENDMODE_ADD);
        SDL_SetTextureAlphaModFloat(from, 1.0f / 8.0f);
        target(to);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        for (const auto& o : kOffsets) {
            const SDL_FRect d{o[0] * sx, o[1] * sy, float(ww), float(wh)}; // (y down, as the GS's)
            SDL_RenderTexture(r, from, nullptr, &d);
        }
        SDL_SetTextureScaleMode(from, old_scale);
        SDL_SetTextureBlendMode(from, old_blend);
        SDL_SetTextureAlphaModFloat(from, old_alpha);
    };
    pass(in, blur_, rx, ry);
    // The copies sit a quarter of the radius apart (x evenly, y shuffled over the same steps): at
    // the page's size a pixel or less, but on a larger screen they would show as separate pictures.
    // There a second pass of the same pattern at a quarter of the size fills the gaps between them;
    // the blur's reach and shape stay the original's.
    SDL_Texture* out = blur_;
    if (0.25f * ry > 1.0f) {
        pass(blur_, in, 0.25f * rx, 0.25f * ry);
        out = in;
    }
    if (out != src) {
        // Made smaller, the picture loses its finest detail at once, so over the first steps of the
        // radius (Blur2D's first 7 frames) the result fades in over the sharp picture.
        const float weight = f < 1.0f ? std::min(1.0f, radius / 0.5f) : 1.0f;
        if (weight < 1.0f) {
            SDL_SetTextureBlendMode(out, SDL_BLENDMODE_BLEND);
            SDL_SetTextureAlphaModFloat(out, weight);
            target(src);
            SDL_RenderTexture(r, out, nullptr, nullptr);
            SDL_SetTextureAlphaModFloat(out, 1.0f);
        } else {
            copy(out, src);
        }
    }
    // The art after it: on the page, or on a fresh layer over the picture.
    if (drawn_) model_end(r);
}

SDL_FRect MenuCanvas::to_picture(const SDL_FRect& box) const {
    const float sx = scale_x(), sy = scale_y();
    return {box.x * sx, box.y * sy, box.w * sx, box.h * sy};
}

} // namespace gt3r::menu
