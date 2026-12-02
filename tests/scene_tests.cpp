// SPDX-License-Identifier: GPL-3.0-only
#include "field_map/scene.hpp"
#include "session_storage/persistent.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
namespace {
using namespace field::storage;
struct Disk:PersistentIo{
    std::array<std::vector<std::uint8_t>,4> files;
    bool size(Stream s,std::uint64_t& n)override{n=files[unsigned(s)].size();return true;}
    std::size_t read_at(Stream s,std::uint64_t p,std::uint8_t* out,std::size_t n)override{
        auto& f=files[unsigned(s)];if(p>f.size())return 0;n=std::min(n,f.size()-std::size_t(p));
        if(n)std::memcpy(out,f.data()+p,n);
        return n;
    }
    std::size_t write_at(Stream s,std::uint64_t p,const std::uint8_t* in,std::size_t n)override{
        auto& f=files[unsigned(s)];if(p+n>f.size())f.resize(p+n);if(n)std::memcpy(f.data()+p,in,n);return n;
    }
    bool truncate(Stream s,std::uint64_t n)override{files[unsigned(s)].resize(n);return true;}
    bool sync(Stream)override{return true;}
};
bool tile(void* count,field_map::Tile t,std::uint16_t* out,std::size_t n){
    ++*static_cast<unsigned*>(count);CHECK(t.z<=20&&n==65536);
    std::fill_n(out,n,static_cast<std::uint16_t>(0x1000+(t.x%16)*32+t.y%16));return true;
}
}
int main(){
    using namespace field_map;
    Disk disk;wardrive::PrivacyPolicy privacy;PersistentStore store(disk,{2048,{},{}});
    CHECK(store.begin_recovery()==PersistentResult::pending);
    while(store.recovery_tick(64)==PersistentResult::pending){}
    for(unsigned i=0;i<1000;++i){
        wardrive::Observation o;o.type=wardrive::SignalType::Ble;char key[18];
        std::snprintf(key,sizeof(key),"00:11:22:%02x:%02x:%02x",(i>>16)&255,(i>>8)&255,i&255);
        o.key=key;o.name="GOVEE light";o.observed_ms=1000+i;o.rssi=-55;
        o.location=wardrive::Location{0,0,{},3,o.observed_ms};
        CHECK(store.append(1,o,privacy)==PersistentResult::ok);
    }
    std::vector<std::uint16_t> cache(2*65536),pixels(410*330);
    unsigned reads=0;TileJob<2> job(cache.data(),cache.size(),{tile,&reads},pixels.data(),pixels.size());
    Scene scene(job,"DUMMY ONLY - synthetic XYZ fixture");
    CHECK(scene.begin(77,privacy.revision()));
    auto load_tiles=[&]{
        unsigned ticks=0;while(job.state()==TileState::Pending){
            const auto before=reads;scene.tick_tiles(77,privacy.revision());CHECK(reads-before<=1);CHECK(++ticks<=9);
        }CHECK(job.state()==TileState::Ready);
    };
    auto observations=[&]{
        CHECK(store.begin_query({},privacy)==PersistentResult::pending);Page page;std::size_t count=0;
        do{
            const auto result=store.query_tick(page,privacy,31);
            CHECK(result==PersistentResult::pending||result==PersistentResult::ready||result==PersistentResult::finished);
            for(std::size_t i=0;i<page.count;++i){
                const auto classification=wardrive::classify::identify(page.rows[i].latest);
                CHECK(classification.category==wardrive::classify::Category::SmartHome);
                CHECK(scene.observation(page.rows[i].latest,privacy,&classification));++count;
            }
        }while(!page.finished);
        CHECK(count==1000);scene.finish_observations(77,privacy.revision());
    };
    load_tiles();observations();auto frame=scene.frame();
    CHECK(frame.cluster_count==1&&frame.clusters[0].count==1000);
    const auto cell=frame.clusters[0].first_key,old_content=frame.content_revision;
    CHECK(scene.selection(cell,old_content)&&scene.selection(cell,old_content)->key[0]);
    CHECK(scene.command({Kind::ZoomIn},77,privacy.revision()));CHECK(!scene.selection(cell,old_content));
    load_tiles();observations();CHECK(!scene.selection(cell,old_content));
    CHECK(scene.layers(1,UINT32_MAX,77,privacy.revision()));load_tiles();observations();CHECK(scene.frame().cluster_count==0);
    CHECK(scene.layers(2,1u<<unsigned(wardrive::classify::Category::SmartHome),77,privacy.revision()));
    load_tiles();observations();CHECK(scene.frame().clusters[0].count==1000);
    CHECK(scene.command({Kind::Pan,20,30},77,privacy.revision()));CHECK(!scene.viewport().following());
    const auto panned=scene.viewport().center();
    CHECK(scene.location({1,1,true},77,privacy.revision()));CHECK(scene.viewport().center().latitude==panned.latitude);
    CHECK(scene.command({Kind::Follow},77,privacy.revision()));CHECK(scene.viewport().following());
    CHECK(std::abs(scene.viewport().center().latitude-1)<0.000001);
    scene.tick_tiles(77,privacy.revision()+1);CHECK(job.state()==TileState::Cancelled);
    CHECK(scene.frame().cluster_count==0);
    TileJob<2> short_job(cache.data(),cache.size(),{tile,&reads},pixels.data(),1);
    Scene short_scene(short_job,"DUMMY ONLY");
    CHECK(!short_scene.begin(1,privacy.revision()));
    CHECK(!short_scene.frame().pixels&&short_scene.frame().pixel_count==0);
    std::cout<<"1000 actual persistent query rows streamed into bounded geographic cells; layer/follow/pan/tile and stale-cell selection passed\n";
}
