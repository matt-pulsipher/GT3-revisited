#include "game/wheel_package.h"

#include "base/sha256.h"
#include "base/log.h"
#include "game/package_file.h"
#include "net/session.h"
#include "net/protocol.h"
#include "vfs/mod_wheels.h"
#include "vfs/vfs.h"

#include <cstdio>
#include <set>

namespace gt3r::game {

using namespace package_file;

namespace {

constexpr char kMagic[8] = {'G', 'T', '3', 'P', 'K', 'W', '1', 0};
constexpr size_t kMaxIni = 16u << 10;

// A value as an .ini line keeps it (no line breaks, brackets or comment marks).
std::string clean(std::string s) {
    for (char& c : s)
        if (c == '\n' || c == '\r' || c == '[' || c == ']' || c == ';' || c == '#' || c == '=') c = ' ';
    return s;
}

} // namespace

Bytes serialize_wheel_package(ModPackage p) {
    return serialize(std::move(p), kMagic, [](const std::string& path) { return ext_of(path) == "ini"; });
}

std::vector<std::string> wheels_to_share(const Vfs& vfs, const std::string& fitted, const std::string& front, const std::string& rear) {
    std::vector<std::string> labels;
    auto add = [&](const std::string& label) {
        if (label.empty()) return;
        const std::string from = vfs.source_of(vfs.wheel_dirs().race + label);
        if (!from.empty() && from != "disc") labels.push_back(label);
    };
    if (!fitted.empty()) add(fitted);
    else {
        add(front);
        if (rear != front) add(rear);
    }
    return labels;
}

bool write_wheel_offers(net::Writer& w, const WheelOffers& wheels) {
    if (wheels.size() > 2) return false;
    w.u8_(u8(wheels.size()));
    for (const auto& wheel : wheels) {
        w.str(wheel.label);
        w.str(wheel.hash);
        w.u32_(wheel.size);
    }
    return true;
}

bool read_wheel_offers(net::Reader& r, WheelOffers& wheels) {
    const u8 count = r.u8_();
    if (!r.ok() || count > 2) return false;
    wheels.clear();
    for (u8 i = 0; i < count; ++i) {
        WheelOffer o{r.str(), r.str(), r.u32_()};
        if (!r.ok() || !valid_wheel_label(o.label) || !o.size || o.size > net::kMaxPackage ||
            o.hash.size() != 64 || o.hash.find_first_not_of("0123456789abcdef") != std::string::npos)
            return false;
        if (i && (o.label == wheels.front().label || o.hash == wheels.front().hash)) return false;
        wheels.push_back(std::move(o));
    }
    return true;
}

WheelOffers offer_wheels(net::Session& session, WheelCache& cache, const Vfs& vfs, const std::vector<std::string>& labels,
                            std::string* error) {
    WheelOffers result;
    for (const auto& label : labels) {
        auto [it, fresh] = cache.try_emplace(label);
        if (fresh) {
            std::string why;
            auto blob = build_wheel_package(vfs, label, &why);
            auto pkg = blob ? parse_wheel_package(*blob, &why) : std::nullopt;
            if (!pkg || !validate_wheel_package(*pkg, vfs, label, &why)) {
                LOG_WARN("Online: wheel %s cannot be shared: %s", label.c_str(), why.c_str());
                if (error) *error = "Can't share " + label + " (" + why + ").";
                continue;
            }
            it->second = {label, sha256_hex(*blob), u32(blob->size())};
            session.offer_package(it->second.hash, std::move(*blob));
        }
        if (!it->second.hash.empty()) result.push_back(it->second);
    }
    return result;
}

std::optional<std::string> install_wheel_package(const WheelOffer& offer, ByteSpan blob, const Vfs& vfs,
                                                const std::string& mods_dir, const std::string& from, std::string* error) {
    if (blob.size() != offer.size) {
        fail(error, "wheel size differs from the offer");
        return std::nullopt;
    }
    const auto pkg = parse_wheel_package(blob, error);
    if (!pkg || !validate_wheel_package(*pkg, vfs, offer.label, error)) return std::nullopt;
    return install_mod_package(*pkg, offer.hash, mods_dir, "Wheel " + offer.label, from, error);
}

std::optional<Bytes> build_wheel_package(const Vfs& vfs, const std::string& label, std::string* error) {
    const ModWheelDef* d = nullptr;
    for (const ModWheelDef& w : vfs.mod_wheels())
        if (w.label == label && w.error.empty()) d = &w;
    if (!d) {
        fail(error, label + " is not a mod wheel");
        return std::nullopt;
    }
    std::string root;
    for (const ModInfo& m : vfs.mods())
        if (m.id == d->mod_id) root = m.root;
    ModPackage p;
    p.label = label;
    // Each file once, at its path in the mod; "" when there is none.
    auto add = [&](const std::string& host_path, std::string& rel) -> bool {
        rel.clear();
        if (host_path.empty()) return true;
        if (!disc_rim(host_path).empty()) { // (the disc's own rim: every player's disc has it)
            rel = host_path;
            return true;
        }
        rel = relative_to(root, host_path);
        if (rel.empty() || !safe_package_path(rel))
            return fail(error, host_path + " is outside the mod folder or has an unusual name");
        for (const ModPackage::File& f : p.files)
            if (f.path == rel) return true;
        return p.add_file(rel, host_path, error);
    };
    std::string model, menu, race, blur, picture, logo;
    // A separate menu and race rim together supersede the default model.
    if (((d->menu.empty() || d->race.empty()) && !add(d->model, model)) || !add(d->menu, menu) ||
        !add(d->race, race) || !add(d->race_blur, blur) || !add(d->picture, picture) || !add(d->brand_logo, logo))
        return std::nullopt;
    std::string ini = "[wheel]\nlabel = " + label + "\nbrand = " + clean(d->brand) + "\n";
    if (!model.empty()) ini += "model = " + model + "\n";
    if (!menu.empty()) ini += "menu = " + menu + "\n";
    if (!race.empty()) ini += "race = " + race + "\n";
    if (!picture.empty()) ini += "picture = " + picture + "\n";
    if (!blur.empty()) ini += "race_blur = " + blur + "\n";
    if (d->race_texture) ini += "race_texture = yes\n";
    ini += std::string("for_sale = ") + (d->for_sale ? "yes" : "no") + "\n";
    if (!logo.empty()) ini += "[brand]\nlogo = " + logo + "\n";
    if (d->shape.any()) {
        char shape[160];
        std::snprintf(shape, sizeof shape, "[shape]\ndepth = %.9g\ndish = %.9g\nlip = %.9g\n", double(d->shape.depth),
                      double(d->shape.dish), double(d->shape.lip));
        ini += shape;
    }
    p.files.push_back({"wheels/" + label + ".ini", Bytes(ini.begin(), ini.end())});
    if (p.serialized_size() > kMaxPackageBytes) {
        fail(error, "package exceeds " + std::to_string(kMaxPackageBytes >> 20) + " MiB");
        return std::nullopt;
    }
    return serialize_wheel_package(std::move(p));
}

std::optional<ModPackage> parse_wheel_package(ByteSpan blob, std::string* error) {
    return parse(blob, {kMagic, "wheel", "wheels", kMaxWheelPackageFiles, kMaxIni, valid_wheel_label}, error);
}

bool validate_wheel_package(const ModPackage& p, const Vfs& vfs, const std::string& expected_label, std::string* error) {
    if (p.label != expected_label) return fail(error, "package is for " + p.label + ", not " + expected_label);
    const ModPackage::File* ini = nullptr;
    for (const ModPackage::File& f : p.files)
        if (ext_of(f.path) == "ini") ini = &f;
    if (!ini) return fail(error, "no wheel definition");
    // The definition, its paths relative to an imaginary mod folder ("/" + path).
    const ModWheelDef d = parse_mod_wheel(std::string_view(reinterpret_cast<const char*>(ini->data.data()), ini->data.size()),
                                          ini->path, "package", "", false);
    if (!d.error.empty()) return fail(error, "definition: " + d.error);
    if (d.label != p.label) return fail(error, "definition names " + d.label + ", not " + p.label);
    if (vfs.source_of(vfs.wheel_dirs().race + d.label) == "disc") return fail(error, d.label + " is a wheel of this disc");
    // The files it references are exactly the package's other files.
    std::set<std::string> refs, others;
    for (const std::string* s : {&d.model, &d.menu, &d.race, &d.picture, &d.brand_logo, &d.race_blur}) {
        if (s->empty()) continue;
        if (const std::string w = disc_rim(*s); !w.empty()) { // (the disc's own rim: none in the package)
            if (!vfs.exists(vfs.wheel_dirs().race + w)) return fail(error, "its rim " + w + " is not on this disc");
            continue;
        }
        refs.insert(s->substr(1));
    }
    for (const ModPackage::File& f : p.files)
        if (&f != ini) others.insert(f.path);
    if (refs != others) return fail(error, "the package's files do not match what the definition references");
    for (const std::string* s : {&d.model, &d.menu, &d.race, &d.race_blur})
        if (!s->empty() && disc_rim(*s).empty() && ext_of(*s) != "glb") return fail(error, "rims must be .glb files");
    for (const std::string* s : {&d.picture, &d.brand_logo})
        if (!s->empty() && ext_of(*s) != "png") return fail(error, "pictures must be .png files");
    return check_package_contents(p, error);
}

} // namespace gt3r::game
