#include "net/gamebanana.h"
#include "base/config.h"
#include "formats/json.h"
#include <algorithm>
#include <set>
#include <map>
#include <charconv>

namespace gt3r::gb {
namespace {
using json::Value;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
const std::string api = "https://gamebanana.com/apiv11/Mod/";
const std::string images = "https://images.gamebanana.com/img/ss/mods/";
const std::string files = "https://files.gamebanana.com/mods/";
const std::string dl = "https://gamebanana.com/dl/";

bool resource(std::string_view url, std::string_view base) {
    if (!url.starts_with(base) || url.size() > 512) return false;
    url.remove_prefix(base.size());
    return !url.empty() && url.front() != '.' &&
           url.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_") == url.npos;
}

// GameBanana's /dl/<id> redirects to files, then to a numbered file cache.
bool distribution(const std::string& url) {
    if (resource(url, files)) return true;
    constexpr std::string_view prefix = "https://filecache";
    if (!url.starts_with(prefix)) return false;
    auto end = url.find_first_not_of("0123456789", prefix.size());
    return end > prefix.size() && end <= prefix.size() + 3 && resource(url, url.substr(0, end) + ".gamebanana.com/mods/");
}

std::string plain(std::string_view html, size_t limit = 4096) {
    std::string out;
    bool tag = false, space = false;
    for (char c : html) {
        if (c == '<')
            tag = space = true;
        else if (tag)
            tag = c != '>';
        else if ((unsigned char)c <= 32)
            space = true;
        else {
            if (space && !out.empty()) out += ' ';
            space = false;
            out += c;
            if (out.size() >= limit) break;
        }
    }
    for (auto [entity, ch] : {std::pair{"&nbsp;", ' '},
                              {"&quot;", '"'},
                              {"&#39;", '\''},
                              {"&#039;", '\''},
                              {"&lt;", '<'},
                              {"&gt;", '>'},
                              {"&amp;", '&'}})
        for (size_t i = 0; (i = out.find(entity, i)) != out.npos; ++i)
            out.replace(i, strlen(entity), 1, ch);
    return out;
}

int positive(const Value& v) {
    const int n = v.integer();
    return n > 0 && v.number() == n ? n : 0;
}

bool visible(const Value& v, int game) {
    return game > 0 && positive(v["_aGame"]["_idRow"]) == game && positive(v["_idRow"]) && !v["_bHasContentRatings"].boolean() &&
           !v["_bIsObsolete"].boolean() && !v["_bIsPrivate"].boolean() && !v["_bIsTrashed"].boolean() &&
           !v["_bIsWithheld"].boolean() && !v["_bIsNsfw"].boolean() && !v["_aContentRatings"].size() &&
           v["_sInitialVisibility"].string() == "show";
}

// The public index can omit _idRow on categories, but includes the numeric
// category permalink. Never use the server-supplied URL for navigation.
int category_id(const Value& v) {
    if (int id = positive(v["_idRow"])) return id;
    constexpr std::string_view prefix = "https://gamebanana.com/mods/cats/";
    const auto url = v["_sProfileUrl"].string();
    if (!url.starts_with(prefix)) return 0;
    int id = 0;
    auto [end, ec] = std::from_chars(url.data() + prefix.size(), url.data() + url.size(), id);
    return ec == std::errc() && end == url.data() + url.size() && id > 0 ? id : 0;
}

Mod summary(const Value& v, bool thumbnail) {
    Mod m;
    m.game = positive(v["_aGame"]["_idRow"]);
    m.id = positive(v["_idRow"]);
    m.name = plain(v["_sName"].string(), 150);
    m.author = plain(v["_aSubmitter"]["_sName"].string(), 100);
    m.version = plain(v["_sVersion"].string(), 64);
    const auto& root = v["_aRootCategory"];
    auto& sub = v["_aSubCategory"].is_object() ? v["_aSubCategory"] : v["_aCategory"];
    m.root = category_id(root);
    m.leaf = category_id(sub);
    m.category = plain(root["_sName"].string(), 100);
    if (m.category.empty()) m.category = plain(sub["_sName"].string(), 100);
    m.added = positive(v["_tsDateAdded"]);
    m.modified = std::max(m.added, positive(v["_tsDateModified"]));
    m.downloads = v["_nDownloadCount"].integer(-1);
    for (auto& image : v["_aPreviewMedia"]["_aImages"].items()) {
        for (auto key : {thumbnail ? "_sFile530" : "_sFile800", thumbnail ? "_sFile220" : "_sFile530", "_sFile"}) {
            auto url = image["_sBaseUrl"].string() + "/" + image[key].string();
            if (resource(url, images)) {
                m.images.push_back(url);
                break;
            }
        }
        if (m.images.size() >= (thumbnail ? 1u : 8u)) break;
    }
    return m;
}

FileInfo parse_file(const Value& f) {
    FileInfo a;
    a.id = positive(f["_idRow"]);
    a.size = positive(f["_nFilesize"]);
    a.added = positive(f["_tsDateAdded"]);
    a.name = f["_sFile"].string();
    a.description = plain(f["_sDescription"].string(), 180);
    a.version = plain(f["_sVersion"].string(), 64);
    if (!a.id || f["_bIsArchived"].boolean() || f["_sDownloadUrl"].string() != dl + std::to_string(a.id))
        a.blocked = "File unavailable";
    else if (!to_lower(a.name).ends_with(".zip") || a.name.size() <= 4 || !safe_archive_path(a.name) ||
             a.name.find('/') != a.name.npos || a.name.size() > 200)
        a.blocked = "Requires a ZIP";
    else if (!a.size || a.size > 512 * 1024 * 1024)
        a.blocked = "Unknown size or over 512 MiB";
    else if (f["_sAvState"].string() != "done")
        a.blocked = "Virus scan pending or unavailable";
    else if (f["_sAvResult"].string() != "clean" || f["_sAnalysisState"].string() != "done" ||
             f["_sAnalysisResult"].string() != "ok")
        a.blocked = "Scan did not confirm a clean file";
    return a;
}
} // namespace

Page parse_page(int game, int page, std::string_view body) {
    auto v = Value::parse(body);
    auto& meta = v["_aMetadata"];
    int per = positive(meta["_nPerpage"]), total = meta["_nRecordCount"].integer(-1);
    if (!v["_aRecords"].is_array() || v["_aRecords"].size() > 50 || !per || total < 0 || page < 1)
        throw FormatError("Invalid GameBanana catalog.");
    Page result;
    result.more = s64(page) * per < total;
    for (auto& r : v["_aRecords"].items())
        if (r["_sModelName"].string() == "Mod" && visible(r, game)) result.mods.push_back(summary(r, true));
    return result;
}

Mod parse_detail(int game, int id, std::string_view body) {
    auto v = Value::parse(body);
    if (!visible(v, game) || positive(v["_idRow"]) != id) throw FormatError("Submission unavailable for this game.");
    Mod m = summary(v, false);
    m.text = plain(v["_sText"].string());
    if (m.text.empty()) m.text = plain(v["_sDescription"].string());
    m.updates = v["_bHasUpdates"].boolean();
    for (auto& group : v["_aCredits"].items())
        for (auto& author : group["_aAuthors"].items()) {
            if (m.credits.size() > 1500) break;
            if (!m.credits.empty()) m.credits += ", ";
            m.credits += plain(author["_sName"].string(), 100);
            if (auto role = plain(author["_sRole"].string(), 100); !role.empty()) m.credits += " (" + role + ")";
        }
    if (v["_aFiles"].size() > 512) throw FormatError("Too many submission files.");
    for (auto& f : v["_aFiles"].items())
        m.files.push_back(parse_file(f));
    return m;
}

std::vector<Category> parse_categories(int game, std::string_view body) {
    auto root = Value::parse(body);
    if (!root.is_array() || game <= 0) throw FormatError("Invalid GameBanana category list.");
    std::vector<Category> result;
    std::set<int> seen;
    auto visit = [&](auto&& self, const Value& nodes, int parent, int depth) -> void {
        if (depth > 12) throw FormatError("Too many nested categories.");
        for (const auto& node : nodes.items()) {
            if (result.size() >= 2048) throw FormatError("Too many categories.");
            const int id = positive(node["_idRow"]);
            auto name = plain(node["_sName"].string(), 100);
            if (!id || name.empty() || node["_bIsObsolete"].boolean() || node["_bHasContentRatings"].boolean() ||
                node["_bIsNsfw"].boolean() || (!node["_idGameRow"].is_null() && positive(node["_idGameRow"]) != game) ||
                (!node["_aGame"].is_null() && positive(node["_aGame"]["_idRow"]) != game) || !seen.insert(id).second)
                continue;
            result.push_back({id, parent, depth, std::move(name)});
            if (node["_aChildren"].size()) self(self, node["_aChildren"], id, depth + 1);
        }
    };
    visit(visit, root, 0, 0);
    return result;
}

std::vector<Category> organize_categories(std::vector<Mod>& mods, std::vector<Category> tree) {
    tree.insert(tree.begin(), Category{0, 0, 0, "All mods", int(mods.size())});
    std::map<int, size_t> index;
    std::map<std::string, int> roots;
    for (size_t i = 1; i < tree.size(); ++i) {
        index[tree[i].id] = i;
        if (!tree[i].parent) roots[tree[i].name] = tree[i].id;
    }
    for (auto& m : mods) {
        // An index response may arrive before the new category is in the tree.
        int id = index.contains(m.leaf) ? m.leaf : m.root;
        if (!id && roots.contains(m.category)) id = roots.at(m.category);
        if (!index.contains(id) && !m.category.empty()) {
            if (!id) id = -int(tree.size());
            index[id] = tree.size();
            roots[m.category] = id;
            tree.push_back({id, 0, 0, m.category});
        }
        m.categories.clear();
        if (!index.contains(id)) continue;
        m.category = tree[index.at(id)].name;
        // Count only this game's visible submissions, including descendants.
        while (id && index.contains(id)) {
            auto& category = tree[index.at(id)];
            ++category.count;
            m.categories.push_back(id);
            id = category.parent;
        }
    }
    return tree;
}

std::vector<Mod> filter(const std::vector<Mod>& mods, Sort sort, std::string_view search, int category) {
    std::vector<Mod> result;
    auto q = to_lower(trim(search));
    for (auto& m : mods)
        if ((!category || std::find(m.categories.begin(), m.categories.end(), category) != m.categories.end()) &&
            (q.empty() || to_lower(m.name + " " + m.author).find(q) != q.npos))
            result.push_back(m);
    if (sort != Sort::Popular)
        std::stable_sort(result.begin(), result.end(),
                         [sort](auto& a, auto& b) { return sort == Sort::New ? a.added > b.added : a.modified > b.modified; });
    return result;
}

bool newer(const Mod& mod, int installed_file, int added) {
    for (auto& f : mod.files)
        if (added && f.added > added && f.id != installed_file && f.blocked.empty()) return true;
    return false;
}

void Job::check() const {
    if (cancel) throw FormatError("Cancelled.");
}

void Client::request(Job& job, const std::string& url, size_t limit, bool archive, const Sink& sink) {
    if (Clock::now() < retry_) throw FormatError("GameBanana rate limit. Wait a minute before retrying.");
    std::string next = url;
    for (int hop = 0; hop < 4; ++hop) {
        job.check();
        size_t received = 0;
        bool failed = false;
        auto response = fetch_(next, job, [&](ByteSpan b) {
            if (job.cancel || b.size() > limit - received || !sink(b)) {
                failed = true;
                return false;
            }
            received += b.size();
            return true;
        });
        job.check();
        if (failed) throw FormatError("Transfer exceeded its limit or storage is full.");
        if (response.status == 200) return;
        if (response.status == 429) {
            retry_ = Clock::now() + 60s;
            throw FormatError("GameBanana rate limit. Try again in a minute.");
        }
        if (response.status < 300 || response.status >= 400)
            throw FormatError(response.status ? "GameBanana HTTP " + std::to_string(response.status)
                                              : "Cannot reach GameBanana. Check your connection and retry.");
        if (!archive || received || !distribution(response.location)) throw FormatError("Untrusted download redirect.");
        next = response.location;
    }
    throw FormatError("Too many redirects.");
}

std::string Client::read(Job& job, const std::string& url, bool refresh) {
    job.check();
    std::erase_if(cache_, [](auto& entry) { return entry.until <= Clock::now(); });
    if (!refresh)
        for (auto& entry : cache_)
            if (entry.url == url) return entry.body;
    std::string body;
    request(job, url, 2 << 20, false, [&](ByteSpan data) {
        body.append(reinterpret_cast<const char*>(data.data()), data.size());
        return true;
    });
    std::erase_if(cache_, [&](auto& entry) { return entry.url == url; });
    if (cache_.size() >= 24) cache_.erase(cache_.begin());
    cache_.push_back({url, body, Clock::now() + 5min});
    return body;
}

std::vector<Mod> Client::catalog(Job& job, bool refresh) {
    // Small title-specific indexes. Keep queries local, including category and sort combinations.
    std::vector<Mod> result;
    std::set<int> seen;
    for (int page = 1; page <= 20; ++page) {
        auto url = api + "Index?_nPerpage=50&_aFilters%5BGeneric_Game%5D=" + std::to_string(game_) +
                   "&_sSort=Generic_MostDownloaded&_nPage=" + std::to_string(page);
        auto parsed = parse_page(game_, page, read(job, url, refresh));
        for (auto& mod : parsed.mods)
            if (seen.insert(mod.id).second) result.push_back(std::move(mod));
        if (!parsed.more) return result;
    }
    throw FormatError("Catalog exceeds 1,000 submissions.");
}

std::vector<Category> Client::categories(Job& job, bool refresh) {
    return parse_categories(
        game_,
        read(job, "https://gamebanana.com/apiv11/Util/ModCategory/NestedStructure?_idGameRow=" + std::to_string(game_), refresh));
}

Mod Client::detail(Job& job, int id, bool refresh) {
    const auto base = api + std::to_string(id);
    auto m = parse_detail(game_, id, read(job, base + "/ProfilePage", refresh));
    if (m.updates && !refresh) {
        try {
            auto updates = Value::parse(read(job, base + "/Updates", false));
            for (auto& u : updates["_aRecords"].items()) {
                m.notes = plain(u["_sName"].string() + " " + u["_sText"].string(), 2000);
                break;
            }
        } catch (const std::exception&) {
            job.check();
            m.notes = "Update notes unavailable.";
        }
    }
    return m;
}

std::shared_ptr<Picture> Client::picture(Job& job, const std::string& url) {
    if (!resource(url, images)) return {};
    auto body = read(job, url, false);
    return decode({reinterpret_cast<const u8*>(body.data()), body.size()});
}

Mod Client::download(Job& job, int game, Source source, const FileInfo* selection, const Sink& sink) {
    if (!source || game != game_) throw FormatError("Invalid GameBanana source.");
    auto current = detail(job, source.submission, true);
    for (const auto& f : current.files) {
        if (f.id != source.file || !f.blocked.empty()) continue;
        if (selection && (f.id != selection->id || f.size != selection->size || f.name != selection->name ||
                          f.added != selection->added || !selection->blocked.empty())) continue;
        job.progress.total = f.size;
        job.progress.done = 0;
        request(job, dl + std::to_string(f.id), f.size, true, [&](ByteSpan data) {
            if (!sink(data)) return false;
            job.progress.done += data.size();
            return true;
        });
        if (job.progress.done != u64(f.size)) throw FormatError("Incomplete download. Please retry.");
        return current;
    }
    throw FormatError("File or scan changed. Reopen the submission.");
}
} // namespace gt3r::gb
