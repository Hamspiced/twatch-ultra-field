// SPDX-License-Identifier: GPL-3.0-only
#include "lvgl_view.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>

#define CHECK(value) do { if (!(value)) std::exit(1); } while (false)
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    CHECK(display);
    auto* screen = lv_screen_active();
    int starts = 0, stops = 0, homes = 0;
    bool background = false;
    wardrive::ViewActions actions;
    actions.start_requested = [&] { ++starts; };
    actions.stop_requested = [&] { ++stops; };
    actions.home_requested = [&] { ++homes; };
    actions.background_changed = [&](bool enabled) { background = enabled; };
    {
        wardrive::LvglView view(screen, actions);
        wardrive::Dashboard d;
        d.unique = 42; d.wifi = 40; d.ble = 2; d.status = "Test data, not live RF";
        view.render(d);
        lv_obj_update_layout(view.root());
        auto* start = lv_obj_get_child(view.root(), 5);
        CHECK(lv_obj_get_height(start) >= 44);
        auto* home = lv_obj_get_child(view.root(), 7);
        CHECK(lv_obj_get_y(home) + lv_obj_get_height(home) <= 502 - 20);
        lv_obj_send_event(start, LV_EVENT_CLICKED, nullptr);
        CHECK(starts == 1);
        d.state = wardrive::AppState::Running;
        view.render(d);
        lv_obj_send_event(start, LV_EVENT_CLICKED, nullptr);
        CHECK(stops == 1);
        d.state = wardrive::AppState::Paused;
        view.render(d);
        lv_obj_send_event(start, LV_EVENT_CLICKED, nullptr);
        CHECK(starts == 1 && stops == 1);
        auto* row = lv_obj_get_child(view.root(), 6);
        auto* control = lv_obj_get_child(row, 1);
        lv_obj_add_state(control, LV_STATE_CHECKED);
        lv_obj_send_event(control, LV_EVENT_VALUE_CHANGED, nullptr);
        CHECK(background);
        lv_obj_send_event(home, LV_EVENT_CLICKED, nullptr);
        CHECK(homes == 1);
    }
    {
        auto* parent = lv_obj_create(screen);
        wardrive::LvglView view(parent, actions);
        lv_obj_delete(parent);
        CHECK(view.root() == nullptr);
        view.render({});
    }
    {
        std::unique_ptr<wardrive::LvglView> view;
        actions.home_requested = [&] { view.reset(); };
        view = std::make_unique<wardrive::LvglView>(screen, actions);
        auto* home = lv_obj_get_child(view->root(), 7);
        lv_obj_send_event(home, LV_EVENT_CLICKED, nullptr);
        CHECK(!view);
    }
    lv_display_delete(display);
    lv_deinit();
    std::cout << "LVGL dashboard layout, actions, and teardown passed\n";
}
