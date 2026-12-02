// SPDX-License-Identifier: GPL-3.0-only
#include "support/field_owner_fixture.hpp"
using namespace field_owner_test;
int main(){
    Guard guard;guard.worker=true;Files files(guard);wardrive::PrivacyPolicy privacy;
    PersistentStore store(files,{2048,{},{}});CHECK(store.begin_recovery()==PersistentResult::pending);
    while(store.recovery_tick(64)==PersistentResult::pending){}
    for(unsigned i=0;i<1000;++i){
        wardrive::Observation o;o.type=wardrive::SignalType::Ble;char key[18];
        std::snprintf(key,sizeof(key),"00:11:22:%02x:%02x:%02x",(i>>16)&255,(i>>8)&255,i&255);
        o.key=key;o.name="Govee DUMMY fixture with long public device name";o.observed_ms=1000+i;o.rssi=-55;
        o.utc_seconds=1700000000+i;
        o.location=wardrive::Location{0,0,{},3,o.observed_ms};CHECK(store.append(1,o,privacy)==PersistentResult::ok);
    }
    FileActions file_actions(files,store);std::vector<std::uint16_t> cache(2*65536),pixels(410*330);
    field_map::TileJob<2> tiles(cache.data(),cache.size(),{tile,nullptr},pixels.data(),pixels.size());
    field_map::Scene scene(tiles,"DUMMY ONLY");std::array<Action,8> slots;OwnerControl control;
    Publisher publisher;OwnerHooks hooks;hooks.context=&publisher;hooks.publish_privacy=Publisher::publish;hooks.monotonic_ms=Publisher::now;
    publisher.guard=&guard;hooks.prime_lookup=Publisher::lookup;hooks.current_location=Publisher::location;
    Network network;ServiceOwner service{&network,Network::submit,Network::poll,Network::cancel};
    WorkerOwner owner(store,privacy,file_actions,files,scene,slots.data(),control,guard.hooks(),{},{},hooks,service);
    OwnerSnapshot snapshot;guard.worker=false;
    auto capture=[&]{auto pin=owner.snapshot(snapshot);CHECK(pin&&snapshot.valid);};
    auto action=[&](Kind kind){capture();Action a;a.kind=kind;a.route=snapshot.model.navigation.route();
        a.generation=snapshot.model.navigation.generation();a.privacy_revision=snapshot.policy->revision();return a;};
    auto run=[&]{
        guard.worker=true;WorkResult result;unsigned ticks=0;
        do{result=owner.step(64);CHECK(++ticks<10000);}while(result==WorkResult::Pending);
        CHECK(result==WorkResult::Done);guard.worker=false;capture();
    };
    auto send=[&](Action a){const auto before=files.io;CHECK(owner.post(a));CHECK(files.io==before);run();};
    auto go=[&](Route route){auto a=action(Kind::Navigate);a.value=int(route);send(a);};
    CHECK(owner.step(1)==WorkResult::Error); // GUI thread may never run disk work.
    for(unsigned i=0;i<8;++i){auto a=action(Kind::EditText);a.field=Field::Search;a.assign("queued");CHECK(owner.post(a));}
    CHECK(!owner.post(action(Kind::Refresh)));run();
    auto a=action(Kind::EditText);a.field=Field::Search;a.assign("");send(a);
    go(Route::Statistics);CHECK(snapshot.model.statistics.unique==1000);
    go(Route::Observations);CHECK(snapshot.model.page.count>0);
    OwnerSnapshot independent;{auto pin=owner.snapshot(independent);CHECK(pin);}
    CHECK(independent.model.page.rows[0].latest.name.data()!=snapshot.model.page.rows[0].latest.name.data());
    snapshot.model.page.rows[0].latest.name="changed GUI copy";capture();
    CHECK(snapshot.model.page.rows[0].latest.name!= "changed GUI copy");
    auto repeated=snapshot.model.page.rows[0].latest;
    repeated.observed_ms+=10000;repeated.utc_seconds=*repeated.utc_seconds+100;
    repeated.location->captured_ms=repeated.observed_ms;
    guard.worker=true;CHECK(owner.record(3,repeated)==PersistentResult::ok);guard.worker=false;
    {auto pin=owner.snapshot(snapshot);CHECK(pin);guard.worker=true;const auto before=files.io;
        CHECK(owner.step(1)==WorkResult::Pending);CHECK(!owner.close(true));CHECK(files.io==before);guard.worker=false;}
    go(Route::Map);CHECK(snapshot.map_valid&&snapshot.map.cluster_count==1&&snapshot.map.clusters[0].count==1000);
    CHECK(snapshot.map.location_known);
    CHECK(publisher.lookup_calls>=1000);
    a=action(Kind::MapSelect);a.id=snapshot.map.clusters[0].first_key;a.token=snapshot.map.content_revision;send(a);
    CHECK(snapshot.model.selected&&snapshot.identification&&snapshot.model.selected->latest.key==repeated.key);
    go(Route::History);bool run1=false,run3=false;unsigned records=0;
    for(unsigned pages=0;;++pages){
        CHECK(pages<10);
        for(std::size_t i=0;i<snapshot.model.page.count;++i){
            CHECK(snapshot.model.page.rows[i].latest.key==repeated.key);++records;
            run1=run1||snapshot.model.page.rows[i].run_id==1;
            run3=run3||snapshot.model.page.rows[i].run_id==3;
        }
        if(snapshot.model.page.finished)break;
        send(action(Kind::Next));
    }
    CHECK(records==2&&run1&&run3);
    go(Route::Sessions);CHECK(snapshot.model.files.count==2);
    a=action(Kind::Select);a.id=0;send(a);go(Route::Import);
    a=action(Kind::EditText);a.field=Field::ImportRun;a.assign("2");send(a);
    a=action(Kind::EditChoice);a.field=Field::ImportClock;a.value=int(CsvClock::Utc);send(a);
    a=action(Kind::ImportCsv);files.csv_close_wait=2;send(a);CHECK(snapshot.model.imported==1&&!files.csv_open);
    go(Route::Sessions);a=action(Kind::Select);a.id=1;send(a);go(Route::Export);
    a=action(Kind::PrepareExport);send(a);CHECK(snapshot.model.prepared_export&&snapshot.model.prepared_export->eligible_rows==1000);
    a=action(Kind::ConfirmExport);a.id=1;a.token=snapshot.model.navigation.token();send(a);CHECK(files.commits==1);
    guard.worker=true;CHECK(owner.close(false));guard.worker=false;
    go(Route::Privacy);
    a=action(Kind::EditText);a.field=Field::BlockKey;a.assign("00:ff:ee:dd:cc:bb");send(a);
    go(Route::Blacklist);
    a=action(Kind::Block);publisher.accept=false;CHECK(owner.post(a));
    guard.worker=true;CHECK(owner.step(64)==WorkResult::Pending);guard.worker=false;
    {auto pin=owner.snapshot(snapshot);CHECK(!pin&&owner.policy_pending());}
    publisher.accept=true;run();CHECK(snapshot.policy->revision()==publisher.published);
    go(Route::ProviderStats);a=action(Kind::ServiceQuery);CHECK(owner.post(a));
    guard.worker=true;CHECK(owner.step(64)==WorkResult::Pending);guard.worker=false;
    owner.request_cancel(true);guard.worker=true;CHECK(owner.step(64)==WorkResult::Done);
    files.close_wait=2;unsigned closes=0;while(!owner.close(true)){CHECK(++closes<20);}
    guard.worker=false;CHECK(!network.active&&network.cancelled&&control.retired.load());
    capture();CHECK(snapshot.model.page.count==0&&!snapshot.model.selected&&!snapshot.map_valid);
    CHECK(!owner.post(action(Kind::Refresh)));snapshot.clear();CHECK(!snapshot.valid&&owner.resume());
    std::cout<<"Owner queue8, worker-only IO, C++ copies/pins,1000-row map/history/import, policy publication and closed-ACK retirement passed\n";
}
