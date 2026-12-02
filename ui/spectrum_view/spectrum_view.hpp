// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <lvgl.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace spectrum_view {
inline constexpr std::size_t bin_count = 128;
inline constexpr std::size_t trace_height = 32;
inline constexpr std::size_t row_count = 96;
inline constexpr std::size_t canvas_height = trace_height + row_count;

template<std::size_t N>
class Text {
    static_assert(N > 0);
public:
    Text() = default;
    Text(std::string_view value) { assign(value); }
    Text& operator=(std::string_view value) { assign(value); return *this; }
    const char* c_str() const { return bytes_.data(); }
private:
    void assign(std::string_view value) {
        auto size = std::min(N - 1, value.size());
        if (size < value.size())
            while (size && (static_cast<unsigned char>(value[size]) & 0xc0) == 0x80) --size;
        if (size) std::memcpy(bytes_.data(), value.data(), size);
        bytes_[size] = '\0';
    }
    std::array<char, N> bytes_{};
};

// level: caller-normalized 0..255, low..high on the displayed level scale.
// coverage: 0 means unobserved, 1..254 partial, 255 fully observed.
struct Cell {
    std::uint8_t level = 0;
    std::uint8_t coverage = 0;
};
enum class Source { Unavailable, LoRaRssi, Fft };
enum class SelectedSource { LoRa, EspSdr };
struct Frame {
    std::array<Cell, bin_count> trace{};
    // Row-major, row 0 newest; caller supplies the selected linear/log age bins.
    // The view never fabricates measurements, aggregates, or resamples time.
    std::array<Cell, bin_count * row_count> waterfall{};
    Text<64> frequency{"Frequency unset"};
    Text<48> level_range{"Scale unset"};
    Text<64> age_range{"Age unset"};
    Text<64> status{"No samples"};
    Source source = Source::Unavailable;
    bool has_samples = false;
    bool lora_available = false;
    bool running = false;
    bool frozen = false;
    bool logarithmic_time = true;
    SelectedSource selected_source = SelectedSource::LoRa;
    bool esp_available = false;
    std::uint8_t esp_channel = 6;
    std::uint16_t lora_band_mhz = 0;
    Text<64> esp_status{"ESP-SDR not running"};
    bool transitioning = false;
    Text<128> control_status{"Select a capture; Source / channel changes settings"};
};
enum class Action {
    Home, StartLoRa, Stop, ToggleFreeze, ToggleTimeScale,
    SelectLoRa, SelectEsp, StartEsp, ChannelDown, ChannelUp
};
struct Actions {
    void (*enqueue)(void*, Action) = nullptr;
    void* context = nullptr;
};
enum class Element : std::size_t {
    Canvas, Source, Frequency, LevelRange, AgeRange, Status, Unsupported,
    StartLoRa, Stop, Freeze, TimeScale, Home, SourceChooser, SourceModal,
    ChooseLoRa, ChooseEsp, ChooseRtl, ChannelDown, ChannelUp, ChannelLabel,
    CloseSource, StartEsp, ControlStatus, Count
};

class View {
public:
    static constexpr int width = 410;
    static constexpr int height = 502;
    static constexpr std::uint16_t unavailable_color = 0x5010;
    static constexpr std::uint16_t gap_color = 0x4208;
    static constexpr std::uint16_t trace_background = 0x0841;
    static constexpr std::uint16_t trace_color = 0x07ff;
    static constexpr std::uint16_t partial_trace_color = 0xfd20;
    // LVGL task only. Callback enqueues commands, and its context outlives View.
    explicit View(lv_obj_t* parent, Actions actions = {});
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    View(View&&) = delete;
    View& operator=(View&&) = delete;
    // Always displays the supplied frame; runtime owns frozen-frame selection.
    void update(const Frame& frame);
    lv_obj_t* root() const { return root_; }
    // Borrowed LVGL handles; do not independently delete children.
    lv_obj_t* element(Element id) const;
    static std::uint16_t level_color(std::uint8_t level);
private:
    static void event(lv_event_t* event);
    void render();
    void render_pixels();
    lv_obj_t* root_ = nullptr;
    std::array<lv_obj_t*, static_cast<std::size_t>(Element::Count)> elements_{};
    Frame frame_;
    bool selection_pending_ = false;
    Actions actions_;
    alignas(LV_DRAW_BUF_ALIGN) std::array<std::uint16_t, bin_count * canvas_height> pixels_{};
};
}
