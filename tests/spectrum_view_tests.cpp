// SPDX-License-Identifier: GPL-3.0-only
#include "spectrum_view.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#define CHECK(value) do { if (!(value)) { \
    std::cerr << __LINE__ << ": " #value "\n"; std::exit(1); } } while (false)

using namespace spectrum_view;
namespace {
struct Queue {
    std::array<Action, 32> values{};
    std::size_t size = 0;
    static void enqueue(void* context, Action action) {
        auto& queue = *static_cast<Queue*>(context);
        CHECK(queue.size < queue.values.size());
        queue.values[queue.size++] = action;
    }
};
void click(View& view, Element element) {
    CHECK(view.element(element));
    lv_obj_send_event(view.element(element), LV_EVENT_CLICKED, nullptr);
}
std::string text(View& view, Element element) {
    return lv_label_get_text(view.element(element));
}
std::string caption(View& view, Element element) {
    return lv_label_get_text(lv_obj_get_child(view.element(element), 0));
}
const std::uint16_t* pixels(View& view) {
    auto* canvas = view.element(Element::Canvas);
    const auto* image = lv_canvas_get_image(canvas);
    CHECK(image->header.w == bin_count && image->header.h == canvas_height);
    CHECK(image->header.cf == LV_COLOR_FORMAT_RGB565);
    CHECK(image->header.stride == bin_count * 2);
    return static_cast<const std::uint16_t*>(lv_canvas_get_buf(canvas));
}
void check_uniform(View& view, std::uint16_t color) {
    const auto* buffer = pixels(view);
    for (std::size_t i = 0; i < bin_count * canvas_height; ++i) CHECK(buffer[i] == color);
}
std::size_t widget_count(lv_obj_t* object) {
    std::size_t result = 1;
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        result += widget_count(lv_obj_get_child(object, static_cast<int32_t>(i)));
    return result;
}
void check_layout(lv_obj_t* root, lv_obj_t* object) {
    lv_area_t bounds, child;
    lv_obj_get_coords(root, &bounds);
    lv_obj_get_coords(object, &child);
    CHECK(child.x1 >= bounds.x1 && child.y1 >= bounds.y1);
    CHECK(child.x2 <= bounds.x2 && child.y2 <= bounds.y2);
    CHECK(!lv_obj_has_flag(object, LV_OBJ_FLAG_SCROLLABLE));
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(object); ++i)
        check_layout(root, lv_obj_get_child(object, static_cast<int32_t>(i)));
}
void test_initial(lv_obj_t* screen) {
    Queue queue;
    View view(screen, {Queue::enqueue, &queue});
    CHECK(queue.size == 0);
    CHECK(text(view, Element::Source) == "Spectrum backend unavailable");
    CHECK(text(view, Element::Unsupported) == "ESP-SDR:\nN/A\nRTL:\nN/A");
    CHECK(text(view, Element::Status) == "No samples");
    check_uniform(view, View::unavailable_color);
    for (const auto id : {Element::StartLoRa, Element::Stop, Element::Freeze, Element::TimeScale}) {
        CHECK(lv_obj_has_state(view.element(id), LV_STATE_DISABLED));
        click(view, id);
    }
    CHECK(queue.size == 0);
    click(view, Element::Home);
    CHECK(queue.size == 1 && queue.values[0] == Action::Home);
    lv_obj_update_layout(view.root());
    check_layout(view.root(), view.root());
    CHECK(lv_obj_get_width(view.root()) == 410 && lv_obj_get_height(view.root()) == 502);
    for (const auto id : {Element::StartLoRa, Element::Stop, Element::Freeze,
                          Element::TimeScale, Element::Home})
        CHECK(lv_obj_get_height(view.element(id)) >= 44);
    // Image scale is internal to LVGL image, not the object's coordinate box.
    auto* canvas = view.element(Element::Canvas);
    CHECK(lv_image_get_scale(canvas) == 480);
    lv_point_t pivot;
    lv_image_get_pivot(canvas, &pivot);
    CHECK(pivot.x == 0 && pivot.y == 0);
    CHECK(lv_obj_get_x(canvas) == 85 && lv_obj_get_y(canvas) == 84);
    CHECK(lv_obj_get_x(canvas) + bin_count * 480 / 256 <= View::width);
    CHECK(lv_obj_get_y(canvas) + canvas_height * 480 / 256 <= 326);
    for(auto id:{Element::Unsupported,Element::AgeRange}){
        lv_area_t label_bounds,status_bounds;
        lv_obj_get_coords(view.element(id),&label_bounds);
        lv_obj_get_coords(view.element(Element::ControlStatus),&status_bounds);
        CHECK(label_bounds.y2<status_bounds.y1);
    }
    CHECK(view.element(Element::Count) == nullptr);
}
void test_pixels(lv_obj_t* screen) {
    View view(screen);
    Frame frame;
    frame.source = Source::LoRaRssi;
    frame.frequency = "868.0 - 868.6 MHz";
    frame.level_range = "-120 to\n-40 dBm";
    frame.age_range = "0 s to\n1 hour";
    frame.status = "Fixture";
    frame.trace.fill({255, 255});
    frame.waterfall.fill({255, 255});
    // Without explicit samples flag even supplied bins are not presented.
    view.update(frame);
    check_uniform(view, View::gap_color);
    frame.has_samples = true;
    frame.trace.fill({});
    frame.trace[0] = {0, 255};
    frame.trace[1] = {255, 255};
    frame.trace[3] = {128, 127};
    frame.trace[4] = {0, 255};
    for (std::size_t row = 0; row < row_count; ++row) {
        for (std::size_t x = 0; x < bin_count; ++x) {
            frame.waterfall[row * bin_count + x] = {
                static_cast<std::uint8_t>((row * 17 + x * 3) % 256),
                static_cast<std::uint8_t>(x % 3 == 0 ? 0 : x % 3 == 1 ? 128 : 255)};
        }
    }
    const auto widget_total = widget_count(view.root());
    auto* canvas = view.element(Element::Canvas);
    const auto* original_buffer = pixels(view);
    view.update(frame);
    CHECK(widget_count(view.root()) == widget_total);
    CHECK(view.element(Element::Canvas) == canvas && pixels(view) == original_buffer);
    CHECK(text(view, Element::Source) == "LoRa swept RSSI / dBm estimate");
    CHECK(text(view, Element::Frequency) == "868.0 - 868.6 MHz");
    const auto* buffer = pixels(view);
    CHECK(buffer[31 * bin_count] == View::trace_color);
    CHECK(buffer[0] == View::trace_background);
    for (std::size_t y = 0; y < trace_height; ++y) {
        CHECK(buffer[y * bin_count + 1] == View::trace_color);
        CHECK(buffer[y * bin_count + 2] == View::gap_color);
        CHECK(buffer[y * bin_count + 3] ==
              (y == 15 ? View::partial_trace_color : View::trace_background));
        CHECK(buffer[y * bin_count + 4] == (y == 31 ? View::trace_color : View::trace_background));
    }
    for (std::size_t row = 0; row < row_count; ++row) {
        for (std::size_t x = 0; x < bin_count; ++x) {
            const auto cell = frame.waterfall[row * bin_count + x];
            const bool gap = cell.coverage == 0 || (cell.coverage < 255 && (row + x) % 2 == 1);
            CHECK(buffer[(row + trace_height) * bin_count + x] ==
                  (gap ? View::gap_color : View::level_color(cell.level)));
        }
    }
    // Exercise LVGL's own pixel decoder, not only the raw user-buffer address.
    // LVGL 9.4's RGB565 getter applies x twice; raw-buffer checks above cover all columns.
    const auto decoded = lv_canvas_get_px(canvas, 0, 31);
    CHECK(decoded.alpha == 255);
    CHECK(lv_color_to_u16(lv_color_make(decoded.red, decoded.green, decoded.blue)) == View::trace_color);
    for (unsigned level = 0; level < 256; ++level) {
        const auto color = View::level_color(static_cast<std::uint8_t>(level));
        CHECK(color != View::gap_color && color != View::unavailable_color);
    }
    CHECK(View::level_color(0) == 0x001f && View::level_color(255) == 0xffe0);
    // Updates overwrite previous pixels without replacing widgets or retaining references.
    frame.waterfall[0] = {255, 255};
    view.update(frame);
    frame.waterfall[0] = {};
    frame.frequency = "changed";
    CHECK(pixels(view)[trace_height * bin_count] == 0xffe0);
    CHECK(text(view, Element::Frequency) == "868.0 - 868.6 MHz");
    frame.source = Source::Fft;
    view.update(frame);
    CHECK(text(view, Element::Source) == "FFT bins / caller-supplied dB scale");
    CHECK(pixels(view)[trace_height * bin_count] == View::gap_color);
    frame.source = Source::Unavailable;
    view.update(frame);
    check_uniform(view, View::unavailable_color);
}
void test_actions(lv_obj_t* screen) {
    Queue queue;
    View view(screen, {Queue::enqueue, &queue});
    Frame frame;
    frame.lora_available = true;
    view.update(frame);
    CHECK(queue.size == 0);
    click(view, Element::StartLoRa);
    CHECK(queue.size == 1 && queue.values[0] == Action::StartLoRa);
    CHECK(!lv_obj_has_state(view.element(Element::StartLoRa), LV_STATE_DISABLED));
    frame.running = true;
    frame.has_samples = true;
    frame.source = Source::LoRaRssi;
    view.update(frame);
    click(view, Element::StartLoRa);
    CHECK(queue.size == 1);
    click(view, Element::Stop);
    click(view, Element::Freeze);
    click(view, Element::TimeScale);
    CHECK(queue.size == 4);
    CHECK(queue.values[1] == Action::Stop);
    CHECK(queue.values[2] == Action::ToggleFreeze);
    CHECK(queue.values[3] == Action::ToggleTimeScale);
    CHECK(caption(view, Element::Freeze) == "Freeze view");
    CHECK(caption(view, Element::TimeScale) == "Use linear time");
    frame.frozen = true;
    frame.logarithmic_time = false;
    view.update(frame);
    CHECK(caption(view, Element::Freeze) == "Resume view");
    CHECK(caption(view, Element::TimeScale) == "Use log time");
    frame.lora_available = false;
    frame.running = false;
    frame.source = Source::Unavailable;
    view.update(frame);
    for (const auto id : {Element::StartLoRa, Element::Stop, Element::Freeze, Element::TimeScale})
        click(view, id);
    CHECK(queue.size == 4);
    lv_obj_add_flag(view.root(), LV_OBJ_FLAG_HIDDEN);
    click(view, Element::Home);
    CHECK(queue.size == 4);
    lv_obj_remove_flag(view.root(), LV_OBJ_FLAG_HIDDEN);
    click(view, Element::Home);
    CHECK(queue.size == 5 && queue.values[4] == Action::Home);
}
void test_lifetime_and_bounds(lv_obj_t* screen) {
    {
        auto* parent = lv_obj_create(screen);
        View view(parent);
        lv_obj_delete(parent);
        CHECK(!view.root() && !view.element(Element::Canvas));
        view.update({});
    }
    for (const auto id : {Element::Home, Element::StartLoRa, Element::Stop,
                          Element::Freeze, Element::TimeScale}) {
        std::unique_ptr<View> view;
        view = std::make_unique<View>(screen, Actions{[](void* context, Action) {
            static_cast<std::unique_ptr<View>*>(context)->reset();
        }, &view});
        Frame frame;
        frame.source = Source::LoRaRssi;
        frame.has_samples = true;
        frame.lora_available = true;
        frame.running = id != Element::StartLoRa;
        view->update(frame);
        click(*view, id);
        CHECK(!view);
    }
    {
        auto* parent = lv_obj_create(screen);
        lv_obj_set_size(parent, View::width, View::height);
        lv_obj_set_style_pad_all(parent, 0, 0);
        View view(parent, {[](void* context, Action) {
            lv_obj_delete(static_cast<lv_obj_t*>(context));
        }, parent});
        click(view, Element::Home);
        CHECK(!view.root());
    }
    {
        View view(screen);
        Frame frame;
        const std::string large(10000, 'W');
        frame.frequency = large;
        frame.level_range = large;
        frame.age_range = large;
        frame.status = large;
        CHECK(std::strlen(frame.frequency.c_str()) == 63);
        CHECK(std::strlen(frame.level_range.c_str()) == 47);
        CHECK(std::strlen(frame.age_range.c_str()) == 63);
        CHECK(std::strlen(frame.status.c_str()) == 63);
        frame.has_samples = true;
        frame.source = Source::Fft;
        const auto count = widget_count(view.root());
        for (int i = 0; i < 100; ++i) {
            frame.waterfall.fill({static_cast<std::uint8_t>(i), 255});
            view.update(frame);
            CHECK(widget_count(view.root()) == count);
        }
        lv_obj_update_layout(view.root());
        check_layout(view.root(), view.root());
        lv_obj_delete(view.root());
        CHECK(!view.root());
        view.update(frame);
    }
}
}
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    CHECK(display);
    auto* screen = lv_screen_active();
    test_initial(screen);
    test_pixels(screen);
    test_actions(screen);
    test_lifetime_and_bounds(screen);
    CHECK(lv_obj_get_child_count(screen) == 0);
    lv_display_delete(display);
    lv_deinit();
    std::cout << "Spectrum pixels, coverage, actions, layout and lifetime passed; Frame="
              << sizeof(Frame) << " View=" << sizeof(View) << " bytes excluding LVGL widgets\n";
}
