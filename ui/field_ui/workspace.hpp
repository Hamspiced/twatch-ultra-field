// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/controller.hpp"
#include "field_ui/presentation.hpp"
#include "field_map/view.hpp"
#include "service_settings/contracts.hpp"
#include "wardrive/app.hpp"
#include "classify/classify.hpp"
#include "gnss_diagnostics/diagnostics.hpp"
#include "framework/capability.hpp"

namespace field_ui {
struct Context {
    bool privacy_ready=true,defer_map=false;
    std::uint64_t revision=0;
    const service_settings::Model* sessions=nullptr;
    const wardrive::Dashboard* live=nullptr;
    const wardrive::ObservationStore* live_contacts=nullptr;
    const wardrive::classify::Result* identification=nullptr;
    std::string_view identification_key;
    std::optional<wardrive::SignalType> identification_type;
    const wardrive::SourceInfo* sources=nullptr;
    std::size_t source_count=0;
    unsigned selected_source=0;
    const spectrum_view::Frame* spectrum=nullptr;
    const watch_time::Output* gnss=nullptr;
    const field::gnss::Snapshot* receiver=nullptr;
    const field_map::Frame* map=nullptr;
    const char* receiver_status=nullptr;
    bool can_import=false,can_export=false,can_history=false,can_services=false;
    bool can_map=false,can_reconnect=false,can_peak=false,can_floor=false,can_occupancy=false;
    bool can_private_backup=false;
    const char* owner_status=nullptr;
    bool can_retry_owner=false;
    bool can_edit_privacy=true;
    ui_framework::Conditions conditions;
    bool retention_ready=false,owner_ready=false,owner_closed=false;
    const wardrive::PrivacyPolicy* live_privacy=nullptr;
    const char* logging_status=nullptr;
    std::uint64_t rejected_ui_scope=0,rejected_ui_command=0;
    std::uint64_t media_generation=0;
};
// UI-only. Model/policy/context snapshots must remain immutable during update;
// the parent copies worker responses before this call. Every label copies text.
class Workspace {
public:
    Workspace(lv_obj_t*,Actions);
    ~Workspace();
    Workspace(const Workspace&)=delete;
    Workspace& operator=(const Workspace&)=delete;
    void update(const Model&,const wardrive::PrivacyPolicy&,const Context& = {});
    void unavailable(const Context&);
    void leave(bool cancel_owner=true);
    lv_obj_t* root() const{return root_;}
    Surface* surface() const{return surface_;}
    field_map::View* map() const{return map_;}
private:
    static void root_event(lv_event_t*);
    static bool map_action(void*,const field_map::Action&);
    void render(const Model&,const wardrive::PrivacyPolicy&,const Context&);
    void rows(const Model&,const wardrive::PrivacyPolicy&);
    void detail(const Model&,const wardrive::PrivacyPolicy&,const Context&);
    void statistics(const Model&);
    void services(const Model&,const Context&);
    void radar(const Model&,const wardrive::PrivacyPolicy&,const Context&);
    void channels(const Model&,const wardrive::PrivacyPolicy&,const Context&);
    void retire();
    lv_obj_t* root_=nullptr;
    Surface* surface_=nullptr;
    field_map::View* map_=nullptr;
    std::uint16_t* radar_pixels_=nullptr;
    Actions actions_;
    Route route_=Route::Dashboard;
    std::uint32_t map_types_=7,map_categories_=UINT32_MAX;
    std::array<std::uint16_t,4*234> channel_counts_{};
    std::uint64_t generation_=0,revision_=0,context_revision_=0,privacy_revision_=0;
    bool waiting_=false;
};
}
