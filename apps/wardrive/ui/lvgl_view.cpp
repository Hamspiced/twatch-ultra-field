// SPDX-License-Identifier: GPL-3.0-only
#include "lvgl_view.hpp"
#include <utility>

namespace wardrive {
namespace {
lv_obj_t* label(lv_obj_t* parent, const char* text) {
    auto* object = lv_label_create(parent);
    lv_label_set_text(object, text);
    return object;
}
lv_obj_t* button(lv_obj_t* parent, const char* text) {
    auto* object = lv_button_create(parent);
    lv_obj_set_size(object, lv_pct(100), 52);
    lv_obj_center(label(object, text));
    return object;
}
}
LvglView::LvglView(lv_obj_t* parent, ViewActions actions) : actions_(std::move(actions)) {
    root_ = lv_obj_create(parent);
    lv_obj_set_size(root_, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(root_, lv_color_hex(0x080d16), 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(0xe5edf7), 0);
    lv_obj_set_style_border_width(root_, 0, 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    auto place = [](lv_obj_t* object, int x, int y, int w, int h) {
        lv_obj_set_pos(object,x,y);lv_obj_set_size(object,w,h);
    };
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    auto* title = label(root_, "Wardrive Go");
    place(title,16,8,378,34);
    lv_obj_set_style_text_font(title, &lv_font_montserrat_28, 0);
    source_ = lv_dropdown_create(root_);
    place(source_,16,48,378,44);
    lv_obj_set_style_bg_color(source_, lv_color_hex(0x183343), 0);
    lv_obj_set_style_text_color(source_, lv_color_hex(0xe5edf7), 0);
    lv_dropdown_set_options(source_, "Internal Wi-Fi\nInternal BLE\nPiglet BLE");
    lv_obj_add_event_cb(source_, event, LV_EVENT_VALUE_CHANGED, this);
    count_ = label(root_, "0 unique");
    place(count_,16,100,378,48);
    lv_obj_set_style_text_font(count_, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(count_, lv_color_hex(0x37eccb), 0);
    lv_obj_add_flag(count_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(count_, event, LV_EVENT_CLICKED, this);
    breakdown_ = label(root_, "Wi-Fi 0    BLE 0");
    place(breakdown_,16,152,378,24);
    status_ = label(root_, "Select a source in the watch runtime");
    place(status_,16,180,378,50);
    lv_label_set_long_mode(status_, LV_LABEL_LONG_WRAP);
    toggle_ = button(root_, "Start");
    place(toggle_,16,242,182,52);
    toggle_label_ = lv_obj_get_child(toggle_, 0);
    lv_obj_add_event_cb(toggle_, event, LV_EVENT_CLICKED, this);
    auto* row = lv_obj_create(root_);
    place(row,16,308,378,44);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(row, lv_color_hex(0xe5edf7), 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER,
                         LV_FLEX_ALIGN_CENTER);
    label(row, "Background scan");
    background_ = lv_switch_create(row);
    lv_obj_add_event_cb(background_, event, LV_EVENT_VALUE_CHANGED, this);
    home_ = button(root_, "Back to watch");
    place(home_,16,434,378,48);
    lv_obj_add_event_cb(home_, event, LV_EVENT_CLICKED, this);
    tools_ = button(root_, "Tools / map / files");
    place(tools_,212,242,182,52);
    lv_obj_add_event_cb(tools_, event, LV_EVENT_CLICKED, this);
    auto* hint = label(root_, "Tools: radar, history, maps, privacy,\nGNSS, stored files and provider queries");
    place(hint,16,368,378,48);
}
LvglView::~LvglView() {
    if (root_) lv_obj_delete(root_);
}
void LvglView::render(const Dashboard& d) {
    if (!root_) return;
    state_ = d.state;
    lv_label_set_text_fmt(count_, "%zu cached", d.unique);
    lv_label_set_text_fmt(breakdown_, "Wi-Fi %zu  BLE %zu  / cached observations", d.wifi, d.ble);
    const std::string status(d.status);
    lv_label_set_text(status_, status.c_str());
    lv_label_set_text(toggle_label_, state_ == AppState::Running ? "Stop" :
                                   state_ == AppState::Paused ? "Paused" : "Start");
    if (state_ == AppState::Paused) lv_obj_add_state(toggle_, LV_STATE_DISABLED);
    else lv_obj_remove_state(toggle_, LV_STATE_DISABLED);
    if (d.background_enabled) lv_obj_add_state(background_, LV_STATE_CHECKED);
    else lv_obj_remove_state(background_, LV_STATE_CHECKED);
}
void LvglView::event(lv_event_t* e) {
    auto* self = static_cast<LvglView*>(lv_event_get_user_data(e));
    auto* target = lv_event_get_target_obj(e);
    const auto code = lv_event_get_code(e);
    if (code == LV_EVENT_DELETE && target == self->root_) {
        self->root_ = nullptr;
        return;
    }
    // Copy the action: a navigation callback is allowed to destroy this view.
    std::function<void()> action;
    if (target == self->home_) action = self->actions_.home_requested;
    else if (target == self->count_ || target == self->tools_) action = self->actions_.contacts_requested;
    else if (target == self->toggle_ && self->state_ != AppState::Paused)
        action = self->state_ == AppState::Running ? self->actions_.stop_requested :
                                                    self->actions_.start_requested;
    else if (target == self->source_) {
        const auto callback = self->actions_.source_selected;
        const auto selected = lv_dropdown_get_selected(target);
        if (callback) callback(selected);
        return;
    } else if (target == self->background_) {
        const auto callback = self->actions_.background_changed;
        const bool enabled = lv_obj_has_state(target, LV_STATE_CHECKED);
        if (callback) callback(enabled);
        return;
    }
    if (action) action();
}
}
