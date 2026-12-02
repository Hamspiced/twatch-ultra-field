// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/app.hpp"
#include <lvgl.h>
#include <functional>

namespace wardrive {
struct ViewActions {
    std::function<void()> start_requested;
    std::function<void()> stop_requested;
    std::function<void()> home_requested;
    std::function<void(bool)> background_changed;
    std::function<void(unsigned)> source_selected;
    std::function<void()> contacts_requested;
};

// UI task only. Actions enqueue commands to the watch runtime/resource manager.
class LvglView {
public:
    LvglView(lv_obj_t* parent, ViewActions actions);
    ~LvglView();
    LvglView(const LvglView&) = delete;
    LvglView& operator=(const LvglView&) = delete;
    void render(const Dashboard& dashboard);
    lv_obj_t* root() const { return root_; }
    lv_obj_t* tools_button() const { return tools_; }
private:
    static void event(lv_event_t* event);
    lv_obj_t* root_ = nullptr;
    lv_obj_t* count_ = nullptr;
    lv_obj_t* breakdown_ = nullptr;
    lv_obj_t* status_ = nullptr;
    lv_obj_t* toggle_ = nullptr;
    lv_obj_t* toggle_label_ = nullptr;
    lv_obj_t* background_ = nullptr;
    lv_obj_t* home_ = nullptr;
    lv_obj_t* source_ = nullptr;
    lv_obj_t* tools_ = nullptr;
    AppState state_ = AppState::Idle;
    ViewActions actions_;
};
}
