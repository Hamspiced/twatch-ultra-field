// SPDX-License-Identifier: GPL-3.0-only
#include "watch_application/watch_application.hpp"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>

namespace {
std::size_t checks{0};
void check(bool value, const char* expression, int line) {
    ++checks;
    if (!value) { std::cerr << line << ": " << expression << '\n'; std::exit(1); }
}
#define CHECK(x) check((x), #x, __LINE__)
using S = service_settings::Element;
using M = manual_time_ui::Element;
using T = timepieces_ui::Element;
void click(lv_obj_t* object) {
    CHECK(object && lv_obj_is_visible(object));
    CHECK(!lv_obj_has_state(object, LV_STATE_DISABLED));
    lv_obj_send_event(object, LV_EVENT_CLICKED, nullptr);
}
struct Source final : wardrive::ScanSource {
    unsigned starts{0};
    wardrive::SourceInfo info() const override { return {0, wardrive::SourceKind::Replay, "Fixture", true}; }
    bool start() override { ++starts; return true; }
    void stop() override {}
    std::optional<wardrive::Observation> poll(std::uint64_t) override { return {}; }
};
struct Fixture {
    Source source;
    wardrive::WardriveApp app{8};
    watch::Runtime runtime{app};
    timepieces_ui::Model pieces;
    watch_shell::ViewModel watch;
    std::unique_ptr<spectrum_view::Frame> frame{std::make_unique<spectrum_view::Frame>()};
    manual_time_ui::Model manual;
    service_settings::Model services;
    std::array<manual_time_ui::Command, 16> manual_queue{};
    std::array<service_settings::Command, 32> service_queue{};
    std::size_t manual_count{0}, service_count{0};
    std::unique_ptr<watch_ui::Application> ui;
    bool delete_on_save{false}, accept_manual{true};
    Fixture() {
        app.add_source(source);
        watch.wardrive_available = watch.spectrum_available = true;
        manual.displayed = {2027, 2, 3, 4, 5, 6};
        manual.source = manual_time::Source::Manual;
        services.vault = service_settings::Vault::Unlocked;
        services.encrypted_storage_available = true;
        for (auto& group : services.groups) group = {true, true, true};
        services.run_count = 1;
        services.runs[0].id = 42;
        services.runs[0].title = service_settings::Text<48>("Completed fixture run");
        services.runs[0].completed = services.runs[0].privacy_eligible = true;
        services.runs[0].privacy_checked = true;
        watch_ui::Actions actions;
        actions.runtime = [this](watch::CommandType command) {
            if (ui && command != watch::CommandType::OpenServices) CHECK(ui->services().input_empty());
            CHECK(runtime.post({command}));
        };
        actions.manual = [this](const manual_time_ui::Command& command) {
            if (!accept_manual) return false;
            CHECK(manual_count < manual_queue.size());
            manual_queue[manual_count++] = command;
            return true;
        };
        actions.service = [this](const service_settings::Command& command) {
            CHECK(service_count < service_queue.size());
            if (command.kind == service_settings::Kind::Navigate) CHECK(ui->services().input_empty());
            service_queue[service_count++] = command;
            if (delete_on_save && command.kind == service_settings::Kind::EditSave) ui.reset();
        };
        ui = std::make_unique<watch_ui::Application>(lv_screen_active(), actions);
        render();
    }
    ~Fixture() {
        ui.reset();
        for (auto& command : service_queue) command.secret.clear();
    }
    void render() {
        runtime.tick(1000);
        if (ui) {
            ui->update(runtime.snapshot(), watch, pieces, *frame, nullptr, &manual, &services);
            if (ui->root()) lv_obj_update_layout(ui->root());
        }
    }
    void timepieces_menu() {
        if (runtime.snapshot().page != watch::Page::Home) { runtime.post({watch::CommandType::Home}); render(); }
        click(ui->shell().element(watch_shell::Element::Timepieces)); render();
        CHECK(runtime.snapshot().page == watch::Page::Timepieces);
        CHECK(ui->timepieces().page() == timepieces_ui::Page::Menu);
    }
    void open_services() {
        timepieces_menu();
        click(ui->timepieces().element(T::OpenServices)); render();
        CHECK(runtime.snapshot().page == watch::Page::Services);
        CHECK(ui->services().page() == service_settings::Page::Services);
    }
    void edit_key() {
        click(ui->services().element(S::Wardrift));
        CHECK(ui->services().page() == service_settings::Page::Edit);
        lv_textarea_add_text(ui->services().element(S::Field1), "fixture-private-input");
        CHECK(!ui->services().input_empty());
        CHECK(std::string(lv_textarea_get_text(ui->services().element(S::Field1))) == std::string(21, '*'));
    }
};
void no_plaintext(lv_obj_t* root, const char* needle) {
    if (lv_obj_check_type(root, &lv_label_class)) CHECK(std::strstr(lv_label_get_text(root), needle) == nullptr);
    if (lv_obj_check_type(root, &lv_textarea_class)) CHECK(std::strstr(lv_textarea_get_text(root), needle) == nullptr);
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(root); ++i)
        no_plaintext(lv_obj_get_child(root, static_cast<int>(i)), needle);
}
void menu_layout(Fixture& f) {
    f.timepieces_menu();
    lv_area_t previous{};
    bool first = true;
    for (auto element : {T::OpenAlarm, T::OpenCountdown, T::OpenStopwatch, T::OpenDateTime, T::OpenServices, T::OpenSettings}) {
        auto* button = f.ui->timepieces().element(element);
        CHECK(lv_obj_is_visible(button) && lv_obj_get_height(button) >= 44);
        lv_area_t area; lv_obj_get_coords(button, &area);
        CHECK(area.x1 >= 0 && area.x2 < 410 && area.y1 >= 0 && area.y2 < 502);
        if (!first) CHECK(previous.y2 < area.y1);
        previous = area; first = false;
    }
    CHECK(std::string(lv_label_get_text(lv_obj_get_child(f.ui->timepieces().element(T::OpenDateTime), 0))) == "Date & Time");
    CHECK(f.source.starts == 0);
}
void manual_navigation() {
    Fixture f;
    menu_layout(f);
    click(f.ui->timepieces().element(T::OpenDateTime));
    CHECK(f.runtime.snapshot().page == watch::Page::Timepieces);
    f.render();
    CHECK(f.runtime.snapshot().page == watch::Page::ManualTime);
    auto* date = f.ui->manual_time().element(M::Date);
    auto* time = f.ui->manual_time().element(M::Time);
    CHECK(std::string(lv_textarea_get_text(date)) == "2027-02-03");
    lv_textarea_set_text(date, "2028-05-06"); lv_textarea_set_text(time, "07:08:09");
    f.manual.displayed = {2030, 8, 9, 10, 11, 12};
    for (unsigned i = 0; i < 20; ++i) f.render();
    CHECK(std::string(lv_textarea_get_text(date)) == "2028-05-06");
    click(f.ui->manual_time().element(M::Save));
    CHECK(f.manual_count == 1 && f.manual_queue[0].kind == manual_time_ui::Kind::Save);
    CHECK(f.manual_queue[0].request.civil.year == 2028 && f.manual_queue[0].request.civil.hour == 7);
    CHECK(f.service_count == 0 && f.source.starts == 0);
    click(f.ui->manual_time().element(M::SyncNow));
    CHECK(f.manual_queue[1].kind == manual_time_ui::Kind::SyncGpsNow);
    click(f.ui->manual_time().element(M::Cancel)); f.render();
    CHECK(f.runtime.snapshot().page == watch::Page::Timepieces && f.ui->timepieces().page() == timepieces_ui::Page::Menu);
    click(f.ui->timepieces().element(T::OpenDateTime)); f.render();
    CHECK(std::string(lv_textarea_get_text(f.ui->manual_time().element(M::Date))) == "2030-08-09");
    f.accept_manual = false;
    click(f.ui->manual_time().element(M::Save));
    CHECK(f.manual_count == 3);
    CHECK(std::string(lv_label_get_text(f.ui->manual_time().element(M::Status))).find("queue") != std::string::npos);
}
void service_navigation_and_save() {
    Fixture f; f.open_services();
    for (const auto page : {service_settings::Page::Services, service_settings::Page::Network, service_settings::Page::Runs}) {
        auto* tab = f.ui->service_tab(page);
        CHECK(tab && lv_obj_is_visible(tab) && lv_obj_get_height(tab) >= 44);
        lv_area_t a; lv_obj_get_coords(tab, &a);
        CHECK(a.x1 >= 0 && a.x2 < 410 && a.y1 >= 0 && a.y2 < 502);
    }
    f.edit_key(); no_plaintext(f.ui->root(), "fixture-private-input");
    const auto before = f.service_count;
    f.render();
    CHECK(!f.ui->services().input_empty());
    click(f.ui->services().element(S::Save));
    CHECK(f.service_count == before + 1 && f.service_queue[before].kind == service_settings::Kind::EditSave);
    CHECK(std::string(f.service_queue[before].secret.credentials.wardrift_key.data()) == "fixture-private-input");
    CHECK(f.ui->services().input_empty());
    no_plaintext(f.ui->root(), "fixture-private-input");
    for (std::size_t i = 0; i < f.service_count; ++i) CHECK(f.service_queue[i].kind != service_settings::Kind::UploadConfirmed);
    f.edit_key();
    click(f.ui->service_tab(service_settings::Page::Network));
    CHECK(f.ui->services().input_empty() && f.ui->services().page() == service_settings::Page::Network);
    CHECK(f.service_queue[f.service_count - 1].kind == service_settings::Kind::Navigate);
    click(f.ui->service_tab(service_settings::Page::Runs));
    CHECK(f.ui->services().page() == service_settings::Page::Runs);
    CHECK(f.service_queue[f.service_count - 1].page == service_settings::Page::Runs);
    click(f.ui->services().run_button(0));
    CHECK(f.ui->services().page() == service_settings::Page::RunDetail);
    auto* provider = f.ui->services().provider_checkbox(service_settings::Provider::WiGLE);
    lv_obj_add_state(provider, LV_STATE_CHECKED); lv_obj_send_event(provider, LV_EVENT_VALUE_CHANGED, nullptr);
    const auto requests = f.service_count;
    click(f.ui->services().element(S::BeginUpload));
    CHECK(f.service_count == requests && f.ui->services().page() == service_settings::Page::ConfirmUpload);
    click(f.ui->services().element(S::UploadConfirm));
    CHECK(f.service_count == requests + 1);
    CHECK(f.service_queue[requests].kind == service_settings::Kind::UploadConfirmed &&
          f.service_queue[requests].run_id == 42 && f.service_queue[requests].provider_mask == 1);
    CHECK(f.source.starts == 0);
    click(f.ui->service_tab(service_settings::Page::Services));
    click(f.ui->services().element(S::Back)); f.render();
    CHECK(f.runtime.snapshot().page == watch::Page::Timepieces && f.ui->timepieces().page() == timepieces_ui::Page::Settings);
}
void preemption_and_sleep() {
    Fixture f; f.open_services();
    for (unsigned reason = 0; reason < 3; ++reason) {
        f.edit_key();
        if (reason == 0) f.runtime.set_alarm(true);
        if (reason == 1) f.runtime.set_critical_battery(true);
        if (reason == 2) f.ui->prepare_sleep();
        f.render();
        CHECK(f.ui->services().input_empty() && !lv_obj_is_visible(f.ui->services().root()));
        CHECK(lv_obj_is_visible(f.ui->shell().root()));
        no_plaintext(f.ui->root(), "fixture-private-input");
        f.runtime.set_alarm(false); f.runtime.set_critical_battery(false); f.ui->resume(); f.render();
        CHECK(f.ui->services().page() == service_settings::Page::Services);
    }
    f.edit_key();
    click(f.ui->services().element(S::Home));
    CHECK(f.ui->services().input_empty() && !lv_obj_is_visible(f.ui->services().root()));
    f.render(); CHECK(f.runtime.snapshot().page == watch::Page::Home);
    f.open_services(); f.edit_key();
    f.services.vault = service_settings::Vault::Locked; f.render();
    CHECK(f.ui->services().input_empty() && f.ui->services().page() == service_settings::Page::Services);
}
void lifetime_and_optional_models() {
    {
        Fixture f; f.open_services(); f.edit_key();
        const auto before = f.service_count;
        f.services.secrets_entry_allowed = false;
        f.render();
        CHECK(f.ui->services().input_empty());
        for (auto element : {S::Wigle, S::Wardrift, S::Wdgwars, S::NetworkEdit, S::Save})
            CHECK(lv_obj_has_state(f.ui->services().element(element), LV_STATE_DISABLED));
        lv_obj_send_event(f.ui->services().element(S::Wigle), LV_EVENT_CLICKED, nullptr);
        CHECK(f.ui->services().page() == service_settings::Page::Services && f.service_count == before);
        f.services.secrets_entry_allowed = true;
        f.render();
        CHECK(!lv_obj_has_state(f.ui->services().element(S::Wigle), LV_STATE_DISABLED));
    }
    {
        Fixture f; f.open_services();
        f.ui->update(f.runtime.snapshot(), f.watch, f.pieces, *f.frame);
        CHECK(lv_obj_has_state(f.ui->services().element(S::Wigle), LV_STATE_DISABLED));
        f.render();
        CHECK(!lv_obj_has_state(f.ui->services().element(S::Wigle), LV_STATE_DISABLED));
        f.edit_key();
        lv_obj_delete(f.ui->root());
        CHECK(!f.ui->root() && !f.ui->services().root() && f.ui->services().input_empty());
        CHECK(!f.ui->service_tab(service_settings::Page::Runs));
        f.render(); f.ui->prepare_sleep(); f.ui->resume();
    }
    {
        Fixture f; f.open_services(); f.edit_key(); f.delete_on_save = true;
        click(f.ui->services().element(S::Save));
        CHECK(!f.ui && f.service_queue[0].kind == service_settings::Kind::EditSave);
    }
    for (unsigned i = 0; i < 10; ++i) {
        Fixture f; f.open_services(); f.edit_key();
    }
}
}
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    CHECK(display);
    manual_navigation(); service_navigation_and_save(); preemption_and_sleep(); lifetime_and_optional_models();
    CHECK(lv_obj_get_child_count(lv_screen_active()) == 0);
    lv_display_delete(display); lv_deinit();
    std::cout << checks << " combined shell/manual/services checks passed\n";
}
