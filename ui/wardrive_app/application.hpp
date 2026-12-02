// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "framework/navigation.hpp"
#include "framework/owned.hpp"
#include "wardrive_app/dispatch.hpp"
#include "field_ui/workspace.hpp"

namespace wardrive_ui {
struct State {
    ui_framework::Navigator<field_ui::Route> navigation{field_ui::Route::Dashboard};
    field_ui::PublicSettings settings;
    std::array<int,static_cast<unsigned>(field_ui::Route::Count)> scroll{};
    std::array<std::uint64_t,static_cast<unsigned>(field_ui::Route::Count)> route_ids{};
    std::array<char,65> live_search{};
    int live_type=-1;
    std::size_t live_page=0,radar_page=0,channel_page=0,satellite_page=0;
    std::uint64_t next_command=0,revision=1;
    std::uint64_t privacy_revision=0,media_generation=0;
    bool settings_loaded=false,settings_dirty=false,settings_durable=false;
    bool awaiting_quiescence=false;
};
struct Actions {Ports ports;field_ui::Actions worker;};
// Serialized LVGL owner. Context pointers are consumed only during update;
// no borrowed worker/source/receiver pointers survive a frame.
class Application {
public:
    Application(lv_obj_t*,State&,Actions);
    ~Application();
    Application(const Application&)=delete;
    Application& operator=(const Application&)=delete;
    void update(const field_ui::Model*,const wardrive::PrivacyPolicy*,const field_ui::Context&);
    bool open(field_ui::Route,std::uint64_t id=0);
    void suspend();
    field_ui::Route route()const{return state_.navigation.route();}
    lv_obj_t* root()const{return root_;}
    field_ui::Surface* surface()const{return surface_?surface_.get():workspace_?workspace_->surface():nullptr;}
    field_ui::Workspace* workspace()const{return workspace_.get();}
    const field_ui::Model& view_model()const{return *view_;}
    const State& state()const{return state_;}
private:
    static void root_event(lv_event_t*);
    static bool action(void*,const field_ui::Action&);
    bool handle(field_ui::Action);
    bool submit(field_ui::Action,field_ui::Route expected=field_ui::Route::Count);
    void cancel_scope(bool close_owner=false);
    void save_scroll();
    void clear_views();
    void local_surface();
    void render_local(const field_ui::Context&);
    void render_live(const field_ui::Context&);
    void render_waiting(const field_ui::Context&);
    void synchronize(const field_ui::Model*,const wardrive::PrivacyPolicy*,const field_ui::Context&);
    void synchronize_selection(const field_ui::Model&);
    void set_notice(const char*);
    ui_framework::Availability intent(Intent,unsigned source=0);
    bool storage_route()const;
    State& state_;
    Actions actions_;
    lv_obj_t* root_=nullptr;
    ui_framework::ViewPtr<field_ui::Model> view_;
    ui_framework::ViewPtr<field_ui::Surface> surface_;
    ui_framework::ViewPtr<field_ui::Workspace> workspace_;
    ui_framework::Conditions conditions_;
    std::array<unsigned,16> source_ids_{};
    std::uint64_t source_mask_=0,policy_revision_=0,backend_generation_=0,backend_privacy_=0;
    std::uint64_t attempted_scope_=0;
    std::size_t source_count_=0;
    bool bound_=false,owner_ready_=false,can_retry_=false;
    bool reconnect_=false,esp_available_=false,lora_available_=false,dirty_=true;
    bool waiting_=false;
    std::array<char,129> notice_{};
    field_ui::Route rendered_route_=field_ui::Route::Count;
    std::uint64_t rendered_revision_=0,rendered_context_=0;
    struct Pending {
        field_ui::Kind kind=field_ui::Kind::Cancel;
        std::uint64_t command=0,scope=0;
        field_ui::Route expected=field_ui::Route::Count;
    } pending_;
    std::optional<field::storage::PersistentRow> live_selected_;
    std::array<char,65> selection_key_{};
    wardrive::SignalType selection_type_=wardrive::SignalType::Wifi;
    bool selection_pending_=false,selection_submitted_=false,history_after_selection_=false;
};
}
