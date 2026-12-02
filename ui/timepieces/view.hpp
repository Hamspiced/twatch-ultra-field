// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "timepieces.hpp"
#include <lvgl.h>

namespace timepieces_ui {
enum class Page : std::size_t { Menu, Alarm, Countdown, Stopwatch, Settings, Count };
enum class Kind {
    Home, ToggleAlarm, AdjustAlarmHour, AdjustAlarmMinute, Snooze, Dismiss,
    StartCountdown, CancelCountdown, ToggleStopwatch, Lap, ResetStopwatch,
    ToggleGpsInterval, SetTimezone, AdjustBrightness, AdjustDisplayTimeout,
    OpenManualTime, OpenServices
};
struct Command {
    Kind kind = Kind::Home;
    // Apply deltas/toggles to CURRENT runtime state, not the last UI snapshot.
    // Wrap alarm fields (24/60); clamp brightness (5..100) and timeout (5..300).
    std::int32_t delta = 0;
    // StartCountdown duration in milliseconds; otherwise zero.
    std::uint64_t value = 0;
    std::array<char, 64> timezone_rule{};
};
struct Actions {
    // Copy the command into a bounded queue before returning.
    void (*enqueue)(void*, const Command&) = nullptr;
    void* context = nullptr;
};
struct Model {
    timepieces::Snapshot pieces;
    timepieces::Settings settings;
};
enum class Element : std::size_t {
    OpenAlarm, OpenCountdown, OpenStopwatch, OpenSettings, Menu, Home,
    AlarmStatus, AlarmToggle, HourDown, HourUp, MinuteDown, MinuteUp, Snooze, Dismiss,
    CountdownStatus, Preset, CountdownStart, CountdownCancel,
    StopwatchStatus, StopwatchToggle, Lap, StopwatchReset, Laps,
    GpsInterval, Timezone, ApplyTimezone, BrightnessDown, BrightnessUp,
    TimeoutDown, TimeoutUp, Keyboard, OpenDateTime, OpenServices, Count
};
// LVGL-task only. The context outlives View; callbacks enqueue copied commands.
class View {
public:
    explicit View(lv_obj_t* parent, Actions actions = {});
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    View(View&&) = delete;
    View& operator=(View&&) = delete;
    void update(const Model& model);
    void show(Page page);
    Page page() const { return page_; }
    lv_obj_t* root() const { return root_; }
    lv_obj_t* element(Element id) const;
private:
    static void event(lv_event_t* event);
    void render();
    void close_editor();
    lv_obj_t* root_ = nullptr;
    std::array<lv_obj_t*, static_cast<std::size_t>(Page::Count)> pages_{};
    std::array<lv_obj_t*, static_cast<std::size_t>(Element::Count)> elements_{};
    Model model_;
    Actions actions_;
    Page page_ = Page::Menu;
    std::size_t preset_ = 1;
    bool editing_timezone_ = false;
};
}
