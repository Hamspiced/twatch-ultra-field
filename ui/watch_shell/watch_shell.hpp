// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <lvgl.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <string_view>

namespace watch_shell {

template<std::size_t N>
class Text {
    static_assert(N > 0);
public:
    Text() = default;
    Text(std::string_view text) { assign(text); }
    Text& operator=(std::string_view text) { assign(text); return *this; }
    const char* c_str() const { return bytes_.data(); }
private:
    void assign(std::string_view text) {
        auto length = std::min(N - 1, text.size());
        // Preserve complete UTF-8 code points when truncating valid input.
        if (length < text.size()) {
            while (length > 0 && (static_cast<unsigned char>(text[length]) & 0xc0) == 0x80)
                --length;
        }
        if (length) std::memcpy(bytes_.data(), text.data(), length);
        bytes_[length] = '\0';
    }
    std::array<char, N> bytes_{};
};

struct ViewModel {
    Text<16> time{"--:--"};
    Text<48> date{"Date unset"};
    Text<32> battery{"Battery unknown"};
    Text<96> sync{"Time not synchronized"};
    Text<96> activity;
    Text<96> power;
    bool wardrive_available = false;
    bool spectrum_available = false;
    bool charging = false;
};

enum class Action { Home, OpenWardrive, OpenSpectrum, OpenTimepieces };
struct Actions {
    void (*enqueue)(void* context, Action action) = nullptr;
    void* context = nullptr;
};
enum class Page { Home, Launcher };
enum class Element : std::size_t {
    Time, Date, Battery, Sync, Activity, Launcher, Wardrive, Spectrum, Home, Timepieces, Power, Charging, Count
};

// All methods and destruction run on the LVGL task. The callback enqueues only;
// its context must outlive the shell. No radio or service calls are made here.
class Shell {
public:
    static constexpr int width = 410;
    static constexpr int height = 502;
    explicit Shell(lv_obj_t* parent, Actions actions = {});
    ~Shell();
    Shell(const Shell&) = delete;
    Shell& operator=(const Shell&) = delete;
    Shell(Shell&&) = delete;
    Shell& operator=(Shell&&) = delete;
    void update(const ViewModel& model);
    void show_home();
    void show_launcher();
    Page page() const { return page_; }
    lv_obj_t* root() const { return root_; }
    // Borrowed handles for focus/navigation integration; invalid after deletion.
    lv_obj_t* element(Element element) const;
private:
    static void event(lv_event_t* event);
    void render();
    void set_page(Page page);
    lv_obj_t* root_ = nullptr;
    lv_obj_t* home_page_ = nullptr;
    lv_obj_t* launcher_page_ = nullptr;
    std::array<lv_obj_t*, static_cast<std::size_t>(Element::Count)> elements_{};
    ViewModel model_;
    Actions actions_;
    Page page_ = Page::Home;
};
}
