// SPDX-License-Identifier: GPL-3.0-only
#include "support/field_owner_fixture.hpp"
#include "field_ui/workspace.hpp"
#include <fstream>
using namespace field_owner_test;
namespace {
std::vector<std::uint16_t> screen(410*502);
void flush(lv_display_t* display,const lv_area_t* area,std::uint8_t* bytes){
    const auto* p=reinterpret_cast<const std::uint16_t*>(bytes);
    for(int y=area->y1;y<=area->y2;++y)for(int x=area->x1;x<=area->x2;++x)screen[y*410+x]=*p++;
    lv_display_flush_ready(display);
}
bool xyz(void*,field_map::Tile id,std::uint16_t* p,std::size_t n){
    for(std::size_t i=0;i<n;++i)p[i]=(i%256)%64<2||(i/256)%64<2?0x4208:
        static_cast<std::uint16_t>(0x18a4+(id.x%3)*32);
    return true;
}
void save(lv_display_t* display,const std::string& path){
    auto* watermark=lv_label_create(lv_screen_active());
    lv_label_set_text(watermark,"DUMMY ONLY");lv_obj_set_pos(watermark,265,24);lv_obj_set_size(watermark,145,20);
    lv_obj_set_style_bg_color(watermark,lv_color_hex(0x600000),0);lv_obj_set_style_bg_opa(watermark,LV_OPA_COVER,0);
    lv_obj_set_style_text_color(watermark,lv_color_white(),0);
    lv_tick_inc(200);lv_timer_handler();lv_obj_invalidate(lv_screen_active());lv_refr_now(display);
    std::ofstream out(path,std::ios::binary);out<<"P6\n410 502\n255\n";
    for(auto rgb:screen){
        const unsigned char bytes[]={static_cast<unsigned char>((rgb>>11)*255/31),
            static_cast<unsigned char>(((rgb>>5)&63)*255/63),static_cast<unsigned char>((rgb&31)*255/31)};
        out.write(reinterpret_cast<const char*>(bytes),3);
    }
    CHECK(out);lv_obj_delete(watermark);
}
}
int main(int argc,char** argv){
    if(argc!=2)return 1;
    lv_init();auto* display=lv_display_create(410,502);std::vector<std::uint16_t> draw(410*40);
    lv_display_set_color_format(display,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display,draw.data(),nullptr,draw.size()*2,LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display,flush);
    {
        Guard guard;guard.worker=true;Files files(guard);wardrive::PrivacyPolicy policy;
        PersistentStore store(files,{2048,{},{}});CHECK(store.begin_recovery()==PersistentResult::pending);
        while(store.recovery_tick(64)==PersistentResult::pending){}
        for(unsigned i=0;i<1000;++i){
            wardrive::Observation o;o.type=wardrive::SignalType::Ble;char key[18];
            std::snprintf(key,sizeof(key),"00:11:22:%02x:%02x:%02x",(i>>16)&255,(i>>8)&255,i&255);
            o.key=key;o.name="Govee DUMMY fixture";o.observed_ms=1000+i;o.utc_seconds=1700000000+i;o.rssi=-45-int(i%40);
            o.location=wardrive::Location{0,0,{},3,o.observed_ms};CHECK(store.append(1,o,policy)==PersistentResult::ok);
        }
        FileActions actions(files,store);std::vector<std::uint16_t> cache(2*65536),pixels(410*330);
        field_map::TileJob<2> tiles(cache.data(),cache.size(),{xyz,nullptr},pixels.data(),pixels.size());
        field_map::Scene scene(tiles,"DUMMY ONLY - synthetic XYZ tiles");
        std::array<Action,8> slots;OwnerControl control;Publisher publisher;OwnerHooks hooks;
        hooks.context=&publisher;hooks.publish_privacy=Publisher::publish;hooks.monotonic_ms=Publisher::now;
        WorkerOwner owner(store,policy,actions,files,scene,slots.data(),control,guard.hooks(),{},{},hooks);
        OwnerSnapshot snapshot;guard.worker=false;
        Workspace view(lv_screen_active(),{[](void* c,const Action& a){return static_cast<WorkerOwner*>(c)->post(a);},&owner});
        auto action=[&](Kind kind){auto pin=owner.snapshot(snapshot);CHECK(pin);Action a;
            a.kind=kind;a.route=snapshot.model.navigation.route();a.generation=snapshot.model.navigation.generation();
            a.privacy_revision=snapshot.policy->revision();return a;};
        auto send=[&](Action a){
            CHECK(owner.post(a));guard.worker=true;unsigned count=0;WorkResult result;
            do{result=owner.step(64);CHECK(++count<10000);}while(result==WorkResult::Pending);
            CHECK(result==WorkResult::Done);guard.worker=false;
        };
        auto go=[&](Route route){auto a=action(Kind::Navigate);a.value=int(route);send(a);};
        auto render=[&](const char* name){
            auto pin=owner.snapshot(snapshot);CHECK(pin);Context context;
            context.can_map=context.can_import=context.can_export=true;context.map=snapshot.map_valid?&snapshot.map:nullptr;
            context.identification=snapshot.identification?&*snapshot.identification:nullptr;
            context.identification_key=snapshot.identification_key.data();context.identification_type=snapshot.identification_type;
            view.update(snapshot.model,snapshot.policy->policy(),context);save(display,std::string(argv[1])+"-"+name+".ppm");
        };
        go(Route::Statistics);render("statistics");
        go(Route::Observations);render("observations");
        auto a=action(Kind::Select);a.id=0;send(a);render("detail");
        go(Route::History);render("history");
        go(Route::Map);render("geographic-map");
        go(Route::MapLayers);render("layers");
        go(Route::Sessions);render("sessions");
        a=action(Kind::Select);a.id=0;send(a);go(Route::Import);
        a=action(Kind::EditText);a.field=Field::ImportRun;a.assign("2");send(a);
        a=action(Kind::ImportCsv);send(a);render("import");
        go(Route::Sessions);a=action(Kind::Select);a.id=1;send(a);go(Route::Export);
        a=action(Kind::PrepareExport);send(a);render("export-confirmation");
        go(Route::Privacy);render("privacy");
        owner.request_cancel(true);guard.worker=true;owner.step(1);
        while(!owner.close(true)){}guard.worker=false;
        snapshot.clear();view.leave(false);
    }
    lv_display_delete(display);lv_deinit();
    std::cout<<"Rendered queued WorkerOwner data only: DUMMY fixtures, no device captures or live APIs.\n";
}
