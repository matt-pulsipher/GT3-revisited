#pragma once

// The event creator and the car database use the same names for GT3's tuning parts.
#include "game/gt_parts.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace gt3r::tuning {

inline std::string readable(std::string name) {
    std::replace(name.begin(), name.end(), '_', ' ');
    if (!name.empty()) name[0] = char(std::toupper(static_cast<unsigned char>(name[0])));
    return name;
}

// The tune shop's categories (its items by their name's first word) and each one's stages for a car.
struct TuneCategory {
    std::string key, name;
    std::vector<const game::ShopItem*> items;
};
inline const std::vector<TuneCategory>& tune_categories() {
    static const std::vector<TuneCategory> cats = [] {
        static const std::map<std::string, std::string> kNames = {
            {"bkt", "Brakes"},        {"bbl", "Brake balance"},  {"sus", "Suspension"},     {"muf", "Exhaust"},
            {"nat", "NA tuning"},     {"ptp", "Port polishing"}, {"egb", "Engine balancing"}, {"dsp", "Displacement"},
            {"cpu", "Racing chip"},   {"clt", "Clutch"},         {"fly", "Flywheel"},       {"prp", "Driveshaft"},
            {"tms", "Transmission"},  {"lsd", "Limited slip"},   {"ayc", "Yaw control"},    {"vcd", "Torque split"},
            {"wtr", "Weight reduction"}, {"tbk", "Turbo"},      {"icl", "Intercooler"},     {"tir", "Tires"},
            {"tcs", "Traction control"}, {"sms", "Stability control"}};
        std::vector<TuneCategory> out;
        for (const game::ShopItem& si : game::shop_items()) {
            const std::string item = si.item, key = item.substr(0, item.find('_'));
            auto it = std::find_if(out.begin(), out.end(), [&](const TuneCategory& c) { return c.key == key; });
            if (it == out.end()) {
                auto n = kNames.find(key);
                out.push_back({key, n != kNames.end() ? n->second : key, {}});
                it = out.end() - 1;
            }
            it->items.push_back(&si);
        }
        return out;
    }();
    return cats;
}
// "nat_2" -> "Stage 2", "sus_semi_racing" -> "Semi-racing", "lsd_15" -> "1.5-way".
inline std::string stage_name(const std::string& item) {
    const std::string key = item.substr(0, item.find('_')), rest = item.substr(item.find('_') + 1);
    if (key == "lsd" && (rest == "1" || rest == "15" || rest == "2")) return rest == "15" ? "1.5-way" : rest + "-way";
    if (!rest.empty() && std::isdigit(static_cast<unsigned char>(rest[0]))) return "Stage " + rest;
    static const std::map<std::string, std::string> kNames = {{"on", "Fitted"}, {"semi_racing", "Semi-racing"},
                                                              {"racing_big", "Racing"}, {"cr_mo", "Cr-Mo"},
                                                              {"light_cr_mo", "Light Cr-Mo"}, {"super_close", "Super close"},
                                                              {"variable", "Full custom"}, {"super_hard", "Super hard"},
                                                              {"medium_hard", "Medium hard"}, {"medium_soft", "Medium soft"},
                                                              {"super_soft", "Super soft"}, {"control", "Control"}};
    if (auto it = kNames.find(rest); it != kNames.end()) return it->second;
    return readable(rest);
}

inline std::pair<std::string, std::string> part_name(data::TableId table, int stage) {
    const int id = game::goods_id(int(table), stage);
    for (const auto& category : tune_categories())
        for (const auto* part : category.items)
            if (part->goods == id) {
                const std::string label = stage_name(part->item);
                return {category.name, label == "Fitted" ? "Price" : label};
            }
    // A mod can supply a stage outside the shop's list.
    return {readable(data::table_name(table)), "Stage " + std::to_string(stage)};
}

inline std::string tire_name(const data::Tire& tire, const ByteSpan* size) {
    const auto& compound = tire.compound[0];
    std::string name = compound == "shard" ? "Super hard" : compound == "ssoft" ? "Super soft" :
                       compound == "mhard" ? "Medium hard" : compound == "msoft" ? "Medium soft" :
                       compound == "f1" ? "F1" : readable(compound);
    std::string dimensions = tire.size;
    if (size && size->size() >= 11 && (*size)[8] && (*size)[9] && (*size)[10])
        dimensions = std::to_string((*size)[10] * 5) + "/" + std::to_string((*size)[9] * 5) + " R" + std::to_string((*size)[8]);
    if (name.empty() || dimensions.empty()) return name + dimensions;
    return name + "  " + dimensions;
}

} // namespace gt3r::tuning
