// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/controller.hpp"
#include "upload_flow/exporter.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace field::storage;
using namespace field_ui;
struct Disk:PersistentIo {
    std::array<std::vector<std::uint8_t>,4> data;
    bool size(Stream s,std::uint64_t& n)override{n=data[unsigned(s)].size();return true;}
    std::size_t read_at(Stream s,std::uint64_t p,std::uint8_t* out,std::size_t n)override{
        auto& d=data[unsigned(s)];if(p>d.size())return 0;
        n=std::min(n,d.size()-std::size_t(p));if(n)std::memcpy(out,d.data()+p,n);return n;
    }
    std::size_t write_at(Stream s,std::uint64_t p,const std::uint8_t* in,std::size_t n)override{
        auto& d=data[unsigned(s)];if(p+n>d.size())d.resize(p+n);
        if(n)std::memcpy(d.data()+p,in,n);
        return n;
    }
    bool truncate(Stream s,std::uint64_t n)override{data[unsigned(s)].resize(n);return true;}
    bool sync(Stream)override{return true;}
};
struct Files:FileIo {
    std::array<FileEntry,2> entries{{{{3,ManagedFileKind::csv},123,1,456,false},{{4,ManagedFileKind::journal},999,1,789,true}}};
    std::array<bool,2> removed{};
    bool catalogue(std::uint64_t,FilePage& page)override{
        page={};for(unsigned i=0;i<2;++i)if(!removed[i])page.entries[page.count++]=entries[i];
        page.finished=true;return true;
    }
    bool inspect(FileId id,FileEntry& out)override{
        for(unsigned i=0;i<2;++i) {
            if(!removed[i]&&entries[i].id.run_id==id.run_id&&entries[i].id.kind==id.kind){
                out=entries[i];return true;
            }
        }
        return false;
    }
    bool remove(FileId id)override{
        for(unsigned i=0;i<2;++i) {
            if(entries[i].id.run_id==id.run_id&&entries[i].id.kind==id.kind){
                removed[i]=true;return true;
            }
        }
        return false;
    }
};
struct ExportIo:field::upload_flow::ExportIo {
    PersistentStore& store;std::optional<RunJournalReader> reader;std::string csv;
    explicit ExportIo(PersistentStore& s):store(s){}
    bool begin_export(std::uint64_t run,field::sessions::FrozenFile& file)override{
        reader.emplace(store,run);csv.clear();std::strcpy(file.path.data(),"/dummy-export.csv");return true;
    }
    field::upload::Read journal_read(std::uint8_t* out,std::size_t bound)override{
        auto r=reader->read(out,bound,1);
        return {r.bytes,r.state==ReadState::error?field::upload::IoState::error:
            r.state==ReadState::eof?field::upload::IoState::eof:field::upload::IoState::data};
    }
    bool csv_write(const std::uint8_t* p,std::size_t n)override{csv.append(reinterpret_cast<const char*>(p),n);return true;}
    bool finish_export()override{return true;}
    void abort_export()override{csv.clear();reader.reset();}
};
struct Owner {
    PersistentStore& store;wardrive::PrivacyPolicy& policy;
    ExportIo export_io;field::upload_flow::Exporter exporter;
    std::optional<CsvObservationImport> importer;
    std::uint64_t generation=0;unsigned commits=0;std::size_t at=0;
    const std::string csv=
        "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n"
        "00:11:22:33:44:01,DUMMY-ONLY,[WPA2],2026-11-21 06:07:08,6,2437,-42,43.1,-76.2,5,3,,,WIFI\n";
    Owner(PersistentStore& s,wardrive::PrivacyPolicy& p):store(s),policy(p),export_io(s),exporter(export_io,p){}
    static ReadResult read(void* c,std::uint8_t* out,std::size_t n) {
        auto& self=*static_cast<Owner*>(c);n=std::min({n,self.csv.size()-self.at,std::size_t{7}});
        if(n)std::memcpy(out,self.csv.data()+self.at,n);
        self.at+=n;
        return {n,self.at==self.csv.size()?ReadState::eof:ReadState::data};
    }
    static bool start_import(void* c,FileId id,const CsvImportOptions& input,std::uint64_t generation,std::uint64_t revision){
        auto& self=*static_cast<Owner*>(c);CHECK(id.run_id==3&&id.kind==ManagedFileKind::csv);
        CHECK(revision==self.policy.revision());auto options=input;options.ingest_monotonic_ms=45000;
        self.at=0;self.generation=generation;self.importer.emplace(self.store,options,self.policy,read,&self);return true;
    }
    static bool submit(void* c,const Action& a,const Query&) {
        auto& self=*static_cast<Owner*>(c);self.generation=a.generation;
        if(a.kind==Kind::PrepareExport)return self.exporter.begin(a.id);
        if(a.kind==Kind::ConfirmExport){CHECK(a.token==512);++self.commits;return true;}
        return a.kind==Kind::Home;
    }
};
int main(){
    Disk disk;wardrive::PrivacyPolicy policy;PersistentStore store(disk,{64,{},{}});
    CHECK(store.begin_recovery()==PersistentResult::pending);
    while(store.recovery_tick(16)==PersistentResult::pending){}
    Files files;FileActions file_actions(files,store);Owner owner(store,policy);
    ExternalActions actions;actions.submit=Owner::submit;actions.import_csv=Owner::start_import;actions.context=&owner;
    Controller controller(store,policy,actions,&file_actions);
    auto action=[&](Kind kind){Action a;a.kind=kind;a.route=controller.model().navigation.route();
        a.generation=controller.model().navigation.generation();a.privacy_revision=policy.revision();return a;};
    auto go=[&](Route route){auto a=action(Kind::Navigate);a.value=int(route);CHECK(controller.execute(a));};
    auto select=[&](unsigned index){go(Route::Sessions);auto a=action(Kind::Select);a.id=index;CHECK(controller.execute(a));};
    select(0);go(Route::Import);
    auto a=action(Kind::EditText);a.field=Field::ImportRun;a.assign("4");CHECK(controller.execute(a));
    a=action(Kind::EditChoice);a.field=Field::ImportClock;a.value=int(CsvClock::Utc);CHECK(controller.execute(a));
    a=action(Kind::ImportCsv);CHECK(controller.execute(a));
    PersistentResult imported;
    do{imported=owner.importer->tick(policy);CHECK(controller.publish_import(owner.generation,imported,*owner.importer));}
    while(imported==PersistentResult::pending);
    CHECK(imported==PersistentResult::finished&&controller.model().imported==1&&controller.model().import_invalid==0);
    CHECK(owner.csv.find("DUMMY-ONLY")!=std::string::npos);
    select(1);go(Route::Export);a=action(Kind::PrepareExport);CHECK(controller.execute(a));
    field::upload_flow::Run exported;field::upload_flow::Step step;
    do{step=owner.exporter.tick(exported);CHECK(controller.publish_export(owner.generation,512,step,owner.exporter.progress()));}
    while(step==field::upload_flow::Step::pending);
    CHECK(step==field::upload_flow::Step::ready&&exported.eligible_rows==1);
    CHECK(owner.export_io.csv.find("DUMMY-ONLY")!=std::string::npos);
    a=action(Kind::ConfirmExport);a.id=4;a.token=512;CHECK(controller.execute(a));CHECK(owner.commits==1);
    CHECK(!controller.execute(a));
    a=action(Kind::PrepareExport);CHECK(controller.execute(a));
    do{step=owner.exporter.tick(exported);CHECK(controller.publish_export(owner.generation,512,step,owner.exporter.progress()));}
    while(step==field::upload_flow::Step::pending);
    a=action(Kind::ConfirmExport);a.id=4;a.token=512;CHECK(policy.block("00:ff:ee:dd:cc:bb"));
    CHECK(!controller.execute(a)&&owner.commits==1&&!controller.model().prepared_export);
    select(1);a=action(Kind::PrepareDelete);CHECK(controller.execute(a));
    a=action(Kind::ConfirmDelete);a.id=4;a.token=controller.model().file_deletion.nonce;CHECK(controller.execute(a));
    a=action(Kind::Home);CHECK(controller.execute(a));unsigned ticks=0;
    while(controller.model().busy){controller.tick(2);CHECK(++ticks<1000);}
    CHECK(store.ready()&&!files.removed[1]); // Committed index rebuild drains; cancelled removal preserves source.
    select(0);a=action(Kind::PrepareDelete);CHECK(controller.execute(a));
    a=action(Kind::ConfirmDelete);a.id=3;a.token=controller.model().file_deletion.nonce;CHECK(controller.execute(a));
    while(controller.model().busy)controller.tick(2);
    CHECK(files.removed[0]&&!files.removed[1]);
    std::cout<<"Managed-ID CSV import, real filtered export, privacy/one-use confirmation and late-cancel delete drain passed\n";
}
