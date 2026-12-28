#pragma once

// Static model of a menu screen: a decoded .pmb file plus its images, and the
// rules for turning one page into an ordered list of things to draw. This is
// the foundation for the reimplementation of the original menu system;
// animation, input and game-code widgets come later.

#include "formats/menu/pmb.h"
#include "formats/texture_pack.h"

#include <memory>
#include <string>
#include <vector>

namespace gt3r {
class Vfs;
}

namespace gt3r::menu {

// Original menus are laid out for a 640x448 NTSC frame buffer, displayed at 4:3.
constexpr float kMenuWidth = 640.0f;
constexpr float kMenuHeight = 448.0f;

struct MenuImage {
    u32 width = 0, height = 0;
    std::vector<u32> rgba; // empty if the image failed to decode
};

struct SceneOptions {
    // Per layer of the current page; missing entries use default_layer_visible().
    std::vector<int> layer_visible; // -1 default, 0 hidden, 1 shown
    int focus = -1;                 // page item drawn in its alternative (focused) state
    bool show_items = true;
    bool show_widgets = true;       // draw the widgets' own parts
};

struct DrawItem {
    const Element* element = nullptr;
    int layer = -1;      // -1 for page items
    bool widget = false;
};

class MenuScene {
public:
    // Reads a pmb file's layout. The scene keeps the file and decodes an image when it is asked for,
    // with the texture pack of the load. Throws FormatError; an image that does not decode is empty.
    static MenuScene load(Bytes pmb_data, std::string path = {});
    static MenuScene load(const Vfs& vfs, const std::string& path);

    const std::string& path() const { return path_; }
    const PmbFile& file() const { return file_; }
    size_t image_count() const { return images_.size(); }
    // This load's own number: another load in the same place in memory has another.
    u64 load_id() const { return load_id_; }
    // Image `i` for one use (an upload): the scene does not keep what it decodes for it.
    MenuImage decode_image(size_t i) const;
    // Image `i`, decoded once and kept as long as the scene. One thread at a time.
    const MenuImage& image(size_t i) const;
    size_t images_decoded() const { return decoded_; } // so far, for the tests
    // Content patches (mods, src/menu/flow/menu_set.h MenuPatches): edit the layout and add
    // images (decoded RGBA) for new elements to reference. Only before the scene is drawn.
    PmbFile& mutable_file() { return file_; }
    u32 add_image(MenuImage img) {
        images_.push_back({std::move(img), true});
        return u32(images_.size() - 1);
    }
    // How many of the file's images do not decode. Decodes them all.
    size_t image_failures() const;

    // Whether a layer is shown when the user has not chosen: pages with a
    // "defaultLayer" show only it; otherwise everything but "hidden".
    bool default_layer_visible(int page, int layer) const;
    bool layer_visible(int page, int layer, const SceneOptions& o) const;

    // Everything visible on `page`, sorted back to front (stable z sort).
    std::vector<DrawItem> draw_list(int page, const SceneOptions& o) const;

private:
    std::string path_;
    u64 load_id_ = 0;
    PmbFile file_;
    Bytes data_; // the file, for the images still to decode
    std::shared_ptr<const texture_pack::Pack> pack_;
    struct Slot {
        MenuImage image;
        bool kept = false; // `image` is final: added, or decoded by image()
    };
    mutable std::vector<Slot> images_;
    mutable size_t decoded_ = 0;
};

// Menu file naming: "menu/<LANG>/<screen><n>.pmb".
extern const char* const kMenuLanguages[]; // folders under menu/, nullptr-terminated
std::vector<std::string> list_menu_files(const Vfs& vfs, const std::string& lang, std::string_view ext);

} // namespace gt3r::menu
