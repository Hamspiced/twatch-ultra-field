// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/controller.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace field_ui;
using namespace field::storage;
struct Disk:PersistentIo {
    std::array<std::vector<std::uint8_t>,4> data;
    bool size(Stream s,std::uint64_t& n)override{n=data[static_cast<unsigned>(s)].size();return true;}
    std::size_t read_at(Stream s,std::uint64_t p,std::uint8_t* out,std::size_t n)override{
        auto& d=data[static_cast<unsigned>(s)];if(p>d.size())return 0;
        n=std::min(n,d.size()-static_cast<std::size_t>(p));if(n)std::memcpy(out,d.data()+p,n);return n;
    }
    std::size_t write_at(Stream s,std::uint64_t p,const std::uint8_t* in,std::size_t n)override{
        auto& d=data[static_cast<unsigned>(s)];if(p+n>d.size())d.resize(p+n);
        if(n)std::memcpy(d.data()+p,in,n);
        return n;
    }
    bool truncate(Stream s,std::uint64_t n)override{data[static_cast<unsigned>(s)].resize(n);return true;}
    bool sync(Stream)override{return true;}
};
struct ServiceOwner {
    field::services::Query last;unsigned requests=0,cancels=0;
    static bool request(void* c,const field::services::Query& q){
        auto& self=*static_cast<ServiceOwner*>(c);self.last=q;++self.requests;return true;
    }
    static void cancel(void* c,std::uint64_t){++static_cast<ServiceOwner*>(c)->cancels;}
};
int main() {
    Disk disk;wardrive::PrivacyPolicy policy;PersistentStore store(disk,{512,{},{}});
    CHECK(store.begin_recovery()==PersistentResult::pending);
    while(store.recovery_tick(32)==PersistentResult::pending){}
    for(unsigned i=0;i<100;++i) {
        wardrive::Observation o;char key[18];std::snprintf(key,sizeof(key),"00:11:22:33:44:%02x",i);
        o.key=key;o.name=i%2?"odd":"even";
        o.channel=i%2?6:11;o.rssi=-40-static_cast<int>(i%50);o.observed_ms=1000+i;
        o.location=wardrive::Location{40,-74,{},3,o.observed_ms};
        o.metadata.connectability=wardrive::Connectability::Yes;
        CHECK(store.append(i<50?1:2,o,policy)==PersistentResult::ok);
    }
    ServiceOwner service;
    ExternalActions external;external.service=ServiceOwner::request;external.cancel=ServiceOwner::cancel;external.context=&service;
    Controller controller(store,policy,external);
    PublicSettings restored_settings;restored_settings.theme=Theme::Amber;restored_settings.text_percent=150;
    CHECK(controller.restore_settings(restored_settings,true));
    controller.clear_transient();
    CHECK(controller.model().settings==restored_settings&&controller.model().settings_durable);
    auto invalid_settings=restored_settings;invalid_settings.text_percent=101;
    CHECK(!controller.restore_settings(invalid_settings,false));
    CHECK(controller.model().settings==restored_settings&&controller.model().settings_durable);
    controller.settings_persisted(false);CHECK(!controller.model().settings_durable);
    controller.settings_persisted(true);CHECK(controller.model().settings_durable);
    auto action=[&](Kind kind) {
        Action a;a.kind=kind;a.route=controller.model().navigation.route();
        a.generation=controller.model().navigation.generation();a.privacy_revision=policy.revision();return a;
    };
    auto go=[&](Route route) {auto a=action(Kind::Navigate);a.value=static_cast<int>(route);
        if(route==Route::ZoneEdit)a.id=UINT64_MAX;
        CHECK(controller.execute(a));};
    auto drain=[&]{unsigned ticks=0;while(controller.model().busy){controller.tick(31);CHECK(++ticks<1000);}};
    go(Route::Statistics);drain();CHECK(controller.model().statistics.unique==100);
    go(Route::Observations);drain();CHECK(controller.model().page.count==8);
    auto old=action(Kind::Select);old.id=0;
    auto a=action(Kind::Next);CHECK(controller.execute(a));drain();
    CHECK(!controller.execute(old));
    a=action(Kind::EditText);a.field=Field::Search;a.assign("odd");CHECK(controller.execute(a));
    a=action(Kind::Refresh);CHECK(controller.execute(a));drain();
    for(std::size_t i=0;i<controller.model().page.count;++i)CHECK(controller.model().page.rows[i].latest.name=="odd");
    a=action(Kind::Select);a.id=0;CHECK(controller.execute(a));CHECK(controller.model().selected);
    a=action(Kind::SelectKey);a.assign("00:11:22:33:44:5a");a.value=0;
    CHECK(controller.execute(a));drain();CHECK(controller.model().selected);
    CHECK(controller.model().selected->latest.key=="00:11:22:33:44:5a");
    const auto key=controller.model().selected->latest.key;
    a=action(Kind::Block);CHECK(controller.execute(a));CHECK(policy.blocked_count()==1);
    CHECK(!controller.model().selected&&controller.model().page.count==0);
    go(Route::Statistics);drain();CHECK(controller.model().statistics.unique==99);
    go(Route::ZoneEdit);
    for(auto f:{Field::Latitude,Field::Longitude,Field::Radius}) {
        a=action(Kind::EditText);a.field=f;a.assign(f==Field::Radius?"300":"0");CHECK(controller.execute(a));
    }
    a=action(Kind::SaveZone);CHECK(controller.execute(a));CHECK(policy.zone_count()==1);
    go(Route::Sessions);a=action(Kind::Select);a.id=1;CHECK(controller.execute(a));
    a=action(Kind::PrepareDelete);CHECK(controller.execute(a));CHECK(controller.model().deletion.nonce);
    a=action(Kind::ConfirmDelete);a.id=1;a.token=controller.model().deletion.nonce;
    CHECK(controller.execute(a));CHECK(!controller.execute(a));drain();CHECK(store.ready());
    go(Route::Statistics);drain();CHECK(controller.model().statistics.unique==50 || controller.model().statistics.unique==49);
    go(Route::ProviderStats);a=action(Kind::ServiceQuery);CHECK(controller.execute(a));CHECK(service.requests==1);
    field::services::Result response;
    CHECK(field::services::decode_response(service.last,
        R"({"success":true,"user":"dummy-fixture","statistics":{"discoveredWiFiGPS":123},"rank":7})",response));
    response.status=field::services::Status::Success;CHECK(controller.publish_services(response));
    CHECK(controller.model().service_result.rows[0].number(field::services::Metric::WifiGps)==123);
    a=action(Kind::ServiceQuery);CHECK(controller.execute(a));CHECK(service.requests==2);
    CHECK(!controller.publish_services(response));
    a=action(Kind::Navigate);a.value=static_cast<int>(Route::Privacy);CHECK(controller.execute(a));
    response.generation=service.last.generation;CHECK(!controller.publish_services(response));
    go(Route::Leaderboard);
    a=action(Kind::EditChoice);a.field=Field::ServiceOperation;
    a.value=int(field::services::Operation::wigle_standings);CHECK(controller.execute(a));
    a=action(Kind::ServiceQuery);CHECK(controller.execute(a));
    CHECK(field::services::decode_response(service.last,
        R"({"results":[{"userName":"dummy","rank":1}],"totalUsers":3})",response));
    response.status=field::services::Status::Success;CHECK(controller.publish_services(response));
    a=action(Kind::ServiceQuery);a.id=1;CHECK(controller.execute(a));CHECK(service.last.offset==1);
    const auto cancels_before_next=service.cancels;
    field::services::reset_result(response);response.generation=service.last.generation;
    response.operation=service.last.operation;response.status=field::services::Status::Success;
    response.count=8;response.next_local_page={51,8};
    CHECK(controller.publish_services(response));
    a=action(Kind::ServiceQuery);a.id=1;CHECK(controller.execute(a));
    CHECK(service.last.local_page.snapshot_token==51&&service.last.local_page.row_offset==8);
    CHECK(service.last.offset==1&&service.cancels==cancels_before_next);
    response.generation=service.last.generation;response.next_local_page={51,16};
    CHECK(controller.publish_services(response));
    a=action(Kind::ServiceQuery);a.id=1;CHECK(controller.execute(a));
    CHECK(service.last.local_page.row_offset==16&&service.last.offset==1);
    response.generation=service.last.generation;response.count=4;response.next_local_page={};
    response.next_provider_offset=21;response.total=500;
    CHECK(controller.publish_services(response));
    a=action(Kind::ServiceQuery);a.id=1;CHECK(controller.execute(a));
    CHECK(!service.last.local_page.snapshot_token&&service.last.offset==21);
    CHECK(service.cancels==cancels_before_next);
    response.generation=service.last.generation;response.next_provider_offset.reset();
    CHECK(controller.publish_services(response));
    a=action(Kind::ServiceQuery);a.id=1;CHECK(!controller.execute(a));
    a=action(Kind::EditChoice);a.field=Field::ServiceOperation;
    a.value=int(field::services::Operation::wigle_groups);CHECK(controller.execute(a));
    a=action(Kind::ServiceQuery);CHECK(controller.execute(a));
    CHECK(field::services::decode_response(service.last,
        R"({"groups":[{"groupId":7,"groupName":"dummy-group","members":2}]})",response));
    response.status=field::services::Status::Success;CHECK(controller.publish_services(response));
    a=action(Kind::Select);a.id=0;CHECK(controller.execute(a));
    a=action(Kind::ServiceQuery);a.id=2;CHECK(controller.execute(a));
    CHECK(service.last.operation==field::services::Operation::wigle_members);
    CHECK(std::string(service.last.group.data())=="7");
    Action enter;enter.kind=Kind::EnterRoute;enter.value=int(Route::Observations);
    enter.ui_scope=100;enter.ui_command=1000;enter.privacy_revision=policy.revision();
    CHECK(controller.execute(enter));drain();
    CHECK(controller.model().ui_scope==100&&controller.model().last_ui_accepted);
    auto scoped=action(Kind::EditText);scoped.field=Field::Search;scoped.assign("scoped");
    scoped.ui_scope=100;scoped.ui_command=1001;CHECK(controller.execute(scoped));
    CHECK(controller.model().last_ui_command==1001);
    CHECK(!controller.execute(scoped));
    enter.ui_scope=101;enter.ui_command=1002;enter.value=int(Route::Privacy);
    CHECK(controller.execute(enter));
    CHECK(!controller.execute(scoped)&&controller.model().navigation.route()==Route::Privacy);
    enter.ui_scope=100;enter.ui_command=1003;CHECK(!controller.execute(enter));
    enter.ui_scope=102;enter.ui_command=1004;enter.privacy_revision=policy.revision()-1;
    CHECK(!controller.execute(enter)&&controller.model().ui_scope==101);
    CHECK(controller.model().response_ui_scope==102&&controller.model().response_ui_command==1004&&
          !controller.model().response_ui_accepted);
    controller.clear_transient();
    CHECK(controller.model().ui_scope==101&&controller.model().last_ui_command==1002);
    CHECK(!controller.execute(scoped));
    std::cout<<"Persistent flows, parsed provider generations and scoped UI route/command acknowledgements passed\n";
}
