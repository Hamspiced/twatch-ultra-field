// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/worker_owner.hpp"
#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace field_ui {
using Result=field::storage::PersistentResult;
void OwnerSnapshot::clear(){
    reset_owned_value(model);policy.reset();map={};map_status.fill(0);map_attribution.fill(0);
    valid=map_valid=false;
    identification.reset();identification_key.fill(0);
}
WorkerOwner::Pin::~Pin(){if(owner_)owner_->unlock();}
WorkerOwner::Pin::Pin(Pin&& other)noexcept:owner_(std::exchange(other.owner_,nullptr)){}
WorkerOwner::Pin& WorkerOwner::Pin::operator=(Pin&& other)noexcept{
    if(this!=&other){if(owner_)owner_->unlock();owner_=std::exchange(other.owner_,nullptr);}return *this;
}
WorkerOwner::WorkerOwner(field::storage::PersistentStore& store,wardrive::PrivacyPolicy& privacy,
    field::storage::FileActions& files,WorkerFiles& io,field_map::Scene& scene,Action* slots,
    OwnerControl& control,OwnerGuard guard,wardrive::MemoryResource memory,
    field::storage::ByteAllocator bytes,OwnerHooks hooks,ServiceOwner network)
    :store_(store),privacy_(privacy),file_actions_(files),files_(io),scene_(scene),slots_(slots),control_(control),
     guard_(guard),hooks_(hooks),service_(network),memory_(memory),
     controller_(store,privacy,ExternalActions{command,cancel,service,import_csv,this},&files),
     export_io_(io,store),bytes_(bytes),policy_generation_(privacy.revision()){
    if(!slots||!guard.try_lock||!guard.unlock||!guard.in_worker)throw std::invalid_argument("field owner guard/storage missing");
    control_.head=control_.count=0;control_.queued.store(0);
    control_.privacy_revision.store(privacy.revision());
    for(std::size_t i=0;i<queue_capacity;++i)slots_[i]={};
}
bool WorkerOwner::lock(){return guard_.try_lock(guard_.context,0);}
void WorkerOwner::unlock(){guard_.unlock(guard_.context);}
bool WorkerOwner::post(const Action& action){
    if(control_.retire.load()||control_.closing.load()||!lock())return false;
    const bool accepted=!control_.retire.load()&&!control_.closing.load()&&control_.count<queue_capacity;
    if(accepted){
        slots_[(control_.head+control_.count)%queue_capacity]=action;++control_.count;
        control_.queued.store(control_.count);
    }
    unlock();return accepted;
}
bool WorkerOwner::resume(){
    if(!lock())return false;
    const bool accepted=control_.closed.load()&&service_closed_&&!initialized_;
    if(accepted){control_.retire.store(false);control_.retired.store(false);failed_=false;}
    unlock();return accepted;
}
bool WorkerOwner::restore_settings(const PublicSettings& value,bool durable){
    if(!guard_.in_worker(guard_.context)||!lock())return false;
    const bool result=controller_.restore_settings(value,durable);unlock();return result;
}
void WorkerOwner::request_cancel(bool retiring){
    if(retiring)control_.retire.store(true);
    control_.cancel.store(true);
}
bool WorkerOwner::wants_work()const{
    return control_.queued.load()!=0||control_.cancel.load()||
        (control_.retire.load()&&!control_.retired.load());
}
bool WorkerOwner::ExportIo::begin_export(std::uint64_t run,field::sessions::FrozenFile& file){
    reader_.emplace(store_,run);return files_.begin_export(run,file);
}
field::upload::Read WorkerOwner::ExportIo::journal_read(std::uint8_t* out,std::size_t capacity){
    if(!reader_)return {0,field::upload::IoState::error};
    const auto r=reader_->read(out,capacity,1);
    return {r.bytes,r.state==field::storage::ReadState::error?field::upload::IoState::error:
        r.state==field::storage::ReadState::eof?field::upload::IoState::eof:field::upload::IoState::data};
}
bool WorkerOwner::ExportIo::csv_write(const std::uint8_t* p,std::size_t n){return files_.write_export(p,n);}
bool WorkerOwner::ExportIo::finish_export(){
    if(!files_.seal_export())return false;
    reader_.reset();return true;
}
void WorkerOwner::ExportIo::abort_export(){if(reader_)reader_->cancel();reader_.reset();files_.abort_export();}
bool WorkerOwner::command(void* owner,const Action& a,const field::storage::Query& q){
    return static_cast<WorkerOwner*>(owner)->execute_external(a,q);
}
void WorkerOwner::cancel(void* owner,std::uint64_t){static_cast<WorkerOwner*>(owner)->cancel_operations();}
void WorkerOwner::cancel_operations(){
    deferred_.reset();deferred_import_.reset();deferred_service_.reset();
    catalogue_action_.reset();
    if(importer_){importer_->cancel();import_closing_=true;}
    if(exporter_){exporter_->cancel();exporter_.reset();}
    if(export_owned_){files_.abort_export();export_owned_=false;}
    scene_.cancel(generation_);
    if(!service_closed_&&service_.cancel)service_.cancel(service_.context,service_generation_);
    phase_=!service_closed_?Phase::Service:importer_?Phase::Import:Phase::Idle;
}
bool WorkerOwner::service(void* context,const field::services::Query& query){
    auto& self=*static_cast<WorkerOwner*>(context);
    if(!self.service_.submit||!self.service_.poll)return false;
    if(self.phase_!=Phase::Idle){self.deferred_service_=query;return true;}
    if(!self.service_.submit(self.service_.context,query))return false;
    self.service_generation_=query.generation;self.service_closed_=false;self.phase_=Phase::Service;
    return true;
}
field::storage::ReadResult WorkerOwner::read_csv(void* context,std::uint8_t* p,std::size_t n){
    return static_cast<WorkerOwner*>(context)->files_.read_csv(p,n);
}
bool WorkerOwner::import_csv(void* context,field::storage::FileId file,
    const field::storage::CsvImportOptions& input,std::uint64_t generation,std::uint64_t revision){
    auto& self=*static_cast<WorkerOwner*>(context);
    if(revision!=self.privacy_.revision())return false;
    if(self.phase_!=Phase::Idle){self.deferred_import_=ImportRequest{file,input,generation,revision};return true;}
    if(!self.files_.open_csv(file))return false;
    auto options=input;
    if(self.hooks_.monotonic_ms)options.ingest_monotonic_ms=self.hooks_.monotonic_ms(self.hooks_.context);
    try{self.importer_.emplace(self.store_,options,self.privacy_,read_csv,&self,self.memory_);}
    catch(...){self.files_.close_csv();return false;}
    self.generation_=generation;self.phase_=Phase::Import;self.import_closing_=false;return true;
}
bool WorkerOwner::execute_external(const Action& a,const field::storage::Query& query){
    if(a.kind==Kind::Home)return true;
    if(a.kind==Kind::ConfirmExport){
        if(!export_owned_)return false;
        const auto run=exported_;
        const bool accepted=run.privacy_checked&&run.privacy_revision==privacy_.revision()&&files_.commit_export(run);
        if(accepted){export_owned_=false;controller_.status("Export committed by file owner");}
        else controller_.status("Frozen export changed or commit failed");
        return accepted;
    }
    const bool map=a.route==Route::Map;
    if(map||a.kind==Kind::PrepareExport){
        if(phase_!=Phase::Idle){deferred_=a;deferred_query_=query;return true;}
        generation_=a.generation;
        if(map){
            if(a.kind!=Kind::MapSelect&&hooks_.current_location){
                field_map::Geo fix;
                if(hooks_.current_location(hooks_.context,fix)&&field_map::valid(fix))
                    scene_.location(fix,generation_,privacy_.revision());
            }
            bool accepted=false;
            if(a.kind==Kind::Refresh)accepted=scene_.begin(generation_,privacy_.revision());
            else if(a.kind==Kind::MapApplyLayers)accepted=scene_.layers(a.id,a.token,generation_,privacy_.revision());
            else if(a.kind==Kind::MapSelect){
                const auto* selected=scene_.selection(a.id,a.token);if(!selected)return false;
                Action request=a;request.kind=Kind::SelectKey;request.assign(selected->key.data());
                request.value=static_cast<int>(selected->type);return controller_.execute(request);
            }else{
                field_map::Action command;command.dx=a.value;command.dy=a.dy;
                if(a.kind==Kind::MapPan)command.kind=field_map::Kind::Pan;
                else if(a.kind==Kind::MapZoomIn)command.kind=field_map::Kind::ZoomIn;
                else if(a.kind==Kind::MapZoomOut)command.kind=field_map::Kind::ZoomOut;
                else if(a.kind==Kind::MapFollow)command.kind=field_map::Kind::Follow;
                else return false;
                accepted=scene_.command(command,generation_,privacy_.revision());
            }
            if(!accepted)return false;
            map_query_=query;map_query_.history=false;map_query_.located_only=true;map_query_.cursor={};
            phase_=Phase::MapTiles;return true;
        }
        if(a.value){controller_.status("Private backup requires its encrypted owner; public CSV not substituted");return false;}
        exporter_.emplace(export_io_,privacy_,memory_,bytes_);
        if(!exporter_->begin(a.id)){exporter_.reset();return false;}
        export_owned_=true;phase_=Phase::Export;return true;
    }
    return hooks_.command&&hooks_.command(hooks_.context,a);
}
bool WorkerOwner::publish_policy(){
    if(privacy_.revision()==policy_generation_&&!control_.policy_pending.load())return true;
    control_.policy_pending.store(true);
    if(!policy_publication_||policy_publication_->revision()!=privacy_.revision()){
        policy_publication_.reset();policy_publication_.emplace(privacy_);
    }
    if(!hooks_.publish_privacy||!hooks_.publish_privacy(hooks_.context,*policy_publication_))return false;
    policy_generation_=privacy_.revision();control_.privacy_revision.store(policy_generation_);
    control_.policy_pending.store(false);policy_publication_.reset();return true;
}
bool WorkerOwner::pending()const{
    return phase_!=Phase::Idle||controller_.model().busy||deferred_||deferred_import_||deferred_service_||
        control_.count||control_.policy_pending.load();
}
WorkResult WorkerOwner::step(unsigned budget){
    if(!guard_.in_worker(guard_.context))return WorkResult::Error;
    if(!lock())return WorkResult::Pending;
    if(control_.closed.exchange(false))control_.closing.store(false);
    WorkResult output=WorkResult::Pending;
    try{
        budget=std::clamp(budget,1u,64u);
        if(control_.cancel.exchange(false)){
            controller_.cancel();control_.head=control_.count=0;control_.queued.store(0);
            for(std::size_t i=0;i<queue_capacity;++i)slots_[i]={};
        }
        if(control_.retire.load()){
            controller_.cancel();
            if(controller_.drain_required())controller_.tick(1);
            // Business work is cancelled; close() remains the non-droppable
            // lifetime gate and drains imports/network/committed deletes.
            output=WorkResult::Done;
        }else{
            if(!initialized_){
                if(!files_.initialize())throw std::runtime_error("field storage unavailable");
                const auto media=files_.media_generation();
                if(!media)throw std::runtime_error("field media generation missing");
                if(media_&&media_!=media){controller_.clear_transient();scene_.clear();}
                initialized_=true;needs_close_=true;failed_=false;
                if(media_!=media||!store_.ready()){
                    media_=media;const auto result=store_.begin_recovery();
                    if(result!=Result::pending)throw std::runtime_error("persistent recovery could not start");
                    recovering_=true;phase_=Phase::Recover;
                }
            }
            if(phase_==Phase::Recover){
                const auto result=store_.recovery_tick(budget);
                if(result==Result::ready){recovering_=false;phase_=Phase::Idle;}
                else if(result!=Result::pending)throw std::runtime_error("persistent recovery failed");
            }else {
                if(control_.policy_pending.load()){
                    if(importer_&&import_closing_&&files_.close_csv()){
                        importer_.reset();import_closing_=false;phase_=Phase::Idle;
                    }
                    if(!service_closed_){
                        bool changed=false,closed=false;
                        if(service_.poll&&service_.poll(service_.context,service_result_,changed,closed)){
                            service_closed_=closed;if(closed)phase_=Phase::Idle;
                        }
                    }
                    if(controller_.drain_required())controller_.tick(1);
                }
                if(publish_policy()){
                if(control_.count&&phase_!=Phase::Catalogue){
                    const auto action=slots_[control_.head];slots_[control_.head]={};
                    control_.head=(control_.head+1)%queue_capacity;--control_.count;control_.queued.store(control_.count);
                    const auto old_revision=privacy_.revision();
                    const auto old_settings=controller_.model().settings;
                    bool action_accepted=false;
                    if(catalogue_closed_&&action.route==Route::Sessions&&
                       (action.kind==Kind::Next||action.kind==Kind::Previous)&&controller_.catalogue_target(action)){
                        catalogue_action_=action;catalogue_target_=controller_.catalogue_target(action);
                        catalogue_cursor_=0;phase_=Phase::Catalogue;
                        controller_.status("Reopening managed catalogue under current SD ownership");
                    }else {
                        action_accepted=controller_.execute(action);
                        if(controller_.model().navigation.route()==Route::Sessions)catalogue_closed_=false;
                    }
                    if(old_revision!=privacy_.revision())publish_policy();
                    const auto& settings=controller_.model().settings;
                    if(action_accepted&&(action.kind==Kind::SavePublicSettings||(action.kind==Kind::Refresh&&action.route==Route::Themes)||
                       settings.theme!=old_settings.theme||settings.metric!=old_settings.metric||
                       settings.reduced_motion!=old_settings.reduced_motion||settings.text_percent!=old_settings.text_percent)){
                        const bool saved=hooks_.persist_settings&&hooks_.persist_settings(hooks_.context,settings);
                        controller_.settings_persisted(saved);
                    }
                }
                if(!control_.policy_pending.load()){
                    if(phase_==Phase::Idle&&deferred_){
                        auto a=*deferred_;auto q=deferred_query_;deferred_.reset();
                        if(a.generation==controller_.model().navigation.generation())execute_external(a,q);
                    }else if(phase_==Phase::Idle&&deferred_import_){
                        const auto r=*deferred_import_;deferred_import_.reset();
                        if(r.generation==controller_.model().navigation.generation())import_csv(this,r.file,r.options,r.generation,r.privacy_revision);
                    }else if(phase_==Phase::Idle&&deferred_service_){
                        const auto query=*deferred_service_;deferred_service_.reset();
                        if(query.generation==controller_.model().navigation.generation())service(this,query);
                    }
                    if(phase_==Phase::Catalogue){
                        const auto result=file_actions_.list(catalogue_cursor_,catalogue_page_);
                        if(result!=Result::ready)throw std::runtime_error("catalogue replay failed");
                        if(catalogue_page_.next==catalogue_target_){
                            const auto action=*catalogue_action_;catalogue_action_.reset();phase_=Phase::Idle;
                            catalogue_closed_=false;controller_.execute(action);
                        }else if(catalogue_page_.finished||catalogue_page_.next<=catalogue_cursor_||
                                 catalogue_page_.next>catalogue_target_){
                            catalogue_action_.reset();phase_=Phase::Idle;
                            controller_.status("Catalogue changed; refresh before paging");
                        }else catalogue_cursor_=catalogue_page_.next;
                    }else if(phase_==Phase::MapTiles){
                        const auto state=scene_.tick_tiles(generation_,privacy_.revision());
                        if(state==field_map::TileState::Ready){
                            if(store_.begin_query(map_query_,privacy_)!=Result::pending)throw std::runtime_error("map query failed");
                            phase_=Phase::MapRows;
                        }else if(state!=field_map::TileState::Pending)phase_=Phase::Idle;
                    }else if(phase_==Phase::MapRows){
                        const auto result=store_.query_tick(map_page_,privacy_,budget);
                        if(result!=Result::ready&&result!=Result::pending&&result!=Result::finished)throw std::runtime_error("map read failed");
                        for(std::size_t i=0;i<map_page_.count;++i){
                            const auto& observation=map_page_.rows[i].latest;
                            const auto* lookup=hooks_.prime_lookup?hooks_.prime_lookup(hooks_.context,observation):nullptr;
                            const auto classification=wardrive::classify::identify(observation,{},lookup);
                            scene_.observation(map_page_.rows[i].latest,privacy_,&classification);
                        }
                        if(map_page_.finished){scene_.finish_observations(generation_,privacy_.revision());phase_=Phase::Idle;}
                    }else if(phase_==Phase::Import){
                        if(!import_closing_){
                            const auto result=importer_->tick(privacy_);
                            controller_.publish_import(generation_,result,*importer_);
                            import_closing_=result!=Result::pending;
                        }
                        if(import_closing_&&files_.close_csv()){
                            importer_.reset();import_closing_=false;phase_=Phase::Idle;
                            if(generation_==controller_.model().navigation.generation()&&controller_.model().import_result)
                                controller_.status(*controller_.model().import_result==Result::finished?
                                    "CSV import completed; source closed":"CSV import stopped; inspect row results");
                        }
                    }else if(phase_==Phase::Export){
                        field::upload_flow::Run run;const auto result=exporter_->tick(run);
                        if(result==field::upload_flow::Step::ready){
                            exported_=run;
                            if(confirmation_==UINT64_MAX)throw std::runtime_error("export token exhausted");
                            if(controller_.publish_export(generation_,++confirmation_,result,run))
                                controller_.status("Export prepared; review counts and confirm");
                            exporter_.reset();phase_=Phase::Idle;
                        }else if(result==field::upload_flow::Step::error){
                            controller_.publish_export(generation_,0,result,exporter_->progress());
                            exporter_->cancel();exporter_.reset();export_owned_=false;phase_=Phase::Idle;
                        }
                    }else if(phase_==Phase::Service){
                        bool changed=false,closed=false;
                        if(service_.poll&&service_.poll(service_.context,service_result_,changed,closed)){
                            if(changed)controller_.publish_services(service_result_);
                            service_closed_=closed;if(closed)phase_=Phase::Idle;
                        }
                    }else if(phase_==Phase::Idle)controller_.tick(budget);
                }
            }
                }
            if(controller_.model().selected&&!control_.policy_pending.load()){
                const auto& observation=controller_.model().selected->latest;
                if(!identification_||observation.key!=identification_key_.data()||
                   observation.type!=identification_type_||observation.observed_ms!=identified_at_){
                    const auto* lookup=hooks_.prime_lookup?hooks_.prime_lookup(hooks_.context,observation):nullptr;
                    identification_=wardrive::classify::identify(observation,{},lookup);
                    std::snprintf(identification_key_.data(),identification_key_.size(),"%s",observation.key.c_str());
                    identification_type_=observation.type;identified_at_=observation.observed_ms;
                }
            }else {identification_.reset();identification_key_.fill(0);}
            output=failed_?WorkResult::Error:pending()?WorkResult::Pending:WorkResult::Done;
        }
    }catch(...){failed_=true;controller_.status("Field worker I/O/allocation failure; close acknowledgement required");output=WorkResult::Error;}
    unlock();return output;
}
bool WorkerOwner::close(bool cancelled){
    if(!guard_.in_worker(guard_.context)||!lock())return false;
    bool closed=false;
    try{
        control_.closing.store(true);
        if(failed_)cancelled=true;
        if(!cancelled&&!control_.retire.load()&&pending()){
            unlock();step(1);return false;
        }
        if(cancelled||control_.retire.load())controller_.cancel();
        if(controller_.drain_required()){controller_.tick(1);unlock();return false;}
        if(importer_){importer_->cancel();if(!files_.close_csv()){unlock();return false;}importer_.reset();import_closing_=false;}
        if(!service_closed_){
            if(service_.cancel)service_.cancel(service_.context,service_generation_);
            bool changed=false,ack=false;
            if(service_.poll&&service_.poll(service_.context,service_result_,changed,ack)){
                if(changed)controller_.publish_services(service_result_);
                service_closed_=ack;
            }
            if(!service_closed_){unlock();return false;}
        }
        closed=files_.close(cancelled);
        if(closed){
            initialized_=needs_close_=false;phase_=Phase::Idle;recovering_=false;
            catalogue_closed_=true;catalogue_action_.reset();reset_owned_value(catalogue_page_);
            if(cancelled||control_.retire.load()){
                controller_.clear_transient();scene_.clear();reset_owned_value(map_page_);
                reset_owned_value(service_result_);exported_={};
                identification_.reset();identification_key_.fill(0);identified_at_=0;
                control_.head=control_.count=0;control_.queued.store(0);deferred_.reset();deferred_import_.reset();deferred_service_.reset();
                for(std::size_t i=0;i<queue_capacity;++i)slots_[i]={};
            }
            control_.closed.store(true);if(control_.retire.load())control_.retired.store(true);
            control_.closing.store(false);
            control_.cancel.store(false);
            if(cancelled||control_.retire.load())policy_publication_.reset();
        }
    }catch(...){closed=false;}
    unlock();return closed;
}
WorkerOwner::Pin WorkerOwner::snapshot(OwnerSnapshot& out){
    if(control_.policy_pending.load()||!lock())return {};
    if(control_.policy_pending.load()){unlock();return {};}
    try{
        out.valid=false;out.model=controller_.model();out.policy.reset();out.policy.emplace(privacy_);
        out.map=scene_.frame();out.map_valid=out.map.generation==out.model.navigation.generation()&&
            out.map.privacy_revision==privacy_.revision()&&out.map.pixels;
        std::snprintf(out.map_status.data(),out.map_status.size(),"%s",out.map.status?out.map.status:"");
        std::snprintf(out.map_attribution.data(),out.map_attribution.size(),"%s",out.map.attribution?out.map.attribution:"");
        out.map.status=out.map_status.data();out.map.attribution=out.map_attribution.data();out.valid=true;
        out.identification=identification_;out.identification_key=identification_key_;out.identification_type=identification_type_;
        return Pin(this);
    }catch(...){out.clear();unlock();return {};}
}
bool WorkerOwner::clear_snapshot(OwnerSnapshot& snapshot){
    if(!lock())return false;
    snapshot.clear();unlock();return true;
}
Result WorkerOwner::record(std::uint64_t run,const wardrive::Observation& observation){
    if(!guard_.in_worker(guard_.context))return Result::invalid;
    if(!lock())return Result::pending;
    Result result=Result::pending;
    if(initialized_&&phase_==Phase::Idle&&!controller_.model().busy&&!control_.retire.load()&&
       !control_.policy_pending.load())result=store_.append(run,observation,privacy_);
    unlock();return result;
}
}
