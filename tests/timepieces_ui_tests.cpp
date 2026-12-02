// SPDX-License-Identifier: GPL-3.0-only
#include "view.hpp"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace timepieces_ui;
namespace {
struct Queue {
    std::array<Command, 64> commands{};
    std::size_t size = 0;
    static void enqueue(void* context, const Command& command) {
        auto& self = *static_cast<Queue*>(context);
        CHECK(self.size < self.commands.size());
        self.commands[self.size++] = command;
    }
    const Command& last() const { CHECK(size); return commands[size - 1]; }
};
void click(View& view, Element id) {
    CHECK(view.element(id));
    lv_obj_send_event(view.element(id), LV_EVENT_CLICKED, nullptr);
}
void key(View& view, const char* text) {
    auto* keyboard = view.element(Element::Keyboard);
    const auto* map = lv_keyboard_get_map_array(keyboard);
    std::uint32_t button = 0;
    for (std::size_t i = 0; map[i][0]; ++i) {
        if (std::strcmp(map[i], "\n") == 0) continue;
        if (std::strcmp(map[i], text) == 0) {
            lv_buttonmatrix_set_selected_button(keyboard, button);
            lv_obj_send_event(keyboard, LV_EVENT_VALUE_CHANGED, nullptr);
            return;
        }
        ++button;
    }
    CHECK(false);
}
void layout(lv_obj_t* root, lv_obj_t* object) {
    if (!lv_obj_is_visible(object)) return;
    lv_area_t a, b;
    lv_obj_get_coords(root, &a);
    lv_obj_get_coords(object, &b);
    CHECK(b.x1 >= a.x1 && b.y1 >= a.y1 && b.x2 <= a.x2 && b.y2 <= a.y2);
    // Textarea labels may extend horizontally within their clipped one-line viewport.
    if (lv_obj_check_type(object, &lv_textarea_class)) return;
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        layout(root, lv_obj_get_child(object, static_cast<int32_t>(i)));
}
std::size_t count(lv_obj_t* object) {
    std::size_t result = 1;
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        result += count(lv_obj_get_child(object, static_cast<int32_t>(i)));
    return result;
}
void navigate(View& view, Element id, Page expected, Queue& queue) {
    const auto before = queue.size;
    click(view, id);
    CHECK(view.page() == expected && queue.size == before);
    lv_obj_update_layout(view.root());
    layout(view.root(), view.root());
}
void actions_and_layout(lv_obj_t* screen) {
    Queue queue;
    View view(screen, {Queue::enqueue, &queue});
    const auto widgets = count(view.root());
    CHECK(view.page() == Page::Menu && queue.size == 0);
    CHECK(view.element(Element::Count) == nullptr);
    lv_obj_update_layout(view.root());
    layout(view.root(), view.root());
    click(view, Element::HourUp); // hidden-page controls reject synthetic events
    CHECK(queue.size == 0);
    navigate(view, Element::OpenAlarm, Page::Alarm, queue);
    click(view, Element::Snooze);
    click(view, Element::Dismiss);
    CHECK(queue.size == 0);
    click(view, Element::AlarmToggle); CHECK(queue.last().kind == Kind::ToggleAlarm);
    click(view, Element::HourUp); CHECK(queue.last().kind == Kind::AdjustAlarmHour && queue.last().delta == 1);
    click(view, Element::HourDown); CHECK(queue.last().kind == Kind::AdjustAlarmHour && queue.last().delta == -1);
    click(view, Element::MinuteUp); CHECK(queue.last().kind == Kind::AdjustAlarmMinute && queue.last().delta == 1);
    click(view, Element::MinuteDown); CHECK(queue.last().kind == Kind::AdjustAlarmMinute && queue.last().delta == -1);
    Model model;
    model.pieces.alarm.enabled = true;
    model.pieces.alarm.hour = 23;
    model.pieces.alarm.minute = 59;
    model.pieces.ringing = true;
    view.update(model);
    CHECK(std::string(lv_label_get_text(view.element(Element::AlarmStatus))) == "23:59  enabled / RINGING");
    click(view, Element::Snooze); CHECK(queue.last().kind == Kind::Snooze);
    click(view, Element::Dismiss); CHECK(queue.last().kind == Kind::Dismiss);
    navigate(view, Element::Menu, Page::Menu, queue);
    navigate(view, Element::OpenCountdown, Page::Countdown, queue);
    auto before = queue.size;
    click(view, Element::CountdownCancel);
    CHECK(queue.size == before);
    click(view, Element::CountdownStart);
    CHECK(queue.last().kind == Kind::StartCountdown && queue.last().value == 300000);
    before = queue.size;
    click(view, Element::Preset);
    CHECK(queue.size == before);
    click(view, Element::CountdownStart); CHECK(queue.last().value == 600000);
    click(view, Element::Preset);
    click(view, Element::Preset);
    click(view, Element::CountdownStart); CHECK(queue.last().value == 60000);
    model.pieces.countdown = timepieces::CountdownState::Running;
    model.pieces.countdown_remaining_ms = 61000;
    view.update(model);
    CHECK(std::string(lv_label_get_text(view.element(Element::CountdownStatus))) == "0:01:01\nRunning");
    click(view, Element::CountdownCancel); CHECK(queue.last().kind == Kind::CancelCountdown);
    navigate(view, Element::Menu, Page::Menu, queue);
    navigate(view, Element::OpenStopwatch, Page::Stopwatch, queue);
    before = queue.size;
    click(view, Element::Lap); click(view, Element::StopwatchReset);
    CHECK(queue.size == before);
    click(view, Element::StopwatchToggle); CHECK(queue.last().kind == Kind::ToggleStopwatch);
    model.pieces.stopwatch_running = true;
    model.pieces.stopwatch_elapsed_ms = 123000;
    model.pieces.lap_count = 4;
    for (std::size_t i = 0; i < 4; ++i) model.pieces.laps_ms[i] = (i + 1) * 1000;
    view.update(model);
    model.pieces.laps_ms[3] = 999999;
    CHECK(std::string(lv_label_get_text(view.element(Element::Laps))).find("Lap 4: 0:00:04") != std::string::npos);
    click(view, Element::Lap); CHECK(queue.last().kind == Kind::Lap);
    click(view, Element::StopwatchReset); CHECK(queue.last().kind == Kind::ResetStopwatch);
    model.pieces.lap_count = timepieces::max_laps + 100;
    view.update(model); // copied-model bounds remain safe even for invalid adapter input
    before = queue.size; click(view, Element::Lap); CHECK(queue.size == before);
    navigate(view, Element::Menu, Page::Menu, queue);
    navigate(view, Element::OpenSettings, Page::Settings, queue);
    click(view, Element::GpsInterval); CHECK(queue.last().kind == Kind::ToggleGpsInterval);
    click(view, Element::BrightnessDown); CHECK(queue.last().kind == Kind::AdjustBrightness && queue.last().delta == -10);
    click(view, Element::BrightnessUp); CHECK(queue.last().delta == 10);
    click(view, Element::TimeoutDown); CHECK(queue.last().kind == Kind::AdjustDisplayTimeout && queue.last().delta == -15);
    click(view, Element::TimeoutUp); CHECK(queue.last().delta == 15);
    CHECK(count(view.root()) == widgets);
    click(view, Element::Home); CHECK(queue.last().kind == Kind::Home);
    for (const auto id : {Element::OpenAlarm, Element::Home, Element::HourDown, Element::CountdownStart,
                          Element::StopwatchToggle, Element::GpsInterval})
        CHECK(lv_obj_get_height(view.element(id)) >= 44);
    view.show(Page::Count); CHECK(view.page() == Page::Settings);
}
void editor(lv_obj_t* screen) {
    Queue queue;
    View view(screen, {Queue::enqueue, &queue});
    Model model;
    view.show(Page::Settings);
    click(view, Element::Timezone);
    CHECK(!lv_obj_has_flag(view.element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN));
    auto* area = view.element(Element::Timezone);
    lv_textarea_set_text(area, "EST5EDT,M3.2.0/2,M11.1.0/2");
    view.update(model); // polling snapshots must not erase in-progress input
    CHECK(std::string(lv_textarea_get_text(area)) == "EST5EDT,M3.2.0/2,M11.1.0/2");
    lv_obj_update_layout(view.root());
    CHECK(lv_obj_is_visible(view.element(Element::Keyboard)));
    layout(view.root(), view.root());
    key(view, LV_SYMBOL_OK);
    CHECK(queue.size == 1 && queue.last().kind == Kind::SetTimezone);
    CHECK(std::string(queue.last().timezone_rule.data()) == "EST5EDT,M3.2.0/2,M11.1.0/2");
    CHECK(lv_obj_has_flag(view.element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN));
    click(view, Element::Timezone);
    lv_textarea_set_text(area, "UTC");
    key(view, "1#");
    key(view, "2");
    CHECK(std::string(lv_textarea_get_text(area)) == "UTC2");
    lv_obj_send_event(view.element(Element::Keyboard), LV_EVENT_CANCEL, nullptr);
    CHECK(queue.size == 1 && std::string(lv_textarea_get_text(area)) == "UTC0");
    click(view, Element::Timezone);
    lv_textarea_set_text(area, "");
    click(view, Element::ApplyTimezone);
    CHECK(queue.size == 1); // empty setting rejected
    lv_textarea_set_text(area, std::string(1000, 'A').c_str());
    CHECK(std::strlen(lv_textarea_get_text(area)) <= 63);
    click(view, Element::ApplyTimezone);
    CHECK(queue.size == 2 && std::strlen(queue.last().timezone_rule.data()) == 63);
    model.settings.timezone_rule.fill('A'); // ensure malformed adapter text is bounded
    view.update(model);
    CHECK(std::strlen(lv_textarea_get_text(area)) <= 63);
    click(view, Element::Timezone);
    click(view, Element::Home);
    CHECK(queue.last().kind == Kind::Home);
    CHECK(lv_obj_has_flag(view.element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN));
    CHECK(std::string(queue.commands[0].timezone_rule.data()) == "EST5EDT,M3.2.0/2,M11.1.0/2");
}
void lifetime(lv_obj_t* screen) {
    {
        auto* parent = lv_obj_create(screen);
        View view(parent);
        lv_obj_delete(parent);
        CHECK(!view.root() && !view.element(Element::Home));
        view.update({});
        view.show(Page::Settings);
    }
    for (const auto page : {Page::Menu, Page::Alarm, Page::Countdown, Page::Stopwatch, Page::Settings}) {
        std::unique_ptr<View> view;
        view = std::make_unique<View>(screen, Actions{[](void* context, const Command&) {
            static_cast<std::unique_ptr<View>*>(context)->reset();
        }, &view});
        view->show(page);
        if (page == Page::Settings) {
            click(*view, Element::Timezone);
            lv_textarea_set_text(view->element(Element::Timezone), "UTC0");
            key(*view, LV_SYMBOL_OK);
        } else if (page == Page::Alarm) click(*view, Element::AlarmToggle);
        else if (page == Page::Countdown) click(*view, Element::CountdownStart);
        else if (page == Page::Stopwatch) click(*view, Element::StopwatchToggle);
        else click(*view, Element::Home);
        CHECK(!view);
    }
    for (int i = 0; i < 30; ++i) {
        View view(screen);
        view.show(Page::Settings);
        click(view, Element::Timezone);
        lv_obj_delete(view.root());
        CHECK(!view.root());
    }
}
}
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    CHECK(display);
    auto* screen = lv_screen_active();
    actions_and_layout(screen);
    editor(screen);
    lifetime(screen);
    CHECK(lv_obj_get_child_count(screen) == 0);
    lv_display_delete(display);
    lv_deinit();
    std::cout << "Timepieces/settings UI queued actions, editor, pages, layout and lifetime passed\n";
}
