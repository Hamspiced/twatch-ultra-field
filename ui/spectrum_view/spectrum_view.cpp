// SPDX-License-Identifier: GPL-3.0-only
#include "spectrum_view.hpp"
#include <cstdio>

namespace spectrum_view {
namespace {
static_assert((bin_count * sizeof(std::uint16_t)) % LV_DRAW_BUF_STRIDE_ALIGN == 0,
              "Canvas width must satisfy configured stride alignment");

void place(lv_obj_t* object, int x, int y, int w, int h) {
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, w, h);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}
lv_obj_t* label(lv_obj_t* parent, const char* text, int x, int y, int w, int h) {
    auto* object = lv_label_create(parent);
    place(object, x, y, w, h);
    lv_label_set_long_mode(object, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(object, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(object, text);
    return object;
}
lv_obj_t* button(lv_obj_t* parent, const char* text, int x, int y, int w) {
    auto* object = lv_button_create(parent);
    place(object, x, y, w, 44);
    lv_obj_set_style_radius(object, 10, 0);
    lv_obj_set_style_shadow_width(object, 0, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x183343), 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x171e26), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(object, lv_color_hex(0x79818c), LV_STATE_DISABLED);
    auto* caption = label(object, text, 0, 0, w - 8, 18);
    lv_obj_center(caption);
    return object;
}
void enabled(lv_obj_t* object, bool value) {
    if (value) lv_obj_remove_state(object, LV_STATE_DISABLED);
    else lv_obj_add_state(object, LV_STATE_DISABLED);
}
}

View::View(lv_obj_t* parent, Actions actions) : actions_(actions) {
    root_ = lv_obj_create(parent);
    place(root_, 0, 0, width, height);
    lv_obj_set_style_radius(root_, 0, 0);
    lv_obj_set_style_bg_color(root_, lv_color_hex(0x080d16), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(0xe5edf7), 0);
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    auto put = [this](Element id, lv_obj_t* object) {
        elements_[static_cast<std::size_t>(id)] = object;
        return object;
    };
    label(root_, "Spectrum", 12, 8, 386, 20);
    put(Element::Source, label(root_, "", 8, 32, 394, 20));
    put(Element::Frequency, label(root_, "", 8, 56, 394, 20));
    put(Element::LevelRange, label(root_, "", 2, 88, 72, 68));
    put(Element::Status, label(root_, "", 2, 168, 72, 68));
    put(Element::AgeRange, label(root_, "", 2, 246, 72, 72));
    label(root_, "Gray:\ngap\n\nDots:\npartial", 336, 88, 72, 122);
    label(root_, "Purple:\nN/A", 336, 210, 72, 32);
    put(Element::Unsupported, label(root_, "ESP-SDR:\nN/A\nRTL:\nN/A", 336, 246, 72, 72));
    auto* canvas = put(Element::Canvas, lv_canvas_create(root_));
    lv_canvas_set_buffer(canvas, pixels_.data(), bin_count, canvas_height, LV_COLOR_FORMAT_RGB565);
    place(canvas, 85, 84, bin_count, canvas_height);
    lv_image_set_pivot(canvas, 0, 0);
    lv_image_set_scale(canvas, 480);
    lv_image_set_antialias(canvas, false);
    put(Element::ControlStatus,label(root_,"",8,326,394,20));
    put(Element::StartLoRa, button(root_, "Start LoRa", 8, 350, 122));
    put(Element::StartEsp, button(root_, "Start ESP-SDR", 138, 350, 144));
    put(Element::Stop, button(root_, "Stop", 290, 350, 112));
    put(Element::Freeze, button(root_, "Freeze", 12, 400, 186));
    put(Element::TimeScale, button(root_, "Use linear time", 212, 400, 186));
    put(Element::Home, button(root_, "Home", 12, 450, 186));
    put(Element::SourceChooser, button(root_, "Source / channel", 212, 450, 186));
    auto* modal = put(Element::SourceModal, lv_obj_create(root_));
    place(modal, 0, 0, width, height);
    lv_obj_set_style_radius(modal, 0, 0);
    lv_obj_set_style_bg_color(modal, lv_color_hex(0x080d16), 0);
    lv_obj_set_style_bg_opa(modal, LV_OPA_COVER, 0);
    label(modal, "Select spectrum source", 20, 28, 370, 30);
    auto* choose_lora = put(Element::ChooseLoRa, button(modal, "LoRa", 30, 88, 350));
    lv_obj_set_height(choose_lora, 60);
    auto* choose_esp = put(Element::ChooseEsp, button(modal, "ESP-SDR / 2.4 GHz", 30, 158, 350));
    lv_obj_set_height(choose_esp, 60);
    auto* choose_rtl = put(Element::ChooseRtl, button(modal, "RTL-SDR / unavailable", 30, 228, 350));
    lv_obj_set_height(choose_rtl, 60);
    put(Element::ChannelDown, button(modal, "-", 30, 310, 70));
    put(Element::ChannelLabel, label(modal, "", 110, 316, 190, 30));
    put(Element::ChannelUp, button(modal, "+", 310, 310, 70));
    label(modal, "Stop capture before changing source/channel", 12, 374, 386, 40);
    put(Element::CloseSource, button(modal, "Close", 112, 440, 186));
    lv_obj_add_flag(modal, LV_OBJ_FLAG_HIDDEN);
    for (auto id : {Element::StartLoRa, Element::StartEsp, Element::Stop, Element::Freeze,
                    Element::TimeScale, Element::Home, Element::SourceChooser,
                    Element::ChooseLoRa, Element::ChooseEsp, Element::ChooseRtl,
                    Element::ChannelDown, Element::ChannelUp, Element::CloseSource})
        lv_obj_add_event_cb(element(id), event, LV_EVENT_CLICKED, this);
    lv_obj_update_layout(root_);
    render();
}

View::~View() {
    if (root_) lv_obj_delete(root_);
}

lv_obj_t* View::element(Element id) const {
    const auto index = static_cast<std::size_t>(id);
    return root_ && index < elements_.size() ? elements_[index] : nullptr;
}

std::uint16_t View::level_color(std::uint8_t level) {
    // Fixed blue -> cyan -> yellow palette. No reserved gap/N/A colors occur here.
    if (level < 128)
        return static_cast<std::uint16_t>(0x001f | ((level * 63u / 127u) << 5));
    const auto red = (static_cast<unsigned>(level) - 128u) * 31u / 127u;
    return static_cast<std::uint16_t>((red << 11) | 0x07e0 | (31u - red));
}

void View::update(const Frame& frame) {
    frame_ = frame;
    selection_pending_ = false;
    if (root_) render();
}

void View::render() {
    const bool esp = frame_.selected_source == SelectedSource::EspSdr;
    const char* source = esp ? (frame_.esp_available ? "ESP-SDR ADC/FFT / dBFS" : "ESP-SDR unavailable") :
                         frame_.source == Source::LoRaRssi || frame_.lora_available ? "LoRa swept RSSI / dBm estimate" :
                         frame_.source == Source::Fft ? "FFT bins / caller-supplied dB scale" :
                         "Spectrum backend unavailable";
    lv_label_set_text(element(Element::Source), source);
    lv_label_set_text(element(Element::Frequency), frame_.frequency.c_str());
    lv_label_set_text(element(Element::LevelRange), esp ? "-140..0\ndBFS/bin" : frame_.level_range.c_str());
    lv_label_set_text(element(Element::AgeRange), frame_.age_range.c_str());
    lv_label_set_text(element(Element::Status), esp ? frame_.esp_status.c_str() : frame_.status.c_str());
    const bool data = frame_.source != Source::Unavailable && frame_.has_samples &&
        (!esp || (frame_.esp_available && frame_.source == Source::Fft));
    enabled(element(Element::StartLoRa), frame_.lora_available && !frame_.running &&
        !frame_.transitioning && !selection_pending_);
    enabled(element(Element::StartEsp), frame_.esp_available && !frame_.running &&
        !frame_.transitioning && !selection_pending_);
    lv_label_set_text(element(Element::ControlStatus),frame_.control_status.c_str());
    lv_label_set_text(element(Element::Unsupported), frame_.esp_available ? "ESP:\nexp.\nRTL:\nN/A" : "ESP-SDR:\nN/A\nRTL:\nN/A");
    enabled(element(Element::ChooseLoRa), frame_.lora_available && !frame_.running && !frame_.transitioning);
    enabled(element(Element::ChooseEsp), frame_.esp_available && !frame_.running && !frame_.transitioning);
    enabled(element(Element::ChooseRtl), false);
    const bool channel_valid = frame_.esp_channel >= 1 && frame_.esp_channel <= 13;
    enabled(element(Element::ChannelDown), frame_.esp_available && !frame_.running && !frame_.transitioning && channel_valid && frame_.esp_channel > 1);
    enabled(element(Element::ChannelUp), frame_.esp_available && !frame_.running && !frame_.transitioning && channel_valid && frame_.esp_channel < 13);
    char caption[64];
    if (frame_.lora_band_mhz)
        std::snprintf(caption, sizeof(caption), "LoRa %u MHz / SX1262", frame_.lora_band_mhz);
    else std::snprintf(caption, sizeof(caption), "LoRa / configured band");
    lv_label_set_text(lv_obj_get_child(element(Element::ChooseLoRa), 0), caption);
    std::snprintf(caption, sizeof(caption), "ESP ch %u / %u MHz", frame_.esp_channel, 2407 + 5 * frame_.esp_channel);
    lv_label_set_text(element(Element::ChannelLabel), caption);
    enabled(element(Element::Stop), frame_.running || frame_.transitioning);
    lv_label_set_text(lv_obj_get_child(element(Element::Stop),0),frame_.transitioning?"Cancel":"Stop");
    enabled(element(Element::Freeze), data);
    enabled(element(Element::TimeScale), data);
    lv_label_set_text(lv_obj_get_child(element(Element::Freeze), 0),
                      frame_.frozen ? "Resume view" : "Freeze view");
    lv_label_set_text(lv_obj_get_child(element(Element::TimeScale), 0),
                      frame_.logarithmic_time ? "Use linear time" : "Use log time");
    render_pixels();
}

void View::render_pixels() {
    const bool invalid_esp = frame_.selected_source == SelectedSource::EspSdr &&
        (!frame_.esp_available || frame_.source != Source::Fft);
    if (invalid_esp) pixels_.fill(unavailable_color);
    else if (frame_.source == Source::Unavailable || !frame_.has_samples) {
        pixels_.fill(frame_.source == Source::Unavailable ? unavailable_color : gap_color);
    } else {
        std::fill_n(pixels_.begin(), trace_height * bin_count, trace_background);
        for (std::size_t x = 0; x < bin_count; ++x) {
            const auto cell = frame_.trace[x];
            if (!cell.coverage) {
                for (std::size_t y = 0; y < trace_height; ++y) pixels_[y * bin_count + x] = gap_color;
                continue;
            }
            const auto y = (255u - cell.level) * (trace_height - 1) / 255u;
            pixels_[y * bin_count + x] = cell.coverage == 255 ? trace_color : partial_trace_color;
            if (x && cell.coverage == 255 && frame_.trace[x - 1].coverage == 255) {
                const auto previous = (255u - frame_.trace[x - 1].level) * (trace_height - 1) / 255u;
                for (auto row = std::min(y, previous); row <= std::max(y, previous); ++row)
                    pixels_[row * bin_count + x] = trace_color;
            }
        }
        for (std::size_t row = 0; row < row_count; ++row) {
            for (std::size_t x = 0; x < bin_count; ++x) {
                const auto cell = frame_.waterfall[row * bin_count + x];
                const bool gap = !cell.coverage || (cell.coverage < 255 && ((row + x) & 1u));
                pixels_[(trace_height + row) * bin_count + x] =
                    gap ? gap_color : level_color(cell.level);
            }
        }
    }
    auto* canvas = element(Element::Canvas);
    lv_draw_buf_flush_cache(lv_canvas_get_draw_buf(canvas), nullptr);
    lv_obj_invalidate(canvas);
}

void View::event(lv_event_t* event) {
    auto* self = static_cast<View*>(lv_event_get_user_data(event));
    auto* target = lv_event_get_target_obj(event);
    if (lv_event_get_code(event) == LV_EVENT_DELETE && target == self->root_) {
        self->root_ = nullptr;
        self->elements_.fill(nullptr);
        return;
    }
    if (lv_event_get_code(event) != LV_EVENT_CLICKED || !self->root_ ||
        !lv_obj_is_visible(target) || lv_obj_has_state(target, LV_STATE_DISABLED)) return;
    if (!lv_obj_has_flag(self->element(Element::SourceModal), LV_OBJ_FLAG_HIDDEN)) {
        auto* parent = target;
        while (parent && parent != self->element(Element::SourceModal)) parent = lv_obj_get_parent(parent);
        if (!parent) return;
    }
    Action action;
    if (target == self->element(Element::SourceChooser)) {
        lv_obj_remove_flag(self->element(Element::SourceModal), LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(self->element(Element::SourceModal));
        return;
    }
    if (target == self->element(Element::CloseSource)) {
        lv_obj_add_flag(self->element(Element::SourceModal), LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (target == self->element(Element::ChooseLoRa) && !self->frame_.running && self->frame_.lora_available) {
        action = Action::SelectLoRa;
        self->selection_pending_ = true;
        enabled(self->element(Element::StartLoRa), false);
        enabled(self->element(Element::StartEsp), false);
        lv_obj_add_flag(self->element(Element::SourceModal), LV_OBJ_FLAG_HIDDEN);
    } else if (target == self->element(Element::ChooseEsp) && !self->frame_.running && self->frame_.esp_available) {
        action = Action::SelectEsp;
        self->selection_pending_ = true;
        enabled(self->element(Element::StartLoRa), false);
        enabled(self->element(Element::StartEsp), false);
        lv_obj_add_flag(self->element(Element::SourceModal), LV_OBJ_FLAG_HIDDEN);
    } else if (target == self->element(Element::ChannelDown) && self->frame_.esp_channel > 1 &&
               self->frame_.esp_channel <= 13 &&
               !self->frame_.running && self->frame_.esp_available) action = Action::ChannelDown;
    else if (target == self->element(Element::ChannelUp) && self->frame_.esp_channel >= 1 && self->frame_.esp_channel < 13 &&
             !self->frame_.running && self->frame_.esp_available) action = Action::ChannelUp;
    else if (target == self->element(Element::Home)) action = Action::Home;
    else if (target == self->element(Element::StartLoRa) && !self->selection_pending_ &&
             !self->frame_.running && !self->frame_.transitioning && self->frame_.lora_available) action = Action::StartLoRa;
    else if (target == self->element(Element::StartEsp) && !self->selection_pending_ &&
             !self->frame_.running && !self->frame_.transitioning && self->frame_.esp_available) action = Action::StartEsp;
    else if (target == self->element(Element::Stop) && (self->frame_.running || self->frame_.transitioning)) action = Action::Stop;
    else if (self->frame_.source != Source::Unavailable && self->frame_.has_samples) {
        if (target == self->element(Element::Freeze)) action = Action::ToggleFreeze;
        else if (target == self->element(Element::TimeScale)) action = Action::ToggleTimeScale;
        else return;
    } else return;
    const auto callback = self->actions_;
    if (callback.enqueue) callback.enqueue(callback.context, action);
}
}
