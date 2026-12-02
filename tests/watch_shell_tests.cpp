// SPDX-License-Identifier: GPL-3.0-only
#include "watch_shell.hpp"
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#define CHECK(value) do { if (!(value)) { \
    std::cerr << __LINE__ << ": " #value "\n"; std::exit(1); } } while (false)

using namespace watch_shell;
namespace {
struct Queue {
    std::array<Action, 16> values{};
    std::size_t size = 0;
    static void enqueue(void* context, Action action) {
        auto& queue = *static_cast<Queue*>(context);
        CHECK(queue.size < queue.values.size());
        queue.values[queue.size++] = action;
    }
};
void click(Shell& shell, Element element) {
    CHECK(shell.element(element));
    lv_obj_send_event(shell.element(element), LV_EVENT_CLICKED, nullptr);
}
const char* text(Shell& shell, Element element) {
    return lv_label_get_text(shell.element(element));
}
void check_layout(lv_obj_t* root, lv_obj_t* object) {
    if (!lv_obj_is_visible(object)) return;
    lv_area_t bounds, child;
    lv_obj_get_coords(root, &bounds);
    lv_obj_get_coords(object, &child);
    CHECK(child.x1 >= bounds.x1 && child.y1 >= bounds.y1);
    CHECK(child.x2 <= bounds.x2 && child.y2 <= bounds.y2);
    CHECK(!lv_obj_has_flag(object, LV_OBJ_FLAG_SCROLLABLE));
    const auto count = lv_obj_get_child_count(object);
    for (std::uint32_t i = 0; i < count; ++i)
        check_layout(root, lv_obj_get_child(object, static_cast<int32_t>(i)));
}
void check_buttons(Shell& shell, std::initializer_list<Element> elements) {
    for (const auto element : elements) {
        CHECK(lv_obj_get_height(shell.element(element)) >= 44);
        CHECK(lv_obj_get_width(shell.element(element)) >= 44);
    }
}
void test_navigation(lv_obj_t* screen) {
    Queue queue;
    Shell shell(screen, {Queue::enqueue, &queue});
    CHECK(shell.page() == Page::Home);
    CHECK(queue.size == 0);
    CHECK(std::string(text(shell, Element::Time)) == "--:--");
    CHECK(std::string(text(shell, Element::Sync)) == "Time not synchronized");
    CHECK(lv_obj_has_flag(shell.element(Element::Activity), LV_OBJ_FLAG_HIDDEN));
    CHECK(lv_obj_has_flag(shell.element(Element::Power), LV_OBJ_FLAG_HIDDEN));
    CHECK(lv_obj_has_flag(shell.element(Element::Charging), LV_OBJ_FLAG_HIDDEN));
    click(shell, Element::Wardrive);
    CHECK(queue.size == 0);
    lv_obj_update_layout(shell.root());
    CHECK(lv_obj_get_width(shell.root()) == 410);
    CHECK(lv_obj_get_height(shell.root()) == 502);
    check_layout(shell.root(), shell.root());
    check_buttons(shell, {Element::Launcher, Element::Home});
    click(shell, Element::Launcher);
    CHECK(shell.page() == Page::Launcher);
    CHECK(queue.size == 0);
    CHECK(lv_obj_has_state(shell.element(Element::Wardrive), LV_STATE_DISABLED));
    CHECK(lv_obj_has_state(shell.element(Element::Spectrum), LV_STATE_DISABLED));
    CHECK(std::string(lv_label_get_text(lv_obj_get_child(shell.element(Element::Spectrum), 0)))
          == "Spectrum - unavailable");
    click(shell, Element::Wardrive);
    click(shell, Element::Spectrum);
    CHECK(queue.size == 0);
    lv_obj_update_layout(shell.root());
    check_layout(shell.root(), shell.root());
    check_buttons(shell, {Element::Wardrive, Element::Spectrum, Element::Home});
    ViewModel model;
    model.time = "23:59";
    model.date = "Sat 21 Nov 2026";
    model.battery = "Battery 82%";
    model.power = "VBAT 4.100 V / USB power present\nCharging disabled";
    model.sync = "RTC holdover - GPS sync due tomorrow";
    model.activity = "Wardrive paused";
    model.wardrive_available = true;
    shell.update(model);
    model.time = "00:00";
    CHECK(std::string(text(shell, Element::Time)) == "23:59");
    CHECK(std::string(text(shell, Element::Date)) == "Sat 21 Nov 2026");
    CHECK(std::string(text(shell, Element::Battery)) == "Battery 82%");
    CHECK(std::string(text(shell, Element::Power)) == model.power.c_str());
    model.charging=true;shell.update(model);
    CHECK(!lv_obj_has_flag(shell.element(Element::Charging),LV_OBJ_FLAG_HIDDEN));
    const auto indicator=std::string(text(shell,Element::Charging));
    lv_tick_inc(500);shell.update(model);
    CHECK(std::string(text(shell,Element::Charging))!=indicator);
    model.charging=false;shell.update(model);
    CHECK(lv_obj_has_flag(shell.element(Element::Charging),LV_OBJ_FLAG_HIDDEN));
    CHECK(!lv_obj_has_flag(shell.element(Element::Activity), LV_OBJ_FLAG_HIDDEN));
    click(shell, Element::Wardrive);
    CHECK(queue.size == 1 && queue.values[0] == Action::OpenWardrive);
    CHECK(shell.page() == Page::Launcher);
    click(shell, Element::Spectrum);
    CHECK(queue.size == 1);
    model.spectrum_available = true;
    shell.update(model);
    click(shell, Element::Spectrum);
    CHECK(queue.size == 2 && queue.values[1] == Action::OpenSpectrum);
    click(shell, Element::Home);
    CHECK(shell.page() == Page::Home);
    CHECK(queue.size == 3 && queue.values[2] == Action::Home);
    click(shell, Element::Spectrum);
    CHECK(queue.size == 3);
    shell.show_launcher();
    shell.show_home();
    CHECK(shell.page() == Page::Home && queue.size == 3);
    lv_obj_update_layout(shell.root());
    check_layout(shell.root(), shell.root());
    // Revoke while launcher is open, including manually sent click events.
    shell.show_launcher();
    model.wardrive_available = false;
    model.spectrum_available = false;
    shell.update(model);
    click(shell, Element::Wardrive);
    click(shell, Element::Spectrum);
    CHECK(queue.size == 3);
}
void test_bounds(lv_obj_t* screen) {
    Shell shell(screen);
    ViewModel model;
    const std::string long_text(10000, 'W');
    model.time = long_text;
    model.date = long_text;
    model.battery = long_text;
    model.sync = long_text;
    model.activity = long_text;
    model.power = long_text;
    CHECK(std::strlen(model.time.c_str()) == 15);
    CHECK(std::strlen(model.date.c_str()) == 47);
    CHECK(std::strlen(model.battery.c_str()) == 31);
    CHECK(std::strlen(model.sync.c_str()) == 95);
    CHECK(std::strlen(model.activity.c_str()) == 95);
    CHECK(std::strlen(model.power.c_str()) == 95);
    shell.update(model);
    lv_obj_update_layout(shell.root());
    check_layout(shell.root(), shell.root());
    CHECK(shell.element(Element::Count) == nullptr);
    Text<5> unicode{"ab\xe2\x82\xac"};
    CHECK(std::string(unicode.c_str()) == "ab");
    Text<6> complete{"ab\xe2\x82\xac"};
    CHECK(std::string(complete.c_str()) == "ab\xe2\x82\xac");
    model.activity = "";
    shell.update(model);
    CHECK(lv_obj_has_flag(shell.element(Element::Activity), LV_OBJ_FLAG_HIDDEN));
}
void test_lifetime(lv_obj_t* screen) {
    {
        auto* parent = lv_obj_create(screen);
        Shell shell(parent);
        lv_obj_delete(parent);
        CHECK(!shell.root());
        CHECK(!shell.element(Element::Home));
        shell.update({});
        shell.show_home();
        shell.show_launcher();
    }
    {
        Shell shell(screen);
        lv_obj_delete(shell.root());
        CHECK(!shell.root());
        shell.update({});
    }
    for (auto element : {Element::Home, Element::Wardrive, Element::Spectrum}) {
        std::unique_ptr<Shell> shell;
        Actions actions{[](void* context, Action) {
            static_cast<std::unique_ptr<Shell>*>(context)->reset();
        }, &shell};
        shell = std::make_unique<Shell>(screen, actions);
        ViewModel model;
        model.wardrive_available = model.spectrum_available = true;
        shell->update(model);
        shell->show_launcher();
        click(*shell, element);
        CHECK(!shell);
    }
    {
        auto* parent = lv_obj_create(screen);
        lv_obj_set_size(parent, Shell::width, Shell::height);
        lv_obj_set_style_pad_all(parent, 0, 0);
        Shell shell(parent, {[](void* context, Action) {
            lv_obj_delete(static_cast<lv_obj_t*>(context));
        }, parent});
        click(shell, Element::Home);
        CHECK(!shell.root());
    }
    for (int i = 0; i < 100; ++i) {
        Shell shell(screen);
        click(shell, Element::Launcher);
        click(shell, Element::Home);
    }
}
}
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    CHECK(display);
    auto* screen = lv_screen_active();
    test_navigation(screen);
    test_bounds(screen);
    test_lifetime(screen);
    CHECK(lv_obj_get_child_count(screen) == 0);
    lv_display_delete(display);
    lv_deinit();
    std::cout << "Watch shell navigation, availability, copied models, layout and lifetime passed\n";
}
