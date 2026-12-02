// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "core/runtime/runtime.hpp"
#include "watch_shell/watch_shell.hpp"
#include "spectrum_view/spectrum_view.hpp"
#include "timepieces/view.hpp"
#include "wardrive_browser/browser.hpp"
#include "manual_time/view.hpp"
#include "service_settings/view.hpp"
#include "framework/owned.hpp"
#include "wardrive_app/application.hpp"
#include <functional>
#include <memory>
#include <new>
#include <utility>

namespace field_ui { class Workspace; struct Model; struct Context; struct Action; }
namespace watch_ui {
template<class T>using ViewPtr=ui_framework::ViewPtr<T>;
using ui_framework::make_view;
struct Actions {
    std::function<void(watch::CommandType)> runtime;
    std::function<void(const timepieces_ui::Command&)> timepiece;
    std::function<void(unsigned)> source;
    std::function<void(spectrum_view::Action)> spectrum_option;
    std::function<void(const wardrive_browser::Action&)> browser;
    // Copy to bounded application queues. Consumers wipe owned service payloads.
    std::function<bool(const manual_time_ui::Command&)> manual;
    std::function<void(const service_settings::Command&)> service;
    std::function<bool(const field_ui::Action&)> field;
    std::function<bool(watch::CommandType)> try_runtime;
    std::function<bool(unsigned)> try_source;
    std::function<bool(spectrum_view::Action)> try_spectrum;
    ui_framework::LifecycleHooks lifecycle;
};
class Application {
public:
    Application(lv_obj_t* parent, Actions actions);
    ~Application();
    Application(const Application&) = delete;
    Application& operator=(const Application&) = delete;
    void update(const watch::RuntimeSnapshot&, const watch_shell::ViewModel&,
                const timepieces_ui::Model&, const spectrum_view::Frame&,
                const wardrive_browser::Model* browser = nullptr,
                const manual_time_ui::Model* manual = nullptr,
                const service_settings::Model* services = nullptr,
                const field_ui::Model* field = nullptr,
                const wardrive::PrivacyPolicy* privacy = nullptr,
                const field_ui::Context* field_context = nullptr);
    // LVGL task: call BEFORE display sleep or externally hiding this root.
    void prepare_sleep();
    void clear_private_inputs();
    void resume();
    watch_shell::Shell& shell() { return shell_; }
    spectrum_view::View& spectrum() { ensure_spectrum(); return *spectrum_; }
    timepieces_ui::View& timepieces() { ensure_timepieces(); return *timepieces_; }
    manual_time_ui::View& manual_time() { ensure_manual(); return *manual_; }
    service_settings::View& services() { ensure_services(); return *services_; }
    wardrive_ui::Application& wardrive_app() {ensure_app();return *app_;}
    field_ui::Route wardrive_route()const{return app_state_.navigation.route();}
    std::uint64_t wardrive_scope()const{return app_state_.navigation.generation();}
    lv_obj_t* service_tab(service_settings::Page) const;
    lv_obj_t* root() const { return root_; }
    std::size_t resident_tools() const { return bool(app_)+bool(spectrum_)+bool(timepieces_)+bool(manual_)+bool(services_); }
private:
    void ensure_app();
    static bool app_runtime(void*,watch::CommandType);
    static bool app_source(void*,unsigned);
    static bool app_spectrum(void*,spectrum_view::Action);
    void ensure_spectrum();
    void ensure_timepieces();
    void ensure_manual();
    void ensure_services();
    void retire_tools(watch::Page, bool preempt);
    void allocation_failure(const watch::RuntimeSnapshot&,const watch_shell::ViewModel&,const timepieces_ui::Model&);
    static void shell_action(void*, watch_shell::Action);
    static void spectrum_action(void*, spectrum_view::Action);
    static void timepiece_action(void*, const timepieces_ui::Command&);
    static bool manual_action(void*, const manual_time_ui::Command&);
    static void service_action(void*, const service_settings::Command&);
    static bool field_action(void*, const field_ui::Action&);
    static void event(lv_event_t*);
    void post(watch::CommandType command);
    void leave_services(bool preserve_public_page = false);
    void navigate_service(service_settings::Page);
    lv_obj_t* root_;
    Actions actions_;
    watch_shell::Shell shell_;
    ui_framework::Lifecycle lifecycle_;
    wardrive_ui::State app_state_;
    ViewPtr<wardrive_ui::Application> app_;
    bool service_return_wardrive_=false;
    ViewPtr<spectrum_view::View> spectrum_;
    ViewPtr<timepieces_ui::View> timepieces_;
    ViewPtr<manual_time_ui::View> manual_;
    ViewPtr<service_settings::View> services_;
    std::array<lv_obj_t*, 3> service_tabs_{};
    lv_obj_t* alert_ = nullptr;
    lv_obj_t* dismiss_ = nullptr;
    lv_obj_t* snooze_ = nullptr;
    watch::Page previous_page_ = watch::Page::Home;
    timepieces_ui::Page next_timepieces_page_ = timepieces_ui::Page::Menu;
    service_settings::Page service_resume_page_ = service_settings::Page::Services;
    bool manual_visible_ = false, services_visible_ = false, sleeping_ = false;
};
}
