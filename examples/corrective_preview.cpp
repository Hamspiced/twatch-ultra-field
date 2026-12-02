// SPDX-License-Identifier: GPL-3.0-only
#include "watch_application/watch_application.hpp"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <vector>

namespace {
std::vector<std::uint16_t> pixels(410 * 502);
void flush(lv_display_t* display, const lv_area_t* area, std::uint8_t* data) {
    const auto* input = reinterpret_cast<const std::uint16_t*>(data);
    for (int y = area->y1; y <= area->y2; ++y)
        for (int x = area->x1; x <= area->x2; ++x) pixels[y * 410 + x] = *input++;
    lv_display_flush_ready(display);
}
void save(lv_display_t* display, const std::filesystem::path& path) {
    lv_tick_inc(300);
    lv_timer_handler();
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(display);
    std::ofstream output(path, std::ios::binary);
    output << "P6\n410 502\n255\n";
    for (auto pixel : pixels) {
        const unsigned char rgb[] = {
            static_cast<unsigned char>(((pixel >> 11) & 31) * 255 / 31),
            static_cast<unsigned char>(((pixel >> 5) & 63) * 255 / 63),
            static_cast<unsigned char>((pixel & 31) * 255 / 31)};
        output.write(reinterpret_cast<const char*>(rgb), 3);
    }
    if (!output) throw std::runtime_error("Render write failed");
}
void click(lv_obj_t* object) { lv_obj_send_event(object, LV_EVENT_CLICKED, nullptr); }
}
int main(int argc, char** argv) {
    const std::filesystem::path directory = argc > 1 ? argv[1] : "images";
    std::filesystem::create_directories(directory);
    lv_init();
    auto* display = lv_display_create(410, 502);
    std::vector<std::uint16_t> buffer(410 * 40);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer.data(), nullptr, buffer.size() * sizeof(buffer[0]), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    {
        watch_ui::Actions actions;
        actions.manual = [](const manual_time_ui::Command&) { return true; };
        actions.service = [](const service_settings::Command&) {};
        watch_ui::Application application(lv_screen_active(), actions);
        watch::RuntimeSnapshot runtime;
        watch_shell::ViewModel home;
        timepieces_ui::Model pieces;
        auto frame = std::make_unique<spectrum_view::Frame>();
        manual_time_ui::Model manual;
        manual.displayed = {2026, 11, 21, 12, 34, 56};
        manual.source = manual_time::Source::Manual;
        manual.hold_remaining_ms = 48 * watch_time::hour_ms;
        service_settings::Model services;
        if (service_settings::Run{}.privacy_checked) throw std::runtime_error("Privacy default must be unchecked");
        services.secrets_entry_allowed = true;
        services.encrypted_storage_available = true;
        services.vault = service_settings::Vault::Locked;
        for (auto& group : services.groups) group = {false, false, false, false};
        auto update = [&] {
            application.update(runtime, home, pieces, *frame, nullptr, &manual, &services);
            lv_obj_update_layout(application.root());
        };
        auto capture = [&](const char* name) { save(display, directory / (std::string(name) + ".ppm")); };
        runtime.page = watch::Page::ManualTime;
        update();
        capture("01-date-time-top");
        auto& time = application.manual_time();
        std::cout << "Manual field heights: date=" << lv_obj_get_height(time.element(manual_time_ui::Element::Date))
                  << " time=" << lv_obj_get_height(time.element(manual_time_ui::Element::Time))
                  << " timezone=" << lv_obj_get_height(time.element(manual_time_ui::Element::ZoneRule)) << "\n";
        lv_obj_scroll_to_view(time.element(manual_time_ui::Element::FoldChoice), LV_ANIM_OFF);
        capture("02-date-time-bottom");
        click(time.element(manual_time_ui::Element::Date));
        capture("03-date-time-keyboard");
        lv_obj_send_event(time.element(manual_time_ui::Element::Keyboard), LV_EVENT_READY, nullptr);
        lv_dropdown_open(time.element(manual_time_ui::Element::ZonePreset));
        capture("18-date-time-dropdown");
        lv_dropdown_close(time.element(manual_time_ui::Element::ZonePreset));
        manual.displayed = {2026, 3, 8, 2, 30, 0};
        std::snprintf(manual.timezone.data(), manual.timezone.size(), "EST5EDT,M3.2.0/2,M11.1.0/2");
        manual.error = manual_time::Error::Gap;
        time.open(manual);
        update();
        capture("04-date-time-gap");
        runtime.page = watch::Page::Services;
        update();
        capture("05-services-locked");
        services.vault = service_settings::Vault::Unlocked;
        services.result = service_settings::Result::SavedEncrypted;
        for (auto& group : services.groups) group = {true, true, true, true};
        update();
        capture("06-services-unlocked");
        auto& service = application.services();
        click(service.element(service_settings::Element::Wigle));
        lv_textarea_add_text(service.element(service_settings::Element::Field1), "dummy-api-name");
        lv_textarea_add_text(service.element(service_settings::Element::Field2), "dummy-token-not-a-real-key");
        lv_obj_update_layout(application.root());
        std::cout << "Service field heights: first=" << lv_obj_get_height(service.element(service_settings::Element::Field1))
                  << " second=" << lv_obj_get_height(service.element(service_settings::Element::Field2)) << "\n";
        capture("07-wigle-masked-edit");
        click(service.element(service_settings::Element::Field2));
        capture("08-wigle-keyboard");
        lv_obj_send_event(service.element(service_settings::Element::Keyboard), LV_EVENT_READY, nullptr);
        click(service.element(service_settings::Element::Back));
        click(application.service_tab(service_settings::Page::Network));
        capture("09-network-status");
        click(service.element(service_settings::Element::NetworkEdit));
        lv_textarea_add_text(service.element(service_settings::Element::Field1), "DummyHome");
        lv_textarea_add_text(service.element(service_settings::Element::Field2), "dummy-password-only");
        capture("10-network-masked-edit");
        click(service.element(service_settings::Element::Back));
        services.run_count = 1;
        auto& run = services.runs[0];
        run.id = 42;
        run.title.assign("Dummy completed run");
        run.completed = true;
        run.privacy_eligible = false;
        run.privacy_checked = false;
        run.check_pending = false;
        services.logging_active = true;
        update();
        click(application.service_tab(service_settings::Page::Runs));
        capture("11-runs-active-log");
        click(service.run_button(0));
        if (!lv_obj_has_state(service.element(service_settings::Element::BeginUpload), LV_STATE_DISABLED))
            throw std::runtime_error("Unchecked privacy must block upload");
        capture("12-run-privacy-unknown");
        run.check_pending = true;
        update();
        if (!lv_obj_has_state(service.element(service_settings::Element::BeginUpload), LV_STATE_DISABLED))
            throw std::runtime_error("Pending privacy must block upload");
        capture("13-run-privacy-pending");
        run.check_pending = false;
        run.privacy_checked = true;
        run.privacy_eligible = true;
        services.logging_active = false;
        update();
        capture("14-run-eligible");
        for (const auto provider : {service_settings::Provider::WiGLE, service_settings::Provider::Wardrift}) {
            auto* checkbox = service.provider_checkbox(provider);
            lv_obj_add_state(checkbox, LV_STATE_CHECKED);
            lv_obj_send_event(checkbox, LV_EVENT_VALUE_CHANGED, nullptr);
        }
        click(service.element(service_settings::Element::BeginUpload));
        capture("15-upload-confirm");
        click(service.element(service_settings::Element::Back));
        run.providers[0] = {service_settings::UploadState::Uploading, 47};
        run.providers[1] = {service_settings::UploadState::Rejected, 0};
        run.providers[2] = {service_settings::UploadState::Duplicate, 100};
        update();
        capture("16-upload-provider-results");
        services.secrets_entry_allowed = false;
        services.result = service_settings::Result::Idle;
        services.vault = service_settings::Vault::Locked;
        services.encrypted_storage_available = false;
        for (auto& group : services.groups) group = {false, false, false, false};
        update();
        click(application.service_tab(service_settings::Page::Services));
        capture("17-services-capture-blocked");
        std::cout << "Capture guard service buttons disabled="
                  << lv_obj_has_state(service.element(service_settings::Element::Wigle), LV_STATE_DISABLED) << "\n";
        click(service.element(service_settings::Element::Wigle));
        if (service.page() == service_settings::Page::Edit || !service.input_empty())
            throw std::runtime_error("Capture guard must fail closed");
    }
    lv_display_delete(display);
    lv_deinit();
    std::cout << "Rendered dummy-only corrected UI states (not device captures).\n";
}
