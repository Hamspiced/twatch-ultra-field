// SPDX-License-Identifier: GPL-3.0-only
#include "watch_application/watch_application.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
struct Source final : wardrive::ScanSource {
    bool running = false;
    wardrive::SourceInfo info() const override { return {0, wardrive::SourceKind::Replay, "Test", true}; }
    bool start() override { running = true; return true; }
    void stop() override { running = false; }
    std::optional<wardrive::Observation> poll(std::uint64_t) override { return {}; }
};
lv_obj_t* caption(lv_obj_t* object,const char* text){
    if(lv_obj_check_type(object,&lv_label_class)&&std::string(lv_label_get_text(object))==text)return object;
    for(unsigned i=0;i<lv_obj_get_child_count(object);++i)
        if(auto* result=caption(lv_obj_get_child(object,i),text))return result;
    return nullptr;
}
void click(watch_ui::Application& ui,const char* text){
    auto* label=caption(ui.wardrive_app().root(),text);CHECK(label);
    auto* control=lv_obj_get_parent(label);CHECK(!lv_obj_has_state(control,LV_STATE_DISABLED));
    lv_obj_scroll_to_view(control,LV_ANIM_OFF);lv_obj_update_layout(ui.root());
    lv_obj_send_event(control,LV_EVENT_CLICKED,nullptr);
}
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    Source source;
    wardrive::WardriveApp app;
    app.add_source(source);
    watch::Runtime runtime(app);
    timepieces_ui::Model pieces;
    auto frame = std::make_unique<spectrum_view::Frame>();
    watch_shell::ViewModel watch;
    watch.time = "12:34";
    watch.date = "Saturday";
    watch.wardrive_available = true;
    watch.spectrum_available = true;
    unsigned selected = 99;
    watch_ui::Actions actions;
    actions.runtime = [&](watch::CommandType type) { CHECK(runtime.post({type})); };
    actions.source = [&](unsigned id) { selected = id; };
    field_ui::Context context;
    wardrive::PrivacyPolicy privacy;
    const wardrive::SourceInfo sources[]{{0,wardrive::SourceKind::Replay,"Test",true},
                                        {1,wardrive::SourceKind::Replay,"Second",true}};
    context.conditions.privacy_ready=context.conditions.storage_ready=true;
    context.live_privacy=&privacy;context.retention_ready=true;
    context.sources=sources;context.source_count=2;
    auto observations = std::make_unique<wardrive_browser::Model>();
    {
        auto ui = std::make_unique<watch_ui::Application>(lv_screen_active(), actions);
        auto render = [&] {
            runtime.tick(1000);
            ++context.revision;
            ui->update(runtime.snapshot(), watch, pieces, *frame, observations.get(),nullptr,nullptr,nullptr,nullptr,&context);
        };
        render();
        CHECK(!source.running);
        lv_obj_send_event(ui->shell().element(watch_shell::Element::Launcher), LV_EVENT_CLICKED, nullptr);
        lv_obj_send_event(ui->shell().element(watch_shell::Element::Wardrive), LV_EVENT_CLICKED, nullptr);
        render();
        CHECK(runtime.snapshot().page == watch::Page::Wardrive && !source.running);
        click(*ui,"Start scanning");
        render();
        CHECK(source.running);
        click(*ui,"Observations");
        render();
        CHECK(ui->wardrive_route()==field_ui::Route::LiveObservations&&source.running);
        lv_obj_send_event(ui->wardrive_app().surface()->back(),LV_EVENT_CLICKED,nullptr);
        render();
        CHECK(runtime.snapshot().page == watch::Page::Wardrive && source.running);
        lv_obj_t* dropdown=nullptr;
        auto* surface=ui->wardrive_app().surface();
        for(std::size_t i=0;i<surface->controls();++i)
            if(lv_obj_check_type(surface->control(i),&lv_dropdown_class))dropdown=surface->control(i);
        CHECK(dropdown);
        lv_obj_scroll_to_view(dropdown,LV_ANIM_OFF);lv_obj_update_layout(ui->root());
        lv_dropdown_set_selected(dropdown, 1);
        lv_obj_send_event(dropdown, LV_EVENT_VALUE_CHANGED, nullptr);
        CHECK(selected == 1);
        lv_obj_send_event(ui->wardrive_app().surface()->home(),LV_EVENT_CLICKED,nullptr);
        render();
        CHECK(runtime.snapshot().page == watch::Page::Home && !source.running);
        CHECK(ui->shell().page() == watch_shell::Page::Home);
        CHECK(runtime.post({watch::CommandType::OpenWardrive}));render();
        click(*ui,"Tools and settings");render();
        click(*ui,"API keys / Wi-Fi / uploads");render();
        CHECK(runtime.snapshot().page==watch::Page::Services&&ui->resident_tools()==1);
        lv_obj_send_event(ui->services().element(service_settings::Element::Back),LV_EVENT_CLICKED,nullptr);
        render();CHECK(runtime.snapshot().page==watch::Page::Wardrive);
        CHECK(ui->wardrive_route()==field_ui::Route::Tools&&ui->resident_tools()==1);
        lv_obj_send_event(ui->wardrive_app().surface()->home(),LV_EVENT_CLICKED,nullptr);render();
        lv_obj_send_event(ui->shell().element(watch_shell::Element::Timepieces), LV_EVENT_CLICKED, nullptr);
        render();
        CHECK(runtime.snapshot().page == watch::Page::Timepieces);
        runtime.set_alarm(true);
        render();
        CHECK(!source.running);
        CHECK(ui->root() != nullptr);
        lv_obj_delete(ui->root());
        CHECK(ui->root() == nullptr);
        ui->update(runtime.snapshot(), watch, pieces, *frame);
    }
    lv_display_delete(display);
    lv_deinit();
    std::cout << "Integrated watch home, tool opt-in, source selection and return navigation passed\n";
}
