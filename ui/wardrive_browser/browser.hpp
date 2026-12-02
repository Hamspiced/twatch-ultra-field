// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <lvgl.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace wardrive_browser {
inline constexpr std::size_t max_rows = 32;
inline constexpr std::size_t max_channels = 16;
inline constexpr std::size_t max_points = 128;
inline constexpr int plot_width = 128;
inline constexpr int plot_height = 112;
template<std::size_t N> class Text {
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
struct Point {
    double latitude = 0;
    double longitude = 0;
    bool valid = false;
};
struct ContactRow {
    Text<48> key;
    Text<48> name;
    Text<48> auth;
    Text<24> source;
    Text<12> type;
    Text<64> maker;
    Text<48> category;
    int rssi_dbm = -100;
    int channel = 0; // Zero means unknown, never channel zero.
    std::uint64_t sightings = 0;
    std::uint64_t first_seen_ms = 0;
    std::uint64_t last_seen_ms = 0;
    Point location;
};
struct ChannelCount {
    Text<20> label;
    std::uint16_t observed_aps = 0;
};
struct Model {
    // Parent copies its service Contact vector before calling update, on UI task.
    std::array<ContactRow, max_rows> rows{};
    std::size_t row_count = 0;
    std::uint16_t page_index = 0;
    std::uint16_t page_count = 1;
    // Parent retains selection by stable service key after SelectContact; update
    // replaces this snapshot, including clearing detail when selected_valid=false.
    bool selected_valid = false;
    ContactRow selected;
    // Counts are caller-aggregated observed APs, NOT energy/airtime measurements.
    std::array<ChannelCount, max_channels> channels{};
    std::size_t channel_count = 0;
    // Ordered caller-supplied GNSS track, not a basemap or distance projection.
    // Invalid points and >180-degree longitude jumps break connecting segments.
    std::array<Point, max_points> route{};
    std::size_t route_count = 0;
};
enum class Tab { Contacts, Details, Channels, Track };
enum class Kind { Home, BackToDashboard, SelectContact, SelectPage, TabChanged };
struct Action {
    Kind kind = Kind::Home;
    Tab tab = Tab::Contacts;
    std::uint16_t page = 0;
    std::uint8_t row = 0;
    Text<48> key;
};
struct Actions {
    // Copy action into a bounded queue before returning; context outlives View.
    void (*enqueue)(void*, const Action&) = nullptr;
    void* context = nullptr;
};
enum class Element : std::size_t {
    ContactsTab, ChannelsTab, TrackTab, Previous, Next, PageLabel, EmptyContacts,
    Detail, ChannelNote, Canvas, TrackBounds, TrackNote, Back, Home, Count
};
// LVGL task only. Borrowed objects must not be deleted independently of root.
class View {
public:
    static constexpr std::uint16_t background_color = 0x0841;
    static constexpr std::uint16_t grid_color = 0x2104;
    static constexpr std::uint16_t track_color = 0x07ff;
    static constexpr std::uint16_t latest_color = 0xffe0;
    explicit View(lv_obj_t* parent, Actions actions = {});
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    View(View&&) = delete;
    View& operator=(View&&) = delete;
    void update(const Model& model);
    void show(Tab tab);
    Tab tab() const { return tab_; }
    lv_obj_t* root() const { return root_; }
    lv_obj_t* element(Element id) const;
    lv_obj_t* row(std::size_t index) const;
    lv_obj_t* channel_bar(std::size_t index) const;
private:
    static void event(lv_event_t* event);
    void render();
    void render_detail();
    void render_route();
    lv_obj_t* root_ = nullptr;
    std::array<lv_obj_t*, 4> pages_{};
    std::array<lv_obj_t*, static_cast<std::size_t>(Element::Count)> elements_{};
    std::array<lv_obj_t*, max_rows> rows_{};
    std::array<lv_obj_t*, max_channels> channel_rows_{};
    std::array<lv_obj_t*, max_channels> bars_{};
    Model model_;
    Actions actions_;
    Tab tab_ = Tab::Contacts;
    alignas(LV_DRAW_BUF_ALIGN) std::array<std::uint16_t, plot_width * plot_height> pixels_{};
};
}
