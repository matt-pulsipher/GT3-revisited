#include "test_framework.h"

#include "app/overlay_draw.h"
#include "app/ui.h"
#include "formats/png_reader.h"

using namespace gt3r;

TEST(overlay_drawing_preserves_the_host_canvas) {
    SDL_Surface* surface = SDL_CreateSurface(320, 180, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* r = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    CHECK(r);
    if (r) {
        Ui ui(r);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_NONE);
        const SDL_Rect clip{20, 20, 260, 140};
        SDL_SetRenderClipRect(r, &clip);
        using C = overlay::Command;
        auto mark = std::make_shared<PngImage>(PngImage{1, 1, {0xff00ffffu}});
        const C commands[] = {
            {C::Image, 75, 5, 10, 10, 0, 0xffffffff, "mark", mark},
            {C::Rect, 0, 0, 20, 20, 0, 0xff0000ff, {}},
            {C::Circle, 50, 20, 10, 0, 0, 0x00ff00ff, {}},
            {C::Line, 20, 40, 70, 40, 3, 0x0000ffff, {}},
            {C::Sprite, 100, 30, 14, 20, 0, 0xff00ffff, "gt4.tire_diagram_car"},
            {C::Text, 50, 60, 0, 10, 0, 0xffffffff, "RPM"},
        };
        overlay::render(ui, commands, {10, 10, 2, 1});
        SDL_FlushRenderer(r);
        auto rgb = [&](int x, int y) {
            u8 r, g, b, a;
            CHECK(SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &a));
            return (int(r) << 16) | (int(g) << 8) | b;
        };
        CHECK(rgb(15, 15) == 0);
        CHECK(rgb(25, 25) == 0xff0000);
        CHECK(rgb(110, 50) == 0x00ff00);
        CHECK(rgb(110, 90) == 0x0000ff);
        CHECK(rgb(170, 30) == 0xffff00);
        CHECK(rgb(210, 70) == 0xff00ff); // simple marker when there is no disc texture
        SDL_Rect after;
        SDL_BlendMode blend;
        CHECK(SDL_GetRenderClipRect(r, &after) && SDL_RectsEqual(&clip, &after));
        CHECK(SDL_GetRenderDrawBlendMode(r, &blend) && blend == SDL_BLENDMODE_NONE);
        SDL_RenderClear(r); // restored black
        SDL_FlushRenderer(r);
        CHECK(rgb(25, 25) == 0);
    }
    SDL_DestroyRenderer(r);
    SDL_DestroySurface(surface);
}
