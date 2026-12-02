// SPDX-License-Identifier: GPL-3.0-only
#include "watch_application/watch_application.hpp"
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
std::vector<std::uint16_t> pixels(410 * 502);
void flush(lv_display_t* display, const lv_area_t* area, std::uint8_t* data) {
    const auto* input = reinterpret_cast<const std::uint16_t*>(data);
    for (int y = area->y1; y <= area->y2; ++y)
        for (int x = area->x1; x <= area->x2; ++x) pixels[y * 410 + x] = *input++;
    lv_display_flush_ready(display);
}
void save(lv_display_t* display, const std::string& path) {
    lv_tick_inc(200);
    lv_timer_handler();
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(display);
    std::ofstream out(path, std::ios::binary);
    out << "P6\n410 502\n255\n";
    for (auto rgb : pixels) {
        const unsigned char bytes[] = {
            static_cast<unsigned char>(((rgb >> 11) & 31) * 255 / 31),
            static_cast<unsigned char>(((rgb >> 5) & 63) * 255 / 63),
            static_cast<unsigned char>((rgb & 31) * 255 / 31)};
        out.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
    }
    if (!out) throw std::runtime_error("Preview write failed");
}
}
int main(int argc, char** argv) {
    const std::string prefix = argc > 1 ? argv[1] : "watch-preview";
    lv_init();
    auto* display = lv_display_create(410, 502);
    std::vector<std::uint16_t> buffer(410 * 40);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(display, buffer.data(), nullptr, buffer.size() * sizeof(buffer[0]),
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display, flush);
    {
        watch_ui::Application ui(lv_screen_active(), {});
        watch::RuntimeSnapshot runtime;
        watch_shell::ViewModel watch;
        watch.time = "12:34:56"; watch.date = "Saturday Nov 21";
        watch.battery = "Preview / synthetic data";
        watch.sync = "RTC holdover / GPS every 24h";
        watch.wardrive_available = watch.spectrum_available = true;
        timepieces_ui::Model pieces;
        auto spectrum = std::make_unique<spectrum_view::Frame>();
        ui.update(runtime, watch, pieces, *spectrum);
        save(display, prefix + "-home.ppm");
        runtime.page = watch::Page::Wardrive;
        runtime.wardrive.status = "Preview: tools stopped";
        ui.update(runtime, watch, pieces, *spectrum);
        save(display, prefix + "-wardrive.ppm");
        runtime.page = watch::Page::Spectrum;
        spectrum->status = "Preview\nno RF";
        ui.update(runtime, watch, pieces, *spectrum);
        save(display, prefix + "-spectrum.ppm");
    }
    lv_display_delete(display);
    lv_deinit();
    std::cout << "Rendered synthetic UI previews; not device captures.\n";
}
