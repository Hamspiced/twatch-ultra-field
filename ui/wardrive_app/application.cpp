// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive_app/application.hpp"
#include "field_ui/gnss_presentation.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace wardrive_ui {
using R=field_ui::Route;using K=field_ui::Kind;using F=field_ui::Field;
namespace {
bool local_route(R route){
    switch(route){
    case R::Dashboard:case R::Tools:case R::LiveObservations:case R::LiveDetail:
    case R::Radar:case R::Channels:case R::Gnss:case R::Satellites:case R::Sources:
    case R::Themes:case R::Providers:case R::Analysis:return true;
    default:return false;
    }
}
bool contains(std::string_view text,std::string_view needle){
    return std::search(text.begin(),text.end(),needle.begin(),needle.end(),[](unsigned char a,unsigned char b){
        return std::tolower(a)==std::tolower(b);
    })!=text.end();
}
}
Application::Application(lv_obj_t* parent,State& state,Actions actions)
    :state_(state),actions_(actions),view_(ui_framework::make_view<field_ui::Model>()){
    root_=lv_obj_create(parent);lv_obj_remove_style_all(root_);lv_obj_set_size(root_,410,502);
    lv_obj_remove_flag(root_,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(root_,root_event,LV_EVENT_DELETE,this);
}
Application::~Application(){clear_views();if(root_)lv_obj_delete(root_);}
void Application::root_event(lv_event_t* event){static_cast<Application*>(lv_event_get_user_data(event))->root_=nullptr;}
void Application::set_notice(const char* text){
    std::snprintf(notice_.data(),notice_.size(),"%s",text?text:"");++state_.revision;dirty_=true;
}
void Application::save_scroll(){
    if(auto* current=surface())state_.scroll[static_cast<unsigned>(route())]=lv_obj_get_scroll_y(current->body());
}
void Application::clear_views(){
    surface_.reset();if(workspace_)workspace_->leave(false);workspace_.reset();
}
void Application::cancel_scope(bool close_owner){
    if(close_owner&&(bound_||pending_.command)&&actions_.worker.enqueue&&state_.next_command!=UINT64_MAX){
        field_ui::Action cancel;cancel.kind=K::Cancel;cancel.route=route();
        cancel.ui_scope=state_.navigation.generation();cancel.ui_command=++state_.next_command;
        state_.awaiting_quiescence=actions_.worker.enqueue(actions_.worker.context,cancel);
    }
    pending_={};bound_=false;attempted_scope_=0;
}
bool Application::open(R target,std::uint64_t id){
    if(target>=R::Count||target==route())return false;
    save_scroll();cancel_scope();
    if(!state_.navigation.open(target))return false;
    state_.route_ids[static_cast<unsigned>(target)]=id;
    notice_.fill(0);dirty_=true;++state_.revision;return true;
}
void Application::suspend(){
    save_scroll();cancel_scope(true);
    state_.navigation.invalidate();clear_views();dirty_=true;
}
bool Application::storage_route()const{return !local_route(route());}
ui_framework::Availability Application::intent(Intent requested,unsigned source){
    const bool available=source<64&&(source_mask_&(std::uint64_t{1}<<source));
    auto result=dispatch(actions_.ports,requested,conditions_,source,available,esp_available_,lora_available_);
    set_notice(result?"Request queued; waiting for the actual owner":result.text());
    return result;
}
bool Application::submit(field_ui::Action request,R expected){
    const bool edit=request.kind==K::EditText||request.kind==K::EditChoice||request.kind==K::Toggle;
    if(pending_.command&&!(edit&&pending_.kind==K::EditText)){set_notice("Owner request pending; Back and Home remain available");return false;}
    if(request.kind!=K::EnterRoute&&!bound_){set_notice("Waiting for this view's current owner snapshot");return false;}
    if(state_.next_command==UINT64_MAX){set_notice("UI request sequence exhausted; restart required");return false;}
    request.ui_scope=state_.navigation.generation();request.ui_command=++state_.next_command;
    if(!actions_.worker.enqueue||!actions_.worker.enqueue(actions_.worker.context,request)){
        set_notice("Command queue or owner busy; retry explicitly");return false;
    }
    pending_={request.kind,request.ui_command,request.ui_scope,expected};
    dirty_=true;return true;
}
void Application::synchronize_selection(const field_ui::Model& model){
    if(!selection_pending_||!bound_)return;
    if(!selection_submitted_&&!pending_.command){
        field_ui::Action request;request.kind=K::SelectKey;request.route=route();
        request.generation=backend_generation_;request.privacy_revision=backend_privacy_;
        request.assign(selection_key_.data());request.value=static_cast<int>(selection_type_);
        selection_submitted_=submit(request,R::Detail);return;
    }
    if(selection_submitted_&&!pending_.command&&!model.busy){
        const bool found=model.selected&&model.selected->latest.key==selection_key_.data()&&
            model.selected->latest.type==selection_type_;
        selection_pending_=selection_submitted_=false;
        if(found&&history_after_selection_){history_after_selection_=false;open(R::History);}
        else if(!found){history_after_selection_=false;set_notice("This live key has no current stored history");}
    }
}
void Application::synchronize(const field_ui::Model* model,const wardrive::PrivacyPolicy* policy,
                               const field_ui::Context& context){
    conditions_=context.conditions;owner_ready_=context.owner_ready&&model&&policy&&context.privacy_ready;
    can_retry_=context.can_retry_owner;reconnect_=context.can_reconnect;
    esp_available_=context.spectrum&&context.spectrum->esp_available;
    lora_available_=context.spectrum&&context.spectrum->lora_available;
    source_count_=0;source_mask_=0;
    for(std::size_t i=0;context.sources&&i<std::min<std::size_t>(context.source_count,16);++i){
        const auto& source=context.sources[i];source_ids_[source_count_++]=source.id;
        if(source.available&&source.id<64)source_mask_|=std::uint64_t{1}<<source.id;
    }
    const auto revision=policy&&context.privacy_ready?policy->revision():
        context.live_privacy?context.live_privacy->revision():0;
    if((state_.privacy_revision&&revision!=state_.privacy_revision)||
       (state_.media_generation&&context.media_generation!=state_.media_generation)){
        if(storage_route()||route()==R::LiveDetail)state_.navigation.home();
        else state_.navigation.invalidate();
        state_.route_ids.fill(0);pending_={};attempted_scope_=0;live_selected_.reset();
        bound_=false;selection_pending_=selection_submitted_=history_after_selection_=false;
        selection_key_.fill(0);state_.live_search.fill(0);state_.live_type=-1;
        state_.live_page=state_.radar_page=state_.channel_page=state_.satellite_page=0;
        field_ui::reset_owned_value(*view_);clear_views();state_.scroll.fill(0);dirty_=true;
        set_notice("Privacy changed; stale selections and prepared views were invalidated");
    }
    policy_revision_=revision;
    state_.privacy_revision=revision;state_.media_generation=context.media_generation;
    if(state_.awaiting_quiescence&&context.owner_closed)state_.awaiting_quiescence=false;
    if(pending_.command&&context.rejected_ui_scope==pending_.scope&&context.rejected_ui_command==pending_.command){
        pending_={};set_notice("Owner could not accept the request; retry after cleanup");
    }
    if(pending_.command&&!owner_ready_&&context.owner_closed&&can_retry_){
        pending_={};set_notice("Owner closed without a current result; retry storage explicitly");
    }
    if(owner_ready_){
        if(!state_.settings_dirty&&(!state_.settings_loaded||model->settings_durable)){
            state_.settings=model->settings;state_.settings_durable=model->settings_durable;state_.settings_loaded=true;
        }
        if(pending_.command&&model->response_ui_scope==pending_.scope&&model->response_ui_command==pending_.command){
            const auto command=pending_;pending_={};dirty_=true;
            if(!model->response_ui_accepted)set_notice(model->status[0]?model->status.data():"Owner rejected a stale or invalid request");
            else if(command.expected!=R::Count&&model->navigation.route()==command.expected){
                save_scroll();state_.navigation.adopt(command.expected,command.scope);
            }
            if(command.kind==K::SavePublicSettings){
                state_.settings_durable=model->settings_durable&&model->settings==state_.settings;
                state_.settings_dirty=!state_.settings_durable;
                set_notice(state_.settings_durable?"Public settings saved and verified on SD":"Settings remain in RAM; save failed");
            }
        }
    }
    bound_=owner_ready_&&model->ui_scope==state_.navigation.generation()&&model->navigation.route()==route();
    if(bound_){
        *view_=*model;backend_generation_=model->navigation.generation();backend_privacy_=policy->revision();
        synchronize_selection(*model);
    }
    if(pending_.kind==K::RetryOwner&&owner_ready_)pending_={};
    if(owner_ready_&&!bound_&&!pending_.command&&!state_.awaiting_quiescence&&
       !conditions_.battery_critical&&!conditions_.watch_alert&&attempted_scope_!=state_.navigation.generation()&&
       (storage_route()||route()==R::Dashboard||route()==R::Themes||route()==R::LiveDetail)){
        field_ui::Action enter;enter.kind=K::EnterRoute;enter.value=static_cast<int>(route());
        enter.id=state_.route_ids[static_cast<unsigned>(route())];enter.privacy_revision=policy->revision();
        attempted_scope_=state_.navigation.generation();submit(enter);
    }
}
bool Application::action(void* context,const field_ui::Action& request){
    return static_cast<Application*>(context)->handle(request);
}
bool Application::handle(field_ui::Action request){
    if(request.kind==K::Home){
        return actions_.ports.runtime&&actions_.ports.runtime(actions_.ports.context,watch::CommandType::Home);
    }
    if(request.kind==K::Back){
        save_scroll();cancel_scope();
        if(!state_.navigation.back())return actions_.ports.runtime&&
            actions_.ports.runtime(actions_.ports.context,watch::CommandType::Home);
        dirty_=true;++state_.revision;notice_.fill(0);return true;
    }
    if(request.route!=route())return false;
    const bool local=local_route(route())||waiting_;
    if(local&&(request.generation!=state_.navigation.generation()||request.privacy_revision!=policy_revision_))
        return false;
    if(!local&&(!bound_||request.generation!=backend_generation_||request.privacy_revision!=backend_privacy_))
        return false;
    if(request.kind==K::Navigate){
        const auto target=static_cast<R>(request.value);
        if(target==R::History&&live_selected_&&(route()==R::LiveDetail)){
            std::snprintf(selection_key_.data(),selection_key_.size(),"%s",live_selected_->latest.key.c_str());
            selection_type_=live_selected_->latest.type;selection_pending_=history_after_selection_=true;
            selection_submitted_=false;return open(R::Detail);
        }
        return open(target,request.id);
    }
    if(request.kind==K::OpenServices||request.kind==K::OpenSpectrum){
        const auto command=request.kind==K::OpenServices?watch::CommandType::OpenServices:watch::CommandType::OpenSpectrum;
        return actions_.ports.runtime&&actions_.ports.runtime(actions_.ports.context,command);
    }
    if(request.kind==K::Start)return bool(intent(Intent::Start));
    if(request.kind==K::Stop)return bool(intent(Intent::Stop));
    if(request.kind==K::Toggle&&request.field==F::Background)
        return bool(intent(request.value?Intent::BackgroundOn:Intent::BackgroundOff));
    if(request.kind==K::SourceSelect)return bool(intent(Intent::SelectSource,static_cast<unsigned>(request.id)));
    if(request.kind==K::SourceReconnect||request.kind==K::AnalysisOption){
        if(request.kind==K::SourceReconnect&&!reconnect_)return false;
        request.ui_scope=state_.navigation.generation();
        return actions_.worker.enqueue&&actions_.worker.enqueue(actions_.worker.context,request);
    }
    if(route()==R::LiveDetail&&request.kind==K::Block){
        if(!live_selected_||!bound_)return false;
        request.kind=K::BlockKey;request.assign(live_selected_->latest.key.c_str());
        request.generation=backend_generation_;request.privacy_revision=backend_privacy_;
        return submit(request);
    }
    if(request.kind==K::EditChoice&&request.field==F::Source){
        return request.value>=0&&std::size_t(request.value)<source_count_&&
            bool(intent(Intent::SelectSource,source_ids_[static_cast<std::size_t>(request.value)]));
    }
    if(request.kind==K::RetryOwner){
        attempted_scope_=0;dirty_=true;notice_.fill(0);
        if(owner_ready_)return true;
        if(!can_retry_||!actions_.worker.enqueue||state_.next_command==UINT64_MAX)return false;
        request.ui_scope=state_.navigation.generation();request.ui_command=++state_.next_command;
        if(!actions_.worker.enqueue(actions_.worker.context,request))return false;
        pending_={K::RetryOwner,request.ui_command,request.ui_scope,R::Count};return true;
    }
    if(route()==R::Themes){
        if(request.kind==K::SetTheme&&request.id<field_ui::theme_names.size())state_.settings.theme=static_cast<field_ui::Theme>(request.id);
        else if(request.kind==K::EditChoice&&request.field==F::TextScale&&request.value>=0&&request.value<=2)
            state_.settings.text_percent=static_cast<std::uint8_t>(100+request.value*25);
        else if(request.kind==K::Toggle&&request.field==F::Units)state_.settings.metric=request.value!=0;
        else if(request.kind==K::Toggle&&request.field==F::ReducedMotion)state_.settings.reduced_motion=request.value!=0;
        else if(request.kind==K::Refresh){
            field_ui::Action save;save.kind=K::SavePublicSettings;save.route=route();
            save.generation=backend_generation_;save.privacy_revision=backend_privacy_;
            save.id=static_cast<unsigned>(state_.settings.theme);save.value=state_.settings.text_percent;
            save.token=(state_.settings.metric?1:0)|(state_.settings.reduced_motion?2:0);
            return submit(save);
        }else return false;
        state_.settings_dirty=true;state_.settings_durable=false;
        set_notice("Display settings applied in RAM; explicitly save to SD");return true;
    }
    if(route()==R::LiveObservations&&request.kind==K::EditText&&request.field==F::Search){
        std::snprintf(state_.live_search.data(),state_.live_search.size(),"%s",request.text.data());
        state_.live_page=0;++state_.revision;dirty_=true;return true;
    }
    if(route()==R::LiveObservations&&request.kind==K::EditChoice&&request.field==F::Type){
        if(request.value<0||request.value>3)return false;
        state_.live_type=request.value-1;state_.live_page=0;++state_.revision;dirty_=true;return true;
    }
    if((route()==R::LiveObservations&&request.kind==K::Select)||
       (route()==R::Radar&&request.kind==K::SelectKey)){
        for(std::size_t i=0;i<view_->page.count;++i){
            const auto& row=view_->page.rows[i];
            const bool selected=request.kind==K::Select?i==request.id:
                row.latest.key==request.text.data()&&static_cast<int>(row.latest.type)==request.value;
            if(selected){live_selected_=row;return open(R::LiveDetail);}
        }
        return false;
    }
    if(request.kind==K::EditChoice&&(request.field==F::RadarPage||request.field==F::ChannelPage)){
        if(request.value<0||request.value>65535)return false;
        auto& page=request.field==F::RadarPage?state_.radar_page:state_.channel_page;
        page=static_cast<std::size_t>(request.value);++state_.revision;dirty_=true;return true;
    }
    if(route()==R::Satellites&&(request.kind==K::Next||request.kind==K::Previous)){
        if(request.kind==K::Next&&state_.satellite_page<7)++state_.satellite_page;
        else if(request.kind==K::Previous&&state_.satellite_page)--state_.satellite_page;
        else return false;
        ++state_.revision;dirty_=true;return true;
    }
    if(route()==R::LiveObservations&&(request.kind==K::Next||request.kind==K::Previous)){
        if(request.kind==K::Next&&state_.live_page<65535)++state_.live_page;
        else if(request.kind==K::Previous&&state_.live_page)--state_.live_page;else return false;
        ++state_.revision;dirty_=true;return true;
    }
    R expected=R::Count;
    if(request.kind==K::Select)expected=route()==R::Sessions?R::SessionDetail:
        route()==R::ProviderSearch||route()==R::ProviderStats||route()==R::Leaderboard?R::ProviderDetail:R::Detail;
    if(request.kind==K::SelectKey||request.kind==K::MapSelect)expected=R::Detail;
    if(request.kind==K::PrepareDelete)expected=R::Delete;
    if(request.kind==K::SaveZone)expected=R::Privacy;
    if(request.kind==K::MapLayers)expected=R::MapLayers;
    if(request.kind==K::MapApplyLayers)expected=R::Map;
    if(request.kind==K::ServiceQuery&&request.id==2)expected=R::Leaderboard;
    if(request.kind==K::Next||request.kind==K::Previous){if(auto* current=surface())current->scroll_to(0);}
    return submit(request,expected);
}
void Application::local_surface(){
    if(workspace_)workspace_->leave(false);
    workspace_.reset();
    if(!surface_)surface_=ui_framework::make_view<field_ui::Surface>(root_,field_ui::Actions{action,this});
    surface_->theme(state_.settings);surface_->begin(route(),state_.navigation.generation(),policy_revision_);
}
void Application::render_waiting(const field_ui::Context& context){
    waiting_=true;
    local_surface();auto& s=*surface_;
    s.card(field_ui::title(route()),pending_.command?"Waiting for this request's owner acknowledgement":"Stored data is not ready");
    if(conditions_.battery_critical)s.note(ui_framework::reason_text(ui_framework::Reason::BatteryCritical));
    else if(conditions_.watch_alert)s.note(ui_framework::reason_text(ui_framework::Reason::WatchAlert));
    if(context.owner_status)s.note(context.owner_status);
    if(notice_[0])s.note(notice_.data());
    s.button("Retry this view / storage",K::RetryOwner,0,!pending_.command&&(owner_ready_||can_retry_));
    s.route("Live receiver status",R::Gnss);s.route("Sources and diagnostics",R::Sources);
    s.route("Wardrive dashboard",R::Dashboard);
    s.note("No stale rows or successful operation are implied by this screen.");s.finish();
}
void Application::render_live(const field_ui::Context& context){
    local_surface();auto& s=*surface_;
    s.edit("Search live cache",F::Search,state_.live_search.data(),64);
    s.choice("Signal type",F::Type,"All\nWi-Fi\nBluetooth\nCell",static_cast<unsigned>(state_.live_type+1));
    s.route("Search stored observations",R::Observations);
    view_->page.count=0;std::size_t eligible=0;
    if(context.retention_ready&&context.live_contacts&&context.live_privacy){
        const auto offset=state_.live_page*8;
        for(const auto& contact:context.live_contacts->contacts()){
            const auto& o=contact.latest;
            if(!context.live_privacy->allows(o)||(state_.live_type>=0&&static_cast<int>(o.type)!=state_.live_type)||
               (!contains(o.key,state_.live_search.data())&&!contains(o.name,state_.live_search.data())))continue;
            if(eligible>=offset&&view_->page.count<8){
                auto& row=view_->page.rows[view_->page.count++];row.latest=o;row.sightings=contact.sightings;
                row.first_observed_ms=contact.first_seen_ms;
            }
            ++eligible;
        }
    }else s.note("Live identifiers are withheld until retention privacy is ready");
    for(std::size_t i=0;i<view_->page.count;++i){
        const auto& o=view_->page.rows[i].latest;char text[128];
        std::snprintf(text,sizeof(text),"%s / %d dBm",o.name.empty()?o.key.c_str():o.name.c_str(),o.rssi);
        s.button(text,K::Select,i);
    }
    if(!view_->page.count)s.note("No current policy-eligible observations on this live page");
    s.button("Previous live page",K::Previous,0,state_.live_page>0);
    s.button("Next live page",K::Next,0,(state_.live_page+1)*8<eligible);s.finish();
}
void Application::render_local(const field_ui::Context& c){
    if(route()==R::LiveObservations){render_live(c);return;}
    local_surface();auto& s=*surface_;char text[192];
    if(notice_[0])s.note(notice_.data());
    switch(route()){
    case R::Dashboard:{
        s.heading("Wardrive Go");
        if(c.live){
            std::snprintf(text,sizeof(text),"%zu cached / Wi-Fi %zu / BLE %zu",c.live->unique,c.live->wifi,c.live->ble);
            s.card("Live observations",text);
            std::snprintf(text,sizeof(text),"%.*s / filtered %llu / dropped %llu",
                static_cast<int>(std::min<std::size_t>(c.live->status.size(),80)),c.live->status.data(),
                static_cast<unsigned long long>(c.live->filtered),static_cast<unsigned long long>(c.live->dropped));
            s.note(text);
        }else s.card("Live observations","No live snapshot");
        s.button("Start scanning",K::Start,0,bool(ui_framework::scan_availability(conditions_)));
        s.button("Stop scanning",K::Stop,0,c.live&&c.live->state!=wardrive::AppState::Idle);
        const auto admission=ui_framework::scan_availability(conditions_);
        if(!admission)s.note(admission.text());
        char options[512]{};std::size_t used=0;unsigned selected=0;
        for(std::size_t i=0;c.sources&&i<source_count_;++i){
            const auto& source=c.sources[i];if(source.id==c.selected_source)selected=static_cast<unsigned>(i);
            const int wrote=std::snprintf(options+used,sizeof(options)-used,"%s%.*s%s",i?"\n":"",
                static_cast<int>(std::min<std::size_t>(source.label.size(),24)),source.label.data(),source.available?"":" (unavailable)");
            if(wrote<0||static_cast<std::size_t>(wrote)>=sizeof(options)-used)break;
            used+=static_cast<std::size_t>(wrote);
        }
        if(source_count_)s.choice("Acquisition source",F::Source,options,selected);
        s.toggle("Background collection (explicit opt-in)",F::Background,c.live&&c.live->background_enabled,0,
            bool(admission)||(c.live&&c.live->background_enabled));
        s.card("Logging",c.logging_status?c.logging_status:"Logger status unavailable");
        s.card("GNSS",c.receiver_status?c.receiver_status:"Receiver status unavailable");
        if(bound_&&view_->statistics.store_revision&&view_->statistics.privacy_revision==backend_privacy_){
            std::snprintf(text,sizeof(text),"%llu unique / %llu records",static_cast<unsigned long long>(view_->statistics.unique),
                static_cast<unsigned long long>(view_->statistics.observations));s.card("Persistent SD totals",text);
        }else s.note("Persistent totals not loaded; live counts are not lifetime totals");
        s.route("Observations",R::LiveObservations);s.route("Geographic SD map",R::Map);
        s.route("Stored sessions",R::Sessions);s.route("Tools and settings",R::Tools);break;
    }
    case R::Tools:
        for(auto destination:{R::Radar,R::Statistics,R::Channels,R::Gnss,R::Sources,R::Privacy,R::Providers,R::Themes})
            s.route(field_ui::title(destination),destination);
        s.button("Spectrum: ESP-SDR / LoRa",K::OpenSpectrum);s.button("API keys / Wi-Fi / uploads",K::OpenServices);break;
    case R::Gnss:
        if(c.gnss)field_ui::present_gnss(s,*c.gnss,nullptr);
        field_ui::present_receiver_measurements(s,c.receiver,c.receiver_status);break;
    case R::Satellites:field_ui::present_satellite_measurements(s,c.receiver,state_.satellite_page);break;
    case R::Sources:
        field_ui::present_sources(s,c.sources,c.source_count,c.selected_source,c.can_reconnect,"Published source capabilities");
        s.note(ui_framework::radio_availability(conditions_).text());break;
    case R::Providers:
        s.route("Provider search",R::ProviderSearch);s.route("Provider statistics",R::ProviderStats);
        s.route("Provider leaderboards",R::Leaderboard);s.button("API keys / Wi-Fi / uploads",K::OpenServices);
        s.note("Read-only queries never start automatically. Keys stay in the masked owner.");break;
    case R::Themes:
        s.note(state_.settings_durable?"Last save verified on SD":"Display settings are RAM-only until explicitly saved");
        field_ui::present_themes(s,state_.settings);
        s.button("Save public settings to SD",K::Refresh,0,bound_&&!pending_.command);break;
    case R::Analysis:
        s.button("Open spectrum controls",K::OpenSpectrum);s.route("Observed AP channels",R::Channels);
        if(c.spectrum)field_ui::present_analysis(s,*c.spectrum,c.can_peak,c.can_floor,c.can_occupancy);
        break;
    default:break;
    }
    s.finish();
}
void Application::update(const field_ui::Model* model,const wardrive::PrivacyPolicy* policy,const field_ui::Context& c){
    if(!root_)return;
    waiting_=false;
    synchronize(model,policy,c);
    view_->settings=state_.settings;
    const bool live_widget=route()==R::Radar||route()==R::Channels||route()==R::LiveDetail;
    if(storage_route()&&(!bound_||selection_pending_)){render_waiting(c);return;}
    if(storage_route()||live_widget){
        if(live_widget){
            view_->radar_page=state_.radar_page;view_->channel_page=state_.channel_page;
            if(!c.retention_ready||!c.live_privacy){render_waiting(c);return;}
            if(route()==R::LiveDetail){view_->selected=live_selected_;}
            if(route()==R::Radar){
                view_->page.count=0;
                if(c.live_contacts){
                    const auto& contacts=c.live_contacts->contacts();const auto offset=view_->radar_page*8;
                    for(std::size_t i=offset;i<std::min(contacts.size(),offset+8);++i){
                        if(!c.live_privacy->allows(contacts[i].latest))continue;
                        auto& row=view_->page.rows[view_->page.count++];row.latest=contacts[i].latest;row.sightings=contacts[i].sightings;
                    }
                }
            }
            view_->navigation.present(route(),state_.navigation.generation(),c.live_privacy->revision());
            view_->settings=state_.settings;++view_->revision;
        }
        surface_.reset();
        if(!workspace_)workspace_=ui_framework::make_view<field_ui::Workspace>(root_,field_ui::Actions{action,this});
        auto context=c;context.privacy_ready=true;context.can_edit_privacy=bound_;
        workspace_->update(*view_,live_widget?*c.live_privacy:*policy,context);
    }else{
        if(surface_&&surface_->editing()&&rendered_route_==route())return;
        if(!dirty_&&rendered_route_==route()&&rendered_revision_==state_.revision&&rendered_context_==c.revision)return;
        render_local(c);
    }
    if(rendered_route_!=route()){
        if(auto* current=surface())current->scroll_to(state_.scroll[static_cast<unsigned>(route())]);
    }
    rendered_route_=route();rendered_revision_=state_.revision;rendered_context_=c.revision;dirty_=false;
}
}
