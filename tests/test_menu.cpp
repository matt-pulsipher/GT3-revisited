// Menu formats (.pmb, .mbl, IMGS) and the static menu scene.

#include "menu_flow_synth.h"
#include "test_framework.h"

#include "base/file.h"
#include "formats/menu/imgs.h"
#include "formats/menu/mbl.h"
#include "formats/menu/pmb.h"
#include "formats/png_writer.h"
#include "formats/texture_pack.h"
#include "menu/menu_canvas.h"
#include "menu/menu_renderer.h"
#include "menu/menu_scene.h"
#include "menu/menu_text.h"
#include "text/game_font.h"
#include "vfs/vfs.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <set>
#include <utility>

using namespace gt3r;
using namespace gt3r::menu;

namespace {

void put32(Bytes& b, size_t o, u32 v) {
    if (b.size() < o + 4) b.resize(o + 4);
    std::memcpy(&b[o], &v, 4);
}
void putf(Bytes& b, size_t o, float f) {
    u32 v;
    std::memcpy(&v, &f, 4);
    put32(b, o, v);
}
void putstr(Bytes& b, size_t o, const char* s) {
    size_t n = std::strlen(s) + 1;
    if (b.size() < o + n) b.resize(o + n);
    std::memcpy(&b[o], s, n);
}

// Builds a minimal synthetic pmb: one page, no items, one layer with one
// element (colored rectangle with text). Not game data.
Bytes synthetic_pmb() {
    Bytes b(0x400, 0);
    put32(b, 0x00, 1);    // pages
    put32(b, 0x04, 0x10); // page table
    put32(b, 0x08, 0);    // images
    put32(b, 0x0C, 0x400);
    put32(b, 0x10, 0x20); // -> page
    // page @0x20: name[64], 0 items, 1 layer
    putstr(b, 0x20, "root");
    put32(b, 0x60, 0);
    put32(b, 0x64, 0x70);
    put32(b, 0x68, 1);
    put32(b, 0x6C, 0x70);
    put32(b, 0x70, 0x80); // -> layer
    // layer @0x80
    putstr(b, 0x80, "defaultLayer");
    put32(b, 0xC0, 1);
    put32(b, 0xC4, 0xD0);
    put32(b, 0xC8, 0);
    put32(b, 0xCC, 0x3FC);
    put32(b, 0xD0, 0x100); // -> element
    // element @0x100
    putstr(b, 0x100, "box");
    put32(b, 0x140, Element::kColor | Element::kText | (0x0C << 16));
    putf(b, 0x144, 0);
    putf(b, 0x148, 0);
    putf(b, 0x14C, 5);
    putf(b, 0x150, 640);
    putf(b, 0x154, 224); // bottom half of the screen (y grows upwards)
    put32(b, 0x164, 0x200); // colors
    put32(b, 0x168, 0x220); // text
    for (int i = 0; i < 4; ++i) put32(b, 0x200 + i * 4, 0xFF0000FF); // opaque red
    put32(b, 0x220, 1 | (4 << 16));
    put32(b, 0x224, 0x7FFFFFFF);
    put32(b, 0x228, 0x240);
    put32(b, 0x22C, 0x250);
    putstr(b, 0x240, "HELLO");
    putstr(b, 0x250, "sw_16#1*90");
    return b;
}

} // namespace

TEST(menu_pmb_synthetic) {
    Bytes b = synthetic_pmb();
    PmbFile f = PmbFile::parse(b);
    CHECK(f.name_size == 64);
    CHECK(f.pages.size() == 1);
    CHECK(f.pages[0].layers.size() == 1);
    const Element& e = f.pages[0].layers[0].elements.at(0);
    CHECK(e.name == "box");
    CHECK(e.colors && (*e.colors)[0].r == 0xFF && (*e.colors)[0].a == 0xFF);
    CHECK(e.text && e.text->text == "HELLO" && e.text->align == 4);
    CHECK(!e.image && e.alt.empty() && !e.widget_class);
    CHECK(e.h == 224.0f);
}

TEST(menu_font_spec) {
    FontSpec a = FontSpec::parse("sw_16#1*90");
    CHECK(a.name == "sw_16" && a.size == 16 && a.variant == 1);
    CHECK(std::fabs(a.sx - 0.9f) < 1e-6f && std::fabs(a.sy - 0.9f) < 1e-6f); // one value scales both axes
    CHECK(FontSpec::parse("sw_16#!1").variant == 0); // the game reads '!' (< '0') as look 0
    FontSpec b = FontSpec::parse("sw_16#1*65,75");
    CHECK(std::fabs(b.sy - 0.75f) < 1e-6f);
    FontSpec c = FontSpec::parse("sq_9");
    CHECK(c.size == 9 && c.sx == 1.0f);
}

TEST(menu_render_synthetic) {
    Bytes b = synthetic_pmb();
    MenuScene s = MenuScene::load(b, "synthetic");
    SceneOptions so;
    RenderOptions ro;
    ro.text = false;
    std::vector<u32> px = render_page_rgba(s, 0, so, ro, 64, 44);
    CHECK(px.size() == 64 * 44);
    if (px.size() == 64 * 44) {
        // Bottom half red, top half black (y up in menu space).
        const u8* top = reinterpret_cast<const u8*>(&px[5 * 64 + 10]);
        const u8* bottom = reinterpret_cast<const u8*>(&px[40 * 64 + 10]);
        CHECK(top[0] < 16);
        CHECK(bottom[0] > 240 && bottom[1] < 16);
    }
}

namespace {

// The target's pixel at (x, y) as 0xAABBGGRR.
u32 target_pixel(SDL_Renderer* r, int x, int y) {
    SDL_Surface* s = SDL_RenderReadPixels(r, nullptr);
    if (!s) return 0;
    SDL_Surface* rgba = SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(s);
    if (!rgba) return 0;
    u32 v = 0;
    std::memcpy(&v, static_cast<const u8*>(rgba->pixels) + size_t(y) * rgba->pitch + size_t(x) * 4, 4);
    SDL_DestroySurface(rgba);
    return v;
}

// A Tex1 set of one 4x4 CT32 texture in one colour (0xAABBGGRR, alpha 0x80 = opaque).
Bytes solid_picture(u32 color) {
    Bytes d(0xA0, 0);
    std::memcpy(&d[0], "Tex1", 4);
    put32(d, 0x0C, u32(d.size()));
    put32(d, 0x14, 1 | 1 << 16);
    put32(d, 0x18, 0x28), put32(d, 0x1C, 0x50);
    const u64 tex0 = 1ull << 14 | 2ull << 26 | 2ull << 30 | 1ull << 34; // TBW 1, 4 x 4, with alpha
    put32(d, 0x28, u32(tex0)), put32(d, 0x2C, u32(tex0 >> 32));
    put32(d, 0x50, 0x60), put32(d, 0x54, 1 << 16), put32(d, 0x58, 4 | 4 << 16); // CT32, 4 x 4
    for (size_t i = 0; i < 16; ++i) put32(d, 0x60 + 4 * i, color);
    return d;
}

// `pmb` (written without images) with these as its image table.
Bytes with_pictures(Bytes pmb, const std::vector<Bytes>& pictures) {
    const size_t table = pmb.size();
    pmb.resize(table + 8 * pictures.size());
    put32(pmb, 0x08, u32(pictures.size()));
    put32(pmb, 0x0C, u32(table));
    for (size_t i = 0; i < pictures.size(); ++i) {
        put32(pmb, table + 8 * i, u32(pictures[i].size()));
        put32(pmb, table + 8 * i + 4, u32(pmb.size()));
        pmb.insert(pmb.end(), pictures[i].begin(), pictures[i].end());
    }
    return pmb;
}

// Page "a" shows picture 0 on the left and, in a hidden layer, 1 on the right; page "b" shows the
// broken 2 on the left and 1 on the right.
MenuScene picture_scene(u32 first = 0x800000FF) {
    auto el = [](const char* name, float x) {
        test::menusynth::SynElement e;
        e.name = name, e.x = x, e.w = 320, e.h = 448, e.image = true;
        return e;
    };
    Bytes broken = solid_picture(0);
    put32(broken, 0x14, 0); // no textures
    const Bytes pmb = test::menusynth::write_pmb({{"a", {}, {{"defaultLayer", {el("p0", 0)}}, {"hidden", {el("p1", 320)}}}},
                                                  {"b", {}, {{"defaultLayer", {el("p2", 0), el("p1", 320)}}}}});
    MenuScene s = MenuScene::load(with_pictures(pmb, {solid_picture(first), solid_picture(0x8000FF00), broken}), "synthetic");
    for (Page& p : s.mutable_file().pages)
        for (Layer& l : p.layers)
            for (Element& e : l.elements) e.image = ImageRef{u32(e.name[1] - '0'), {0, 0, 1, 0, 1, 1, 0, 1}};
    return s;
}

struct SoftwareTarget {
    SDL_Surface* surface = SDL_CreateSurface(64, 44, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* r = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    ~SoftwareTarget() {
        if (r) SDL_DestroyRenderer(r);
        SDL_DestroySurface(surface);
    }
};

} // namespace

// A picture is decoded when a page first draws it, once, and never for a page that does not.
TEST(menu_pictures_decode_when_drawn) {
    const MenuScene s = picture_scene();
    CHECK(s.image_count() == 3 && s.images_decoded() == 0);
    SoftwareTarget t;
    CHECK(t.r != nullptr);
    if (!t.r) return;
    const RenderOptions ro;
    const SDL_FRect dst{0, 0, 64, 44};
    {
        MenuRenderer mr(t.r);
        auto draw = [&](int page) {
            mr.set_scene(&s); // (as the pause menu does before every draw)
            SDL_SetRenderDrawColor(t.r, 0, 0, 0, 255);
            SDL_RenderClear(t.r);
            mr.draw(page, SceneOptions{}, ro, dst);
        };
        draw(0);
        CHECK(target_pixel(t.r, 10, 20) == 0xFF0000FFu && target_pixel(t.r, 50, 20) == 0xFF000000u);
        CHECK(s.images_decoded() == 1);
        draw(0);
        CHECK(s.images_decoded() == 1);
        draw(1); // the broken picture's element keeps its own colours (white)
        CHECK(target_pixel(t.r, 10, 20) == 0xFFFFFFFFu && target_pixel(t.r, 50, 20) == 0xFF00FF00u);
        CHECK(s.images_decoded() == 3);
        for (int i = 0; i < 4; ++i) draw(i & 1);
        CHECK(s.images_decoded() == 3);

        // The same from a draw list, whose scenes each keep their own; what is not drawn is not decoded.
        const MenuScene other = picture_scene();
        const Element& p0 = other.file().pages[0].layers[0].elements[0];
        ElementDraw d;
        d.scene = &other, d.element = &p0, d.alpha = 0;
        mr.draw_elements({d}, ro, dst);
        d.alpha = 1, d.hide_parts = true;
        mr.draw_elements({d}, ro, dst);
        CHECK(other.images_decoded() == 0);
        d.hide_parts = false;
        mr.draw_elements({d, d}, ro, dst);
        mr.draw_elements({d}, ro, dst);
        CHECK(other.images_decoded() == 1);
        CHECK(target_pixel(t.r, 10, 20) == 0xFF0000FFu);
        mr.clear_cache();
    }
    // image() decodes once and keeps the picture in its place.
    const MenuImage* kept = &s.image(0);
    CHECK(kept->width == 4 && kept->height == 4 && kept->rgba == std::vector<u32>(16, 0xFF0000FFu));
    CHECK(&s.image(0) == kept && s.decode_image(0).rgba == kept->rgba && s.image(2).rgba.empty() && s.image(2).rgba.empty());
    CHECK(s.images_decoded() == 5);
    CHECK(s.image_failures() == 1);
}

// A scene loaded again in the same place in memory (a menu's member) shows its own pictures.
TEST(menu_pictures_of_a_reloaded_scene) {
    SoftwareTarget t;
    CHECK(t.r != nullptr);
    if (!t.r) return;
    MenuRenderer mr(t.r);
    MenuScene s = picture_scene();
    for (u32 color : {0x800000FFu, 0x80FF0000u}) {
        s = picture_scene(color);
        mr.set_scene(&s);
        mr.draw(0, SceneOptions{}, RenderOptions{}, SDL_FRect{0, 0, 64, 44});
        CHECK(target_pixel(t.r, 10, 20) == (color | 0xFF000000u));
    }
}

// The pictures come from the texture pack a scene was loaded with, whatever pack is set when they are drawn.
TEST(menu_pictures_keep_their_pack) {
    struct NoPack {
        ~NoPack() { texture_pack::set_pack(nullptr); }
    } after;
    const auto file = test::temp_dir("menu-pictures-pack") / "blue.png";
    CHECK(write_host_file(file.string(), encode_png(8, 8, std::vector<u32>(64, 0xFFFF0000u))));
    const u64 key = texture_pack::keys_of_set(solid_picture(0x800000FF)).at(0);
    auto pack = std::make_shared<texture_pack::Pack>();
    CHECK(pack->add_file(key, file.string()));
    const MenuScene before = picture_scene();
    texture_pack::set_pack(pack);
    const MenuScene with = picture_scene();
    CHECK(before.decode_image(0).width == 4);
    const std::shared_ptr<const texture_pack::Image> held = pack->find(key);
    CHECK(held && pack->find(key) == held);
    texture_pack::set_pack(nullptr);
    CHECK(pack->find(key) != held); // the replaced pack let go of its pictures, and reads them again
    CHECK(with.decode_image(0).rgba == std::vector<u32>(64, 0xFFFF0000u));
    CHECK(with.decode_image(1).rgba == std::vector<u32>(16, 0xFF00FF00u));
    CHECK(before.decode_image(0).width == 4);
}

// Every page of the biggest layouts drawn from pictures decoded as they are needed, and from the same
// pictures all decoded beforehand.
TEST(menu_pictures_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Volume& vol = disc->volume();
    const auto each_element = [](Page& p, const std::function<void(Element&)>& f) {
        auto one = [&](Element& e) {
            f(e);
            for (Element& a : e.alt) f(a);
        };
        for (Element& e : p.items) one(e);
        for (Layer& l : p.layers) {
            for (Element& e : l.elements) one(e);
            for (Element& e : l.widgets) one(e);
        }
    };
    size_t files = 0;
    for (const char* name : {"arcade1", "gt_mode2", "gt_mode3", "pause1", "result1"}) {
        const Volume::Entry* entry = nullptr;
        for (int l = 0; !entry && kMenuLanguages[l]; ++l) entry = vol.find(std::string("menu/") + kMenuLanguages[l] + "/" + name + ".pmb");
        CHECK(entry != nullptr);
        if (!entry) continue;
        ++files;
        const Bytes data = vol.read(*entry);
        const MenuScene drawn = MenuScene::load(data, name);
        MenuScene whole = MenuScene::load(data, name);
        const size_t n = whole.image_count();
        for (size_t i = 0; i < n; ++i) {
            const Bytes tex = whole.file().image_data(data, i);
            const Tex1 set = Tex1::parse(tex);
            GsMemory gs;
            set.upload(tex, gs);
            Tex1::Image img = set.decode(gs, 0);
            const MenuImage mine = drawn.decode_image(i);
            CHECK(mine.width == img.width && mine.height == img.height && mine.rgba == img.rgba);
            whole.add_image({img.width, img.height, std::move(img.rgba)});
        }
        std::set<u32> used;
        for (Page& p : whole.mutable_file().pages)
            each_element(p, [&](Element& e) {
                if (!e.image || e.image->image >= n) return;
                used.insert(e.image->image);
                e.image->image += u32(n);
            });
        RenderOptions ro;
        ro.text = false;
        SoftwareTarget t;
        if (!t.r) return;
        {
            MenuRenderer mr(t.r);
            mr.set_scene(&drawn);
            const size_t start = drawn.images_decoded();
            for (int round = 0; round < 2; ++round)
                for (int p = 0; p < int(drawn.file().pages.size()); ++p) {
                    SceneOptions all;
                    all.layer_visible.assign(drawn.file().pages[size_t(p)].layers.size(), 1);
                    mr.draw(p, all, ro, SDL_FRect{0, 0, 64, 44});
                }
            CHECK(drawn.images_decoded() > start && drawn.images_decoded() - start <= used.size());
        }
        for (int p = 0; p < int(drawn.file().pages.size()); ++p) {
            SceneOptions all;
            all.layer_visible.assign(drawn.file().pages[size_t(p)].layers.size(), 1);
            CHECK(render_page_rgba(drawn, p, SceneOptions{}, ro, 320, 224) == render_page_rgba(whole, p, SceneOptions{}, ro, 320, 224));
            CHECK(render_page_rgba(drawn, p, all, ro, 320, 224) == render_page_rgba(whole, p, all, ro, 320, 224));
        }
        CHECK(whole.images_decoded() == 0);
    }
    CHECK(files == 5);
}

TEST(menu_disc_files) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Volume& vol = disc->volume();
    int pmb = 0, pmb_ok = 0, mbl = 0, mbl_ok = 0, imgs = 0, imgs_ok = 0;
    for (const auto& e : vol.entries()) {
        auto ends = [&](const char* s) {
            size_t n = std::strlen(s);
            return e.path.size() > n && e.path.compare(e.path.size() - n, n, s) == 0;
        };
        try {
            if (ends(".pmb")) {
                ++pmb;
                Bytes d = vol.read(e);
                if (d.empty() || PmbFile::is_pmb(d)) {
                    if (!d.empty()) PmbFile::parse(d);
                    ++pmb_ok;
                }
            } else if (ends(".mbl")) {
                ++mbl;
                MblFile::parse(vol.read(e));
                ++mbl_ok;
            } else if (ends(".imgs")) {
                ++imgs;
                Imgs::parse(vol.read(e));
                ++imgs_ok;
            }
        } catch (const std::exception& ex) {
            std::printf("  %s: %s\n", e.path.c_str(), ex.what());
        }
    }
    // 3 Italian .pmb files are headerless fragments: counted in pmb, left out of pmb_ok.
    CHECK(pmb == 963);
    CHECK(pmb_ok == 960);
    CHECK(mbl == 51 && mbl_ok == 51);
    CHECK(imgs == 23 && imgs_ok == 23);

    // Spot check: the US home screen.
    Bytes d = vol.read(*vol.find("menu/US/gt_mode2.pmb"));
    MenuScene s = MenuScene::load(d, "menu/US/gt_mode2.pmb");
    int hm = s.file().find_page("hm/hm");
    CHECK(hm >= 0);
    CHECK(s.image_failures() == 0);
    if (hm >= 0) CHECK(!s.draw_list(hm, SceneOptions{}).empty());

    MblFile flow = MblFile::parse(vol.read(*vol.find("menu/option.mbl")));
    CHECK(!flow.legacy);
    CHECK(flow.find_page("ghost/ghost") >= 0);
}

namespace {

bool close_rgb(u32 a, u32 b, int tolerance) {
    for (int shift = 0; shift < 24; shift += 8)
        if (std::abs(int(a >> shift & 255) - int(b >> shift & 255)) > tolerance) return false;
    return true;
}

void fill(SDL_Renderer* r, SDL_BlendMode mode, const SDL_FRect& box, u8 cr, u8 cg, u8 cb, u8 ca) {
    SDL_SetRenderDrawBlendMode(r, mode);
    SDL_SetRenderDrawColor(r, cr, cg, cb, ca);
    SDL_RenderFillRect(r, &box);
}

// The art before the model, the model's stand-in, the art after it (elements blend or add).
void art_before(SDL_Renderer* r) {
    SDL_SetRenderDrawColor(r, 30, 60, 90, 255);
    SDL_RenderClear(r);
    fill(r, SDL_BLENDMODE_BLEND, {200, 0, 200, 448}, 200, 40, 40, 128);
}
void art_after(SDL_Renderer* r) {
    fill(r, SDL_BLENDMODE_BLEND, {0, 100, 640, 100}, 20, 200, 60, 96);
    fill(r, SDL_BLENDMODE_ADD, {0, 300, 640, 100}, 40, 50, 60, 128);
}

// A software renderer drawing into its own w x h surface; both destroyed with it.
struct SoftwareCanvas {
    SDL_Surface* surface;
    SDL_Renderer* renderer;
    SoftwareCanvas(int w, int h)
        : surface(SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32)), renderer(surface ? SDL_CreateSoftwareRenderer(surface) : nullptr) {}
    ~SoftwareCanvas() {
        if (renderer) SDL_DestroyRenderer(renderer);
        if (surface) SDL_DestroySurface(surface);
    }
};

} // namespace

// The page around a model: art over the larger picture comes out as on one flat 640 x 448 page.
TEST(menu_canvas_art_matches_a_flat_page) {
    const SoftwareCanvas screen(8, 8);
    SDL_Renderer* r = screen.renderer;
    CHECK(r != nullptr);
    if (!r) return;
    const auto target = [&] {
        return SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 640, 448);
    };
    SDL_Texture* flat = target();
    SDL_Texture* page = target();
    CHECK(flat && page);
    const SDL_FRect model{100, 50, 400, 300};

    SDL_SetRenderTarget(r, flat);
    art_before(r);
    fill(r, SDL_BLENDMODE_NONE, model, 250, 220, 10, 255);
    art_after(r);

    {
        MenuCanvas canvas;
        SDL_SetRenderTarget(r, page);
        canvas.begin(r, page, 1280, 896);
        CHECK(canvas.on());
        CHECK(canvas.scale_x() == 2.0f && canvas.scale_y() == 2.0f);
        art_before(r);
        canvas.model_begin(r);
        fill(r, SDL_BLENDMODE_NONE, canvas.to_picture(model), 250, 220, 10, 255);
        canvas.model_end(r);
        art_after(r);
        canvas.end(r);
        SDL_Texture* shown = canvas.shown(page);
        CHECK(shown != page);

        // Inside each overlap of art and model, away from the edges the scaling softens.
        const int spots[][2] = {{50, 20}, {50, 150}, {50, 350}, {150, 20}, {150, 150}, {150, 250}, {150, 350},
                                {300, 150}, {300, 250}, {300, 350}, {450, 20}, {450, 150}, {450, 350}, {600, 420}};
        for (const auto& [x, y] : spots) {
            SDL_SetRenderTarget(r, flat);
            const u32 want = target_pixel(r, x, y);
            SDL_SetRenderTarget(r, shown);
            CHECK(close_rgb(target_pixel(r, x * 2, y * 2), want, 2));
        }

        // No model: the page itself, as on a screen no larger than the page.
        SDL_SetRenderTarget(r, page);
        canvas.begin(r, page, 1280, 896);
        canvas.end(r);
        CHECK(canvas.shown(page) == page);
        canvas.begin(r, page, 640, 448);
        CHECK(!canvas.on());
        canvas.end(r);
        CHECK(canvas.shown(page) == page);
    }
    SDL_DestroyTexture(flat);
    SDL_DestroyTexture(page);
}

// GT3's Blur2D (menus §5, §9.2): what the page holds so far, a model included, becomes the mean of 8
// shifted copies of itself; the art drawn after it stays sharp.
TEST(menu_canvas_blur) {
    const SoftwareCanvas screen(8, 8);
    SDL_Renderer* r = screen.renderer;
    CHECK(r != nullptr);
    if (!r) return;
    SDL_Texture* page = SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_TARGET, 640, 448);
    CHECK(page != nullptr);
    const auto gray = [](u32 v) { return int(v & 255); };
    const auto alpha = [](u32 v) { return int(v >> 24); };
    for (const bool model : {false, true}) {
        MenuCanvas canvas;
        SDL_SetRenderTarget(r, page);
        canvas.begin(r, page, model ? 1280 : 640, model ? 896 : 448);
        CHECK(canvas.on() == model);
        const float k = model ? 2.0f : 1.0f; // picture pixels per menu pixel
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        // The top left quarter white: page art, or the model's stand-in in the larger picture.
        if (model) {
            canvas.model_begin(r);
            fill(r, SDL_BLENDMODE_NONE, canvas.to_picture({0, 0, 320, 224}), 255, 255, 255, 255);
            canvas.model_end(r);
        } else {
            fill(r, SDL_BLENDMODE_NONE, {0, 0, 320, 224}, 255, 255, 255, 255);
        }
        canvas.blur(r, 2.0f);
        fill(r, SDL_BLENDMODE_BLEND, {500, 100, 20, 20}, 255, 0, 0, 255); // after the blur: sharp
        canvas.end(r);
        SDL_Texture* shown = canvas.shown(page);
        CHECK((shown != page) == model);
        SDL_SetRenderTarget(r, shown);
        const auto at = [&](float x, float y) { return target_pixel(r, int(x * k), int(y * k)); };
        // Away from the edges: as it was, opaque.
        CHECK(gray(at(100, 100)) == 255 && alpha(at(100, 100)) == 255);
        CHECK(gray(at(400, 300)) == 0 && alpha(at(400, 300)) == 255);
        // At the right edge: part of the copies brought white over, part black (offsets up to 1.75
        // menu pixels across at radius 2).
        const int edge = gray(at(320, 100)), before = gray(at(319, 100));
        CHECK(edge > 20 && edge < 235 && before > edge && before < 255);
        CHECK(alpha(at(320, 100)) == 255);
        CHECK(gray(at(323, 100)) == 0);
        // Down, twice as far (the original's 640 x 224 frame drawn at 448 lines: up to 3.5 menu pixels).
        CHECK(gray(at(100, 226)) > 20 && gray(at(100, 226)) < 235);
        CHECK(gray(at(100, 231)) == 0);
        // The art after it: red, and its edge as sharp as the page's scaling leaves it.
        CHECK(close_rgb(at(510, 110), 0xFF0000FFu, 2));
        CHECK(gray(at(495, 110)) == 0);
    }
    // Over the larger picture the blur works at half its size and fades in over its first steps: at a
    // small radius a model's line one picture pixel wide keeps most of its brightness (the half-size
    // result alone would halve it).
    {
        MenuCanvas canvas;
        SDL_SetRenderTarget(r, page);
        canvas.begin(r, page, 1280, 896);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        canvas.model_begin(r);
        fill(r, SDL_BLENDMODE_NONE, {201, 0, 1, 896}, 255, 255, 255, 255);
        canvas.model_end(r);
        canvas.blur(r, 0.1f);
        canvas.end(r);
        SDL_SetRenderTarget(r, canvas.shown(page));
        CHECK(gray(target_pixel(r, 201, 400)) > 200);
    }
    // A picture four times the page's size (a 4K screen's): the 8 copies would sit 4 pixels apart down,
    // a blurred edge going from white to black in 8 steps of 32 with flat rows between. Filled, it
    // falls a little on every row.
    {
        MenuCanvas canvas;
        SDL_SetRenderTarget(r, page);
        canvas.begin(r, page, 2560, 1792);
        SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
        SDL_RenderClear(r);
        canvas.model_begin(r);
        fill(r, SDL_BLENDMODE_NONE, {0, 0, 2560, 896}, 255, 255, 255, 255);
        canvas.model_end(r);
        canvas.blur(r, 2.0f);
        canvas.end(r);
        SDL_SetRenderTarget(r, canvas.shown(page));
        int largest_step = 0, flat_rows = 0;
        for (int y = 880; y < 912; ++y) {
            const int a = gray(target_pixel(r, 1000, y)), b = gray(target_pixel(r, 1000, y + 1));
            largest_step = std::max(largest_step, a - b);
            if (a == b && a > 8 && a < 247) ++flat_rows;
            CHECK(b <= a);
        }
        CHECK(largest_step <= 20);
        CHECK(flat_rows <= 2);
    }
    SDL_DestroyTexture(page);
}

// menus §5.7: a menu item's left / right aligned text sits half its font's size (the font's
// byte 0x0C) in from its box: 9.5 units for sw_12 (size 19), 14 for sw_20 (size 28); centred
// text does not move. Drawn at 2 pixels a unit.
TEST(menu_text_item_inset_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    const SoftwareCanvas screen(400, 80);
    SDL_Renderer* r = screen.renderer;
    const SDL_Surface* surface = screen.surface;
    CHECK(r != nullptr);
    if (!r) return;
    {
        text::GameFonts fonts;
        CHECK(fonts.load(vfs, r));
        const TextDrawer draw = make_game_font_drawer(fonts);
        // The lit columns of "457 HP" in a box 20 .. 180 units across.
        auto columns = [&](const char* font, u16 align, bool inset) {
            TextStyle st;
            st.align = align;
            st.font = font;
            st.text = "457 HP";
            TextDrawRequest req;
            req.style = &st;
            req.box = {40, 20, 320, 40};
            req.scale_x = req.scale_y = 2;
            req.color = {1, 1, 1, 1};
            req.font_inset = inset;
            SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
            SDL_RenderClear(r);
            draw(r, req);
            SDL_FlushRenderer(r);
            int lo = surface->w, hi = -1;
            for (int y = 0; y < surface->h; ++y)
                for (int x = 0; x < surface->w; ++x) {
                    const auto* p = static_cast<const u8*>(surface->pixels) + y * surface->pitch + x * 4;
                    if (p[0] | p[1] | p[2]) lo = std::min(lo, x), hi = std::max(hi, x);
                }
            return std::pair<int, int>{lo, hi};
        };
        std::pair<int, int> a = columns("sw_12#1", 3, false), b = columns("sw_12#1", 3, true);
        CHECK(a.second > a.first && b.first - a.first == 19 && b.second - a.second == 19);
        a = columns("sw_20#1", 5, false), b = columns("sw_20#1", 5, true);
        CHECK(a.second > a.first && a.first - b.first == 28 && a.second - b.second == 28);
        CHECK(columns("sw_12#1", 4, false) == columns("sw_12#1", 4, true));
    }
}

// Issue 849: on a 16:10 screen the pause window's 4:3 frame meets the dims beside it at a fractional
// pixel; each column must be dimmed once, by the window's whole-pixel clip or by a side dim. Disc-free.
TEST(menu_dims_beside_a_page_meet_its_clip) {
    // In pixels: a fill covers the columns whose centres it holds; the clip is SDL's floor / ceil of
    // the clip rect times the scale (UpdatePixelClipRect).
    auto cover = [](float x0, float x1, std::vector<int>& hits) {
        for (int i = 0; i < int(hits.size()); ++i)
            if (i + 0.5f >= x0 && i + 0.5f < x1) ++hits[size_t(i)];
    };
    const struct {
        int pw, ph; // the window's pixels
        float ui_h; // the layout's height (360, or the window's own)
    } screens[] = {{1280, 800, 360}, {1920, 1200, 360}, {2560, 1600, 360}, {1280, 720, 360},
                   {2340, 1080, 360}, {1280, 800, 800}, {1366, 768, 360}, {2880, 1800, 360}};
    for (const auto& sc : screens) {
        const float s = float(sc.ph) / sc.ui_h;
        const float W = float(sc.pw) / s, H = sc.ui_h;
        const SDL_FRect dst{(W - H * 4 / 3) / 2, 0, H * 4 / 3, H}; // Ui::picture43
        const SDL_Rect clip = destination_clip(dst);
        const BesideClip side = beside_clip(dst, s);
        std::vector<int> hits(size_t(sc.pw), 0);
        if (side.left > 0) cover(0, side.left * s, hits);
        const float c0 = std::floor(float(clip.x) * s);
        cover(c0, c0 + std::ceil(float(clip.w) * s), hits); // the window's own dim (bg1, wider than the frame)
        if (side.right < W) cover(side.right * s, W * s, hits);
        CHECK(std::all_of(hits.begin(), hits.end(), [](int n) { return n == 1; }));
    }
    // 1280 x 800 (the report): the layout 576 x 360, the frame at 48; the clip from pixel 106 (106.67
    // scaled), so the left dim stops there (it ran to 106.67, dimming column 106 twice).
    const float s = 800 / 360.0f;
    const SDL_FRect deck{48, 0, 480, 360};
    CHECK(std::fabs(beside_clip(deck, s).left * s - 106) < 1e-3f);
    CHECK(std::fabs(beside_clip(deck, s).right * s - 1173) < 1e-3f);
}
