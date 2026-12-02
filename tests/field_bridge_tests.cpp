// SPDX-License-Identifier: GPL-3.0-only
#include "support/field_owner_fixture.hpp"
#include "arduino/field_application.hpp"
#include "field_ui/workspace.hpp"
using namespace field_owner_test;
using namespace field::arduino;
namespace {
struct Runner {
    Guard& guard;FieldWorkRequest request;FieldWorkAck ack;
    bool active=false,closing=false,cancelled=false,pause_before_close=false,close_done=false;
    unsigned submissions=0,ack_wait=0;
    explicit Runner(Guard& g):guard(g){}
    static bool submit(void* c,const FieldWorkRequest& r){
        auto& self=*static_cast<Runner*>(c);CHECK(!self.active);
        self.request=r;self.ack={r.id,1,1,false};self.active=true;self.closing=false;
        self.cancelled=false;self.close_done=false;++self.submissions;return true;
    }
    static void cancel(void* c,std::uint32_t id){
        auto& self=*static_cast<Runner*>(c);CHECK(self.active&&self.request.id==id);
        self.cancelled=true;self.closing=true;
    }
    static bool snapshot(void* c,FieldWorkAck& out){out=static_cast<Runner*>(c)->ack;return true;}
    FieldWorkPort port(){return {this,submit,cancel,snapshot};}
    void tick(){
        if(!active)return;
        guard.worker=true;
        if(!closing){
            const auto result=request.step(request.context,64);
            if(result!=WorkResult::Pending){closing=true;cancelled=result==WorkResult::Error;}
        }
        if(closing&&!pause_before_close){
            if(!close_done)close_done=request.close(request.context,cancelled);
            if(close_done){
                if(ack_wait)--ack_wait;
                else {active=false;ack.closed=true;}
            }
        }
        guard.worker=false;
    }
};
}
int main(){
    Guard guard;Files files(guard);wardrive::PrivacyPolicy privacy;
    PersistentStore store(files,{64,{},{}});FileActions file_actions(files,store);
    std::vector<std::uint16_t> cache(2*65536),pixels(410*330);
    field_map::TileJob<2> tiles(cache.data(),cache.size(),{tile,nullptr},pixels.data(),pixels.size());
    field_map::Scene scene(tiles,"DUMMY ONLY");std::array<Action,8> payload;
    OwnerControl control;Publisher publisher;OwnerHooks hooks;hooks.context=&publisher;hooks.publish_privacy=Publisher::publish;
    WorkerOwner owner(store,privacy,file_actions,files,scene,payload.data(),control,guard.hooks(),{},{},hooks);
    OwnerSnapshot snapshot;Runner runner(guard);FieldApplication bridge(owner,snapshot,runner.port());
    auto action=[&](Kind kind){auto pin=bridge.snapshot();CHECK(pin);
        Action a;a.kind=kind;a.route=snapshot.model.navigation.route();
        a.generation=snapshot.model.navigation.generation();a.privacy_revision=snapshot.policy->revision();return a;};
    auto drain=[&]{unsigned count=0;do{runner.tick();bridge.poll();CHECK(++count<10000);}while(!bridge.closed());};
    auto a=action(Kind::Navigate);a.value=int(Route::Statistics);
    const auto before=files.io;CHECK(bridge.post(a)&&files.io==before&&!bridge.closed());
    {
        auto pin=bridge.snapshot();CHECK(pin);
        runner.tick();CHECK(files.io==before); // Worker never races a GUI pixel/model pin.
        field_ui::Context context;bridge.context(context,true);CHECK(context.privacy_ready);
    }
    drain();CHECK(snapshot.valid&&runner.submissions==1);
    // Admit a command after Done but before the first close callback: close()
    // drains it on the same worker; further admission is backpressured.
    a=action(Kind::EditText);a.field=Field::Search;a.assign("first");runner.pause_before_close=true;
    CHECK(bridge.post(a));unsigned count=0;
    while(!runner.closing){runner.tick();CHECK(++count<1000);}
    a=action(Kind::EditText);a.field=Field::Search;a.assign("raced-close");CHECK(bridge.post(a));
    runner.pause_before_close=false;runner.tick();
    CHECK(!bridge.post(a)); // Closing rejects new payloads rather than deadlocking.
    drain();{auto pin=bridge.snapshot();CHECK(pin&&std::string(snapshot.model.query.text.data())=="raced-close");}
    // Old closed publications must not acknowledge a different operation.
    a=action(Kind::EditText);a.field=Field::Search;a.assign("next");CHECK(bridge.post(a));
    const auto active=bridge.operation_id();const auto real=runner.ack;runner.ack={active-1,1,1,true};
    bridge.poll();CHECK(bridge.operation_id()==active&&!bridge.closed());runner.ack=real;drain();
    files.paged=true;
    a=action(Kind::Navigate);a.value=int(Route::Sessions);CHECK(bridge.post(a));drain();
    {auto pin=bridge.snapshot();CHECK(pin&&snapshot.model.files.entries[0].id.run_id==1000);}
    CHECK(!files.directory); // No directory handle survives a closed work item.
    a=action(Kind::Next);CHECK(bridge.post(a));drain();
    {auto pin=bridge.snapshot();CHECK(pin&&snapshot.model.files.entries[0].id.run_id==1008);}
    a=action(Kind::Next);CHECK(bridge.post(a));drain();
    {auto pin=bridge.snapshot();CHECK(pin&&snapshot.model.files.entries[0].id.run_id==1016&&snapshot.model.files.finished);}
    a=action(Kind::Previous);CHECK(bridge.post(a));drain();
    {auto pin=bridge.snapshot();CHECK(pin&&snapshot.model.files.entries[0].id.run_id==1008);}
    // Retire stays pending through finite close failures and matching ACK.
    files.close_wait=2;bridge.cancel(true);CHECK(!bridge.closed());
    {
        auto pin=bridge.snapshot();CHECK(pin);runner.tick();CHECK(!bridge.closed());
    }
    drain();CHECK(control.retired.load()&&!bridge.post(a)&&!bridge.cached().valid);
    bridge.clear_snapshot();CHECK(!bridge.cached().valid&&bridge.resume());
    field_ui::Context context;bridge.context(context,false);CHECK(!context.privacy_ready&&context.defer_map&&!context.map);
    std::cout<<"SDK work bridge: queued-only UI, pinned pixels, close race drain, stale ACK rejection and retire/resume passed\n";
}
