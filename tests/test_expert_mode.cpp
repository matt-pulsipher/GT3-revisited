// Expert mode (ours): the [game] expert_mode switch, the per-game rules (GameState::expert) as a save holds them,
// and the rules a game's races use while the switch is on or off.

#include "test_framework.h"

#include "game/gt_mode.h"
#include "game/gt_save.h"
#include "gtmode_synth.h"

#include <memory>
#include <string>

using namespace gt3r;
using namespace gt3r::game;

TEST(expert_mode_switch_values) {
    CHECK(parse_expert_mode("on"));
    CHECK(parse_expert_mode(" ON "));
    CHECK(!parse_expert_mode(""));
    CHECK(!parse_expert_mode("off"));
    CHECK(!parse_expert_mode("junk"));
}

TEST(expert_rules_valid) {
    CHECK(!ExpertRules{}.custom());
    // Race length snaps down to 1/2/4/8; tire wear clamps to 0..4; opponents to 0..31.
    const std::pair<int, int> laps[] = {{0, 1}, {1, 1}, {2, 2}, {3, 2}, {4, 4}, {7, 4}, {8, 8}, {16, 8}, {-3, 1}};
    for (const auto& [in, want] : laps) CHECK((ExpertRules{in, 0, 0, true}.valid().laps_x == want));
    CHECK((ExpertRules{1, 9, 0, true}.valid().wear_x == 4));
    CHECK((ExpertRules{1, -1, 0, true}.valid().wear_x == 0));
    CHECK((ExpertRules{1, 0, 40, true}.valid().opponents == 31));
    CHECK((ExpertRules{1, 0, -2, true}.valid().opponents == 0));
}

TEST(expert_rules_follow_switch) {
    GameState s;
    s.expert = {4, 2, 20, false};
    set_expert_mode(false);
    CHECK(active_expert_rules(s) == ExpertRules{}); // off: every event as designed, the game's rules kept
    CHECK(s.expert.custom());
    set_expert_mode(true);
    CHECK(active_expert_rules(s) == (ExpertRules{4, 2, 20, false}));
    s.expert = {3, 7, 99, true}; // a hand-edited save: used made valid
    CHECK(active_expert_rules(s) == (ExpertRules{2, 4, 31, true}));
    set_expert_mode(false);
}

TEST(expert_rules_native_save) {
    GameState s;
    // The defaults write nothing: a game without Expert rules saves as before.
    CHECK(save_to_text(s).find("expert") == std::string::npos);
    s.expert = {8, 3, 15, false};
    const std::string text = save_to_text(s);
    CHECK(text.find("expert 8 3 15 0 0\n") != std::string::npos);
    CHECK(load_from_text(text).expert == s.expert);
    // A hand-edited line loads made valid.
    std::string edited = text;
    edited.replace(edited.find("expert 8 3 15 0"), 15, "expert 5 9 50 1");
    GameState e = load_from_text(edited);
    CHECK(e.expert == (ExpertRules{4, 4, 31, true}));
}

TEST(expert_rules_shuffle_grid_save) {
    // The shuffle rule alone is a custom rule: it must survive a save.
    CHECK(!ExpertRules{}.custom());
    CHECK((ExpertRules{1, 0, 0, true, true}.custom()));
    GameState s;
    s.expert = {1, 0, 0, true, true};
    const std::string text = save_to_text(s);
    CHECK(text.find("expert 1 0 0 1 1\n") != std::string::npos);
    CHECK(load_from_text(text).expert == s.expert);
    // A line from before the rule (four words) keeps its four words; the missing 5th word defaults to false.
    std::string edited = text;
    const std::string line = "expert 1 0 0 1 1";
    edited.replace(edited.find(line), line.size(), "expert 8 3 15 0");
    GameState e = load_from_text(edited);
    CHECK(e.expert == (ExpertRules{8, 3, 15, false, false}));
}

TEST(expert_rules_dropped_by_ps2_export) {
    auto data = std::make_shared<GtData>();
    CHECK(data->load(test::gtsynth::gtmode_reader()));
    GameState s;
    s.expert = {4, 2, 20, false};
    GameState back = import_ps2_save(export_ps2_save(s, *data), *data);
    CHECK(back.expert == ExpertRules{}); // the PS2 save has no place for them
}
