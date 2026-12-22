#pragma once

// What an online race shows over its picture (docs/dev/ONLINE.md "Race screen"): the players' names over their cars and the
// list of the players in race order. Plain data in, so every game on this engine draws the same.

#include "app/ui.h"
#include "render/math3d.h"

#include <SDL3/SDL_rect.h>

#include <string>
#include <vector>

namespace gt3r {

struct OnlineRaceCar {
    std::string name;
    char letter = 0; // the map's letter for it (0: none)
    bool ours = false, retired = false, finished = false, ghost = false;
    std::string note; // why it is a ghost, as the list says it ("slow link"); "" none
};

// A car's place in the picture: where its name goes (UI units), how far it is (m); drawn when `seen`.
struct OnlineRaceLabel {
    size_t car = 0;
    float x = 0, y = 0, distance = 0;
    bool seen = false;
};
// The label of a point over a car's roof, `view` the camera's and `proj` its projection into `rect`.
OnlineRaceLabel online_race_label(size_t car, const render::Vec3& at, const render::Mat4& view, const render::Mat4& proj, const SDL_FRect& rect);

// The names over the cars, the far ones first; none over ours, over a car that left the race or past 150 m.
void draw_online_names(Ui& ui, const std::vector<OnlineRaceCar>& cars, std::vector<OnlineRaceLabel> labels);

// The rows of a list of `count` cars that holds `rows`: from which place on, so that place `ours` is among them.
int online_list_first(int count, int ours, int rows);
// The list, right-aligned at `right` from `top` down: `order` the cars, the leader first; at most `rows` of them, ours among them.
void draw_online_list(Ui& ui, const std::vector<OnlineRaceCar>& cars, const std::vector<size_t>& order, float right, float top, int rows = 12);

} // namespace gt3r
