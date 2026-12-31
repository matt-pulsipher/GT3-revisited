#include "game/gamebanana_package.h"

#include "base/app_identity.h"
#include "base/file.h"
#include "base/log.h"
#include "base/sha256.h"
#include "disc/volume.h"
#include "formats/json.h"
#include "game/course_package.h"
#include "game/data/car_database.h"
#include "game/livery_package.h"
#include "game/net_car.h"
#include "game/wheel_package.h"
#include "race/custom_paints.h"
#include "vfs/gamebanana_install.h"

#include <algorithm>

namespace gt3r::game {

namespace {
bool digest(const std::string& s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == s.npos;
}

// Cover both mods/dl-... and individual downloaded_liveries/liveries/dl-... folders.
std::string receipt_id(const std::string& folder, bool livery) {
    return livery ? "livery-" + folder : folder;
}

// Reproduce the installer's image rewrite when a previous guest offers a
// package. Each re-encoded GLB can gain another set of embedded image views.
// Stop at the requested size and bound work on an unrelated or stale ZIP.
std::optional<Bytes> installed_copy(gb::Job& job, Bytes blob, bool wheel, u32 size) {
    auto package = wheel ? parse_wheel_package(blob) : parse_mod_package(blob);
    if (!package) return {};
    blob = {};
    for (int pass = 0; pass < 8; ++pass) {
        const auto before = package->serialized_size();
        for (auto& file : package->files) {
            job.check();
            auto image = reencode_package_image(file);
            if (!image.empty()) file.data = std::move(image);
        }
        const auto after = package->serialized_size();
        if (after == size)
            return wheel ? serialize_wheel_package(std::move(*package)) : serialize_mod_package(std::move(*package));
        if (after > size || (pass && after <= before)) break;
    }
    return {};
}
} // namespace

GameBananaSources::GameBananaSources(const std::string& data)
    : directory_(data + "gamebanana/" + std::to_string(kGameBananaGame) + "/multiplayer/"),
      browser_(gb::sources(data, kGameBananaGame)) {
    for (const auto& file : host_dir_entries(directory_)) {
        if (file.dir || file.size > 1024 || !file.name.ends_with(".json")) continue;
        try {
            const auto bytes = read_host_file(directory_ + file.name);
            if (!bytes) continue;
            const auto v = json::Value::parse(std::string(bytes->begin(), bytes->end()));
            const auto original = v["package"].string(), local = v["installed"].string();
            const gb::Source source{v["submission"].integer(), v["file"].integer()};
            if (!source || !digest(original) || !digest(local)) continue;
            const auto id = receipt_id("dl-" + original.substr(0, 12), v["livery"].integer() == 1);
            if (file.name == id + ".json") downloads_[id] = {local, source};
        } catch (const std::exception&) {
            // An unreadable hint cannot prevent joining or using player transfers.
        }
    }
}

void GameBananaSources::installed(PackageKind kind, const std::string& hash, const std::string& label,
                                  gb::Source source, const data::CarDatabase& db, const Vfs& vfs) {
    if (!digest(hash)) return;
    const bool livery = kind == PackageKind::Livery;
    const auto id = receipt_id("dl-" + hash.substr(0, 12), livery);
    const auto path = directory_ + id + ".json";
    try {
        if (downloads_.erase(id)) host_remove(path);
        if (!source) return;
        // Models and PNGs can change encoding during installation. Bind the
        // receipt to the package this player will actually offer after a rescan.
        std::string local = hash;
        if (kind == PackageKind::Car || kind == PackageKind::Wheels) {
            const auto blob = kind == PackageKind::Car ? build_mod_package(db, vfs, label) : build_wheel_package(vfs, label);
            if (!blob) return;
            local = sha256_hex(*blob);
        }
        downloads_[id] = {local, source};
        using json::Value;
        auto v = Value::empty_object();
        v.set("package", Value::of_string(hash));
        v.set("installed", Value::of_string(local));
        v.set("livery", Value::of_number(livery));
        v.set("submission", Value::of_number(source.submission));
        v.set("file", Value::of_number(source.file));
        const auto text = v.dump();
        if (!host_make_dir(directory_) || !write_host_file(path, Bytes(text.begin(), text.end())))
            LOG_WARN("Online: could not save GameBanana source for %s", id.c_str());
    } catch (const std::exception& e) {
        LOG_WARN("Online: could not record GameBanana source for %s: %s", id.c_str(), e.what());
    }
}

gb::Source GameBananaSources::find(const std::string& folder, const std::string& hash, bool livery) const {
    if (!livery) {
        const auto it = browser_.find(folder);
        if (it != browser_.end()) return it->second;
    }
    if (!folder.starts_with("dl-")) return {};
    const auto it = downloads_.find(receipt_id(folder, livery));
    return it != downloads_.end() && it->second.hash == hash ? it->second.source : gb::Source{};
}

gb::Source GameBananaSources::course(const Vfs& vfs, const std::string& label, const std::string& hash) const {
    return find(vfs.source_of(course_file_path(vfs, label)), hash);
}

gb::Sources GameBananaSources::car(const OnlineCar& c, const data::CarDatabase& db, const Vfs& vfs) const {
    gb::Sources result;
    if (browser_.empty() && downloads_.empty()) return result;
    auto add = [&](const std::string& hash, const std::string& folder, bool livery = false) {
        if (const auto source = find(folder, hash, livery)) result[hash] = source;
    };
    if (!c.package.empty())
        if (const auto* def = db.mod_car(c.car)) add(c.package, def->mod);
    if (!c.livery.empty()) {
        const auto id = race::livery_id_for_hash(c.livery);
        if (const auto slash = id.find('/'); slash != id.npos) {
            const auto mod = id.substr(0, slash);
            if (mod == kDownloadedLiveriesMod) add(c.livery, id.substr(slash + 1), true);
            else add(c.livery, mod);
        }
    }
    for (const auto& wheel : c.wheels)
        add(wheel.hash, vfs.source_of(vfs.wheel_dirs().race + wheel.label));
    return result;
}

std::vector<Bytes> download_packages(gb::Job& job, gb::Client& client, const std::string& data,
                                     Volume& disc, const GameBananaRequest& request, std::shared_ptr<gb::Preview>& archive,
                                     std::optional<ModInfo> local_car) {
    using Kind = PackageKind;
    if (request.items.empty()) throw FormatError("Missing package offer.");
    job.check();
    if (!archive || archive->mod.game != kGameBananaGame || archive->mod.id != request.source.submission ||
        archive->file.id != request.source.file) {
        archive.reset();
        archive = gb::stage_package(job, client, data, kGameBananaGame, request.source);
    }
    const auto root = archive->staging + "/unpacked";
    Vfs vfs(&disc);
    auto mods = Vfs::discover_mods(root, nullptr, disc.disc_key(), disc.serial(), false);
    // Never mount unrelated replacements over disc data. A livery may be for a
    // mod car installed from another ZIP, so use the recipient's car definition.
    for (auto& mod : mods) {
        if (request.kind != Kind::Wheels) mod.wheels.clear();
        if (request.kind != Kind::Course) mod.courses.clear();
        if (request.kind != Kind::Car) mod.cars.clear();
        if (request.kind != Kind::Livery) mod.liveries.clear();
        mod.events.clear();
        mod.makers.clear();
        std::erase_if(mod.files, [&](const std::string& path) {
            if (request.kind != Kind::Course) return true;
            for (const auto* dir : {"courses/", "courses/US/", "courses/UK/", "courses/EU/", "courses/JP/"})
                if (path == dir + request.items.front().label) return false;
            return true;
        });
    }
    if (request.kind == Kind::Livery && local_car) mods.push_back(std::move(*local_car));
    vfs.apply_mods(std::move(mods));
    std::vector<Bytes> packages;
    for (const auto& item : request.items) {
        job.check();
        const auto matches = [&](const Bytes& bytes) {
            return bytes.size() == item.size && sha256_hex(bytes) == item.hash;
        };
        std::optional<Bytes> blob;
        if (request.kind == Kind::Course) {
            blob = build_course_package(vfs, gt3_course_format(), item.label).blob;
        } else if (request.kind == Kind::Wheels) {
            blob = build_wheel_package(vfs, item.label);
        } else {
            data::CarDatabase db;
            if (!db.load(vfs)) throw FormatError("Could not load the car database.");
            if (request.kind == Kind::Car) {
                blob = build_mod_package(db, vfs, item.label);
            } else {
                const auto paints = race::load_custom_paints(vfs);
                for (const auto& paint : paints->of(item.label)) {
                    job.check();
                    if (!paint.pictures) continue;
                    blob = build_livery_package(paint, vfs, nullptr, &db);
                    if (blob && matches(*blob)) break;
                    blob.reset();
                }
            }
        }
        if (blob && request.kind != Kind::Livery && !matches(*blob)) {
            if (request.kind == Kind::Car || request.kind == Kind::Wheels)
                blob = installed_copy(job, std::move(*blob), request.kind == Kind::Wheels, item.size);
            else blob.reset();
            if (blob && !matches(*blob)) blob.reset();
        }
        if (!blob) throw FormatError("GameBanana file differs from the lobby offer.");
        packages.push_back(std::move(*blob));
    }
    return packages;
}

} // namespace gt3r::game
