// SPDX-License-Identifier: GPL-3.0-only
#include "view.hpp"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

namespace timepieces_ui {
namespace {
constexpr std::array<unsigned, 4> presets{{1, 5, 10, 30}};
void place(lv_obj_t* o, int x, int y, int w, int h) {
    lv_obj_set_align(o, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}
lv_obj_t* label(lv_obj_t* parent, const char* text, int y, int h) {
    auto* o = lv_label_create(parent);
    place(o, 20, y, 370, h);
    lv_label_set_long_mode(o, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(o, text);
    return o;
}
lv_obj_t* button(lv_obj_t* parent, const char* text, int y, int x = 20, int w = 370) {
    auto* o = lv_button_create(parent);
    place(o, x, y, w, 48);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x183343), 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x171e26), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(o, lv_color_hex(0x79818c), LV_STATE_DISABLED);
    auto* caption = label(o, text, 0, 20);
    lv_obj_set_width(caption, w - 8);
    lv_obj_center(caption);
    return o;
}
void caption(lv_obj_t* o, const char* text) { lv_label_set_text(lv_obj_get_child(o, 0), text); }
void enabled(lv_obj_t* o, bool value) {
    if (value) lv_obj_remove_state(o, LV_STATE_DISABLED);
    else lv_obj_add_state(o, LV_STATE_DISABLED);
}
void duration(char* output, std::size_t size, std::uint64_t ms) {
    const auto seconds = ms / 1000;
    std::snprintf(output, size, "%llu:%02llu:%02llu",
                  static_cast<unsigned long long>(seconds / 3600),
                  static_cast<unsigned long long>((seconds / 60) % 60),
                  static_cast<unsigned long long>(seconds % 60));
}
}
View::View(lv_obj_t* parent, Actions actions) : actions_(actions) {
    root_ = lv_obj_create(parent);
    place(root_, 0, 0, 410, 502);
    lv_obj_set_style_radius(root_, 0, 0);
    lv_obj_set_style_bg_color(root_, lv_color_hex(0x080d16), 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(0xe5edf7), 0);
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    for (auto& page : pages_) {
        page = lv_obj_create(root_);
        place(page, 0, 0, 410, 390);
        lv_obj_set_style_radius(page, 0, 0);
        lv_obj_set_style_bg_opa(page, LV_OPA_TRANSP, 0);
        lv_obj_set_style_text_color(page, lv_color_hex(0xe5edf7), 0);
    }
    auto get = [this](Page id) { return pages_[static_cast<std::size_t>(id)]; };
    auto put = [this](Element id, lv_obj_t* o, bool interactive = true) {
        elements_[static_cast<std::size_t>(id)] = o;
        if (interactive) lv_obj_add_event_cb(o, event, LV_EVENT_CLICKED, this);
        return o;
    };
    label(get(Page::Menu), "Timepieces", 24, 28);
    put(Element::OpenAlarm, button(get(Page::Menu), "Daily alarm", 64));
    put(Element::OpenCountdown, button(get(Page::Menu), "Countdown", 118));
    put(Element::OpenStopwatch, button(get(Page::Menu), "Stopwatch / laps", 172));
    put(Element::OpenDateTime, button(get(Page::Menu), "Date & Time", 226));
    put(Element::OpenServices, button(get(Page::Menu), "Services / uploads", 280));
    put(Element::OpenSettings, button(get(Page::Menu), "Settings", 334));
    label(get(Page::Alarm), "Daily local alarm", 22, 28);
    put(Element::AlarmStatus, label(get(Page::Alarm), "", 66, 36), false);
    put(Element::AlarmToggle, button(get(Page::Alarm), "", 112));
    put(Element::HourDown, button(get(Page::Alarm), "Hour -", 180, 20, 170));
    put(Element::HourUp, button(get(Page::Alarm), "Hour +", 180, 220, 170));
    put(Element::MinuteDown, button(get(Page::Alarm), "Minute -", 244, 20, 170));
    put(Element::MinuteUp, button(get(Page::Alarm), "Minute +", 244, 220, 170));
    put(Element::Snooze, button(get(Page::Alarm), "Snooze", 320, 20, 170));
    put(Element::Dismiss, button(get(Page::Alarm), "Dismiss", 320, 220, 170));
    label(get(Page::Countdown), "Countdown", 22, 28);
    put(Element::CountdownStatus, label(get(Page::Countdown), "", 84, 50), false);
    put(Element::Preset, button(get(Page::Countdown), "", 158));
    put(Element::CountdownStart, button(get(Page::Countdown), "Start / restart", 238));
    put(Element::CountdownCancel, button(get(Page::Countdown), "Cancel", 318));
    label(get(Page::Stopwatch), "Stopwatch", 22, 28);
    put(Element::StopwatchStatus, label(get(Page::Stopwatch), "", 74, 40), false);
    put(Element::StopwatchToggle, button(get(Page::Stopwatch), "", 126));
    put(Element::Lap, button(get(Page::Stopwatch), "Lap", 190, 20, 170));
    put(Element::StopwatchReset, button(get(Page::Stopwatch), "Reset", 190, 220, 170));
    put(Element::Laps, label(get(Page::Stopwatch), "", 266, 100), false);
    label(get(Page::Settings), "Settings", 18, 28);
    put(Element::GpsInterval, button(get(Page::Settings), "", 62));
    label(get(Page::Settings), "Timezone rule (POSIX)", 112, 18);
    auto* zone = put(Element::Timezone, lv_textarea_create(get(Page::Settings)), false);
    place(zone, 20, 134, 370, 44);
    lv_textarea_set_one_line(zone, true);
    lv_textarea_set_max_length(zone, 63);
    lv_textarea_set_accepted_chars(zone,
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-:,./<>");
    lv_obj_add_event_cb(zone, event, LV_EVENT_FOCUSED, this);
    lv_obj_add_event_cb(zone, event, LV_EVENT_CLICKED, this);
    put(Element::ApplyTimezone, button(get(Page::Settings), "Apply timezone", 184));
    put(Element::BrightnessDown, button(get(Page::Settings), "", 258, 20, 170));
    put(Element::BrightnessUp, button(get(Page::Settings), "Brightness +", 258, 220, 170));
    put(Element::TimeoutDown, button(get(Page::Settings), "", 322, 20, 170));
    put(Element::TimeoutUp, button(get(Page::Settings), "Timeout +", 322, 220, 170));
    put(Element::Menu, button(root_, "Back to timepieces", 394));
    put(Element::Home, button(root_, "Home", 448));
    auto* keyboard = put(Element::Keyboard, lv_keyboard_create(root_), false);
    place(keyboard, 0, 236, 410, 206);
    lv_keyboard_set_textarea(keyboard, zone);
    lv_obj_add_event_cb(keyboard, event, LV_EVENT_READY, this);
    lv_obj_add_event_cb(keyboard, event, LV_EVENT_CANCEL, this);
    lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_update_layout(root_);
    render();
    show(Page::Menu);
}
View::~View() { if (root_) lv_obj_delete(root_); }
lv_obj_t* View::element(Element id) const {
    const auto i = static_cast<std::size_t>(id);
    return root_ && i < elements_.size() ? elements_[i] : nullptr;
}
void View::update(const Model& model) {
    model_ = model;
    model_.settings.timezone_rule.back() = '\0';
    if (root_) render();
}
void View::show(Page page) {
    const auto selected = static_cast<std::size_t>(page);
    if (!root_ || selected >= pages_.size()) return;
    close_editor();
    page_ = page;
    for (std::size_t i = 0; i < pages_.size(); ++i) {
        if (i == selected) lv_obj_remove_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(pages_[i], LV_OBJ_FLAG_HIDDEN);
    }
    if (page == Page::Menu) lv_obj_add_flag(element(Element::Menu), LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(element(Element::Menu), LV_OBJ_FLAG_HIDDEN);
}
void View::close_editor() {
    editing_timezone_ = false;
    lv_obj_add_flag(element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN);
    lv_textarea_set_text(element(Element::Timezone), model_.settings.timezone_rule.data());
}
void View::render() {
    const auto& s = model_.pieces;
    char buffer[128], elapsed[32];
    std::snprintf(buffer, sizeof(buffer), "%02u:%02u  %s%s", s.alarm.hour, s.alarm.minute,
                  s.alarm.enabled ? "enabled" : "disabled",
                  s.ringing ? " / RINGING" : s.snoozed ? " / snoozed" : "");
    lv_label_set_text(element(Element::AlarmStatus), buffer);
    caption(element(Element::AlarmToggle), s.alarm.enabled ? "Disable alarm" : "Enable alarm");
    enabled(element(Element::Snooze), s.ringing && s.alarm.enabled);
    enabled(element(Element::Dismiss), s.ringing || s.snoozed);
    duration(elapsed, sizeof(elapsed), s.countdown_remaining_ms);
    std::snprintf(buffer, sizeof(buffer), "%s\n%s", elapsed,
                  s.countdown == timepieces::CountdownState::Running ? "Running" :
                  s.countdown == timepieces::CountdownState::Finished ? "Finished" : "Idle");
    lv_label_set_text(element(Element::CountdownStatus), buffer);
    std::snprintf(buffer, sizeof(buffer), "Preset: %u min (tap to change)", presets[preset_]);
    caption(element(Element::Preset), buffer);
    enabled(element(Element::CountdownCancel), s.countdown == timepieces::CountdownState::Running);
    duration(elapsed, sizeof(elapsed), s.stopwatch_elapsed_ms);
    lv_label_set_text(element(Element::StopwatchStatus), elapsed);
    caption(element(Element::StopwatchToggle), s.stopwatch_running ? "Pause" : "Start / resume");
    const auto count = std::min(s.lap_count, timepieces::max_laps);
    std::snprintf(buffer, sizeof(buffer), "Lap (%zu/%zu)", count, timepieces::max_laps);
    caption(element(Element::Lap), buffer);
    enabled(element(Element::Lap), s.stopwatch_running && count < timepieces::max_laps);
    enabled(element(Element::StopwatchReset), s.stopwatch_running || s.stopwatch_elapsed_ms || count);
    buffer[0] = '\0';
    std::size_t used = 0;
    for (std::size_t i = count > 3 ? count - 3 : 0; i < count; ++i) {
        duration(elapsed, sizeof(elapsed), s.laps_ms[i]);
        const auto written = std::snprintf(buffer + used, sizeof(buffer) - used,
                                          "Lap %zu: %s\n", i + 1, elapsed);
        if (written < 0 || static_cast<std::size_t>(written) >= sizeof(buffer) - used) break;
        used += static_cast<std::size_t>(written);
    }
    lv_label_set_text(element(Element::Laps), count ? buffer : "No laps");
    std::snprintf(buffer, sizeof(buffer), "GPS sync: %u hours (tap 24/48)",
                  model_.settings.gps_interval_hours);
    caption(element(Element::GpsInterval), buffer);
    if (!editing_timezone_)
        lv_textarea_set_text(element(Element::Timezone), model_.settings.timezone_rule.data());
    std::snprintf(buffer, sizeof(buffer), "Brightness - (%u%%)", model_.settings.brightness_percent);
    caption(element(Element::BrightnessDown), buffer);
    std::snprintf(buffer, sizeof(buffer), "Timeout - (%u s)", model_.settings.display_timeout_seconds);
    caption(element(Element::TimeoutDown), buffer);
}
void View::event(lv_event_t* e) {
    auto* self = static_cast<View*>(lv_event_get_user_data(e));
    auto* target = lv_event_get_target_obj(e);
    const auto code = lv_event_get_code(e);
    if (code == LV_EVENT_DELETE && target == self->root_) {
        self->root_ = nullptr;
        self->pages_.fill(nullptr);
        self->elements_.fill(nullptr);
        return;
    }
    if (!self->root_ || !lv_obj_is_visible(target) || lv_obj_has_state(target, LV_STATE_DISABLED)) return;
    if (target == self->element(Element::Timezone) && (code == LV_EVENT_FOCUSED || code == LV_EVENT_CLICKED)) {
        self->editing_timezone_ = true;
        lv_obj_remove_flag(self->element(Element::Keyboard), LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (target == self->element(Element::Keyboard) && code == LV_EVENT_CANCEL) {
        self->close_editor();
        return;
    }
    if (code != LV_EVENT_CLICKED && !(target == self->element(Element::Keyboard) && code == LV_EVENT_READY))
        return;
    for (auto pair : {std::pair{Element::OpenAlarm, Page::Alarm},
                      std::pair{Element::OpenCountdown, Page::Countdown},
                      std::pair{Element::OpenStopwatch, Page::Stopwatch},
                      std::pair{Element::OpenSettings, Page::Settings},
                      std::pair{Element::Menu, Page::Menu}}) {
        if (target == self->element(pair.first)) { self->show(pair.second); return; }
    }
    if (target == self->element(Element::Preset)) {
        self->preset_ = (self->preset_ + 1) % presets.size();
        self->render();
        return;
    }
    Command command;
    if (target == self->element(Element::Home)) {
        self->close_editor();
        command.kind = Kind::Home;
    } else if (target == self->element(Element::OpenDateTime)) {
        self->close_editor();
        command.kind = Kind::OpenManualTime;
    } else if (target == self->element(Element::OpenServices)) {
        self->close_editor();
        command.kind = Kind::OpenServices;
    } else if (target == self->element(Element::AlarmToggle) ||
               target == self->element(Element::HourDown) || target == self->element(Element::HourUp) ||
               target == self->element(Element::MinuteDown) || target == self->element(Element::MinuteUp)) {
        if (target == self->element(Element::AlarmToggle)) command.kind = Kind::ToggleAlarm;
        else if (target == self->element(Element::HourDown) || target == self->element(Element::HourUp)) {
            command.kind = Kind::AdjustAlarmHour;
            command.delta = target == self->element(Element::HourDown) ? -1 : 1;
        } else {
            command.kind = Kind::AdjustAlarmMinute;
            command.delta = target == self->element(Element::MinuteDown) ? -1 : 1;
        }
    } else if (target == self->element(Element::Snooze)) command.kind = Kind::Snooze;
    else if (target == self->element(Element::Dismiss)) command.kind = Kind::Dismiss;
    else if (target == self->element(Element::CountdownStart)) {
        command.kind = Kind::StartCountdown;
        command.value = presets[self->preset_] * 60 * 1000;
    } else if (target == self->element(Element::CountdownCancel)) command.kind = Kind::CancelCountdown;
    else if (target == self->element(Element::StopwatchToggle)) command.kind = Kind::ToggleStopwatch;
    else if (target == self->element(Element::Lap)) command.kind = Kind::Lap;
    else if (target == self->element(Element::StopwatchReset)) command.kind = Kind::ResetStopwatch;
    else if (target == self->element(Element::GpsInterval)) {
        command.kind = Kind::ToggleGpsInterval;
    } else if (target == self->element(Element::BrightnessDown) ||
               target == self->element(Element::BrightnessUp)) {
        command.kind = Kind::AdjustBrightness;
        command.delta = target == self->element(Element::BrightnessDown) ? -10 : 10;
    } else if (target == self->element(Element::TimeoutDown) ||
               target == self->element(Element::TimeoutUp)) {
        command.kind = Kind::AdjustDisplayTimeout;
        command.delta = target == self->element(Element::TimeoutDown) ? -15 : 15;
    } else if (target == self->element(Element::ApplyTimezone) ||
               target == self->element(Element::Keyboard)) {
        const auto* rule = lv_textarea_get_text(self->element(Element::Timezone));
        timepieces::Settings validator;
        if (!validator.set_timezone_rule(rule)) return;
        command.kind = Kind::SetTimezone;
        command.timezone_rule = validator.timezone_rule;
        self->close_editor();
    } else return;
    const auto callback = self->actions_;
    if (callback.enqueue) callback.enqueue(callback.context, command);
}
}
