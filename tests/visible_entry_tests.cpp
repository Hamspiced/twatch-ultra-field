// SPDX-License-Identifier: GPL-3.0-only
#include "support/field_owner_fixture.hpp"
#include "watch_application/watch_application.hpp"
#include "field_ui/workspace.hpp"
#include <memory>
#include <string>
#include <filesystem>
#include <fstream>

namespace {
std::vector<std::uint16_t> pixels(410*502);
void flush(lv_display_t* display,const lv_area_t* area,std::uint8_t* data){
    auto* input=reinterpret_cast<const std::uint16_t*>(data);
    for(int y=area->y1;y<=area->y2;++y)for(int x=area->x1;x<=area->x2;++x)pixels[y*410+x]=*input++;
    lv_display_flush_ready(display);
}
void capture(lv_display_t* display,const std::filesystem::path& directory,const char* name){
    if(directory.empty())return;
    std::filesystem::create_directories(directory);
    lv_obj_invalidate(lv_screen_active());lv_refr_now(display);
    std::ofstream out(directory/(std::string(name)+".ppm"),std::ios::binary);
    out<<"P6\n410 502\n255\n";
    for(auto pixel:pixels){
        const unsigned char rgb[]{static_cast<unsigned char>((pixel>>11)*255/31),
            static_cast<unsigned char>(((pixel>>5)&63)*255/63),static_cast<unsigned char>((pixel&31)*255/31)};
        out.write(reinterpret_cast<const char*>(rgb),3);
    }
    CHECK(out);
}
struct Pointer {
    lv_point_t point{};
    lv_indev_state_t state=LV_INDEV_STATE_RELEASED;
    static void read(lv_indev_t* input,lv_indev_data_t* data){
        auto& self=*static_cast<Pointer*>(lv_indev_get_user_data(input));
        data->point=self.point;data->state=self.state;
    }
    void tap(lv_indev_t* input,lv_obj_t* object){
        static unsigned target=0;++target;
        if(!object)std::cerr<<"Pointer target "<<target<<" is unavailable\n";
        CHECK(object);
        lv_obj_scroll_to_view(object,LV_ANIM_OFF);
        CHECK(lv_obj_is_visible(object));
        lv_obj_update_layout(lv_screen_active());lv_area_t bounds;lv_obj_get_coords(object,&bounds);
        CHECK(bounds.x1>=0&&bounds.y1>=0&&bounds.x2<410&&bounds.y2<502);
        point={static_cast<int32_t>((bounds.x1+bounds.x2)/2),static_cast<int32_t>((bounds.y1+bounds.y2)/2)};
        state=LV_INDEV_STATE_PRESSED;lv_tick_inc(20);lv_indev_read(input);
        state=LV_INDEV_STATE_RELEASED;lv_tick_inc(20);lv_indev_read(input);
    }
};
lv_obj_t* caption(lv_obj_t* object,const char* text){
    if(lv_obj_check_type(object,&lv_label_class)&&std::string(lv_label_get_text(object))==text)return object;
    for(unsigned i=0;i<lv_obj_get_child_count(object);++i)
        if(auto* found=caption(lv_obj_get_child(object,i),text))return found;
    return nullptr;
}
lv_obj_t* button(lv_obj_t* object,const char* text){
    auto* found=caption(object,text);CHECK(found);return lv_obj_get_parent(found);
}
}
int main(int argc,char** argv){
    const std::filesystem::path captures=argc>1?argv[1]:"";
    lv_init();auto* display=lv_display_create(410,502);
    std::vector<std::uint16_t> draw(410*40);
    lv_display_set_color_format(display,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display,draw.data(),nullptr,draw.size()*2,LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display,flush);
    Pointer pointer;auto* input=lv_indev_create();lv_indev_set_type(input,LV_INDEV_TYPE_POINTER);
    lv_indev_set_user_data(input,&pointer);lv_indev_set_read_cb(input,Pointer::read);
    {
        field_owner_test::Guard guard;field_owner_test::Files files(guard);
        wardrive::PrivacyPolicy privacy;PersistentStore store(files,{512,{},{}});
        guard.worker=true;CHECK(store.begin_recovery()==PersistentResult::pending);
        while(store.recovery_tick(32)==PersistentResult::pending){}
        guard.worker=false;
        Controller controller(store,privacy);
        wardrive::WardriveApp app;watch::Runtime runtime(app);
        std::vector<field_ui::Action> commands;std::vector<spectrum_view::Action> spectrum;
        std::vector<watch::CommandType> runtime_commands;
        watch_ui::Actions actions;
        actions.runtime=[&](auto command){runtime_commands.push_back(command);CHECK(runtime.post({command}));};
        actions.field=[&](const auto& command){commands.push_back(command);return true;};
        actions.spectrum_option=[&](auto command){spectrum.push_back(command);};
        watch_ui::Application ui(lv_screen_active(),actions);
        auto frame=std::make_unique<spectrum_view::Frame>();frame->lora_available=frame->esp_available=true;
        watch_shell::ViewModel watch;watch.wardrive_available=watch.spectrum_available=true;
        timepieces_ui::Model pieces;
        Context context;context.owner_status="SD card unavailable. Insert a readable FAT card, then retry.";
        context.live_privacy=&privacy;context.retention_ready=true;
        context.can_retry_owner=true;bool ready=false;std::uint64_t now=1000;
        auto render=[&]{
            context.owner_ready=ready;context.privacy_ready=ready;
            runtime.tick(now+=200);
            ui.update(runtime.snapshot(),watch,pieces,*frame,nullptr,nullptr,nullptr,
                ready?&controller.model():nullptr,ready?&privacy:nullptr,&context);
            lv_tick_inc(200);lv_timer_handler();lv_obj_update_layout(ui.root());
        };
        auto drain=[&]{
            guard.worker=true;
            for(const auto& command:commands){
                if(command.kind==Kind::Cancel){controller.cancel();context.owner_closed=true;}
                else CHECK(controller.execute(command));
            }
            commands.clear();
            unsigned budget=0;while(controller.model().busy){controller.tick(32);CHECK(++budget<1000);}
            guard.worker=false;
        };
        render();pointer.tap(input,ui.shell().element(watch_shell::Element::Launcher));render();
        pointer.tap(input,ui.shell().element(watch_shell::Element::Wardrive));render();
        CHECK(runtime.snapshot().page==watch::Page::Wardrive);
        capture(display,captures,"wardrive-controls");
        pointer.tap(input,button(ui.wardrive_app().root(),"Tools and settings"));render();
        CHECK(ui.wardrive_route()==Route::Tools);
        CHECK(ui.resident_tools()==1);
        pointer.tap(input,button(ui.wardrive_app().root(),"GNSS status"));render();
        CHECK(ui.wardrive_route()==Route::Gnss&&commands.empty());
        pointer.tap(input,ui.wardrive_app().surface()->back());render();
        pointer.tap(input,button(ui.wardrive_app().root(),"Persistent statistics"));render();
        CHECK(caption(ui.wardrive_app().root(),context.owner_status));
        capture(display,captures,"tools-unavailable");
        pointer.tap(input,button(ui.wardrive_app().root(),"Retry this view / storage"));
        CHECK(commands.size()==1&&commands[0].kind==Kind::RetryOwner);commands.clear();
        ready=true;++context.revision;render();
        render();drain();render();
        CHECK(controller.model().navigation.route()==Route::Statistics);
        CHECK(ui.wardrive_app().workspace());
        pointer.tap(input,ui.wardrive_app().surface()->back());drain();render();
        capture(display,captures,"tools-menu");
        pointer.tap(input,button(ui.wardrive_app().root(),"RSSI radar"));render();
        CHECK(ui.wardrive_route()==Route::Radar);
        pointer.tap(input,ui.wardrive_app().surface()->back());render();
        auto* gnss=button(ui.wardrive_app().root(),"GNSS status");
        lv_obj_scroll_to_view(gnss,LV_ANIM_OFF);lv_obj_update_layout(ui.root());
        pointer.tap(input,gnss);drain();render();
        CHECK(ui.wardrive_route()==Route::Gnss);
        pointer.tap(input,ui.wardrive_app().surface()->home());render();
        CHECK(runtime.snapshot().page==watch::Page::Home);
        commands.clear();
        pointer.tap(input,ui.shell().element(watch_shell::Element::Launcher));render();
        pointer.tap(input,ui.shell().element(watch_shell::Element::Spectrum));render();
        CHECK(runtime.snapshot().page==watch::Page::Spectrum);
        capture(display,captures,"spectrum-controls");
        pointer.tap(input,ui.spectrum().element(spectrum_view::Element::StartEsp));
        CHECK(spectrum.size()==1&&spectrum[0]==spectrum_view::Action::StartEsp);
        CHECK(frame->selected_source==spectrum_view::SelectedSource::LoRa);
        frame->transitioning=true;frame->control_status="Preparing ESP-SDR: draining workers";render();
        CHECK(caption(ui.spectrum().root(),"Preparing ESP-SDR: draining workers"));
        pointer.tap(input,ui.spectrum().element(spectrum_view::Element::Stop));
        CHECK(runtime_commands.back()==watch::CommandType::StopSpectrum);
        frame->transitioning=false;frame->esp_available=false;render();
        pointer.tap(input,ui.spectrum().element(spectrum_view::Element::StartEsp));
        CHECK(spectrum.size()==1);
    }
    lv_indev_delete(input);lv_display_delete(display);lv_deinit();
    std::cout<<"Pointer-tested launcher, tools readiness/retry, real native routes and direct ESP-SDR admission intent passed; no RF synthesized\n";
}
