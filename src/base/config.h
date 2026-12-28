#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gt3r {

// Minimal INI document: `[section]` headers, `key = value` lines, `#` or `;`
// comments. Order and duplicate keys are preserved, which the input binding
// format relies on. Hand-editable by users and modders.
class IniDocument {
public:
    struct Section {
        std::string name;
        std::vector<std::pair<std::string, std::string>> entries;
    };

    static IniDocument parse(std::string_view text);
    static std::optional<IniDocument> load(const std::string& path);
    std::string serialize() const;
    bool save(const std::string& path) const;

    const Section* find(std::string_view section) const;
    Section& get_or_add(std::string_view section);
    std::optional<std::string> get(std::string_view section, std::string_view key) const;
    void set(std::string_view section, std::string_view key, std::string_view value);
    // Drops every `key` line of `section` (nothing when there is none).
    void remove(std::string_view section, std::string_view key);
    // Cuts the comment after each value ("wet  ; or dry": a ; or # after a space), which parse() keeps as part of it.
    void drop_value_comments();

    std::vector<Section>& sections() { return sections_; }
    const std::vector<Section>& sections() const { return sections_; }

private:
    std::vector<Section> sections_;
};

std::string_view trim(std::string_view s);
std::vector<std::string_view> split(std::string_view s, char sep);
std::string to_lower(std::string_view s);
// An INI value without a trailing " ; comment" or " # comment", trimmed. The value itself may
// start with '#' (a #RRGGBB color).
std::string ini_value(std::string_view v);
// An INI switch: on, 1, true or yes (any case) is true, other text false; `fallback` when unset.
bool parse_bool(const std::optional<std::string>& v, bool fallback);
// An INI number clamped to lo..hi; `fallback` when unset or when it does not start with a number.
float parse_range(const std::optional<std::string>& v, float fallback, float lo, float hi);
// A number as an INI value, to two decimals: "0.35".
std::string format_hundredths(float v);

} // namespace gt3r
