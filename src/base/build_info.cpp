#include "base/build_info.h"

#include "base/app_identity.h"
#include "base/config.h"
#include "base/sha256.h"

namespace gt3r {

namespace {

std::string known(const std::string& s) { return s.empty() ? "Unknown" : s; }

void row(std::string& out, const char* label, const std::string& value) {
    std::string line = std::string(label) + ":";
    line.resize(17, ' ');
    out += line + value + "\n";
}

void changes_row(std::string& out, const char* label, const SourceInfo& s) {
    if (s.state == TreeState::Modified && !s.changes.empty()) row(out, label, "sha256 " + s.changes);
}

} // namespace

bool Attribution::verifies(const SourceInfo& source) const {
    if (schema != 1 || !preserve_authorship || project.empty() || source.copyright.empty() || source.upstream.empty()) return false;
    const std::string data = "1\n" + project + "\npreserve-authorship\n" + source.copyright + "\n" + source.upstream;
    return digest == sha256_hex({reinterpret_cast<const u8*>(data.data()), data.size()});
}

bool SourceInfo::elsewhere() const { return to_lower(repository) != to_lower(upstream); }

std::string SourceInfo::made_by() const {
    // "Copyright (c) <years> <who>"
    size_t at = copyright.find_first_of("0123456789");
    if (at != std::string::npos) at = copyright.find_first_not_of("0123456789-, ", at);
    return at == std::string::npos ? copyright : copyright.substr(at);
}

std::string SourceInfo::revision_text() const {
    if (revision.empty()) return "Unknown";
    switch (state) {
    case TreeState::Clean: return revision;
    case TreeState::Modified: return revision + "-dirty";
    case TreeState::Unknown: break;
    }
    return revision + " (unverified)";
}

std::string format_build_info(const BuildInfo& b, const std::string& name, const std::string& version) {
    std::string out = name + " " + version + "\n";
    out += b.source.copyright + b.also + "\n\n";
    row(out, "Source", known(b.source.repository));
    if (b.source.elsewhere()) row(out, "Upstream", b.source.upstream);
    row(out, "Revision", b.source.revision_text());
    changes_row(out, "Changes", b.source);
    row(out, "Branch", known(b.branch));
    row(out, "Tag", known(b.tag));
    if (b.has_engine) {
        row(out, "Engine", known(b.engine.repository));
        if (b.engine.elsewhere()) row(out, "Engine upstream", b.engine.upstream);
        row(out, "Engine revision", b.engine.revision_text());
        changes_row(out, "Engine changes", b.engine);
        if (!b.engine_recorded.empty() && b.engine_recorded != b.engine.revision)
            row(out, "Engine recorded", b.engine_recorded);
    }
    row(out, "Build", known(b.configuration) + ", " + known(b.platform));
    row(out, "Compiler", known(b.compiler));
    row(out, "Built", known(b.built));
    return out;
}

std::string build_info_text() { return format_build_info(build_info(), app_identity().name, app_identity().version); }

std::string format_build_line(const BuildInfo& b, const std::string& name, const std::string& version) {
    std::string out = name + " " + version + ", revision " + b.source.revision_text();
    if (b.has_engine) out += ", engine revision " + b.engine.revision_text();
    out += ", " + known(b.configuration) + ", " + known(b.platform);
    if (b.source.elsewhere()) out += ", from " + known(b.source.repository) + " (upstream " + b.source.upstream + ")";
    return out;
}

} // namespace gt3r
