// SPDX-License-Identifier: GPL-3.0-only
#include "watch_application/watch_application.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
int main() {
    lv_init(); auto* display=lv_display_create(410,502);
    {
        watch_ui::Application ui(lv_screen_active(),{});
        watch::RuntimeSnapshot runtime;
        watch_shell::ViewModel watch;
        timepieces_ui::Model pieces;
        auto frame=std::make_unique<spectrum_view::Frame>();
        auto browser=std::make_unique<wardrive_browser::Model>();
        service_settings::Model service;
        manual_time_ui::Model manual;
        CHECK(ui.resident_tools()==0);
        ui.clear_private_inputs(); CHECK(ui.resident_tools()==0);
        for(int loop=0;loop<50;++loop) {
            for(auto page:{watch::Page::Wardrive,watch::Page::Spectrum,watch::Page::Timepieces,
                           watch::Page::Observations,watch::Page::ManualTime,watch::Page::Services}) {
                runtime.page=page;
                ui.update(runtime,watch,pieces,*frame,browser.get(),&manual,&service);
                CHECK(ui.resident_tools()==1);
            }
            runtime.page=watch::Page::Home; ui.update(runtime,watch,pieces,*frame);
            CHECK(ui.resident_tools()==0);
        }
        runtime.page=watch::Page::Services; ui.update(runtime,watch,pieces,*frame);
        CHECK(ui.resident_tools()==1);
        ui.prepare_sleep(); CHECK(ui.resident_tools()==0);
        ui.resume(); runtime.page=watch::Page::Home; ui.update(runtime,watch,pieces,*frame);
        CHECK(ui.resident_tools()==0);
        CHECK(sizeof(watch_ui::Application)<4096);
        lv_obj_delete(ui.root());
        ui.update(runtime,watch,pieces,*frame);
    }
    lv_display_delete(display); lv_deinit();
    std::cout<<"Lazy Home zero tools; one tool per active route; 300 mixed routes; sleep retire; private cleanup and parent deletion passed\n";
}
