// SPDX-License-Identifier: GPL-3.0-only
#include "watch_application.hpp"
#include "field_ui/workspace.hpp"
#include <utility>

namespace watch_ui {
namespace {
lv_obj_t* container(lv_obj_t* parent) {
    auto* root = lv_obj_create(parent);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, 410, 502);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    return root;
}
}
void Application::ensure_app(){
    if(!app_&&root_)app_=make_view<wardrive_ui::Application>(root_,app_state_,
        wardrive_ui::Actions{{this,app_runtime,app_source,app_spectrum},{field_action,this}});
}
bool Application::app_runtime(void* context,watch::CommandType command){
    auto& self=*static_cast<Application*>(context);
    const bool accepted=self.actions_.try_runtime?self.actions_.try_runtime(command):
        self.actions_.runtime?(self.actions_.runtime(command),true):false;
    if(accepted&&command==watch::CommandType::OpenServices)self.service_return_wardrive_=true;
    return accepted;
}
bool Application::app_source(void* context,unsigned source){
    auto& self=*static_cast<Application*>(context);
    return self.actions_.try_source?self.actions_.try_source(source):
        self.actions_.source?(self.actions_.source(source),true):false;
}
bool Application::app_spectrum(void* context,spectrum_view::Action action){
    auto& self=*static_cast<Application*>(context);
    return self.actions_.try_spectrum?self.actions_.try_spectrum(action):
        self.actions_.spectrum_option?(self.actions_.spectrum_option(action),true):false;
}
namespace {
void visible(lv_obj_t* object, bool show) {
    if (!object) return;
    if (show) lv_obj_remove_flag(object, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}
}
Application::Application(lv_obj_t* parent, Actions actions)
    : root_(container(parent)), actions_(std::move(actions)),
      shell_(root_, {shell_action, this}),lifecycle_(actions_.lifecycle) {
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    lv_obj_add_event_cb(root_, event, LV_EVENT_GESTURE, this);
    alert_ = container(root_);
    lv_obj_set_style_bg_color(alert_, lv_color_hex(0x380d16), 0);
    lv_obj_set_style_bg_opa(alert_, LV_OPA_COVER, 0);
    auto* label = lv_label_create(alert_);
    lv_label_set_text(label, "ALARM / TIMER");
    lv_obj_set_style_text_color(label, lv_color_white(), 0);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_28, 0);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 100);
    auto make_button = [this](const char* text, int y) {
        auto* button = lv_button_create(alert_);
        lv_obj_set_size(button, 340, 64);
        lv_obj_align(button, LV_ALIGN_TOP_MID, 0, y);
        auto* caption = lv_label_create(button);
        lv_label_set_text(caption, text);
        lv_obj_center(caption);
        lv_obj_add_event_cb(button, event, LV_EVENT_CLICKED, this);
        return button;
    };
    dismiss_ = make_button("Dismiss", 230);
    snooze_ = make_button("Snooze daily alarm", 320);
    visible(alert_, false);
}

void Application::ensure_spectrum() {
    if (!spectrum_ && root_) spectrum_ = make_view<spectrum_view::View>(root_, spectrum_view::Actions{spectrum_action, this});
}
void Application::ensure_timepieces() {
    if (!timepieces_ && root_) timepieces_ = make_view<timepieces_ui::View>(root_, timepieces_ui::Actions{timepiece_action, this});
}
void Application::ensure_manual() {
    if (!manual_ && root_) manual_ = make_view<manual_time_ui::View>(root_, manual_time_ui::Actions{manual_action, this});
}
void Application::ensure_services() {
    if (services_ || !root_) return;
    services_ = make_view<service_settings::View>(root_, service_settings::Actions{service_action, this});
    visible(services_->element(service_settings::Element::Header), false);
    constexpr const char* tabs[] = {"API keys", "Wi-Fi", "Runs"};
    for (std::size_t i = 0; i < service_tabs_.size(); ++i) {
        auto* tab = service_tabs_[i] = lv_button_create(services_->root());
        lv_obj_set_pos(tab, static_cast<int>(i) * 138, 0);
        lv_obj_set_size(tab, 134, 44);
        lv_obj_set_style_radius(tab, 0, 0);
        lv_obj_set_style_pad_all(tab, 0, 0);
        lv_obj_set_style_border_width(tab, 0, 0);
        lv_obj_set_style_shadow_width(tab, 0, 0);
        lv_obj_set_style_bg_color(tab, lv_color_hex(0x183343), 0);
        auto* caption = lv_label_create(tab);
        lv_label_set_text(caption, tabs[i]);
        lv_obj_center(caption);
        lv_obj_add_event_cb(tab, event, LV_EVENT_CLICKED, this);
    }
    services_->leave();
    visible(services_->root(), false);
}
void Application::retire_tools(watch::Page page, bool preempt) {
    if((page!=watch::Page::Wardrive&&page!=watch::Page::Observations)||sleeping_){
        if(app_)app_->suspend();
        app_.reset();
    }
    if (page != watch::Page::Spectrum) spectrum_.reset();
    if (page != watch::Page::Timepieces) timepieces_.reset();
    if (page != watch::Page::ManualTime || preempt) manual_.reset();
    if (page != watch::Page::Services || preempt) {
        if (services_) services_->leave();
        services_.reset(); service_tabs_.fill(nullptr);
    }
}
Application::~Application() {
    if (services_) services_->leave();
    if (root_) lv_obj_delete(root_);
}
bool Application::field_action(void* context,const field_ui::Action& action) {
    auto* self=static_cast<Application*>(context);
    if(action.kind==field_ui::Kind::Home) {self->post(watch::CommandType::Home);return true;}
    if(action.kind==field_ui::Kind::Start) {self->post(watch::CommandType::OpenWardrive);return true;}
    if(action.kind==field_ui::Kind::Stop) {self->post(watch::CommandType::StopWardrive);return true;}
    if(action.kind==field_ui::Kind::Back&&action.route==field_ui::Route::Dashboard) {
        self->post(watch::CommandType::OpenWardrive);return true;
    }
    const auto callback=self->actions_.field;return callback&&callback(action);
}
void Application::post(watch::CommandType command) {
    const auto callback = actions_.runtime;
    if (command != watch::CommandType::OpenServices) leave_services();
    if (command != watch::CommandType::OpenManualTime) {
        if (manual_) visible(manual_ ? manual_->root() : nullptr, false);
        manual_visible_ = false;
    }
    if (callback) callback(command);
}
lv_obj_t* Application::service_tab(service_settings::Page page) const {
    if (!root_ || !services_ || !services_->root()) return nullptr;
    const auto i = page == service_settings::Page::Services ? 0 :
                   page == service_settings::Page::Network ? 1 :
                   page == service_settings::Page::Runs ? 2 : 3;
    return i < 3 ? service_tabs_[i] : nullptr;
}
void Application::leave_services(bool preserve_public_page) {
    if (!services_) return;
    const auto page = services_->page();
    service_resume_page_ = preserve_public_page &&
        static_cast<unsigned>(page) <= static_cast<unsigned>(service_settings::Page::RunDetail) ?
        page : service_settings::Page::Services;
    services_->leave();
    visible(services_ ? services_->root() : nullptr, false);
    services_visible_ = false;
}
void Application::prepare_sleep() {
    lifecycle_.suspend();
    leave_services(true);
    if (manual_) visible(manual_ ? manual_->root() : nullptr, false);
    manual_visible_ = false;
    sleeping_ = true;
    retire_tools(watch::Page::Home, true);
}
void Application::clear_private_inputs() {
    lifecycle_.suspend();
    if(app_)app_->suspend();
    leave_services();
    if (manual_) visible(manual_->root(), false);
    manual_visible_ = false;
}
void Application::resume() { sleeping_ = false;lifecycle_.resume(); }
void Application::navigate_service(service_settings::Page page) {
    if (!root_ || !services_ || !services_visible_ || sleeping_) return;
    services_->leave();
    services_->show(page);
    service_resume_page_ = page;
    service_settings::Command command;
    command.kind = service_settings::Kind::Navigate;
    command.page = page;
    const auto callback = actions_.service;
    if (callback) callback(command);
}
void Application::shell_action(void* context, watch_shell::Action action) {
    auto* self = static_cast<Application*>(context);
    switch (action) {
        case watch_shell::Action::Home: self->post(watch::CommandType::Home); break;
        case watch_shell::Action::OpenWardrive: self->post(watch::CommandType::OpenWardrive); break;
        case watch_shell::Action::OpenSpectrum: self->post(watch::CommandType::OpenSpectrum); break;
        case watch_shell::Action::OpenTimepieces: self->post(watch::CommandType::OpenTimepieces); break;
    }
}
void Application::spectrum_action(void* context, spectrum_view::Action action) {
    auto* self = static_cast<Application*>(context);
    switch (action) {
        case spectrum_view::Action::Home: self->post(watch::CommandType::Home); break;
        case spectrum_view::Action::StartLoRa: self->post(watch::CommandType::StartLoRaSurvey); break;
        case spectrum_view::Action::Stop: self->post(watch::CommandType::StopSpectrum); break;
        default: {
            const auto callback = self->actions_.spectrum_option;
            if (callback) callback(action);
        }
    }
}
void Application::timepiece_action(void* context, const timepieces_ui::Command& command) {
    auto* self = static_cast<Application*>(context);
    if (command.kind == timepieces_ui::Kind::Home) {
        self->post(watch::CommandType::Home);
        return;
    }
    if (command.kind == timepieces_ui::Kind::OpenManualTime) {
        self->post(watch::CommandType::OpenManualTime);
        return;
    }
    if (command.kind == timepieces_ui::Kind::OpenServices) {
        self->post(watch::CommandType::OpenServices);
        return;
    }
    const auto callback = self->actions_.timepiece;
    if (callback) callback(command);
}
bool Application::manual_action(void* context, const manual_time_ui::Command& command) {
    auto* self = static_cast<Application*>(context);
    const auto callback = self->actions_.manual;
    const bool accepted = callback && callback(command);
    if (!accepted) return false;
    if (command.kind == manual_time_ui::Kind::Cancel) {
        self->next_timepieces_page_ = timepieces_ui::Page::Menu;
        self->post(watch::CommandType::OpenTimepieces);
    }
    return true;
}
void Application::service_action(void* context, const service_settings::Command& command) {
    auto* self = static_cast<Application*>(context);
    if (command.kind == service_settings::Kind::Home) {
        self->post(watch::CommandType::Home);
        return;
    }
    if (command.kind == service_settings::Kind::BackSettings) {
        if(self->service_return_wardrive_){
            self->service_return_wardrive_=false;
            self->post(watch::CommandType::OpenWardrive);return;
        }
        self->next_timepieces_page_ = timepieces_ui::Page::Settings;
        self->post(watch::CommandType::OpenTimepieces);
        return;
    }
    const auto callback = self->actions_.service;
    if (callback) callback(command);
}
void Application::event(lv_event_t* e) {
    auto* self = static_cast<Application*>(lv_event_get_user_data(e));
    auto* target = lv_event_get_target_obj(e);
    if (lv_event_get_code(e) == LV_EVENT_DELETE && target == self->root_) {
        if (self->services_) self->services_->leave();
        self->service_tabs_.fill(nullptr);
        self->root_ = nullptr;
        self->alert_ = nullptr;
        return;
    }
    if (lv_event_get_code(e) == LV_EVENT_GESTURE) {
        auto* input = lv_indev_active();
        if (!input) return;
        if (lv_indev_get_gesture_dir(input) == LV_DIR_RIGHT)
            self->post(watch::CommandType::Home);
        else if (lv_indev_get_gesture_dir(input) == LV_DIR_LEFT &&
                 self->previous_page_ == watch::Page::Home)
            self->post(watch::CommandType::Launcher);
        return;
    }
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !lv_obj_is_visible(target)) return;
    for (std::size_t i = 0; i < self->service_tabs_.size(); ++i) {
        if (target != self->service_tabs_[i]) continue;
        const auto page = i == 0 ? service_settings::Page::Services :
                          i == 1 ? service_settings::Page::Network : service_settings::Page::Runs;
        self->navigate_service(page);
        return;
    }
    timepieces_ui::Command command;
    command.kind = target == self->snooze_ ? timepieces_ui::Kind::Snooze :
                                           timepieces_ui::Kind::Dismiss;
    const auto callback = self->actions_.timepiece;
    if (callback) callback(command);
}
void Application::allocation_failure(const watch::RuntimeSnapshot& runtime,const watch_shell::ViewModel& watch,
                                     const timepieces_ui::Model& pieces) {
    clear_private_inputs();retire_tools(watch::Page::Home,true);
    auto failure_watch=watch;failure_watch.activity="Tool allocation failed; Home available";
    shell_.update(failure_watch);shell_.show_home();visible(shell_.root(),true);
    visible(alert_,runtime.alarm);visible(snooze_,pieces.pieces.ringing&&pieces.pieces.alarm.enabled);
    if(runtime.alarm)lv_obj_move_foreground(alert_);
    previous_page_=watch::Page::Home;
}
void Application::update(const watch::RuntimeSnapshot& runtime,
                         const watch_shell::ViewModel& watch,
                         const timepieces_ui::Model& pieces,
                         const spectrum_view::Frame& frame,
                         const wardrive_browser::Model* browser,
                         const manual_time_ui::Model* manual,
                         const service_settings::Model* services,
                         const field_ui::Model* field,
                         const wardrive::PrivacyPolicy* privacy,
                         const field_ui::Context* field_context) {
    if (!root_) return;
    const bool page_changed = runtime.page != previous_page_;
    const auto application=runtime.page==watch::Page::Wardrive||runtime.page==watch::Page::Observations?
        ui_framework::ApplicationId::Wardrive:runtime.page==watch::Page::Spectrum?ui_framework::ApplicationId::Spectrum:
        runtime.page==watch::Page::Timepieces?ui_framework::ApplicationId::Timepieces:
        runtime.page==watch::Page::ManualTime?ui_framework::ApplicationId::ManualTime:
        runtime.page==watch::Page::Services?ui_framework::ApplicationId::Services:ui_framework::ApplicationId::Watch;
    lifecycle_.transition(application);
    if(runtime.alarm||runtime.critical_battery||sleeping_)lifecycle_.suspend();else lifecycle_.resume();
    const bool show_app=(runtime.page==watch::Page::Wardrive||runtime.page==watch::Page::Observations)&&!runtime.alarm&&!sleeping_;
    const bool private_allowed = !runtime.alarm && !runtime.critical_battery && !sleeping_;
    const bool show_manual = runtime.page == watch::Page::ManualTime && private_allowed;
    const bool show_services = runtime.page == watch::Page::Services && private_allowed;
    const bool private_preempted = !private_allowed &&
        (runtime.page == watch::Page::Services || runtime.page == watch::Page::ManualTime);
    if (services_visible_ && !show_services)
        leave_services(runtime.page == watch::Page::Services);
    retire_tools(runtime.page, !private_allowed);
    try {
        if (show_app) ensure_app();
        if (runtime.page == watch::Page::Spectrum) ensure_spectrum();
        if (runtime.page == watch::Page::Timepieces) ensure_timepieces();
        if (show_manual) ensure_manual();
        if (show_services) ensure_services();
    } catch (const std::bad_alloc&) {
        allocation_failure(runtime,watch,pieces);
        return;
    }
    manual_time_ui::Model manual_model;
    if (manual) manual_model = *manual;
    const bool manual_available = manual && static_cast<bool>(actions_.manual);
    if (!manual_available) manual_model.error = manual_time::Error::Environment;
    if (show_manual && !manual_visible_) manual_->open(manual_model);
    else if (show_manual) manual_->update(manual_model);
    if (show_manual && !manual_available && manual_ && manual_->root()) {
        lv_obj_add_state(manual_->element(manual_time_ui::Element::Save), LV_STATE_DISABLED);
        lv_obj_add_state(manual_->element(manual_time_ui::Element::SyncNow), LV_STATE_DISABLED);
    }
    service_settings::Model service_model;
    if (services) service_model = *services;
    const bool services_available = services && static_cast<bool>(actions_.service);
    service_model.secrets_entry_allowed = services_available && service_model.secrets_entry_allowed;
    if (!services_available) service_model.result = service_settings::Result::Failed;
    if (show_services) services_->update(service_model);
    if (show_services && !services_visible_) {
        services_->show(service_resume_page_);
        services_visible_ = true;
    }
    if (show_services && services_->root()) {
        if (!services_available)
            for (const auto element : {service_settings::Element::VaultAction,
                 service_settings::Element::UploadConfirm, service_settings::Element::DeleteConfirm})
                lv_obj_add_state(services_->element(element), LV_STATE_DISABLED);
    }
    shell_.update(watch);
    visible(app_?app_->root():nullptr,show_app);
    (void)browser;
    if (runtime.page == watch::Page::Timepieces) timepieces_->update(pieces);
    if (runtime.page == watch::Page::Spectrum) spectrum_->update(frame);
    if (show_app) {
            auto context=field_context?*field_context:field_ui::Context{};
            if(!context.live)context.live=&runtime.wardrive;
            if(!context.spectrum)context.spectrum=&frame;
            context.conditions.battery_critical=runtime.critical_battery;
            context.conditions.watch_alert=runtime.alarm;
            try {
                if(page_changed&&runtime.page==watch::Page::Observations)app_->open(field_ui::Route::LiveObservations);
                app_->update(field,privacy,context);
            }
            catch(const std::bad_alloc&) {allocation_failure(runtime,watch,pieces);return;}
    }
    visible(shell_.root(), runtime.page == watch::Page::Home ||
                           runtime.page == watch::Page::Launcher || private_preempted);
    if (private_preempted) shell_.show_home();
    visible(spectrum_ ? spectrum_->root() : nullptr, runtime.page == watch::Page::Spectrum);
    visible(timepieces_ ? timepieces_->root() : nullptr, runtime.page == watch::Page::Timepieces);
    visible(manual_ ? manual_->root() : nullptr, show_manual);
    visible(services_ ? services_->root() : nullptr, show_services);
    manual_visible_ = show_manual;
    if (page_changed) {
        if (runtime.page == watch::Page::Home) shell_.show_home();
        if (runtime.page == watch::Page::Launcher) shell_.show_launcher();
        if (runtime.page == watch::Page::Timepieces) {
            timepieces_->show(next_timepieces_page_);
            next_timepieces_page_ = timepieces_ui::Page::Menu;
        }
        auto* active = runtime.page == watch::Page::Wardrive && app_ ? app_->root() :
                       runtime.page == watch::Page::Spectrum ? spectrum_->root() :
                       runtime.page == watch::Page::Timepieces ? timepieces_->root() :
                       runtime.page == watch::Page::ManualTime && manual_ ? manual_->root() :
                       runtime.page == watch::Page::Services && services_ ? services_->root() :
                       runtime.page == watch::Page::Observations && app_ ? app_->root() : shell_.root();
        if (active && !runtime.alarm && !app_state_.settings.reduced_motion) lv_obj_fade_in(active, 120, 0);
    }
    previous_page_ = runtime.page;
    visible(alert_, runtime.alarm);
    visible(snooze_, pieces.pieces.ringing && pieces.pieces.alarm.enabled);
    if (runtime.alarm) lv_obj_move_foreground(alert_);
}
}
