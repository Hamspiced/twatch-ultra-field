// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_map/frame.hpp"
#include <lvgl.h>
#include <array>

namespace field_map {
enum class Element : std::size_t { Back, Home, ZoomIn, ZoomOut, Follow, Layers, Canvas, Status, Attribution, Count };
class View {
public:
    static constexpr int width = 410, height = 330;
    View(lv_obj_t*, Actions = {});
    ~View();
    View(const View&) = delete;
    View& operator=(const View&) = delete;
    void update(const Frame&);
    void text_size(unsigned percent);
    lv_obj_t* root() const { return root_; }
    lv_obj_t* element(Element e) const {
        const auto i=static_cast<std::size_t>(e);
        return root_ && i<elements_.size() ? elements_[i] : nullptr;
    }
private:
    static void event(lv_event_t*);
    void emit(Action);
    lv_obj_t* root_ = nullptr;
    std::array<lv_obj_t*, static_cast<std::size_t>(Element::Count)> elements_{};
    std::array<lv_obj_t*, 32> markers_{};
    std::array<std::uint64_t, 32> keys_{};
    std::uint16_t* pixels_ = nullptr;
    Actions actions_;
    std::uint64_t content_revision_=0;
};
}
