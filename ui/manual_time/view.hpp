// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "manual_time.hpp"
#include <lvgl.h>

namespace manual_time_ui {
enum class Kind { Save, Cancel, SyncGpsNow };
struct Command {
    Kind kind = Kind::Cancel;
    manual_time::Request request;
};
struct Actions {
    // Must only copy to a bounded queue, not perform clock I/O or delete View.
    bool (*enqueue)(void*, const Command&) = nullptr;
    void* context = nullptr;
};
struct Model {
    manual_time::Civil displayed;
    std::array<char, 64> timezone{{'U','T','C','0','\0'}};
    manual_time::Source source = manual_time::Source::Unset;
    manual_time::Error error = manual_time::Error::None;
    unsigned routine_hours = 24;
    std::uint64_t hold_remaining_ms = 0;
    bool busy = false, saved = false, persistent = true;
};
enum class Element : std::size_t {
    Date, Time, ZonePreset, ZoneRule, FoldChoice, Basis, Save, Cancel, SyncNow,
    Status, Source, Keyboard, Form, Count
};
// LVGL-task only. open() loads copied fields; update() never overwrites unsaved
// edits. Save queues civil fields/fold choice, not an unchecked RTC write.
class View {
public:
    explicit View(lv_obj_t* parent, Actions actions = {});
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    void open(const Model&);
    void update(const Model&);
    lv_obj_t* root() const { return root_; }
    lv_obj_t* element(Element id) const;
private:
    static void event(lv_event_t*);
    void dispatch(lv_obj_t*, lv_event_code_t);
    void queue(Command);
    void keyboard(lv_obj_t* target);
    lv_obj_t* root_ = nullptr;
    std::array<lv_obj_t*, static_cast<std::size_t>(Element::Count)> elements_{};
    Model model_;
    Actions actions_;
};
} // namespace manual_time_ui
