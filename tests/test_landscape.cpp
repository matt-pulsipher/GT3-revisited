// Revisited menus: exercise the pointer and pad paths without a disc, window or GPU.
#include "test_framework.h"

#include "app/button_prompts.h"
#include "app/launcher.h"
#include "app/menu_table.h"
#include "app/menu_drive.h"
#include "app/replay_timeline.h"
#include "app/shop_labels.h"
#include "app/shader_wait.h"
#include "app/video_export.h"
#include "app/vehicle_catalog.h"
#include "base/config.h"
#include "input/input_manager.h"

#include <SDL3/SDL_init.h>
#include <SDL3/SDL_joystick.h>

using namespace gt3r;

namespace {
using K = MenuAction::Kind;

SDL_Event finger(Uint32 type, float x, float y, SDL_FingerID id = 0) {
    SDL_Event e{};
    e.type = type;
    e.tfinger.touchID = 7;
    e.tfinger.fingerID = id;
    e.tfinger.x = x;
    e.tfinger.y = y;
    return e;
}

MenuInput press(PadButton button) {
    PadState p;
    p.buttons = u16(1u << unsigned(button));
    p.connected = true;
    MenuInput m;
    m.update(p, 1.0 / 60);
    return m;
}
} // namespace

TEST(landscape_gt3_shop_labels_and_tire_dimensions) {
    using data::TableId;
    CHECK(tuning::part_name(TableId::PortPolish, 1).first == "Port polishing");
    CHECK(tuning::part_name(TableId::Muffler, 2).second == "Semi-racing");
    CHECK(tuning::part_name(TableId::Lsd, 3).second == "1.5-way");
    CHECK(tuning::part_name(TableId::NaTune, 9).second == "Stage 9");
    data::Tire tire{};
    tire.compound[0] = "normal";
    tire.size = "sz050";
    const u8 record[11] = {0,0,0,0,0,0,0,0,17,9,45};
    ByteSpan size(record);
    CHECK(tuning::tire_name(tire, &size) == "Normal  225/45 R17");
    CHECK(tuning::tire_name(tire, nullptr) == "Normal  sz050");
}

TEST(landscape_section_keyboard_focus) {
    MenuSections sections;
    MenuInput menu;
    auto key = [&](SDL_Scancode code, PadButton mapped, bool nested = false, SDL_Keymod mod = 0) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = code;
        e.key.mod = mod;
        const int step = sections.key_event(e, menu, nested);
        PadState p;
        p.buttons = u16(1u << unsigned(mapped));
        menu.update(p, 1.0 / 60);
        const bool press = menu.pressed(mapped);
        menu.update(p, 0.5);
        CHECK(!menu.pressed(mapped)); // a held Right cannot change the option on entry
        menu.update({}, 1.0 / 60);
        return std::pair{step, press};
    };
    CHECK(key(SDL_SCANCODE_ESCAPE, PadButton::Triangle, true).second);
    CHECK(!sections.focused);
    CHECK(!key(SDL_SCANCODE_ESCAPE, PadButton::Triangle).second);
    CHECK(sections.focused);
    CHECK(key(SDL_SCANCODE_TAB, PadButton::Select) == std::make_pair(1, false));
    CHECK(key(SDL_SCANCODE_TAB, PadButton::Select, false, SDL_KMOD_SHIFT) == std::make_pair(-1, false));
    CHECK(sections.focused);
    CHECK(!key(SDL_SCANCODE_RIGHT, PadButton::Right).second);
    CHECK(!sections.focused);
    CHECK(key(SDL_SCANCODE_TAB, PadButton::Select, true) == std::make_pair(1, false));
    CHECK(!sections.focused);
    CHECK(!key(SDL_SCANCODE_ESCAPE, PadButton::Triangle).second);
    CHECK(key(SDL_SCANCODE_ESCAPE, PadButton::Triangle).second);
    sections.reset();
    CHECK(!sections.focused);
    CHECK(key(SDL_SCANCODE_AC_BACK, PadButton::Triangle).second);
    CHECK(!sections.focused);
}

TEST(landscape_interrupted_contacts) {
    for (Uint32 event : {SDL_EVENT_FINGER_CANCELED, SDL_EVENT_WINDOW_FOCUS_LOST, SDL_EVENT_WILL_ENTER_BACKGROUND,
                         SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED, SDL_EVENT_WINDOW_SAFE_AREA_CHANGED}) {
        PointerInput p;
        p.event(finger(SDL_EVENT_FINGER_DOWN, 40, 40), true);
        p.event(finger(event, 40, 40), true);
        p.event(finger(SDL_EVENT_FINGER_UP, 40, 40), true);
        const auto actions = p.take();
        CHECK(actions.size() == 2);
        if (actions.size() != 2) continue;
        CHECK(actions.front().kind == K::Press);
        CHECK(actions.back().kind == K::DragEnd && actions.back().canceled && actions.back().finger);
    }
    PointerInput pointer;
    pointer.event(finger(SDL_EVENT_FINGER_DOWN, 40, 40));
    pointer.event(finger(SDL_EVENT_FINGER_UP, 40, 120)); // no motion event
    const auto end = pointer.take();
    CHECK(end.size() == 1 && end[0].kind == K::DragEnd);
    pointer.event(finger(SDL_EVENT_FINGER_DOWN, 40, 40));
    pointer.clear(); // a different screen now owns the input
    pointer.event(finger(SDL_EVENT_FINGER_UP, 40, 40));
    CHECK(pointer.take().empty());
}

TEST(landscape_input_density_waits_for_release) {
    MenuDevices devices;
    CHECK(devices.current(false, false) == MenuDevice::Keyboard);
    CHECK(devices.current(true, false) == MenuDevice::Touch);
    CHECK(devices.current(true, true) == MenuDevice::Controller);
    devices.event(finger(SDL_EVENT_FINGER_DOWN, 20, 30));
    devices.event(finger(SDL_EVENT_FINGER_DOWN, 60, 30, 1));
    devices.event(finger(SDL_EVENT_FINGER_UP, 60, 30, 1));
    CHECK(devices.current(true, true) == MenuDevice::Controller);
    devices.event(finger(SDL_EVENT_FINGER_UP, 20, 30));
    CHECK(devices.current(true, true) == MenuDevice::Touch);
    SDL_Event e{};
    for (auto code : {SDL_SCANCODE_VOLUMEUP, SDL_SCANCODE_AC_BACK, SDL_SCANCODE_MEDIA_PLAY}) {
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = code;
        devices.event(e);
        CHECK(devices.current(true, true) == MenuDevice::Touch);
    }
    e = {};
    e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    e.gaxis.value = 1200;
    devices.event(e);
    CHECK(devices.current(true, true) == MenuDevice::Touch);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.which = SDL_TOUCH_MOUSEID;
    devices.event(e);
    CHECK(devices.current(true, true) == MenuDevice::Touch);
    e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    devices.event(e);
    CHECK(devices.current(true, true) == MenuDevice::Controller);
    e = {};
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.scancode = SDL_SCANCODE_RETURN;
    devices.event(e);
    CHECK(devices.current(true, true) == MenuDevice::Keyboard);
}

TEST(photo_keyboard_input_and_prompts) {
    InputManager input;
    input.load(IniDocument::parse("[player1]\ncontroller = keyboard\n"));
    auto press = [&](SDL_Scancode code) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = code;
        input.handle_event(e);
        input.update(0.25);
    };
    input.set_photo_mode(true);
    press(SDL_SCANCODE_W);
    CHECK(input.pad(0).axis(PadAxis::LY) == 0);
    CHECK(!input.menu_pad().down(PadButton::Cross));
    CHECK(input.race_pad(0).down(PadButton::Cross));
    press(SDL_SCANCODE_S);
    CHECK(input.pad(0).axis(PadAxis::LY) == 255);
    CHECK(!input.menu_pad().down(PadButton::Square));
    press(SDL_SCANCODE_V);
    CHECK(input.pad(0).down(PadButton::Square));
    const auto hints = button_prompts(input, false, false);
    CHECK(hints.text[size_t(Prompt::LStick)] == key_glyph(SDL_SCANCODE_W) + key_glyph(SDL_SCANCODE_A) +
                                                key_glyph(SDL_SCANCODE_S) + key_glyph(SDL_SCANCODE_D));
    CHECK(hints.text[size_t(Prompt::Square)] == key_glyph(SDL_SCANCODE_V));
    input.set_photo_mode(false);
    press(SDL_SCANCODE_W);
    CHECK(input.pad(0).down(PadButton::Cross));
    CHECK(input.pad(0).axis(PadAxis::LY) == 128);
}

TEST(landscape_mixed_devices_use_the_active_legend) {
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) SKIP("no SDL gamepad subsystem");
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.name = "Menu test pad";
    desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    const auto id = SDL_AttachVirtualJoystick(&desc);
    CHECK(id != 0);
    {
        InputManager input;
        input.load(IniDocument::parse("[player1]\ncontroller = Menu test pad\nkeyboard = on\n"));
        SDL_UpdateJoysticks();
        for (SDL_Event e; SDL_PollEvent(&e);) input.handle_event(e);
        input.update(1.0 / 60);
        CHECK(input.kind(0) == DeviceKind::Pad);
        MenuDevices devices;
        const auto legend = [&] {
            return button_prompts(input, false, true, devices.current(true, true)).keyboard;
        };
        CHECK(!legend());
        SDL_Event e{};
        e.type = SDL_EVENT_MOUSE_WHEEL;
        e.wheel.y = 1;
        devices.event(e);
        CHECK(legend());
        devices.event(finger(SDL_EVENT_FINGER_DOWN, 20, 30));
        CHECK(legend());
        devices.event(finger(SDL_EVENT_FINGER_UP, 20, 30));
        CHECK(!legend());
        e = {};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = SDL_SCANCODE_RETURN;
        input.handle_event(e);
        devices.event(e);
        CHECK(legend());
        e = {};
        e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
        devices.event(e);
        CHECK(!legend());
        // Buttons in the original game still use the previous automatic rules.
        CHECK(button_prompts(input, false, true).keyboard);
        CHECK(!button_prompts(input, true, true).keyboard);
    }
    if (id) SDL_DetachVirtualJoystick(id);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
}

TEST(landscape_drag_owns_first_pane_and_tap_stops_fling) {
    MenuScroll left, right;
    left.layout({0, 0, 220, 200}, 1900, 46);
    right.layout({220, 0, 320, 200}, 1000, 20);
    const MenuAction swipe[] = {{K::Press, 20, 140, 20, 140, 0, true},
                                {K::Drag, 260, 50, 20, 140, 0, true},
                                {K::DragEnd, 260, 50, 20, 140, 0, true}};
    for (const auto& a : swipe) {
        left.input(a);
        right.input(a);
    }
    CHECK(left.offset() == 90 && right.offset() == 0);
    left.tick(1.0 / 60);
    const float coast = left.offset();
    CHECK(coast > 90);
    CHECK(left.input({K::Press, 20, 100}));
    CHECK(left.input({K::Click, 20, 100}));
    left.tick(.04);
    CHECK(left.offset() == coast);
    CHECK(!left.input({K::Press, 20, 100}));
    CHECK(!left.input({K::Click, 20, 100}));
    CHECK(left.at(3, 200) == -1 && left.at(220, 80) == -1);
    left.show_row(1);
    CHECK(left.offset() == 46);
    left.layout({0, 0, 220, 200}, 1900, 29);
    CHECK(left.offset() == 29);
    left.input(swipe[1]);
    auto cancel = swipe[2];
    cancel.canceled = true;
    left.input(cancel);
    const float stopped = left.offset();
    left.tick(.06);
    CHECK(left.offset() == stopped);
}

TEST(landscape_swipe_between_frames_and_release_speed) {
    // A fast phone swipe can be delivered in one render frame, with only the
    // release carrying the final coordinates. It must not choose a row.
    MenuScroll scroll;
    scroll.layout({0, 0, 200, 240}, 1600, 46);
    PointerInput pointer;
    const auto send = [&](Uint32 type, float y, u64 ms) {
        auto e = finger(type, 60, y);
        e.common.timestamp = ms * 1000000;
        pointer.event(e, true);
    };
    for (bool intermediate : {false, true}) {
        scroll.jump(0);
        send(SDL_EVENT_FINGER_DOWN, 200, 100);
        if (intermediate) send(SDL_EVENT_FINGER_MOTION, 160, 140);
        send(SDL_EVENT_FINGER_UP, 80, 220);
        for (const auto& a : pointer.take()) {
            CHECK(a.kind != K::Click);
            scroll.input(a);
        }
        CHECK(scroll.offset() == 120);
        scroll.tick(.05);
        CHECK(scroll.offset() > 160 && scroll.offset() < 167); // 1000 units/s, with friction
        const float stopped = scroll.offset();
        send(SDL_EVENT_FINGER_DOWN, 40, 275);
        send(SDL_EVENT_FINGER_UP, 40, 295);
        for (const auto& a : pointer.take()) CHECK(scroll.input(a));
        scroll.tick(.04);
        CHECK(scroll.offset() == stopped);
    }
    // A long hold before release stops the motion, even in a single frame.
    scroll.jump(0);
    send(SDL_EVENT_FINGER_DOWN, 200, 600);
    send(SDL_EVENT_FINGER_MOTION, 80, 660);
    send(SDL_EVENT_FINGER_UP, 80, 910);
    for (const auto& a : pointer.take()) scroll.input(a);
    scroll.tick(.06);
    CHECK(scroll.offset() == 120);
}

TEST(landscape_slider_and_scroll_have_distinct_gestures) {
    MenuFields fields;
    MenuScroll list;
    list.layout({0, 20, 300, 190}, 2000, 46);
    fields.places.push_back({{0, 70, 300, 46}, {}, {}, {100, 70, 120, 46}, {}, {}, 4});
    const auto send = [&](K k, float x, float y) { return fields.input({k, x, y, 130, 90, 0, true}, list); };
    using Hit = MenuFields::Kind;
    CHECK(send(K::Press, 130, 90).kind == Hit::None);
    CHECK(send(K::Drag, 135, 72).kind == Hit::None);
    CHECK(list.offset() == 18);
    CHECK(send(K::Drag, 242, 84).kind == Hit::None); // still scrolling
    CHECK(send(K::DragEnd, 242, 84).kind == Hit::None);
    list.jump(0);
    CHECK(send(K::Press, 130, 90).kind == Hit::None);
    const auto middle = send(K::Drag, 160, 88);
    CHECK(middle.kind == Hit::Slide && middle.row == 4 && middle.fraction == .5f);
    CHECK(send(K::Drag, 260, 10).fraction == 1);
    CHECK(send(K::Drag, 20, 180).fraction == 0);
    CHECK(list.offset() == 0);
    CHECK(send(K::DragEnd, 20, 180).kind == Hit::None);
    send(K::Press, 130, 90);
    CHECK(send(K::Click, 130, 90).fraction == .25f);
    // Vertical intent still owns a gesture when there is nothing to scroll.
    list.layout({0, 20, 300, 190}, 100, 46);
    send(K::Press, 130, 90);
    CHECK(send(K::Drag, 135, 72).kind == Hit::None);
    list.layout({0, 20, 300, 190}, 100, 46);
    CHECK(send(K::Drag, 242, 84).kind == Hit::None);
    CHECK(send(K::DragEnd, 242, 84).kind == Hit::None);
}

TEST(landscape_catalog_selection_survives_sort_filter_and_page_change) {
    VehicleCatalog cars;
    using Sort = VehicleCatalog::Sort;
    using Tab = VehicleCatalog::Tab;
    using Result = VehicleCatalog::Result;
    cars.load({{82, "Test", "Sport", 1999, 255, 1240, 25000, {}},
               {90, "Test", "Tourer", 1999, 256, 1220, 34000, {}},
               {42, "Example", "Roadster", 2004, 155, 920, 28500, {}}},
              VehicleCatalog::Edition::Cars, "hp");
    CHECK(cars.source() == 42);
    const auto key = [&](PadButton b) { return cars.update(nullptr, press(b), {}, 1.0 / 60); };
    key(PadButton::Down);
    CHECK(cars.source() == 82);
    key(PadButton::Right);
    CHECK(cars.tab() == Tab::Power);
    cars.sort(Sort::Price, true);
    CHECK(cars.source() == 82);
    cars.filter("test");
    CHECK(cars.count() == 2 && cars.source() == 82);
    cars.filter("No matches");
    CHECK(!cars.source() && cars.count() == 0);
    cars.filter("");
    CHECK(cars.source() == 82);
    key(PadButton::R1);
    CHECK(cars.source() == 90 && cars.tab() == Tab::Power);
    key(PadButton::Cross);
    CHECK(key(PadButton::Triangle) == Result::None);
    CHECK(key(PadButton::Triangle) == Result::Back);
    VehicleCatalog bikes;
    bikes.load({{8, "Example", "Bike", 2005, 35, 137, 0, {}}}, VehicleCatalog::Edition::Bikes, "PS");
    CHECK(bikes.update(nullptr, press(PadButton::Start), {}, 0) == Result::Ride);
}

TEST(landscape_launcher_columns_and_stable_keys) {
    Launcher menu;
    menu.items = {{100, "Play", "", MenuIcon::Play}, {110, "Race", "", MenuIcon::Flag},
                  {120, "Settings", "", MenuIcon::Settings, 1}, {130, "Controls", "", MenuIcon::Controls, 1}};
    const auto key = [&](PadButton b) { return menu.update(press(b), {}, 0); };
    CHECK(key(PadButton::Cross) == 100);
    key(PadButton::Right);
    CHECK(key(PadButton::Cross) == 120);
    key(PadButton::Down);
    menu.items.insert(menu.items.begin() + 1, {105, "Resume", "", MenuIcon::Resume});
    CHECK(key(PadButton::Cross) == 130);
}

TEST(landscape_delete_requires_a_separate_confirmation) {
    ResumeMenu menu;
    using Result = ResumeMenu::Result;
    const auto key = [&](PadButton b) { return menu.update(press(b), {}, 0); };
    menu.assign({{11, "A", "", ""}, {12, "B", "", ""}});
    key(PadButton::Right);
    CHECK(key(PadButton::Cross) == Result::Wait);
    CHECK(key(PadButton::Cross) == Result::Wait); // default is Cancel
    CHECK(key(PadButton::Cross) == Result::Resume);
    key(PadButton::Right);
    key(PadButton::Cross);
    key(PadButton::Right);
    menu.assign({{12, "B", "", ""}, {11, "A", "", ""}});
    CHECK(menu.index() == 1 && key(PadButton::Cross) == Result::Resume);
    key(PadButton::Right);
    key(PadButton::Cross);
    key(PadButton::Right);
    CHECK(key(PadButton::Cross) == Result::Remove);
    menu.assign({{4, "Older", "", "Requires an earlier build"}});
    CHECK(key(PadButton::Cross) == Result::Wait);
}

namespace {
struct LandscapeCanvas {
    SDL_Surface* surface = SDL_CreateSurface(800, 360, SDL_PIXELFORMAT_RGBA32);
    SDL_Renderer* renderer = surface ? SDL_CreateSoftwareRenderer(surface) : nullptr;
    ~LandscapeCanvas() {
        if (renderer) SDL_DestroyRenderer(renderer);
        if (surface) SDL_DestroySurface(surface);
    }
};

// `n` example cars: Roadster 100, 101, ...
std::vector<VehicleRecord> roadsters(size_t n) {
    std::vector<VehicleRecord> cars;
    for (size_t i = 0; i < n; ++i)
        cars.push_back({i, "Example", "Roadster " + std::to_string(100 + i), 2000, 120, 1000, 0, {}});
    return cars;
}
} // namespace

TEST(landscape_press_in_a_split_table) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (canvas.renderer) {
        Ui ui(canvas.renderer);
        ui.set_layout(800, 360, {15, 5, 760, 340}, true);
        MenuTable table;
        const auto draw = [&] {
            int pressed = -1;
            table.draw(ui, {400, 40, 350, 180}, 8, -1, false, [](int i) { return i ? 46.0f : 74.0f; },
                [&](int i, UiRect r, bool, bool held) {
                    if (!i) r.y += 28, r.h -= 28; // Race rules heading
                    if (held) pressed = i;
                    table.add({r, {}, {}, {}, {}, {}, i + 2});
                });
            return pressed;
        };
        CHECK(draw() == -1);
        table.input({K::Press, 420, 90});
        CHECK(draw() == 0); // Course, not Ghost cars
        const auto hit = table.input({K::Click, 420, 90});
        CHECK(hit.kind == MenuFields::Kind::Activate && hit.row == 2);
        CHECK(draw() == -1);
        table.input({K::Press, 420, 136});
        CHECK(draw() == 1);
        table.input({K::Drag, 420, 62, 420, 136, 0, true});
        CHECK(draw() == -1);
        table.input({K::DragEnd, 420, 62, 420, 136, 0, true});
        table.input({K::Press, 420, 52});
        CHECK(draw() == -1); // this contact brakes the fling
        CHECK(table.input({K::Click, 420, 52}).kind == MenuFields::Kind::None);
        table.input({K::Press, 420, 52});
        CHECK(draw() == 1); // first visible row after scrolling
        table.cancel();
        CHECK(draw() == -1);
    }
}

TEST(landscape_benchmark_keeps_column_labels_above_the_focused_result) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (canvas.renderer) {
        Ui ui(canvas.renderer);
        for (auto device : {MenuDevice::Keyboard, MenuDevice::Controller, MenuDevice::Touch}) {
            ui.landscape_layout(800, 360, 800, 360, {0, 0, 800, 360}, device, 1);
            MenuTable table;
            auto draw = [&](int focus, float expected_header, float expected_focus) {
                int headings = 0;
                float header_y = -1, focused_y = -1;
                bool painted_row_four = false;
                table.draw(ui, {0, 32, 500, 96}, 14, focus, true, [](int) { return 24.0f; },
                           [&](int row, UiRect r, bool selected, bool) {
                               if (row == 2) ++headings, header_y = r.y;
                               if (row == 4) painted_row_four = true;
                               if (selected) focused_y = r.y;
                           }, true, {2, 9});
                CHECK(headings == (expected_header >= 0 ? 1 : 0));
                CHECK(header_y == expected_header);
                CHECK(focused_y == expected_focus);
                // A result completely behind the pinned labels must not draw or keep its help text visible.
                CHECK(painted_row_four == (focus == 4));
                CHECK(table.showing(4) == painted_row_four);
                CHECK(!table.clickable(200, 45));
            };
            draw(0, 80, 32);    // Before the comparison, the heading scrolls with the list.
            draw(7, 32, 104);   // The last visible result uses the space below the heading.
            draw(4, 32, 56);    // Moving back up keeps the focused result below it.
            draw(13, -1, 104);  // No comparison heading over the following section.
        }
    }
}

TEST(landscape_hover_preserves_focus_and_confirm_defaults_to_cancel) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (canvas.renderer) {
        Ui ui(canvas.renderer);
        ui.set_layout(800, 360, {15, 5, 760, 340}, true);
        MenuList list;
        list.focus(2);
        list.draw(ui, {45, 50, 260, 250}, 20, [](int, UiRect, bool, bool) {});
        const MenuAction hover{K::Hover, 50, 62};
        CHECK(list.update({}, std::span(&hover, 1), .02, 20) == -1);
        CHECK(list.selected == 2);
        CHECK(list.update(press(PadButton::Cross), {}, .02, 20) == 2);
        MenuConfirm question;
        question.ask("Delete?", "Setup A", "Delete");
        const MenuAction yes{K::Click, 510, 210};
        CHECK(!question.update({}, std::span(&yes, 1))); // the opening tap
        CHECK(question.active());
        question.draw(ui);
        CHECK(!question.update(press(PadButton::Cross), {}));
        CHECK(!question.active());
        question.ask("Delete?", "Setup A", "Delete");
        question.draw(ui);
        CHECK(question.update({}, std::span(&yes, 1)));
        CHECK(!question.active());
    }
}

TEST(landscape_startup_skip_requires_an_uninterrupted_tap) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    for (auto game : {MenuTitle::GT3, MenuTitle::GT4}) {
        Ui ui(canvas.renderer, game);
        ui.set_layout(800, 360, {24, 6, 752, 348}, true);
        ShaderWait wait;
        CHECK(wait.frame(true, {1, 1000}, {}, .016));
        CHECK(wait.frame(true, {10, 1000}, {}, 1.0));
        wait.render(ui);
        wait.on_event(finger(SDL_EVENT_FINGER_DOWN, 400, 230));
        wait.on_event(finger(SDL_EVENT_FINGER_MOTION, 400, 180));
        wait.on_event(finger(SDL_EVENT_FINGER_UP, 400, 230));
        CHECK(wait.frame(true, {12, 1000}, {}, .016));
        wait.on_event(finger(SDL_EVENT_FINGER_DOWN, 400, 230));
        wait.on_event(finger(SDL_EVENT_FINGER_CANCELED, 400, 230));
        CHECK(wait.frame(true, {13, 1000}, {}, .016));
        wait.on_event(finger(SDL_EVENT_FINGER_DOWN, 400, 255));
        wait.on_event(finger(SDL_EVENT_FINGER_UP, 400, 255, 2));
        CHECK(wait.frame(true, {14, 1000}, {}, .016));
        wait.on_event(finger(SDL_EVENT_FINGER_UP, 400, 255));
        CHECK(!wait.frame(true, {15, 1000}, {}, .016));
    }
}

TEST(landscape_launcher_follows_focus_when_a_phone_needs_to_scroll) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::GT3);
    Launcher menu;
    for (int i = 0; i < 7; ++i) menu.items.push_back({i, "Tool", "", MenuIcon::Tools, 1});
    ui.set_layout(928, 522, {0, 0, 928, 522}, false);
    menu.render(ui);
    for (int i = 0; i < 6; ++i) menu.update(press(PadButton::Down), {}, .016);
    menu.render(ui);
    ui.set_layout(568, 320, {30, 6, 530, 306}, true);
    menu.render(ui);
    const MenuAction tap{K::Click, 400, 294};
    CHECK(menu.update({}, std::span(&tap, 1), .016) == 6);
}

TEST(landscape_replay_tap_opens_before_seeking) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    for (auto game : {MenuTitle::GT3, MenuTitle::GT4, MenuTitle::TT}) {
        Ui ui(canvas.renderer, game);
        ui.set_layout(800, 360, {20, 6, 760, 340}, true);
        ReplayTimeline timeline;
        ReplayTimelineView view;
        view.frames = 7200;
        view.frame = 1800;
        view.paused = true;
        view.width = 225; // a short line requested by a game
        timeline.draw(ui, view);
        using Hit = ReplayTimeline::Hit;
        CHECK(ui.touch_first().size() == 1);
        CHECK(timeline.hit(400, 301) == Hit::None);
        CHECK(timeline.tap(400, 303) == Hit::Open);
        timeline.draw(ui, view);
        float at = 0;
        CHECK(timeline.tap(400, 344, &at) == Hit::Track);
        CHECK(std::fabs(at - .5f) < .01f);
        const Hit actions[]{Hit::BackJump, Hit::BackFrame, Hit::Play, Hit::FwdFrame, Hit::FwdJump, Hit::Speed};
        for (int i = 0; i < 6; ++i) {
            const float x = 255 + float(i) * 58;
            CHECK(timeline.hit(x - 21, 253) == actions[i]);
            CHECK(timeline.hit(x + 21, 295) == actions[i]);
        }
        timeline.tick(ReplayTimeline::kButtonSeconds + 1);
        timeline.draw(ui, view);
        CHECK(timeline.hit(371, 270) == Hit::None);
        ui.set_layout(800, 360, {20, 6, 760, 340}, false);
        timeline.draw(ui, view);
        CHECK(timeline.tap(400, 336) == Hit::Track); // desktop pointer seeks immediately
    }
}

TEST(landscape_drive_touch_pad_and_filtered_selection) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer);
    ui.set_layout(800, 360, {12, 6, 776, 348}, true);
    using Result = DriveLists::Result;
    DriveLists lists;
    lists.courses = {{"Coast", "a"}, {"Mountain", "b"}};
    lists.cars = {{"Roadster", "c"}, {"Tourer", "d"}, {"Special", "e"}};
    int course = 1, car = 2;
    lists.open(course, car);
    const auto input = [&](MenuInput m, std::vector<MenuAction> a = {}) {
        return lists.update(nullptr, m, a, 1.0 / 60, course, car, true);
    };
    lists.draw(ui, "", true);
    CHECK(input({}, {{K::Click, 120, 104}}) == Result::None);
    CHECK(course == 0 && car == 2);
    CHECK(input({}, {{K::Click, 510, 149}}) == Result::None);
    CHECK(course == 0 && car == 1);
    CHECK(input(press(PadButton::Down)) == Result::None);
    CHECK(car == 2);
    CHECK(input(press(PadButton::Square)) == Result::Gearbox);
    CHECK(input(press(PadButton::Circle)) == Result::Replays);
    CHECK(input(press(PadButton::L2)) == Result::None);
    SDL_Event typed{};
    typed.type = SDL_EVENT_TEXT_INPUT;
    typed.text.text = "tour";
    lists.event(typed);
    CHECK(input({}) == Result::None);
    CHECK(input(press(PadButton::Start)) == Result::None);
    lists.draw(ui, "", false);
    CHECK(input(press(PadButton::Cross)) == Result::Drive);
    CHECK(car == 1 && course == 0); // index 0 of the results maps back to car 1
    CHECK(input(press(PadButton::R2)) == Result::None);
    CHECK(input({}, {{K::Click, 733, 30}}) == Result::Drive);
    CHECK(car == 1 && course == 0);
    CHECK(input(press(PadButton::Triangle)) == Result::Back);
}

TEST(landscape_recording_setup_scroll_and_explicit_stop) {
    struct Host : VideoExportHost {
        int saves = 0;
        void notice(const std::string&) override {}
        void settings_changed(const VideoExportSettings&) override { ++saves; }
    } host;
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::GT4);
    ui.set_layout(800, 360, {0, 0, 800, 360}, true);
    VideoExportSetup setup;
    VideoExportSettings settings;
    settings.music = false;
    setup.open(settings);
    using Result = VideoExportSetup::Result;
    const auto input = [&](MenuInput m, std::vector<MenuAction> a = {}) {
        return setup.update(host, m, a, 1.0 / 60);
    };
    setup.render(host, ui, 7200, 60);
    CHECK(setup.row() == VideoExportSetup::kRecord);
    CHECK(input({}, {{K::Click, 550, 100}}) == Result::None);
    CHECK(setup.settings().fps == 60 && host.saves == 1);
    CHECK(input({}, {{K::Click, 555, 150}}) == Result::None);
    CHECK(setup.settings().height == 720);
    CHECK(input({}, {{K::Click, 610, 150}}) == Result::None);
    CHECK(setup.settings().height == 1080);
    const std::vector<MenuAction> drag{{K::Press, 300, 255}, {K::Drag, 300, 82, 300, 255}, {K::DragEnd, 300, 82, 300, 255}};
    CHECK(input({}, drag) == Result::None);
    CHECK(host.saves == 3);
    setup.render(host, ui, 7200, 60);
    CHECK(input({}, {{K::Click, 550, 279}}) == Result::None);
    CHECK(setup.row() == VideoExportSetup::kMusic && setup.settings().music);
    setup.render(host, ui, 7200, 60);
    CHECK(input({}, {{K::Click, 475, 280}}) == Result::Record);
    CHECK(input({}, {{K::Click, 250, 280}}) == Result::Back);
    setup.open(settings);
    CHECK(input(press(PadButton::Up)) == Result::None);
    CHECK(setup.row() == VideoExportSetup::kMusic);
    setup.render(host, ui, std::nullopt, 60);
    CHECK(input(press(PadButton::Circle)) == Result::Back);
    VideoExport recording;
    recording.render_panel(ui, true);
    const MenuAction label{K::Click, 340, 300}, stop{K::Click, 595, 300};
    CHECK(!recording.stop_asked({}, std::span(&label, 1)));
    CHECK(recording.stop_asked({}, std::span(&stop, 1)));
    CHECK(recording.stop_asked(press(PadButton::Circle), {}));
}

TEST(landscape_catalog_follows_selection_across_devices_and_aspect_ratios) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::GT4);
    ui.landscape_layout(2048, 1536, 2048, 1536, {113, 27, 1908, 1482}, MenuDevice::Touch, 2);
    CHECK(ui.width() == 800 && ui.height() == 600 && ui.touch());
    CHECK(ui.safe().x >= 44 && ui.safe().w >= 700);
    ui.landscape_layout(3440, 1440, 3440, 1440, {0, 0, 3440, 1440}, MenuDevice::Controller, 1);
    CHECK(ui.height() == 468 && ui.safe().x > 100 && ui.safe().w < 890);
    CHECK(ui.safe().x + ui.safe().right() == ui.width());
    CHECK(std::abs(picker_pitch(ui, menu_body(ui).h) * 14 - menu_body(ui).h) < 0.001f);
    ui.landscape_layout(1024, 768, 1024, 768, {0, 0, 1024, 768}, MenuDevice::Controller, 1);
    CHECK(ui.width() == 710 && !ui.touch());
    ui.landscape_layout(1024, 768, 1024, 768, {0, 0, 1024, 768}, MenuDevice::Keyboard, 1);
    CHECK(ui.width() == 860 && !ui.touch());

    VehicleCatalog catalog;
    catalog.load(roadsters(30), VehicleCatalog::Edition::Cars, "HP");
    ui.landscape_layout(1280, 720, 1280, 720, {0, 0, 1280, 720}, MenuDevice::Keyboard, 1);
    catalog.draw(ui, {});
    catalog.update(nullptr, press(PadButton::R1), {}, .016);
    catalog.draw(ui, {});
    CHECK(catalog.source() == 10);

    // There are only six full rows on the phone. The selected row should
    // still be at the bottom of the viewport, with a matching hit target.
    ui.landscape_layout(1600, 720, 1600, 720, {0, 0, 1600, 720}, MenuDevice::Touch, 2);
    catalog.draw(ui, {});
    catalog.update(nullptr, {}, {{K::Click, 100, 348}}, .016);
    CHECK(catalog.source() == 10);
    catalog.update(nullptr, press(PadButton::Cross), {}, .016);
    ui.landscape_layout(1136, 640, 1136, 640, {0, 0, 1136, 640}, MenuDevice::Touch, 2);
    catalog.draw(ui, {});
    CHECK(catalog.in_sheet() && catalog.source() == 10);
    ui.landscape_layout(1136, 640, 1136, 640, {0, 0, 1136, 640}, MenuDevice::Controller, 2);
    catalog.draw(ui, {});
    CHECK(!catalog.in_sheet() && catalog.source() == 10);
    catalog.update(nullptr, press(PadButton::Down), {}, .016);
    CHECK(catalog.source() == 10); // D-pad still controls details
    catalog.update(nullptr, press(PadButton::Triangle), {}, .016);
    catalog.update(nullptr, press(PadButton::Down), {}, .016);
    CHECK(catalog.source() == 11);
}

TEST(landscape_catalog_remembers_scroll_when_toggling_index) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::GT4);
    ui.set_layout(800, 360, {0, 0, 800, 360}, true);
    VehicleCatalog catalog;
    catalog.load(roadsters(100), VehicleCatalog::Edition::Cars, "HP");
    catalog.draw(ui, {});
    const auto input = [&](MenuAction a) {
        catalog.update(nullptr, {}, {a}, .016);
        catalog.draw(ui, {});
    };
    input({K::Wheel, 100, 180, 0, 0, -8});
    input({K::Click, 100, 157});
    CHECK(catalog.source() == 10);
    input({K::Click, 760, 24});
    CHECK(catalog.index());
    input({K::Click, 760, 24});
    CHECK(!catalog.index());
    input({K::Click, 100, 157});
    CHECK(catalog.source() == 10); // still under the same finger

    input({K::Wheel, 100, 180, 0, 0, -20});
    input({K::Click, 760, 24});
    CHECK(catalog.index() && catalog.source() == 10);
    input({K::Click, 100, 70});
    CHECK(catalog.source() == 28 && catalog.in_sheet());
    input({K::Click, 30, 24});
    input({K::Click, 500, 70});
    CHECK(catalog.source() == 29 && catalog.in_sheet());
}

TEST(landscape_catalog_independent_panes_and_compact_detail) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::GT4);
    ui.set_layout(800, 360, {0, 0, 800, 360}, true);
    VehicleCatalog catalog;
    VehicleSheet sheet;
    for (size_t i = 0; i < 32; ++i) sheet.row("Event " + std::to_string(i), "Eligible", VehicleSheet::Kind::Good);
    catalog.load(roadsters(32), VehicleCatalog::Edition::Cars, "HP");
    const auto input = [&](std::vector<MenuAction> pointer) {
        const auto result = catalog.update(nullptr, {}, pointer, 1.0 / 60);
        catalog.draw(ui, sheet);
        return result;
    };
    using Tab = VehicleCatalog::Tab;
    using Result = VehicleCatalog::Result;
    catalog.draw(ui, sheet);
    CHECK(input({{K::Click, 710, 160}}) == Result::None);
    CHECK(catalog.tab() == Tab::Events);
    input({{K::Wheel, 500, 250, 0, 0, -4}});
    input({{K::Click, 130, 115}});
    CHECK(catalog.source() == 1 && catalog.tab() == Tab::Events);
    input({{K::Press, 110, 300, 110, 300, 0, true}, {K::Drag, 520, 162, 110, 300, 0, true},
           {K::DragEnd, 520, 162, 110, 300, 0, true}});
    CHECK(catalog.source() == 1 && catalog.tab() == Tab::Events);
    input({{K::Press, 110, 76}, {K::Click, 110, 76}});
    CHECK(catalog.source() == 1); // first tap just stops the fling
    input({{K::Press, 110, 76}, {K::Click, 110, 76}});
    CHECK(catalog.source() && *catalog.source() >= 3);
    input({{K::Click, 760, 30}});
    CHECK(catalog.index());
    input({{K::Click, 590, 78}});
    CHECK(catalog.in_sheet());
    const auto selected = catalog.source();
    CHECK(input({{K::Click, 34, 23}}) == Result::None);
    CHECK(!catalog.in_sheet() && catalog.source() == selected);
    CHECK(catalog.tab() == Tab::Events);
    ui.set_layout(568, 320, {8, 0, 552, 318}, true);
    catalog.draw(ui, sheet);
    input({{K::Click, 225, 120}});
    CHECK(catalog.in_sheet());
    const auto before = catalog.source();
    input({{K::Click, 518, 27}});
    CHECK(before && catalog.source() == *before + 1);
    CHECK(input({{K::Click, 34, 23}}) == Result::None);
    CHECK(input({{K::Click, 34, 23}}) == Result::Back);
}

TEST(landscape_catalog_only_offers_available_finishes) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::TT);
    ui.set_layout(800, 360, {0, 0, 800, 360}, true);
    VehicleCatalog catalog;
    catalog.load({{0, "Example", "Factory", 0, 120, 160, 0, {}, true},
                  {1, "Example", "Street", 0, 90, 185, 0, {}}}, VehicleCatalog::Edition::Bikes, "HP");
    using Result = VehicleCatalog::Result;
    const auto key = [&](PadButton b) { return catalog.update(nullptr, press(b), {}, 0); };
    VehicleSheet sheet;
    sheet.heading("Engine");
    sheet.row("Rev limit", "10000 rpm");
    sheet.curve = CatalogCurve{{1000, 6000, 9500}, {8, 110, 120}, {40, 85, 72}, 10000, "HP", "ft.lb"};
    MenuScroll scroll;
    sheet.draw_facts(ui, {320, 150, 480, 295}, scroll, true);
    CHECK(scroll.limit() == 0);
    sheet.draw_facts(ui, {320, 150, 480, 140}, scroll, true);
    CHECK(scroll.limit() > 0);
    catalog.draw(ui, sheet);
    CHECK(key(PadButton::Select) == Result::None);
    CHECK(catalog.update(nullptr, {}, {{K::Click, 380, 335}}, 0) == Result::Inspect);
    CHECK(catalog.update(nullptr, {}, {{K::Click, 700, 335}}, 0) == Result::Ride);
    key(PadButton::Right);
    key(PadButton::Down);
    CHECK(catalog.source() == 0);
    key(PadButton::Left);
    key(PadButton::Down);
    CHECK(catalog.source() == 1);
    catalog.draw(ui, sheet);
    CHECK(catalog.update(nullptr, {}, {{K::Click, 380, 335}}, 0) == Result::Paint);
    CHECK(key(PadButton::Select) == Result::Paint);
}

TEST(landscape_catalog_search_and_recovery) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::TT);
    ui.set_layout(800, 360, {0, 0, 800, 360}, true);
    VehicleCatalog bikes;
    bikes.load({{2, "Example", "Touring", 0, 30, 200, 0, {}},
                {8, "Example", "Sport", 0, 35, 137, 0, {}}}, VehicleCatalog::Edition::Bikes, "PS");
    const auto search = [&](const char* text, bool done) {
        SDL_Event e{};
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.scancode = SDL_SCANCODE_F;
        bikes.event(e);
        bikes.update(nullptr, {}, {}, 0);
        bikes.draw(ui, {});
        e.type = SDL_EVENT_TEXT_INPUT;
        e.text.text = text;
        bikes.event(e);
        e.type = SDL_EVENT_KEY_DOWN;
        e.key.key = done ? SDLK_RETURN : SDLK_ESCAPE;
        bikes.event(e);
        bikes.update(nullptr, {}, {}, 0);
        bikes.draw(ui, {});
    };
    search("tour", false);
    CHECK(bikes.count() == 2 && bikes.source() == 8);
    search("TOUR", true);
    CHECK(bikes.count() == 1 && bikes.source() == 2);
    search("xyz", true);
    CHECK(!bikes.source());
    bikes.update(nullptr, {}, {{K::Click, 400, 248}}, 0);
    bikes.draw(ui, {});
    CHECK(bikes.source() == 2 && bikes.count() == 2);
    CHECK(bikes.update(nullptr, {}, {{K::Click, 728, 330}}, 0) == VehicleCatalog::Result::Ride);
}

TEST(landscape_facts_resize_and_append) {
    LandscapeCanvas canvas;
    CHECK(canvas.renderer);
    if (!canvas.renderer) return;
    Ui ui(canvas.renderer, MenuTitle::GT4);
    VehicleSheet sheet;
    MenuScroll scroll;
    const UiRect small{220, 100, 310, 145}, wide{170, 100, 560, 145};
    for (int i = 0; i < 300; ++i)
        sheet.row("Series and race " + std::to_string(i), "Production cars registered before 1999 only", VehicleSheet::Kind::Rule);
    sheet.draw_facts(ui, small, scroll, false);
    const float narrow = scroll.limit();
    scroll.jump(narrow);
    sheet.draw_facts(ui, wide, scroll, false);
    const float larger = scroll.limit();
    CHECK(narrow > larger && larger == scroll.offset());
    sheet.note("Last entry");
    sheet.draw_facts(ui, wide, scroll, false);
    CHECK(scroll.limit() > larger);
    CHECK(catalog_unit("6400rpm", "rpm") == "6400 rpm");
    CHECK(catalog_unit("654x2 cc", "cc") == "654x2 cc");
    CHECK(catalog_unit("----", "cc") == "----");
}

TEST(landscape_roster_whole_pages) {
    MenuScroll roster;
    const float pitch = 284.0f / 7;
    roster.layout({0, 0, 300, 284}, 16 * pitch, pitch);
    CHECK(roster.first() == 0 && roster.end() == 7);
    roster.page(1);
    CHECK(roster.first() == 7 && roster.end() == 14);
    roster.page(1);
    CHECK(roster.first() == 9 && roster.end() == 16);
    roster.page(-1);
    CHECK(roster.first() == 7 && roster.end() == 14);
    roster.page(-1);
    CHECK(roster.first() == 0 && roster.end() == 7);
    roster.jump(46); // switching from finger scrolling to triggers
    roster.page(1);
    CHECK(roster.first() == 7 && roster.end() == 14);
}
