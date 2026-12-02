// SPDX-License-Identifier: GPL-3.0-only
#include "view.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace manual_time_ui {
namespace {
using manual_time::Basis;
using manual_time::Error;
using manual_time::Fold;
constexpr const char* zones[] = {
    "UTC0", "EST5EDT,M3.2.0/2,M11.1.0/2", "CST6CDT,M3.2.0/2,M11.1.0/2",
    "MST7MDT,M3.2.0/2,M11.1.0/2", "PST8PDT,M3.2.0/2,M11.1.0/2",
    "GMT0BST,M3.5.0/1,M10.5.0/2", "CET-1CEST,M3.5.0/2,M10.5.0/3",
    "AEST-10AEDT,M10.1.0/2,M4.1.0/3"
};
constexpr std::uint32_t foreground = 0xe5edf7, background = 0x080d16, surface = 0x162231;
static const char* const numeric_map[] = {
    "1", "2", "3", "4", "5", "\n",
    "6", "7", "8", "9", "0", "\n",
    "-", ":", LV_SYMBOL_BACKSPACE, "\n",
    LV_SYMBOL_CLOSE, LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, LV_SYMBOL_OK, ""
};
constexpr lv_buttonmatrix_ctrl_t key_ctrl(unsigned width, bool action = false) {
    return static_cast<lv_buttonmatrix_ctrl_t>(width | (action ? LV_KEYBOARD_CTRL_BUTTON_FLAGS : 0));
}
static const lv_buttonmatrix_ctrl_t numeric_ctrl[] = {
    key_ctrl(1), key_ctrl(1), key_ctrl(1), key_ctrl(1), key_ctrl(1),
    key_ctrl(1), key_ctrl(1), key_ctrl(1), key_ctrl(1), key_ctrl(1),
    key_ctrl(1), key_ctrl(1), key_ctrl(2),
    key_ctrl(1, true), key_ctrl(1), key_ctrl(1), key_ctrl(1, true)
};
void dark_panel(lv_obj_t* object) {
    lv_obj_set_style_bg_color(object, lv_color_hex(background), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_text_color(object, lv_color_hex(foreground), LV_PART_MAIN);
}
void dropdown_ready(lv_event_t* event) {
    auto* list = lv_dropdown_get_list(lv_event_get_target_obj(event));
    if (!list) return;
    dark_panel(list);
    lv_obj_set_style_bg_color(list, lv_color_hex(0x183343), LV_PART_SELECTED);
    lv_obj_set_style_text_color(list, lv_color_hex(foreground), LV_PART_SELECTED);
}
lv_obj_t* label(lv_obj_t* parent, const char* text) {
    auto* value = lv_label_create(parent);
    lv_label_set_text(value, text);
    lv_obj_set_width(value, lv_pct(100));
    lv_label_set_long_mode(value, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_color(value, lv_color_hex(foreground), LV_PART_MAIN);
    return value;
}
lv_obj_t* area(lv_obj_t* parent, const char* placeholder, unsigned limit, const char* accepted) {
    auto* value = lv_textarea_create(parent);
    lv_obj_set_size(value, lv_pct(100), 44);
    lv_textarea_set_one_line(value, true);
    // one_line changes height to content; reapply the watch touch target last.
    lv_obj_set_height(value, 44);
    lv_obj_set_style_bg_color(value, lv_color_hex(surface), LV_PART_MAIN);
    lv_obj_set_style_text_color(value, lv_color_hex(foreground), LV_PART_MAIN);
    lv_obj_set_style_text_color(lv_textarea_get_label(value), lv_color_hex(foreground), LV_PART_MAIN);
    lv_obj_set_style_bg_color(value, lv_color_hex(0x37eccb), LV_PART_CURSOR);
    lv_obj_set_style_border_color(value, lv_color_hex(0x314557), LV_PART_MAIN);
    lv_textarea_set_max_length(value, limit);
    lv_textarea_set_placeholder_text(value, placeholder);
    if (accepted) lv_textarea_set_accepted_chars(value, accepted);
    return value;
}
lv_obj_t* dropdown(lv_obj_t* parent, const char* options) {
    auto* value = lv_dropdown_create(parent);
    lv_obj_set_size(value, lv_pct(100), 44);
    lv_dropdown_set_options(value, options);
    lv_obj_set_style_bg_color(value, lv_color_hex(surface), LV_PART_MAIN);
    lv_obj_set_style_text_color(value, lv_color_hex(foreground), LV_PART_MAIN);
    lv_obj_set_style_border_color(value, lv_color_hex(0x314557), LV_PART_MAIN);
    lv_obj_add_event_cb(value, dropdown_ready, LV_EVENT_READY, nullptr);
    return value;
}
lv_obj_t* button(lv_obj_t* parent, const char* text) {
    auto* value = lv_button_create(parent);
    lv_obj_set_size(value, lv_pct(31), 44);
    lv_obj_set_style_bg_color(value, lv_color_hex(0x183343), LV_PART_MAIN);
    lv_obj_set_style_text_color(value, lv_color_hex(foreground), LV_PART_MAIN);
    lv_obj_set_style_shadow_width(value, 0, LV_PART_MAIN);
    auto* caption = lv_label_create(value);
    lv_label_set_text(caption, text);
    lv_obj_set_style_text_color(caption, lv_color_hex(foreground), LV_PART_MAIN);
    lv_obj_center(caption);
    return value;
}
std::size_t index(Element element) { return static_cast<std::size_t>(element); }
} // namespace
View::View(lv_obj_t* parent, Actions actions) : actions_(actions) {
    root_ = lv_obj_create(parent);
    dark_panel(root_);
    lv_obj_set_size(root_, 410, 502);
    lv_obj_set_style_pad_all(root_, 8, 0);
    lv_obj_set_style_pad_row(root_, 4, 0);
    lv_obj_set_style_border_width(root_, 0, 0);
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(root_, LV_FLEX_FLOW_COLUMN);
    label(root_, "Date & Time");
    elements_[index(Element::Source)] = label(root_, "Source: Unset");
    auto* status = elements_[index(Element::Status)] = label(root_, "Ready");
    lv_obj_set_height(status, 44);
    auto* form = elements_[index(Element::Form)] = lv_obj_create(root_);
    dark_panel(form);
    lv_obj_set_width(form, lv_pct(100));
    lv_obj_set_height(form, 0);
    lv_obj_set_flex_grow(form, 1);
    lv_obj_set_style_pad_all(form, 2, 0);
    lv_obj_set_style_border_width(form, 0, 0);
    lv_obj_set_style_pad_row(form, 4, 0);
    lv_obj_set_flex_flow(form, LV_FLEX_FLOW_COLUMN);
    label(form, "Entry basis");
    elements_[index(Element::Basis)] = dropdown(form, "Local date/time\nUTC date/time");
    label(form, "Date (YYYY-MM-DD)");
    elements_[index(Element::Date)] = area(form, "2026-01-01", 10, "0123456789-");
    label(form, "Time (HH:MM:SS)");
    elements_[index(Element::Time)] = area(form, "00:00:00", 8, "0123456789:");
    label(form, "Timezone (POSIX rules, not a zone database)");
    elements_[index(Element::ZonePreset)] = dropdown(form,
        "UTC\nUS Eastern\nUS Central\nUS Mountain\nUS Pacific\nUK\nCentral Europe\nSydney\nCustom/keep current");
    elements_[index(Element::ZoneRule)] = area(form, "UTC0", 63, nullptr);
    label(form, "If DST repeats this local time");
    elements_[index(Element::FoldChoice)] = dropdown(form, "Require explicit choice\nEarlier occurrence\nLater occurrence");
    auto* controls = lv_obj_create(root_);
    dark_panel(controls);
    lv_obj_set_size(controls, lv_pct(100), 48);
    lv_obj_set_style_pad_all(controls, 0, 0);
    lv_obj_set_style_border_width(controls, 0, 0);
    lv_obj_set_flex_flow(controls, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(controls, LV_FLEX_ALIGN_SPACE_BETWEEN, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    elements_[index(Element::Save)] = button(controls, "Save");
    elements_[index(Element::Cancel)] = button(controls, "Cancel");
    elements_[index(Element::SyncNow)] = button(controls, "GPS now");
    auto* keys = elements_[index(Element::Keyboard)] = lv_keyboard_create(root_);
    lv_obj_set_size(keys, lv_pct(100), 196);
    lv_keyboard_set_map(keys, LV_KEYBOARD_MODE_USER_1, numeric_map, numeric_ctrl);
    lv_keyboard_set_popovers(keys, false);
    dark_panel(keys);
    lv_obj_set_style_pad_all(keys, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_row(keys, 4, LV_PART_MAIN);
    lv_obj_set_style_pad_column(keys, 4, LV_PART_MAIN);
    for (const auto state : {LV_STATE_DEFAULT, LV_STATE_CHECKED}) {
        lv_obj_set_style_bg_color(keys, lv_color_hex(0x183343), LV_PART_ITEMS | state);
        lv_obj_set_style_text_color(keys, lv_color_hex(foreground), LV_PART_ITEMS | state);
    }
    lv_obj_set_style_bg_color(keys, lv_color_hex(0x2a5368), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_add_flag(keys, LV_OBJ_FLAG_HIDDEN);
    for (const auto id : {Element::Date,Element::Time,Element::ZoneRule}) {
        lv_obj_add_event_cb(element(id), event, LV_EVENT_FOCUSED, this);
        lv_obj_add_event_cb(element(id), event, LV_EVENT_CLICKED, this);
    }
    for (const auto id : {Element::Save,Element::Cancel,Element::SyncNow}) {
        lv_obj_add_event_cb(element(id), event, LV_EVENT_CLICKED, this);
    }
    lv_obj_add_event_cb(element(Element::ZonePreset), event, LV_EVENT_VALUE_CHANGED, this);
    lv_obj_add_event_cb(keys, event, LV_EVENT_READY, this);
    lv_obj_add_event_cb(keys, event, LV_EVENT_CANCEL, this);
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    open({});
}
View::~View() { if (root_) lv_obj_delete(root_); }
lv_obj_t* View::element(Element id) const {
    return index(id) < elements_.size() ? elements_[index(id)] : nullptr;
}
void View::open(const Model& model) {
    if (!root_) return;
    model_ = model;
    char text[24];
    const auto civil = manual_time::valid_civil(model.displayed) ? model.displayed : manual_time::Civil{};
    std::snprintf(text, sizeof(text), "%04u-%02u-%02u", civil.year, civil.month, civil.day);
    lv_textarea_set_text(element(Element::Date), text);
    std::snprintf(text, sizeof(text), "%02u:%02u:%02u", civil.hour, civil.minute, civil.second);
    lv_textarea_set_text(element(Element::Time), text);
    auto zone = model.timezone;
    zone.back() = 0;
    lv_textarea_set_text(element(Element::ZoneRule), zone.data());
    unsigned chosen = 8;
    for (unsigned i = 0; i < 8; ++i) if (std::strcmp(zone.data(), zones[i]) == 0) chosen = i;
    lv_dropdown_set_selected(element(Element::ZonePreset), chosen);
    lv_dropdown_set_selected(element(Element::FoldChoice), 0);
    lv_dropdown_set_selected(element(Element::Basis), 0);
    keyboard(nullptr);
    update(model);
}
void View::update(const Model& model) {
    if (!root_) return;
    model_ = model;
    char text[96];
    if (model.hold_remaining_ms && model.source == manual_time::Source::Manual) {
        const auto hours = model.hold_remaining_ms / watch_time::hour_ms +
            (model.hold_remaining_ms % watch_time::hour_ms != 0 ? 1 : 0);
        std::snprintf(text, sizeof(text), "Source: Manual / GPS routine in %lluh",
            static_cast<unsigned long long>(hours));
    } else std::snprintf(text, sizeof(text), "Source: %s / GPS routine %uh",
        manual_time::source_text(model.source), model.routine_hours == 48 ? 48u : 24u);
    lv_label_set_text(element(Element::Source), text);
    const auto* message = model.busy ? "Checking RTC and system clock..." :
        model.error != Error::None ? manual_time::error_text(model.error) :
        model.saved && !model.persistent ? manual_time::error_text(Error::Storage) :
        model.saved ? "Time saved" : "Enter time, then Save. Cancel discards edits.";
    lv_label_set_text(element(Element::Status), message);
    for (const auto id : {Element::Save,Element::SyncNow}) {
        if (model.busy) lv_obj_add_state(element(id), LV_STATE_DISABLED);
        else lv_obj_remove_state(element(id), LV_STATE_DISABLED);
    }
}
void View::keyboard(lv_obj_t* target) {
    if (!root_) return;
    auto* keys = element(Element::Keyboard);
    lv_keyboard_set_textarea(keys, target);
    if (target) {
        lv_keyboard_set_mode(keys, target == element(Element::ZoneRule) ?
                             LV_KEYBOARD_MODE_TEXT_LOWER : LV_KEYBOARD_MODE_USER_1);
        lv_obj_remove_flag(keys, LV_OBJ_FLAG_HIDDEN);
        lv_obj_update_layout(root_);
        lv_obj_scroll_to_view(target, LV_ANIM_OFF);
    } else lv_obj_add_flag(keys, LV_OBJ_FLAG_HIDDEN);
}
void View::queue(Command command) {
    const auto actions = actions_;
    if (!actions.enqueue || !actions.enqueue(actions.context, command))
        lv_label_set_text(element(Element::Status), manual_time::error_text(Error::QueueFull));
}
void View::event(lv_event_t* value) {
    auto* self = static_cast<View*>(lv_event_get_user_data(value));
    auto* target = static_cast<lv_obj_t*>(lv_event_get_target(value));
    const auto code = lv_event_get_code(value);
    if (code == LV_EVENT_DELETE && target == self->root_) {
        self->root_ = nullptr;
        self->elements_.fill(nullptr);
        return;
    }
    self->dispatch(target, code);
}
void View::dispatch(lv_obj_t* target, lv_event_code_t code) {
    if (!root_ || !lv_obj_is_visible(root_)) return;
    if (target == element(Element::Keyboard) && (code == LV_EVENT_READY || code == LV_EVENT_CANCEL)) {
        keyboard(nullptr);
        return;
    }
    if (code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED) {
        for (const auto id : {Element::Date,Element::Time,Element::ZoneRule}) {
            if (target == element(id)) { if (!model_.busy) keyboard(target); return; }
        }
    }
    if (code == LV_EVENT_VALUE_CHANGED && target == element(Element::ZonePreset)) {
        const auto selected = lv_dropdown_get_selected(target);
        if (selected < 8) lv_textarea_set_text(element(Element::ZoneRule), zones[selected]);
        return;
    }
    if (code != LV_EVENT_CLICKED) return;
    if (target == element(Element::Cancel)) {
        keyboard(nullptr);
        queue({Kind::Cancel, {}});
    } else if (target == element(Element::SyncNow) && !model_.busy) {
        keyboard(nullptr);
        queue({Kind::SyncGpsNow, {}});
    } else if (target == element(Element::Save) && !model_.busy) {
        Command command;
        command.kind = Kind::Save;
        const auto error = manual_time::parse_form(
            lv_textarea_get_text(element(Element::Date)), lv_textarea_get_text(element(Element::Time)),
            lv_textarea_get_text(element(Element::ZoneRule)),
            static_cast<Fold>(lv_dropdown_get_selected(element(Element::FoldChoice))),
            static_cast<Basis>(lv_dropdown_get_selected(element(Element::Basis))), command.request);
        if (error != Error::None) {
            lv_label_set_text(element(Element::Status), manual_time::error_text(error));
            return;
        }
        keyboard(nullptr);
        queue(command);
    }
}
} // namespace manual_time_ui
