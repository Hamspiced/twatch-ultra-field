// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/workspace.hpp"
#include "field_ui/font.hpp"
#include "field_map/tile_job.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace field_ui;
using namespace field::storage;
namespace {
struct Disk:PersistentIo {
    std::array<std::vector<std::uint8_t>,4> files;unsigned reads=0;
    bool size(Stream s,std::uint64_t& n)override{n=files[unsigned(s)].size();return true;}
    std::size_t read_at(Stream s,std::uint64_t p,std::uint8_t* out,std::size_t n)override{
        ++reads;auto& f=files[unsigned(s)];if(p>f.size())return 0;
        n=std::min(n,f.size()-std::size_t(p));if(n)std::memcpy(out,f.data()+p,n);return n;
    }
    std::size_t write_at(Stream s,std::uint64_t p,const std::uint8_t* in,std::size_t n)override{
        auto& f=files[unsigned(s)];if(p+n>f.size())f.resize(p+n);if(n)std::memcpy(f.data()+p,in,n);return n;
    }
    bool truncate(Stream s,std::uint64_t n)override{files[unsigned(s)].resize(n);return true;}
    bool sync(Stream)override{return true;}
};
struct Queue {
    std::array<Action,16> values;unsigned count=0;bool accepting=true;
    static bool enqueue(void* c,const Action& action){
        auto& q=*static_cast<Queue*>(c);if(!q.accepting||q.count==q.values.size())return false;
        q.values[q.count++]=action;return true;
    }
    void drain(Controller& controller){
        for(unsigned i=0;i<count;++i){CHECK(controller.execute(values[i]));}
        count=0;
    }
};
std::vector<std::uint16_t> screen(410*502);
void flush(lv_display_t* display,const lv_area_t* area,std::uint8_t* data){
    auto* in=reinterpret_cast<const std::uint16_t*>(data);
    for(int y=area->y1;y<=area->y2;++y)for(int x=area->x1;x<=area->x2;++x)screen[y*410+x]=*in++;
    lv_display_flush_ready(display);
}
void save(lv_display_t* display,const std::string& path){
    lv_tick_inc(200);lv_timer_handler();lv_refr_now(display);
    std::ofstream out(path,std::ios::binary);out<<"P6\n410 502\n255\n";
    for(auto rgb:screen){
        const unsigned char bytes[]={static_cast<unsigned char>((rgb>>11)*255/31),
            static_cast<unsigned char>(((rgb>>5)&63)*255/63),static_cast<unsigned char>((rgb&31)*255/31)};
        out.write(reinterpret_cast<const char*>(bytes),3);
    }
    CHECK(out);
}
void click(lv_obj_t* object){
    CHECK(object);lv_obj_scroll_to_view(object,LV_ANIM_OFF);lv_obj_update_layout(lv_screen_active());
    lv_obj_send_event(object,LV_EVENT_CLICKED,nullptr);
}
void nav_bounds(lv_obj_t* object){
    CHECK(object&&lv_obj_is_visible(object));lv_area_t a;lv_obj_get_coords(object,&a);
    CHECK(a.x1>=0&&a.y1>=0&&a.x2<410&&a.y2<502);CHECK(lv_obj_get_height(object)>=44);
}
bool contains_label(lv_obj_t* object,const char* text){
    if(lv_obj_check_type(object,&lv_label_class)&&std::strstr(lv_label_get_text(object),text))return true;
    for(unsigned i=0;i<lv_obj_get_child_count(object);++i)
        if(contains_label(lv_obj_get_child(object,i),text))return true;
    return false;
}
}
int main(int argc,char** argv){
    lv_init();auto* display=lv_display_create(410,502);
    std::vector<std::uint16_t> draw(410*40);
    lv_display_set_color_format(display,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display,draw.data(),nullptr,draw.size()*2,LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display,flush);
    {
        Disk disk;wardrive::PrivacyPolicy policy;PersistentStore store(disk,{512,{},{}});
        CHECK(store.begin_recovery()==PersistentResult::pending);
        while(store.recovery_tick(32)==PersistentResult::pending){}
        wardrive::ObservationStore live(64);
        for(unsigned i=0;i<96;++i){
            wardrive::Observation o;char key[18];std::snprintf(key,sizeof(key),"00:11:22:33:44:%02x",i);
            o.key=key;o.name=i%2?"DUMMY-ODD":"DUMMY-EVEN";o.rssi=-40-int(i%50);o.channel=6;o.observed_ms=1000+i;
            o.location=wardrive::Location{40,-74,{},3,o.observed_ms};
            o.metadata.source_kind=wardrive::SourceKind::Replay;o.metadata.flags=wardrive::SourceKindKnown|wardrive::Replayed;
            CHECK(store.append(1,o,policy)==PersistentResult::ok);
            if(i<64)CHECK(live.ingest(o,o.observed_ms,policy)==wardrive::IngestResult::Inserted);
        }
        Controller controller(store,policy);Queue queue;Workspace workspace(lv_screen_active(),{Queue::enqueue,&queue});
        Context context;context.live_contacts=&live;
        auto action=[&](Kind kind){Action a;a.kind=kind;a.route=controller.model().navigation.route();
            a.generation=controller.model().navigation.generation();a.privacy_revision=policy.revision();return a;};
        auto drain=[&]{unsigned n=0;while(controller.model().busy){controller.tick(31);CHECK(++n<1000);}};
        auto go=[&](Route route){auto a=action(Kind::Navigate);a.value=int(route);CHECK(controller.execute(a));drain();
            controller.status("DUMMY ONLY - synthetic native fixture");workspace.update(controller.model(),policy,context);};
        go(Route::Observations);CHECK(workspace.surface()&&controller.model().page.count==8);
        auto* search=workspace.surface()->control(0);const auto before=disk.reads;
        CHECK(lv_obj_get_height(search)>=44);
        lv_textarea_set_text(search,"DUMMY-ODD");lv_obj_send_event(search,LV_EVENT_VALUE_CHANGED,nullptr);
        click(workspace.surface()->control(1));CHECK(disk.reads==before); // Touch callback never performs disk I/O.
        queue.drain(controller);drain();workspace.update(controller.model(),policy,context);
        for(std::size_t i=0;i<controller.model().page.count;++i)CHECK(controller.model().page.rows[i].latest.name=="DUMMY-ODD");
        click(workspace.surface()->control(3));queue.drain(controller);
        workspace.update(controller.model(),policy,context);CHECK(controller.model().selected);
        go(Route::Radar);CHECK(workspace.surface());
        click(workspace.surface()->control(0));queue.drain(controller);drain();
        workspace.update(controller.model(),policy,context);
        CHECK(controller.model().selected&&controller.model().selected->latest.key==live.contacts()[0].latest.key);
        for(unsigned scale=0;scale<3;++scale){
            auto resize=action(Kind::EditChoice);resize.field=Field::TextScale;resize.value=static_cast<int>(scale);
            CHECK(controller.execute(resize));
            for(unsigned i=0;i<unsigned(Route::Count);++i){
                go(static_cast<Route>(i));lv_obj_update_layout(workspace.root());
                lv_obj_t* home=nullptr;
                if(workspace.surface()){
                    home=workspace.surface()->home();nav_bounds(home);nav_bounds(workspace.surface()->back());
                }else{
                    CHECK(workspace.map());home=workspace.map()->element(field_map::Element::Home);nav_bounds(home);
                    field_map::Frame waiting;waiting.following=true;workspace.map()->update(waiting);
                    lv_obj_update_layout(workspace.root());
                    const auto* follow=workspace.map()->element(field_map::Element::Follow);
                    CHECK(lv_obj_get_height(lv_obj_get_child(follow,0))<=lv_obj_get_height(follow));
                }
                CHECK(lv_obj_get_style_text_font(lv_obj_get_child(home,0),LV_PART_MAIN)==public_font(100+scale*25));
                if(argc>1)save(display,std::string(argv[1])+"-"+std::to_string(scale)+"-"+std::to_string(i)+".ppm");
            }
        }
        // Satellite paging is independent of persistent observation cursors.
        field::gnss::Snapshot receiver;receiver.powered=true;receiver.has_data=true;
        receiver.satellite_count=9;receiver.complete=true;
        for(unsigned i=0;i<9;++i) {
            receiver.satellites[i].talker={'G','P','\0'};
            receiver.satellites[i].prn=static_cast<std::uint16_t>(i+1);
        }
        receiver.satellites[0].cn0_dbhz=0;context.receiver=&receiver;
        go(Route::Gnss);CHECK(workspace.surface());
        go(Route::Satellites);CHECK(workspace.surface()->controls()==2);
        CHECK(contains_label(workspace.root(),"C/N0 0 dB-Hz"));
        CHECK(contains_label(workspace.root(),"C/N0 unknown dB-Hz"));
        click(workspace.surface()->control(1));queue.drain(controller);
        CHECK(controller.model().satellite_page==1);
        workspace.update(controller.model(),policy,context);
        click(workspace.surface()->control(0));queue.drain(controller);
        CHECK(controller.model().satellite_page==0);
        CHECK(!controller.execute(action(Kind::Previous)));
        for(unsigned i=0;i<7;++i)CHECK(controller.execute(action(Kind::Next)));
        CHECK(!controller.execute(action(Kind::Next)));
        context.receiver=nullptr;
        go(Route::ZoneEdit);auto* surface=workspace.surface();queue.accepting=false;
        auto* latitude=surface->control(0);lv_textarea_set_text(latitude,"1.0");
        lv_obj_send_event(latitude,LV_EVENT_VALUE_CHANGED,nullptr);CHECK(surface->needs_reload());
        const auto queued=queue.count;click(surface->control(3));CHECK(queue.count==queued);
        queue.accepting=true;workspace.update(controller.model(),policy,context);CHECK(!workspace.surface()->needs_reload());
        queue.count=0;
        for(int i=0;i<50;++i){go(Route::Map);go(Route::Observations);}
        const auto old_revision=policy.revision();CHECK(policy.block("00:11:22:33:44:01"));
        CHECK(policy.revision()!=old_revision);workspace.update(controller.model(),policy,context);
        CHECK(workspace.surface()&&workspace.surface()->controls()==0); // No stale rows during policy publication.
        auto* parent=lv_obj_create(lv_screen_active());Workspace orphan(parent,{});
        lv_obj_delete(parent);CHECK(!orphan.root());orphan.update(controller.model(),policy,context);
        workspace.leave();CHECK(!workspace.surface()&&!workspace.map());
    }
    lv_display_delete(display);lv_deinit();
    std::cout<<"Actual widget-to-queue-to-persistent controller flows, 28 lazy routes, privacy/backpressure/lifetime passed; optional renders are DUMMY ONLY\n";
}
