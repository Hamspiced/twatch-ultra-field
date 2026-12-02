// SPDX-License-Identifier: GPL-3.0-only
#include "view.hpp"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

using namespace manual_time_ui;
namespace {
unsigned checks = 0;
void check(bool ok, int line) {
    ++checks;
    if (!ok) { std::cerr << "Check failed at line " << line << '\n'; std::exit(1); }
}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), __LINE__)
struct Queue {
    std::array<Command, 32> commands{};
    std::size_t count = 0;
    bool reject = false;
    static bool enqueue(void* context, const Command& command) {
        auto& self = *static_cast<Queue*>(context);
        if (self.reject || self.count == self.commands.size()) return false;
        self.commands[self.count++] = command;
        return true;
    }
    const Command& last() const { CHECK(count); return commands[count - 1]; }
};
void click(View& view, Element element) {
    CHECK(view.element(element));
    lv_obj_send_event(view.element(element), LV_EVENT_CLICKED, nullptr);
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
void bounds(lv_obj_t* root, lv_obj_t* child) {
    lv_area_t a,b;
    lv_obj_get_coords(root, &a);
    lv_obj_get_coords(child, &b);
    CHECK(b.x1 >= a.x1 && b.y1 >= a.y1 && b.x2 <= a.x2 && b.y2 <= a.y2);
}
void interactions(lv_obj_t* screen) {
    Queue queue;
    View view(screen, {Queue::enqueue,&queue});
    Model model;
    model.displayed = {2026,1,1,1,2,3};
    model.source = manual_time::Source::Manual;
    model.hold_remaining_ms = 24 * watch_time::hour_ms;
    view.open(model);
    CHECK(std::string(lv_label_get_text(view.element(Element::Source))).find("Source: Manual") != std::string::npos);
    CHECK(queue.count == 0);
    lv_obj_update_layout(view.root());
    CHECK((lv_color_to_u32(lv_obj_get_style_bg_color(view.root(), LV_PART_MAIN)) & 0xffffffu) == 0x080d16);
    CHECK((lv_color_to_u32(lv_obj_get_style_text_color(view.element(Element::Form), LV_PART_MAIN)) & 0xffffffu) == 0xe5edf7);
    for (const auto id : {Element::Date,Element::Time,Element::ZoneRule}) {
        CHECK(lv_obj_get_height(view.element(id)) >= 44);
        CHECK((lv_color_to_u32(lv_obj_get_style_text_color(view.element(id), LV_PART_MAIN)) & 0xffffffu) == 0xe5edf7);
    }
    for (const auto id : {Element::Save,Element::Cancel,Element::SyncNow,Element::Form,Element::Source,Element::Status}) {
        bounds(view.root(), view.element(id));
    }
    click(view, Element::Date);
    CHECK(!lv_obj_has_flag(view.element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN));
    CHECK(lv_keyboard_get_mode(view.element(Element::Keyboard)) == LV_KEYBOARD_MODE_USER_1);
    lv_textarea_set_text(view.element(Element::Date), "");
    for (const auto* digit : {"2","0","2","6","-","0","1","-","0","2"}) key(view, digit);
    key(view, LV_SYMBOL_BACKSPACE);
    key(view, "2");
    CHECK(std::string(lv_textarea_get_text(view.element(Element::Date))) == "2026-01-02");
    click(view, Element::Time);
    CHECK(lv_keyboard_get_mode(view.element(Element::Keyboard)) == LV_KEYBOARD_MODE_USER_1);
    lv_textarea_set_text(view.element(Element::Time), "");
    for (const auto* digit : {"0","1",":","0","2",":","0","3"}) key(view, digit);
    CHECK(std::string(lv_textarea_get_text(view.element(Element::Time))) == "01:02:03");
    key(view, LV_SYMBOL_CLOSE);
    CHECK(lv_obj_has_flag(view.element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN));
    click(view, Element::ZoneRule);
    CHECK(lv_keyboard_get_mode(view.element(Element::Keyboard)) == LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_textarea_set_text(view.element(Element::ZoneRule), "UTC");
    key(view, "1#");
    key(view, "0");
    CHECK(std::string(lv_textarea_get_text(view.element(Element::ZoneRule))) == "UTC0");
    click(view, Element::Date);
    CHECK(lv_keyboard_get_mode(view.element(Element::Keyboard)) == LV_KEYBOARD_MODE_USER_1);
    model.displayed = {2030,2,3,4,5,6};
    view.update(model);
    CHECK(std::string(lv_textarea_get_text(view.element(Element::Date))) == "2026-01-02");
    lv_obj_update_layout(view.root());
    for (const auto id : {Element::Save,Element::Cancel,Element::SyncNow,Element::Keyboard}) bounds(view.root(),view.element(id));
    key(view, LV_SYMBOL_OK);
    CHECK(lv_obj_has_flag(view.element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN));
    lv_dropdown_open(view.element(Element::ZonePreset));
    auto* popup = lv_dropdown_get_list(view.element(Element::ZonePreset));
    CHECK(popup);
    CHECK((lv_color_to_u32(lv_obj_get_style_bg_color(popup, LV_PART_MAIN)) & 0xffffffu) == 0x080d16);
    CHECK((lv_color_to_u32(lv_obj_get_style_text_color(popup, LV_PART_MAIN)) & 0xffffffu) == 0xe5edf7);
    lv_dropdown_close(view.element(Element::ZonePreset));
    click(view, Element::Save);
    CHECK(queue.last().kind == Kind::Save);
    CHECK(queue.last().request.civil.year == 2026 && queue.last().request.civil.day == 2);
    CHECK(queue.last().request.civil.hour == 1 && queue.last().request.fold == manual_time::Fold::Unspecified);
    lv_textarea_set_text(view.element(Element::Date), "2026-02-30");
    const auto before = queue.count;
    click(view, Element::Save);
    CHECK(queue.count == before);
    CHECK(std::string(lv_label_get_text(view.element(Element::Status))).find("Invalid calendar") != std::string::npos);
    lv_textarea_set_text(view.element(Element::Date), "2026-11-01");
    lv_textarea_set_text(view.element(Element::Time), "01:30:00");
    lv_dropdown_set_selected(view.element(Element::ZonePreset), 1);
    lv_obj_send_event(view.element(Element::ZonePreset), LV_EVENT_VALUE_CHANGED, nullptr);
    CHECK(std::string(lv_textarea_get_text(view.element(Element::ZoneRule))) == "EST5EDT,M3.2.0/2,M11.1.0/2");
    click(view, Element::Save);
    auto resolution = manual_time::resolve(queue.last().request);
    CHECK(resolution.error == manual_time::Error::FoldChoiceRequired);
    model.error = resolution.error;
    view.update(model);
    CHECK(std::string(lv_label_get_text(view.element(Element::Status))).find("choose Earlier or Later") != std::string::npos);
    CHECK(std::string(lv_textarea_get_text(view.element(Element::Date))) == "2026-11-01");
    lv_dropdown_set_selected(view.element(Element::FoldChoice), 2);
    click(view, Element::Save);
    resolution = manual_time::resolve(queue.last().request);
    CHECK(resolution.error == manual_time::Error::None && resolution.selected);
    CHECK(queue.last().request.fold == manual_time::Fold::Later);
    lv_textarea_set_text(view.element(Element::Date), "2026-03-08");
    lv_textarea_set_text(view.element(Element::Time), "02:30:00");
    click(view, Element::Save);
    CHECK(manual_time::resolve(queue.last().request).error == manual_time::Error::Gap);
    lv_dropdown_set_selected(view.element(Element::Basis), 1);
    click(view, Element::Save);
    CHECK(queue.last().request.basis == manual_time::Basis::Utc);
    CHECK(manual_time::resolve(queue.last().request).error == manual_time::Error::None);
    click(view, Element::SyncNow); CHECK(queue.last().kind == Kind::SyncGpsNow);
    click(view, Element::Cancel); CHECK(queue.last().kind == Kind::Cancel);
    CHECK(queue.commands[0].request.civil.day == 2); // Commands own copied data.
    model.busy = true;
    view.update(model);
    const auto busy_before = queue.count;
    click(view, Element::Save); click(view, Element::SyncNow);
    CHECK(queue.count == busy_before);
    CHECK(lv_obj_has_state(view.element(Element::Save), LV_STATE_DISABLED));
    click(view, Element::Cancel);
    CHECK(queue.count == busy_before + 1);
    model.busy = false;
    model.error = manual_time::Error::None;
    model.saved = true;
    model.persistent = false;
    view.update(model);
    CHECK(std::string(lv_label_get_text(view.element(Element::Status))).find("not saved") != std::string::npos);
    queue.reject = true;
    click(view, Element::SyncNow);
    CHECK(std::string(lv_label_get_text(view.element(Element::Status))).find("queue full") != std::string::npos);
    lv_textarea_set_text(view.element(Element::Date), std::string(1000,'9').c_str());
    lv_textarea_set_text(view.element(Element::Time), std::string(1000,'9').c_str());
    lv_textarea_set_text(view.element(Element::ZoneRule), std::string(1000,'A').c_str());
    CHECK(std::strlen(lv_textarea_get_text(view.element(Element::Date))) <= 10);
    CHECK(std::strlen(lv_textarea_get_text(view.element(Element::Time))) <= 8);
    CHECK(std::strlen(lv_textarea_get_text(view.element(Element::ZoneRule))) <= 63);
    CHECK(view.element(Element::Count) == nullptr);
    for (const auto id : {Element::Save,Element::Cancel,Element::SyncNow}) {
        CHECK(lv_obj_get_height(view.element(id)) >= 44);
    }
}
void lifetime(lv_obj_t* screen) {
    for (unsigned i = 0; i < 20; ++i) {
        auto* parent = lv_obj_create(screen);
        View view(parent);
        click(view, Element::Date);
        lv_obj_delete(parent);
        CHECK(!view.root() && !view.element(Element::Save));
        view.update({});
        view.open({});
    }
}
} // namespace
int main() {
    lv_init();
    auto* display = lv_display_create(410,502);
    CHECK(display);
    auto* screen = lv_screen_active();
    interactions(screen);
    lifetime(screen);
    CHECK(lv_obj_get_child_count(screen) == 0);
    lv_display_delete(display);
    lv_deinit();
    std::cout << checks << " LVGL9.4 interaction/layout checks passed\n";
}
