#include "menu/menu_scene.h"

#include "base/log.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <atomic>

namespace gt3r::menu {

const char* const kMenuLanguages[] = {"US", "JP", "BR", "FR", "GR", "IT", "SP", nullptr};

MenuScene MenuScene::load(Bytes data, std::string path) {
    static std::atomic<u64> loads{0};
    MenuScene s;
    s.path_ = std::move(path);
    s.load_id_ = ++loads;
    s.file_ = PmbFile::parse(data);
    s.images_.resize(s.file_.images.size());
    s.data_ = std::move(data);
    s.pack_ = texture_pack::current_pack();
    return s;
}

MenuImage MenuScene::decode_image(size_t i) const {
    if (images_.at(i).kept) return images_[i].image;
    ++decoded_;
    try {
        Bytes tex = file_.image_data(data_, i);
        Tex1 set = Tex1::parse(tex);
        if (set.textures.empty()) throw FormatError("empty Tex1 set");
        GsMemory gs;
        set.upload(tex, gs);
        Tex1::Image img = set.decode(gs, 0);
        texture_pack::replace_decoded(tex, 0, img, pack_); // the elements' UVs address a pack's picture the same way
        return {img.width, img.height, std::move(img.rgba)};
    } catch (const std::exception& e) {
        LOG_WARN("%s: image %zu: %s", path_.c_str(), i, e.what());
        return {};
    }
}

const MenuImage& MenuScene::image(size_t i) const {
    Slot& s = images_.at(i);
    if (!s.kept) s.image = decode_image(i), s.kept = true;
    return s.image;
}

size_t MenuScene::image_failures() const {
    size_t n = 0;
    for (size_t i = 0; i < file_.images.size(); ++i) n += decode_image(i).rgba.empty();
    return n;
}

MenuScene MenuScene::load(const Vfs& vfs, const std::string& path) {
    auto data = vfs.read(path);
    if (!data) throw FormatError("cannot read " + path);
    return load(std::move(*data), path);
}

bool MenuScene::default_layer_visible(int page, int layer) const {
    const Page& p = file_.pages.at(page);
    const std::string& name = p.layers.at(layer).name;
    bool has_default = std::any_of(p.layers.begin(), p.layers.end(),
                                   [](const Layer& l) { return l.name == "defaultLayer"; });
    if (has_default) return name == "defaultLayer";
    return name != "hidden";
}

bool MenuScene::layer_visible(int page, int layer, const SceneOptions& o) const {
    if (layer < int(o.layer_visible.size()) && o.layer_visible[layer] >= 0) return o.layer_visible[layer] != 0;
    return default_layer_visible(page, layer);
}

std::vector<DrawItem> MenuScene::draw_list(int page, const SceneOptions& o) const {
    std::vector<DrawItem> out;
    if (page < 0 || page >= int(file_.pages.size())) return out;
    const Page& p = file_.pages[page];
    for (int l = 0; l < int(p.layers.size()); ++l) {
        if (!layer_visible(page, l, o)) continue;
        for (const Element& e : p.layers[l].elements) out.push_back({&e, l, false});
        if (o.show_widgets)
            for (const Element& e : p.layers[l].widgets) out.push_back({&e, l, true});
    }
    if (o.show_items)
        for (int i = 0; i < int(p.items.size()); ++i) {
            const Element* e = &p.items[i];
            if (i == o.focus && !e->alt.empty()) e = &e->alt[0];
            out.push_back({e, -1, false});
        }
    std::stable_sort(out.begin(), out.end(),
                     [](const DrawItem& a, const DrawItem& b) { return a.element->z < b.element->z; });
    return out;
}

std::vector<std::string> list_menu_files(const Vfs& vfs, const std::string& lang, std::string_view ext) {
    std::vector<std::string> out;
    std::string dir = lang.empty() ? "menu/" : "menu/" + lang + "/";
    for (const std::string& name : vfs.list_dir(dir)) {
        if (name.empty() || name.back() == '/') continue;
        if (name.size() >= ext.size() && name.compare(name.size() - ext.size(), ext.size(), ext) == 0)
            out.push_back(dir + name);
    }
    return out;
}

} // namespace gt3r::menu
