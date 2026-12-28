#pragma once

#include "overlay/overlay.h"

struct SDL_Texture;
namespace gt3r {
class Ui;

namespace overlay {
struct Canvas {
    float x = 0, y = 0, scale = 1, opacity = 1;
    SDL_Texture* tire_diagram = nullptr; // optional, borrowed from the game's race display
};

void render(Ui& ui, std::span<const Command> commands, Canvas canvas = {});
} // namespace overlay
} // namespace gt3r
