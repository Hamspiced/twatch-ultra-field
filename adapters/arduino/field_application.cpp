// SPDX-License-Identifier: GPL-3.0-only
#include "field_application.hpp"
#include "field_ui/workspace.hpp"
#if defined(ARDUINO_ARCH_ESP32)
#include "sd_session_worker.hpp"
#endif

namespace field::arduino {
FieldApplication::FieldApplication(field_ui::WorkerOwner& owner,field_ui::OwnerSnapshot& cache,FieldWorkPort port)
    :owner_(owner),cache_(cache),port_(port){}
bool FieldApplication::post(const field_ui::Action& action){
    if(action.kind==field_ui::Kind::Cancel||action.kind==field_ui::Kind::Home){
        cancel(false);return true;
    }
    if(retiring_||!owner_.post(action))return false;
    poll();return true;
}
void FieldApplication::cancel(bool retiring){
    retiring_=retiring_||retiring;owner_.request_cancel(retiring);
    if(active_&&port_.cancel)port_.cancel(port_.context,active_);
    poll();
}
bool FieldApplication::resume(){
    if(!closed()||!owner_.resume())return false;
    retiring_=false;return true;
}
bool FieldApplication::closed()const{return active_==0&&acknowledged_&&!owner_.wants_work()&&(!retiring_||!cache_.valid);}
void FieldApplication::poll(){
    if(active_&&port_.snapshot){
        FieldWorkAck ack;
        if(port_.snapshot(port_.context,ack)&&ack.id==active_&&ack.closed){
            active_=0;acknowledged_=true;
        }
    }
    if(!active_&&acknowledged_&&retiring_&&!owner_.wants_work())owner_.clear_snapshot(cache_);
    if(active_||!owner_.wants_work()||!port_.submit||sequence_==UINT32_MAX)return;
    request_={++sequence_,this,step,close};
    if(port_.submit(port_.context,request_)){active_=request_.id;acknowledged_=false;}
}
field_ui::WorkResult FieldApplication::step(void* context,unsigned budget){
    return static_cast<FieldApplication*>(context)->owner_.step(budget);
}
bool FieldApplication::close(void* context,bool cancelled){
    return static_cast<FieldApplication*>(context)->owner_.close(cancelled);
}
field_ui::WorkerOwner::Pin FieldApplication::snapshot(){return owner_.snapshot(cache_);}
void FieldApplication::context(field_ui::Context& context,bool pinned)const{
    const bool current=cache_.valid&&cache_.policy&&!owner_.policy_pending()&&
        cache_.policy->revision()==owner_.privacy_revision();
    context.privacy_ready=current;context.defer_map=!pinned;
    context.map=pinned&&current&&cache_.map_valid?&cache_.map:nullptr;
    if(current&&cache_.identification){
        context.identification=&*cache_.identification;context.identification_key=cache_.identification_key.data();
        context.identification_type=cache_.identification_type;
    }
}
#if defined(ARDUINO_ARCH_ESP32)
FieldWorkPort FieldApplication::sd_port(SdSessionWorker& worker){
    FieldWorkPort port;port.context=&worker;
    port.submit=[](void* context,const FieldWorkRequest& request){
        SdWorkRequest native;native.id=request.id;
        native.context=const_cast<FieldWorkRequest*>(&request);
        native.step=[](void* value,unsigned budget){
            const auto& work=*static_cast<const FieldWorkRequest*>(value);
            switch(work.step(work.context,budget)){
                case field_ui::WorkResult::Done:return WorkStep::Done;
                case field_ui::WorkResult::Error:return WorkStep::Error;
                default:return WorkStep::Pending;
            }
        };
        native.close=[](void* value,bool cancelled){
            const auto& work=*static_cast<const FieldWorkRequest*>(value);
            return work.close(work.context,cancelled);
        };
        return static_cast<SdSessionWorker*>(context)->submit_work(native);
    };
    port.cancel=[](void* context,std::uint32_t id){static_cast<SdSessionWorker*>(context)->cancel_work(id);};
    port.snapshot=[](void* context,FieldWorkAck& ack){
        SdWorkSnapshot native;if(!static_cast<SdSessionWorker*>(context)->work_snapshot(native))return false;
        ack={native.id,native.worker_generation,native.media_generation,native.closed};return true;
    };
    return port;
}
#endif
}
