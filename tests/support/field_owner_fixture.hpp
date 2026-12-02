#pragma once
// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/worker_owner.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace field_ui;
using namespace field::storage;
namespace field_owner_test {
struct Guard {
    std::mutex mutex;bool worker=false;std::atomic<bool> held{false};
    static bool take(void* c,unsigned timeout){CHECK(timeout==0);auto& g=*static_cast<Guard*>(c);if(g.held.load()||!g.mutex.try_lock())return false;g.held.store(true);return true;}
    static void give(void* c){auto& g=*static_cast<Guard*>(c);g.held.store(false);g.mutex.unlock();}
    static bool context(void* c){return static_cast<Guard*>(c)->worker;}
    OwnerGuard hooks(){return {this,take,give,context};}
};
inline std::uint32_t crc(std::string_view bytes){
    std::uint32_t value=~0u;
    for(unsigned char c:bytes){value^=c;for(unsigned i=0;i<8;++i)value=(value>>1)^(0xedb88320u&(0u-(value&1)));}
    return ~value;
}
struct Files:PersistentIo,FileIo,WorkerFiles {
    Guard& guard;std::array<std::vector<std::uint8_t>,4> data;
    unsigned io=0,close_wait=0,csv_close_wait=0,commits=0;
    bool csv_open=false,export_open=false,removed=false,available=true,paged=false,directory=false;
    std::uint64_t directory_next=0;
    std::uint64_t media=1;std::size_t at=0;
    std::string exported;
    const std::string csv=
        "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n"
        "00:11:22:33:44:ee,CSV-DUMMY,[WPA2],2026-11-21 06:07:08,6,2437,-42,0,0,0,3,,,WIFI\n";
    explicit Files(Guard& g):guard(g){}
    void check(){CHECK(guard.worker);++io;}
    bool initialize()override{check();return available;}
    std::uint64_t media_generation()const override{return media;}
    bool size(Stream s,std::uint64_t& n)override{check();n=data[unsigned(s)].size();return available;}
    std::size_t read_at(Stream s,std::uint64_t p,std::uint8_t* out,std::size_t n)override{
        check();auto& d=data[unsigned(s)];if(!available||p>d.size())return 0;
        n=std::min(n,d.size()-std::size_t(p));if(n)std::memcpy(out,d.data()+p,n);return n;
    }
    std::size_t write_at(Stream s,std::uint64_t p,const std::uint8_t* in,std::size_t n)override{
        check();if(!available)return 0;auto& d=data[unsigned(s)];if(p+n>d.size())d.resize(p+n);
        if(n)std::memcpy(d.data()+p,in,n);
        return n;
    }
    bool truncate(Stream s,std::uint64_t n)override{check();if(!available)return false;data[unsigned(s)].resize(n);return true;}
    bool sync(Stream)override{check();return available;}
    bool catalogue(std::uint64_t cursor,FilePage& p)override{
        if(paged){
            check();p={};if(!cursor){directory=true;directory_next=0;}
            if(!directory||cursor!=directory_next)return false;
            for(std::uint64_t i=cursor;i<std::min<std::uint64_t>(20,cursor+8);++i)
                p.entries[p.count++]={{1000+i,ManagedFileKind::csv},0,media,0,false};
            p.next=cursor+p.count;p.finished=p.next==20;directory_next=p.next;return true;
        }
        check();p={};if(!removed){p.entries[0]={{77,ManagedFileKind::csv},csv.size(),media,crc(csv),false};p.count=1;}
        p.entries[p.count++]={{1,ManagedFileKind::journal},data[0].size(),media,0,false};p.finished=true;return available;
    }
    bool inspect(FileId id,FileEntry& out)override{
        check();if(removed||id.run_id!=77||id.kind!=ManagedFileKind::csv)return false;
        out={id,csv.size(),media,crc(csv),false};return true;
    }
    bool remove(FileId)override{check();removed=true;return true;}
    bool open_csv(FileId id)override{check();if(id.run_id!=77||id.kind!=ManagedFileKind::csv)return false;at=0;csv_open=true;return true;}
    ReadResult read_csv(std::uint8_t* out,std::size_t n)override{
        check();CHECK(csv_open);n=std::min({n,csv.size()-at,std::size_t{19}});
        if(n)std::memcpy(out,csv.data()+at,n);
        at+=n;
        return {n,at==csv.size()?ReadState::eof:ReadState::data};
    }
    bool close_csv()override{check();if(csv_close_wait){--csv_close_wait;return false;}csv_open=false;return true;}
    bool begin_export(std::uint64_t,field::sessions::FrozenFile& file)override{
        check();exported.clear();export_open=true;std::strcpy(file.path.data(),"/dummy-export.csv");return true;
    }
    bool write_export(const std::uint8_t* p,std::size_t n)override{check();CHECK(export_open);exported.append(reinterpret_cast<const char*>(p),n);return true;}
    bool seal_export()override{check();export_open=false;return true;}
    bool commit_export(const field::upload_flow::Run& run)override{
        check();if(export_open||run.file.bytes!=exported.size()||run.file.crc32!=crc(exported))return false;
        ++commits;return true;
    }
    void abort_export()override{check();export_open=false;exported.clear();}
    bool close(bool)override{check();if(close_wait){--close_wait;return false;}CHECK(!csv_open&&!export_open);directory=false;return true;}
};
struct Publisher {
    bool accept=true;std::uint64_t published=1;
    Guard* guard=nullptr;unsigned lookup_calls=0;
    static const wardrive::classify::Lookup* lookup(void* c,const wardrive::Observation&){
        auto& self=*static_cast<Publisher*>(c);CHECK(self.guard&&self.guard->worker);++self.lookup_calls;return nullptr;
    }
    static bool location(void* c,field_map::Geo& fix){
        auto& self=*static_cast<Publisher*>(c);CHECK(self.guard&&self.guard->worker);fix={0,0,true};return true;
    }
    static bool publish(void* c,const wardrive::PrivacySnapshot& p){
        auto& self=*static_cast<Publisher*>(c);if(!self.accept)return false;self.published=p.revision();return true;
    }
    static std::uint64_t now(void*){return 9000;}
};
struct Network {
    field::services::Query query;unsigned cleanup=0;bool active=false,cancelled=false;
    static bool submit(void* c,const field::services::Query& q){auto& n=*static_cast<Network*>(c);n.query=q;n.active=true;n.cleanup=3;return true;}
    static void cancel(void* c,std::uint64_t generation){auto& n=*static_cast<Network*>(c);CHECK(generation==n.query.generation);n.cancelled=true;}
    static bool poll(void* c,field::services::Result& out,bool& changed,bool& closed){
        auto& n=*static_cast<Network*>(c);changed=true;
        CHECK(field::services::decode_response(n.query,
            R"({"success":true,"user":"DUMMY","statistics":{"discoveredWiFiGPS":12}})",out));
        out.status=n.cancelled?field::services::Status::Cancelled:field::services::Status::Success;
        if(n.cleanup)--n.cleanup;
        closed=n.cleanup==0;if(closed)n.active=false;return true;
    }
};
inline bool tile(void*,field_map::Tile,std::uint16_t* p,std::size_t n){std::fill_n(p,n,0x1234);return true;}
}
