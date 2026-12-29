#pragma once

#include "app/landscape.h"

namespace gt3r {

enum class MenuIcon { Play, Resume, Flag, Timer, Network, Edit, Car, Bike, Settings, Controls, Mods, Save, Music, Tools, Disc, Files, Trophy };
void menu_icon(Ui& ui, MenuIcon icon, float x, float y, float size, Color color);

// Stable keys keep focus when a suspension appears or a disc has fewer actions.
struct LaunchItem {
    int key;
    std::string name, note;
    MenuIcon icon;
    int column = 0; // game / tools
};

// First launch and recovery after a missing or incompatible image.
class DiscChooser {
public:
    struct Disc { std::string path, name, release; };
    enum { kNone = -1, kBrowse = -2, kSettings = -3, kQuit = -4, kUpdates = -5 };
    std::vector<Disc> discs;
    std::string title, game, version, badge, error;
    bool can_quit = true, settings = false;
    int update(const MenuInput& menu, std::span<const MenuAction> pointer, double dt);
    void render(Ui& ui);
    bool clickable(float x, float y) const { return hits_.at(x, y) || list_.at(x, y) >= 0; }
    void cancel() { pressed_ = kNone; list_.cancel(); }
private:
    HitList hits_;
    MenuList list_;
    int focus_ = kBrowse, pressed_ = kNone;
};

class Launcher {
public:
    static constexpr int kNone = -1, kDisc = -2, kQuit = -3, kBack = -4, kUpdates = -5;
    std::vector<LaunchItem> items;
    std::string disc, release, version, notice, badge;
    bool quit = false, developer = false;

    int update(const MenuInput& menu, std::span<const MenuAction> pointer, double dt);
    void render(Ui& ui);
    bool clickable(float x, float y) const { return question_.active() || hits_.at(x, y); }
    void cancel() { pressed_ = kNone; scroll_.stop(); }
private:
    std::vector<int> column(int which) const;
    MenuChoices question_;
    HitList hits_;
    MenuScroll scroll_;
    int focus_ = kNone, pressed_ = kNone;
    bool follow_ = true;
};

// A Revisited prompt over a game menu. The warning and the consequence of
// continuing are supplied by the game that owns the suspended run.
void resume_prompt(Ui& ui, std::span<const std::string> details, std::string_view warning, bool error,
                   std::string_view proceed, int selected, HitList& hits);

// The two GT games own their save formats and compatibility checks. Keep a
// pending deletion attached to a run, never to a slot that can be replaced.
class ResumeMenu {
public:
    enum class Result { Wait, Back, Resume, Remove };
    struct Item {
        u64 id;
        std::string title, detail, warning;
    };
    void assign(std::vector<Item> items);
    Result update(const MenuInput& m, std::span<const MenuAction> actions, double dt);
    void render(Ui& ui, std::string_view message, std::string_view empty = "No suspended races.");
    int index() const { return list_.selected; }
    bool clickable(float x, float y) const;
    void cancel() { list_.cancel(); }
private:
    std::vector<Item> items_;
    MenuList list_;
    UiRect back_{}, cancel_{}, remove_{};
    float delete_x_ = 0, resume_x_ = 0;
    bool deleting_ = false, asking_ = false, yes_ = false;
};

} // namespace gt3r
