// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/controller.hpp"
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace field_ui {
namespace {
template<std::size_t N>void copy(std::array<char,N>& to,const char* from) {
    const std::string_view source=from?from:"";
    auto n=std::min(source.size(),N-1);
    while(n&&n<source.size()&&(static_cast<unsigned char>(source[n])&0xc0)==0x80)--n;
    to.fill(0);if(n)std::memcpy(to.data(),source.data(),n);
}
bool number(const char* s,double& value) {
    if(!s||!*s)return false;
    errno=0;char* end=nullptr;value=std::strtod(s,&end);
    return !errno&&end&&!*end&&std::isfinite(value);
}
bool integer(const char* s,std::int64_t& value) {
    if(!s||!*s)return false;
    errno=0;char* end=nullptr;value=std::strtoll(s,&end,10);
    return !errno&&end&&!*end;
}
}
Controller::Controller(field::storage::PersistentStore& store,wardrive::PrivacyPolicy& privacy,ExternalActions actions,
                       field::storage::FileActions* files)
    :store_(store),privacy_(privacy),external_(actions),files_(files) {
    model_.navigation.privacy_revision(privacy.revision());
}
void Controller::status(std::string_view text) {
    ++model_.revision;
    const auto n=std::min(text.size(),model_.status.size()-1);
    std::memcpy(model_.status.data(),text.data(),n);model_.status[n]=0;
}
void Controller::cancel() {
    if(file_job_) {
        files_->cancel();job_=Job::None;model_.busy=true;
        if(external_.cancel)external_.cancel(external_.context,model_.navigation.generation());
        return;
    }
    store_.cancel();job_=Job::None;model_.busy=false;
    if(files_)files_->cancel();
    if(external_.cancel)external_.cancel(external_.context,model_.navigation.generation());
}
std::uint64_t Controller::catalogue_target(const Action& action)const {
    if(action.kind==Kind::Next)return model_.files.next;
    if(action.kind==Kind::Previous&&file_depth_)return file_back_[file_depth_-1];
    return 0;
}
void Controller::clear_transient() {
    if(file_job_)return;
    auto navigation=model_.navigation;auto settings=model_.settings;const auto durable=model_.settings_durable;
    const auto scope=model_.ui_scope,command=model_.last_ui_command;
    navigation.invalidate();reset_owned_value(model_);
    model_.navigation=navigation;model_.settings=settings;model_.settings_durable=durable;
    model_.ui_scope=scope;model_.last_ui_command=command;
    job_=Job::None;cursor_depth_=file_depth_=0;file_cursor_=0;
    wanted_key_.fill(0);wanted_type_=-1;export_confirmed_=false;
}
bool Controller::restore_settings(const PublicSettings& value,bool durable){
    if(!valid(value))return false;
    model_.settings=value;model_.settings_durable=durable;++model_.revision;return true;
}
void Controller::settings_persisted(bool durable){
    model_.settings_durable=durable;
    status(durable?"Public settings persisted and verified on SD":"Public settings in RAM only; SD save failed or unavailable");
}
void Controller::navigate(Route route) {
    cancel();model_.navigation.navigate(route);cursor_depth_=0;model_.query.cursor={};
    file_cursor_=0;file_depth_=0;
    refresh();
}
void Controller::refresh() {
    using R=field::storage::PersistentResult;
    model_.navigation.privacy_revision(privacy_.revision());
    model_.navigation.invalidate();++model_.revision;
    if(file_job_){model_.busy=true;return;}
    switch(model_.navigation.route()) {
        case Route::Dashboard:case Route::Statistics:
            job_=Job::Statistics;
            model_.result=store_.begin_statistics(model_.query.run_id,privacy_);
            model_.busy=model_.result==R::pending;break;
        case Route::Observations:case Route::Radar:
            job_=Job::Query;reset_owned_value(model_.page);
            model_.result=store_.begin_query(model_.query,privacy_);
            model_.busy=model_.result==R::pending;break;
        case Route::History: {
            if(!model_.selected){job_=Job::None;model_.busy=false;status("Select an observation first");break;}
            auto query=model_.query;query.history=true;query.type=static_cast<int>(model_.selected->latest.type);
            copy(query.text,model_.selected->latest.key.c_str());
            reset_owned_value(model_.page);job_=Job::History;
            model_.result=store_.begin_query(query,privacy_);model_.busy=model_.result==R::pending;break;
        }
        case Route::Map: {
            job_=Job::None;model_.busy=false;
            Action request;request.kind=Kind::Refresh;request.route=Route::Map;
            request.generation=model_.navigation.generation();request.privacy_revision=privacy_.revision();
            external(request);break;
        }
        case Route::Sessions:
            job_=Job::None;model_.busy=false;
            if(files_) {
                model_.result=files_->list(file_cursor_,model_.files);
                model_.files_ready=model_.result==R::ready;
            }
            break;
        default:job_=Job::None;model_.busy=false;break;
    }
}
void Controller::tick(std::size_t budget) {
    using R=field::storage::PersistentResult;
    if(file_job_) {
        if(model_.navigation.privacy_revision()!=privacy_.revision())privacy_changed();
        model_.result=files_->tick(std::clamp<std::size_t>(budget,1,256));
        model_.busy=model_.result==R::pending;
        if(!model_.busy) {
            file_job_=false;model_.file_deletion={};model_.navigation.invalidate();++model_.revision;
            status(model_.result==R::finished?"File transaction completed":"File transaction cancelled or failed; removal not claimed");
            if(model_.navigation.route()!=Route::Delete)refresh();
        }
        return;
    }
    if(model_.navigation.privacy_revision()!=privacy_.revision()) {
        cancel();privacy_changed();return;
    }
    if(!model_.busy)return;
    budget=std::clamp<std::size_t>(budget,1,256);
    switch(job_) {
        case Job::Query:model_.result=store_.query_tick(model_.page,privacy_,budget);break;
        case Job::History: {
            model_.result=store_.query_tick(model_.page,privacy_,budget);
            if(model_.selected) {
                std::size_t count=0;
                for(std::size_t i=0;i<model_.page.count;++i)
                    if(model_.page.rows[i].latest.key==model_.selected->latest.key) {
                        if(count!=i)model_.page.rows[count]=std::move(model_.page.rows[i]);
                        ++count;
                    }
                model_.page.count=count;
                if(!count&&!model_.page.finished&&model_.result==R::ready)model_.result=R::pending;
            }
            break;
        }
        case Job::Detail: {
            model_.result=store_.query_tick(model_.page,privacy_,budget);
            if(model_.result==R::ready||model_.result==R::finished) {
                for(std::size_t i=0;i<model_.page.count;++i)
                    if(model_.page.rows[i].latest.key==wanted_key_.data()&&
                       static_cast<int>(model_.page.rows[i].latest.type)==wanted_type_)
                        model_.selected=model_.page.rows[i];
                if(!model_.selected&&!model_.page.finished)model_.result=R::pending;
                else if(!model_.selected)status("Selected key is not retained in the current SD store");
            }
            break;
        }
        case Job::Statistics:model_.result=store_.statistics_tick(model_.statistics,privacy_,budget);break;
        case Job::Recovery:model_.result=store_.recovery_tick(budget);break;
        default:break;
    }
    model_.busy=model_.result==R::pending;
    if(!model_.busy) {job_=Job::None;model_.navigation.invalidate();++model_.revision;}
}
bool Controller::external(const Action& a) {
    const auto previous=model_.status;
    if(external_.submit&&external_.submit(external_.context,a,model_.query)) {
        if(model_.status==previous)status("Request queued; waiting for worker result");
        return true;
    }
    status("Operation unavailable: no capable owning service accepted the request");
    return false;
}
bool Controller::edit(const Action& a) {
    std::int64_t value=0;
    switch(a.field) {
        case Field::Search:copy(model_.query.text,a.text.data());model_.query.cursor={};cursor_depth_=0;return true;
        case Field::Run:
            if(!integer(a.text.data(),value)||value<0)return false;
            model_.query.run_id=static_cast<std::uint64_t>(value);return true;
        case Field::Channel:
            if(!integer(a.text.data(),value)||value<0||value>233)return false;
            model_.query.channel=static_cast<int>(value);return true;
        case Field::MinimumRssi:
            if(!integer(a.text.data(),value)||value< -127||value>0)return false;
            model_.query.minimum_rssi=static_cast<int>(value);return true;
        case Field::Type:
            if(a.value<0||a.value>3)return false;
            model_.query.type=a.value-1;return true;
        case Field::LocatedOnly:model_.query.located_only=a.value!=0;return true;
        case Field::RadarPage:
            if(a.value<0||a.value>65535)return false;
            model_.radar_page=static_cast<std::size_t>(a.value);model_.navigation.invalidate();return true;
        case Field::ChannelPage:
            if(a.value<0||a.value>65535)return false;
            model_.channel_page=static_cast<std::size_t>(a.value);model_.navigation.invalidate();return true;
        case Field::Layer:
            if(a.id!=1&&a.id!=2&&a.id!=4)return false;
            if(a.value)model_.map_types|=static_cast<std::uint32_t>(a.id);
            else model_.map_types&=~static_cast<std::uint32_t>(a.id);
            return true;
        case Field::CategoryLayer:
            if(!a.id||a.id>UINT32_MAX||(a.id&(a.id-1)))return false;
            if(a.value)model_.map_categories|=static_cast<std::uint32_t>(a.id);
            else model_.map_categories&=~static_cast<std::uint32_t>(a.id);
            return true;
        case Field::Latitude:copy(model_.latitude,a.text.data());return true;
        case Field::Longitude:copy(model_.longitude,a.text.data());return true;
        case Field::Radius:copy(model_.radius,a.text.data());return true;
        case Field::ZoneName:copy(model_.zone_name,a.text.data());return true;
        case Field::BlockKey:copy(model_.block_key,a.text.data());return true;
        case Field::ImportPath:copy(model_.import_path,a.text.data());return true;
        case Field::ImportRun:
            if(!integer(a.text.data(),value)||value<=0)return false;
            model_.import_options.run_id=static_cast<std::uint64_t>(value);return true;
        case Field::ImportClock:
            if(a.value<0||a.value>2)return false;
            model_.import_options.clock=static_cast<field::storage::CsvClock>(a.value);return true;
        case Field::ImportOffset:
            if(!integer(a.text.data(),value)||value< -840||value>840)return false;
            model_.import_options.utc_offset_minutes=static_cast<int>(value);return true;
        case Field::Units:model_.settings.metric=a.value!=0;return true;
        case Field::ReducedMotion:model_.settings.reduced_motion=a.value!=0;return true;
        case Field::TextScale:
            if(a.value<0||a.value>2)return false;
            model_.settings.text_percent=static_cast<std::uint8_t>(100+a.value*25);return true;
        case Field::ExportPrivate:model_.private_export=a.value!=0;return true;
        case Field::ServiceOperation:
            if(a.value<0||a.value>static_cast<int>(field::services::Operation::wardrift_statistics))return false;
            model_.service_query.operation=static_cast<field::services::Operation>(a.value);
            model_.service_query.offset=0;model_.service_query.cursor.fill(0);model_.service_query.local_page={};return true;
        case Field::Board:
            if(a.value<0||a.value>static_cast<int>(field::services::Board::Cells))return false;
            model_.service_query.board=static_cast<field::services::Board>(a.value);
            model_.service_query.offset=0;model_.service_query.cursor.fill(0);model_.service_query.local_page={};return true;
        case Field::Group:
            copy(model_.service_query.group,a.text.data());
            model_.service_query.offset=0;model_.service_query.cursor.fill(0);model_.service_query.local_page={};return true;
        case Field::Cursor:
            copy(model_.service_query.cursor,a.text.data());model_.service_query.local_page={};return true;
        case Field::South:case Field::North:case Field::West:case Field::East:
            copy(model_.bounds[static_cast<unsigned>(a.field)-static_cast<unsigned>(Field::South)],a.text.data());
            model_.service_query.offset=0;model_.service_query.cursor.fill(0);model_.service_query.local_page={};return true;
        default:return external(a);
    }
}
void Controller::privacy_changed() {
    cancel();model_.navigation.privacy_revision(privacy_.revision());
    reset_owned_value(model_.page);model_.statistics={};model_.selected.reset();model_.deletion={};model_.query.cursor={};
    reset_owned_value(model_.service_result);
    model_.prepared_export.reset();model_.export_step.reset();model_.import_result.reset();
    export_confirmed_=false;
    model_.blacklist_page=privacy_.blocked_count()?std::min(model_.blacklist_page,(privacy_.blocked_count()-1)/8):0;
    cursor_depth_=0;status("Privacy revision changed; prior pages and prepared actions invalidated");
}
bool Controller::save_zone() {
    double lat,lon,radius;
    if(!number(model_.latitude.data(),lat)||!number(model_.longitude.data(),lon)||
       !number(model_.radius.data(),radius))return false;
    const wardrive::ExclusionZone zone{lat,lon,radius};
    const bool saved=model_.zone_index==UINT64_MAX?privacy_.add_zone(zone):
        privacy_.set_zone(static_cast<std::size_t>(model_.zone_index),zone);
    if(saved)privacy_changed();
    return saved;
}
bool Controller::execute(const Action& a) {
    const auto respond=[&](bool accepted){
        if(a.ui_scope){
            model_.response_ui_scope=a.ui_scope;model_.response_ui_command=a.ui_command;
            model_.response_ui_accepted=accepted;++model_.revision;
        }
        return accepted;
    };
    if(a.kind==Kind::EnterRoute){
        const auto route=static_cast<Route>(a.value);
        if(!a.ui_scope||!a.ui_command||route>=Route::Count||
           a.ui_scope<model_.ui_scope||a.privacy_revision!=privacy_.revision()||
           (a.ui_scope==model_.ui_scope&&a.ui_command<=model_.last_ui_command))return respond(false);
        if(model_.navigation.privacy_revision()!=privacy_.revision())privacy_changed();
        if(a.ui_scope==model_.ui_scope&&route==model_.navigation.route()){
            model_.last_ui_command=a.ui_command;model_.last_ui_accepted=true;++model_.revision;return respond(true);
        }
        auto enter=a;enter.kind=Kind::Navigate;enter.route=model_.navigation.route();
        enter.generation=model_.navigation.generation();enter.privacy_revision=privacy_.revision();
        model_.ui_scope=a.ui_scope;
        const bool accepted=execute_owned(enter);
        model_.last_ui_command=a.ui_command;model_.last_ui_accepted=accepted;++model_.revision;
        return respond(accepted);
    }
    if(a.ui_scope&&(a.ui_scope!=model_.ui_scope||!a.ui_command||
                    a.ui_command<=model_.last_ui_command))return respond(false);
    const bool accepted=execute_owned(a);
    if(a.ui_scope){
        model_.last_ui_command=a.ui_command;model_.last_ui_accepted=accepted;++model_.revision;
    }
    return respond(accepted);
}
bool Controller::execute_owned(const Action& a) {
    using R=field::storage::PersistentResult;
    if(model_.navigation.privacy_revision()!=privacy_.revision())privacy_changed();
    if(!model_.navigation.accepts(a)) {status("Stale route or privacy revision rejected");return false;}
    if(file_job_&&a.kind!=Kind::Home&&a.kind!=Kind::Back&&a.kind!=Kind::Navigate&&a.kind!=Kind::Cancel) {
        status("Committed file transaction is draining; Home and Back remain available");return false;
    }
    ++model_.revision;
    switch(a.kind) {
        case Kind::BlockKey:
            if(!a.text[0]||!privacy_.block(a.text.data()))return false;
            privacy_changed();return true;
        case Kind::SavePublicSettings: {
            PublicSettings value;value.theme=static_cast<Theme>(a.id);
            value.text_percent=static_cast<std::uint8_t>(a.value);
            value.metric=(a.token&1)!=0;value.reduced_motion=(a.token&2)!=0;
            if(a.route!=Route::Themes||a.id>=theme_names.size()||a.value<0||a.value>255||
               a.token>3||!valid(value))return false;
            model_.settings=value;model_.settings_durable=false;return true;
        }
        case Kind::Home:cancel();model_.navigation.home();return external(a);
        case Kind::Back:cancel();model_.navigation.back();refresh();return true;
        case Kind::Navigate: {
            const auto route=static_cast<Route>(a.value);
            if(route>=Route::Count)return false;
            if(route==Route::ZoneEdit) {
                model_.zone_index=a.id;
                const auto* zone=privacy_.zone(static_cast<std::size_t>(a.id));
                std::snprintf(model_.latitude.data(),model_.latitude.size(),"%.7f",zone?zone->latitude:0);
                std::snprintf(model_.longitude.data(),model_.longitude.size(),"%.7f",zone?zone->longitude:0);
                std::snprintf(model_.radius.data(),model_.radius.size(),"%.1f",zone?zone->radius_m:300);
            }
            navigate(route);return true;
        }
        case Kind::Refresh:
            if(a.route==Route::Sessions&&!files_)return external(a);
            cancel();model_.query.cursor={};cursor_depth_=0;refresh();return true;
        case Kind::EditText:case Kind::EditChoice:case Kind::Toggle:return edit(a);
        case Kind::Next:
            if(a.route==Route::Satellites) {
                if(model_.satellite_page>=7)return false;
                ++model_.satellite_page;model_.navigation.invalidate();return true;
            }
            if(a.route==Route::Blacklist) {
                if((model_.blacklist_page+1)*8>=privacy_.blocked_count())return false;
                ++model_.blacklist_page;model_.navigation.invalidate();return true;
            }
            if(a.route==Route::Sessions) {
                if(!files_)return external(a);
                if(model_.files.finished)return false;
                if(file_depth_==file_back_.size()) {std::move(file_back_.begin()+1,file_back_.end(),file_back_.begin());--file_depth_;}
                file_back_[file_depth_++]=file_cursor_;file_cursor_=model_.files.next;refresh();return true;
            }
            if(model_.busy||model_.page.finished)return false;
            if(cursor_depth_==cursors_.size()) {std::move(cursors_.begin()+1,cursors_.end(),cursors_.begin());--cursor_depth_;}
            cursors_[cursor_depth_++]=model_.query.cursor;
            model_.query.cursor=model_.page.next;refresh();return true;
        case Kind::Previous:
            if(a.route==Route::Satellites) {
                if(!model_.satellite_page)return false;
                --model_.satellite_page;model_.navigation.invalidate();return true;
            }
            if(a.route==Route::Blacklist) {
                if(!model_.blacklist_page)return false;
                --model_.blacklist_page;model_.navigation.invalidate();return true;
            }
            if(a.route==Route::Sessions) {
                if(!files_)return external(a);
                if(!file_depth_)return false;
                file_cursor_=file_back_[--file_depth_];refresh();return true;
            }
            if(!cursor_depth_)return false;
            model_.query.cursor=cursors_[--cursor_depth_];refresh();return true;
        case Kind::Select:
            if(a.route==Route::Observations||a.route==Route::Radar||a.route==Route::Map) {
                if(a.id>=model_.page.count)return false;
                model_.selected=model_.page.rows[static_cast<std::size_t>(a.id)];
                navigate(Route::Detail);return true;
            }
            if(a.route==Route::Sessions) {
                if(files_) {
                    if(a.id>=model_.files.count)return false;
                    model_.selected_file=model_.files.entries[static_cast<std::size_t>(a.id)];
                    model_.selected_run=model_.selected_file->id.run_id;
                }else model_.selected_run=a.id;
                navigate(Route::SessionDetail);return true;
            }
            if(a.route==Route::ProviderSearch||a.route==Route::ProviderStats||a.route==Route::Leaderboard) {
                if(a.id>=model_.service_result.count)return false;
                model_.selected_service=static_cast<std::size_t>(a.id);navigate(Route::ProviderDetail);return true;
            }
            return external(a);
        case Kind::SelectKey: {
            if(!a.text[0]||a.value<0||a.value>2)return false;
            cancel();copy(wanted_key_,a.text.data());wanted_type_=a.value;
            model_.selected.reset();reset_owned_value(model_.page);
            field::storage::Query query;query.type=wanted_type_;copy(query.text,wanted_key_.data());
            model_.navigation.navigate(Route::Detail);
            model_.navigation.invalidate();
            model_.result=store_.begin_query(query,privacy_);job_=Job::Detail;
            model_.busy=model_.result==R::pending;return model_.busy;
        }
        case Kind::SaveZone:
            if(save_zone()){navigate(Route::Privacy);return true;}
            status("Zone rejected: check latitude, longitude, radius and backend capacity");return false;
        case Kind::DeleteZone:
            if(!privacy_.remove_zone(static_cast<std::size_t>(a.id)))return false;
            privacy_changed();return true;
        case Kind::Block: {
            const auto key=a.route==Route::Detail&&model_.selected?model_.selected->latest.key:std::string(model_.block_key.data());
            if(!privacy_.block(key))return false;
            privacy_changed();return true;
        }
        case Kind::Unblock:
            if(!privacy_.unblock(a.text.data()))return false;
            privacy_changed();return true;
        case Kind::Recover:
            cancel();model_.result=store_.begin_recovery();job_=Job::Recovery;
            model_.busy=model_.result==R::pending;return model_.busy;
        case Kind::PrepareDelete:
            if(files_&&model_.selected_file) {
                model_.result=files_->prepare_delete(model_.selected_file->id,model_.file_deletion);
                if(model_.result!=R::ready)return false;
                navigate(Route::Delete);
                model_.navigation.confirmation(model_.selected_run,model_.file_deletion.nonce);return true;
            }
            model_.deletion=store_.prepare_delete(model_.selected_run);
            navigate(Route::Delete);
            model_.navigation.confirmation(model_.deletion.run_id,model_.deletion.nonce);
            return model_.deletion.nonce!=0;
        case Kind::ConfirmDelete:
            if(!model_.navigation.consume_confirmation(a))return false;
            if(files_&&model_.file_deletion.nonce) {
                model_.result=files_->confirm_delete(model_.file_deletion,true);
                file_job_=model_.result==R::pending;model_.busy=file_job_;
                if(!file_job_)model_.file_deletion={};
                return file_job_;
            }
            model_.result=store_.confirm_delete(model_.deletion,true);model_.deletion={};
            if(model_.result==R::pending) {job_=Job::Recovery;model_.busy=true;}
            return model_.result==R::ok||model_.result==R::pending;
        case Kind::SetTheme:
            if(a.id>=theme_names.size())return false;
            model_.settings.theme=static_cast<Theme>(a.id);return true;
        case Kind::ServiceQuery: {
            if(!external_.service) {status("Provider read-only service owner is unavailable");return false;}
            if(a.id==2&&model_.selected_service<model_.service_result.count&&
               model_.service_result.operation==field::services::Operation::wigle_groups) {
                copy(model_.service_query.group,model_.service_result.rows[model_.selected_service].id.data());
                model_.service_query.operation=field::services::Operation::wigle_members;
                model_.service_query.offset=0;model_.service_query.cursor.fill(0);
                model_.service_query.local_page={};
                model_.navigation.navigate(Route::Leaderboard);
            }else if(a.id==1) {
                if(model_.service_result.status!=field::services::Status::Success)return false;
                if(model_.service_result.next_local_page.snapshot_token) {
                    model_.service_query.local_page=model_.service_result.next_local_page;
                }else{
                    model_.service_query.local_page={};
                    if(model_.service_query.operation==field::services::Operation::wigle_search&&model_.service_result.next_cursor[0])
                        model_.service_query.cursor=model_.service_result.next_cursor;
                    else if(model_.service_result.next_provider_offset)
                        model_.service_query.offset=*model_.service_result.next_provider_offset;
                    else return false;
                }
            }else {model_.service_query.offset=0;model_.service_query.cursor.fill(0);model_.service_query.local_page={};}
            const bool any=std::any_of(model_.bounds.begin(),model_.bounds.end(),[](const auto& b){return b[0]!=0;});
            if(any) {
                field::services::Bounds bounds;
                if(!number(model_.bounds[0].data(),bounds.south)||!number(model_.bounds[1].data(),bounds.north)||
                   !number(model_.bounds[2].data(),bounds.west)||!number(model_.bounds[3].data(),bounds.east)) {
                    status("Provider bounding box is incomplete or invalid");return false;
                }
                model_.service_query.bounds=bounds;
            } else model_.service_query.bounds.reset();
            if(a.id!=1)cancel();
            model_.navigation.invalidate();
            model_.service_query.generation=model_.navigation.generation();
            reset_owned_value(model_.service_result);model_.service_result.generation=model_.service_query.generation;
            model_.service_result.operation=model_.service_query.operation;
            model_.service_result.provider=field::services::provider(model_.service_query.operation);
            if(!external_.service(external_.context,model_.service_query)) {
                model_.service_result.status=field::services::Status::Denied;
                status("Provider request rejected by actual service owner");return false;
            }
            model_.service_result.status=field::services::Status::Pending;return true;
        }
        case Kind::Cancel:cancel();return true;
        case Kind::MapLayers:
            if(!a.id||(a.id&~std::uint64_t{7})||a.token>UINT32_MAX)return false;
            model_.map_types=static_cast<std::uint32_t>(a.id);model_.map_categories=static_cast<std::uint32_t>(a.token);
            navigate(Route::MapLayers);return true;
        case Kind::MapApplyLayers: {
            if(!(model_.map_types&7))return false;
            cancel();model_.navigation.navigate(Route::Map);model_.navigation.invalidate();
            auto request=a;request.route=Route::Map;request.generation=model_.navigation.generation();
            request.id=model_.map_types;request.token=model_.map_categories;
            return external(request);
        }
        case Kind::ImportCsv: {
            if(!external_.import_csv||!model_.selected_file||
               model_.selected_file->id.kind!=field::storage::ManagedFileKind::csv||!model_.import_options.run_id) {
                status("Select a managed CSV, destination run ID and capable import owner");return false;
            }
            cancel();model_.navigation.invalidate();
            model_.import_generation=model_.navigation.generation();
            model_.import_result.reset();
            if(!external_.import_csv(external_.context,model_.selected_file->id,model_.import_options,
                model_.import_generation,privacy_.revision()))return false;
            model_.import_result=R::pending;model_.imported=model_.import_filtered=model_.import_invalid=0;
            return true;
        }
        case Kind::PrepareExport: {
            cancel();model_.navigation.invalidate();model_.prepared_export.reset();
            export_confirmed_=false;
            auto request=a;request.id=model_.selected_run;request.value=model_.private_export;
            request.generation=model_.navigation.generation();
            model_.export_step=field::upload_flow::Step::pending;
            if(!external(request)){model_.export_step=field::upload_flow::Step::error;return false;}
            return true;
        }
        case Kind::ConfirmExport: {
            if(!model_.prepared_export||!model_.prepared_export->privacy_checked||
               model_.prepared_export->privacy_revision!=privacy_.revision()||
               !model_.navigation.consume_confirmation(a))return false;
            auto request=a;request.value=model_.private_export;
            export_confirmed_=true;
            model_.prepared_export.reset();model_.export_step.reset();
            return external(request);
        }
        default:return external(a);
    }
}
bool Controller::publish_services(const field::services::Result& result) {
    if(result.generation!=model_.service_query.generation||
       result.generation!=model_.navigation.generation()||
       model_.navigation.privacy_revision()!=privacy_.revision()||result.count>result.rows.size())return false;
    model_.service_result=result;++model_.revision;return true;
}
bool Controller::publish_import(std::uint64_t generation,field::storage::PersistentResult result,
                                const field::storage::CsvObservationImport& importer) {
    if(generation!=model_.import_generation||generation!=model_.navigation.generation()||
       model_.navigation.privacy_revision()!=privacy_.revision())return false;
    model_.import_result=result;model_.imported=importer.imported();
    model_.import_filtered=importer.filtered();model_.import_invalid=importer.invalid();
    ++model_.revision;return true;
}
bool Controller::publish_export(std::uint64_t generation,std::uint64_t token,
                                field::upload_flow::Step step,const field::upload_flow::Run& run) {
    if(export_confirmed_||generation!=model_.navigation.generation()||run.id!=model_.selected_run||
       model_.navigation.privacy_revision()!=privacy_.revision())return false;
    if(step==field::upload_flow::Step::ready&&
       (!run.privacy_checked||run.privacy_revision!=privacy_.revision()||!token))return false;
    model_.export_step=step;
    if(step==field::upload_flow::Step::ready) {
        model_.prepared_export=run;model_.navigation.confirmation(run.id,token);
    }
    ++model_.revision;return true;
}
}
