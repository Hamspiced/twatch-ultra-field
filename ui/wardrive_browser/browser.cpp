// SPDX-License-Identifier: GPL-3.0-only
#include "browser.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace wardrive_browser {
namespace {
constexpr std::uint32_t foreground = 0xe5edf7;
static_assert((plot_width * 2) % LV_DRAW_BUF_STRIDE_ALIGN == 0);
void place(lv_obj_t* o, int x, int y, int w, int h) {
    lv_obj_set_align(o, LV_ALIGN_TOP_LEFT);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_text_color(o, lv_color_hex(foreground), 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
}
lv_obj_t* panel(lv_obj_t* parent, int x, int y, int w, int h, bool scroll = false) {
    auto* o = lv_obj_create(parent);
    place(o, x, y, w, h);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x080d16), 0);
    if (scroll) {
        lv_obj_add_flag(o, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(o, LV_DIR_VER);
    }
    return o;
}
lv_obj_t* label(lv_obj_t* parent, const char* text, int x, int y, int w, int h) {
    auto* o = lv_label_create(parent);
    place(o, x, y, w, h);
    lv_label_set_long_mode(o, LV_LABEL_LONG_DOT);
    lv_label_set_text(o, text);
    return o;
}
lv_obj_t* button(lv_obj_t* parent, const char* text, int x, int y, int w, int h = 48) {
    auto* o = lv_button_create(parent);
    place(o, x, y, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x183343), 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    auto* caption = label(o, text, 0, 0, w - 8, 20);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(caption);
    return o;
}
void hidden(lv_obj_t* o, bool hide) {
    if (hide) lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
}
void enabled(lv_obj_t* o, bool value) {
    if (value) lv_obj_remove_state(o, LV_STATE_DISABLED);
    else lv_obj_add_state(o, LV_STATE_DISABLED);
}
bool valid(Point p) {
    return p.valid && std::isfinite(p.latitude) && std::isfinite(p.longitude) &&
           p.latitude >= -90 && p.latitude <= 90 && p.longitude >= -180 && p.longitude <= 180;
}
}
View::View(lv_obj_t* parent, Actions actions) : actions_(actions) {
    root_ = panel(parent, 0, 0, 410, 502);
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    auto put = [this](Element id, lv_obj_t* o, bool clickable = false) {
        elements_[static_cast<std::size_t>(id)] = o;
        if (clickable) lv_obj_add_event_cb(o, event, LV_EVENT_CLICKED, this);
        return o;
    };
    label(root_, "Wardrive observations", 20, 12, 370, 24);
    put(Element::ContactsTab, button(root_, "Contacts", 10, 48, 122), true);
    put(Element::ChannelsTab, button(root_, "Channels", 144, 48, 122), true);
    put(Element::TrackTab, button(root_, "Track", 278, 48, 122), true);
    for (auto& page : pages_) page = panel(root_, 0, 100, 410, 286);
    auto* list = panel(pages_[0], 10, 0, 390, 228, true);
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        auto* o = rows_[i] = button(list, "", 6, static_cast<int>(i) * 68, 366, 64);
        auto* first = lv_obj_get_child(o, 0);
        place(first, 8, 4, 350, 18);
        lv_obj_set_style_text_align(first, LV_TEXT_ALIGN_LEFT, 0);
        label(o, "", 8, 23, 350, 18);
        label(o, "", 8, 42, 350, 18);
        lv_obj_add_event_cb(o, event, LV_EVENT_CLICKED, this);
    }
    put(Element::Previous, button(pages_[0], "Previous", 20, 234, 110), true);
    put(Element::Next, button(pages_[0], "Next", 280, 234, 110), true);
    put(Element::PageLabel, label(pages_[0], "", 140, 248, 130, 24));
    put(Element::EmptyContacts, label(pages_[0], "No observations on this page", 20, 80, 370, 30));
    put(Element::Detail, label(pages_[1], "", 20, 2, 370, 282));
    put(Element::ChannelNote, label(pages_[2], "Observed AP counts - not RF spectrum", 20, 0, 370, 26));
    auto* channels = panel(pages_[2], 10, 30, 390, 254, true);
    for (std::size_t i = 0; i < channel_rows_.size(); ++i) {
        auto* r = channel_rows_[i] = panel(channels, 6, static_cast<int>(i) * 48, 366, 44);
        label(r, "", 4, 12, 154, 24);
        bars_[i] = lv_bar_create(r);
        place(bars_[i], 166, 12, 194, 20);
        lv_bar_set_range(bars_[i], 0, 100);
        lv_obj_set_style_bg_color(bars_[i], lv_color_hex(0x162231), LV_PART_MAIN);
        lv_obj_set_style_bg_color(bars_[i], lv_color_hex(0x37eccb), LV_PART_INDICATOR);
    }
    put(Element::TrackNote, label(pages_[3], "GNSS track / lat-lon grid / no basemap", 20, 0, 370, 18));
    auto* canvas = put(Element::Canvas, lv_canvas_create(pages_[3]));
    lv_canvas_set_buffer(canvas, pixels_.data(), plot_width, plot_height, LV_COLOR_FORMAT_RGB565);
    place(canvas, 77, 18, plot_width, plot_height);
    lv_image_set_pivot(canvas, 0, 0);
    lv_image_set_scale(canvas, 512);
    lv_image_set_antialias(canvas, false);
    put(Element::TrackBounds, label(pages_[3], "", 20, 248, 370, 38));
    put(Element::Back, button(root_, "Back to Wardrive", 20, 396, 370), true);
    put(Element::Home, button(root_, "Home", 20, 450, 370), true);
    lv_obj_update_layout(root_);
    render();
    show(Tab::Contacts);
}
View::~View() { if (root_) lv_obj_delete(root_); }
lv_obj_t* View::element(Element id) const {
    const auto i = static_cast<std::size_t>(id);
    return root_ && i < elements_.size() ? elements_[i] : nullptr;
}
lv_obj_t* View::row(std::size_t i) const { return root_ && i < rows_.size() ? rows_[i] : nullptr; }
lv_obj_t* View::channel_bar(std::size_t i) const { return root_ && i < bars_.size() ? bars_[i] : nullptr; }
void View::update(const Model& model) {
    const bool page_changed = model.page_index != model_.page_index;
    model_ = model;
    model_.row_count = std::min(model_.row_count, max_rows);
    model_.channel_count = std::min(model_.channel_count, max_channels);
    model_.route_count = std::min(model_.route_count, max_points);
    model_.page_count = std::max<std::uint16_t>(model_.page_count, 1);
    model_.page_index = std::min<std::uint16_t>(model_.page_index, model_.page_count - 1);
    if (root_) {
        render();
        if (page_changed) lv_obj_scroll_to_y(lv_obj_get_parent(rows_[0]), 0, LV_ANIM_OFF);
    }
}
void View::show(Tab tab) {
    const auto index = static_cast<std::size_t>(tab);
    if (!root_ || index >= pages_.size()) return;
    tab_ = tab;
    for (std::size_t i = 0; i < pages_.size(); ++i) hidden(pages_[i], i != index);
}
void View::render() {
    char buffer[160];
    hidden(element(Element::EmptyContacts), model_.row_count != 0);
    lv_label_set_text(element(Element::ChannelNote), model_.channel_count ?
                      "Observed AP counts - not RF spectrum" : "No observed AP counts - not RF spectrum");
    for (std::size_t i = 0; i < rows_.size(); ++i) {
        hidden(rows_[i], i >= model_.row_count);
        if (i >= model_.row_count) continue;
        const auto& contact = model_.rows[i];
        lv_label_set_text(lv_obj_get_child(rows_[i], 0), contact.name.c_str()[0] ? contact.name.c_str() : "(unnamed)");
        lv_label_set_text(lv_obj_get_child(rows_[i], 1), contact.key.c_str());
        if (contact.channel > 0)
            std::snprintf(buffer, sizeof(buffer), "%d dBm  ch %d  %s", contact.rssi_dbm, contact.channel, contact.source.c_str());
        else std::snprintf(buffer, sizeof(buffer), "%d dBm  ch ?  %s", contact.rssi_dbm, contact.source.c_str());
        lv_label_set_text(lv_obj_get_child(rows_[i], 2), buffer);
    }
    enabled(element(Element::Previous), model_.page_index > 0);
    enabled(element(Element::Next), model_.page_index + 1 < model_.page_count);
    std::snprintf(buffer, sizeof(buffer), "Page %u / %u", model_.page_index + 1, model_.page_count);
    lv_label_set_text(element(Element::PageLabel), buffer);
    std::uint16_t maximum = 1;
    for (std::size_t i = 0; i < model_.channel_count; ++i)
        maximum = std::max(maximum, model_.channels[i].observed_aps);
    for (std::size_t i = 0; i < channel_rows_.size(); ++i) {
        hidden(channel_rows_[i], i >= model_.channel_count);
        if (i >= model_.channel_count) continue;
        std::snprintf(buffer, sizeof(buffer), "%s: %u APs", model_.channels[i].label.c_str(), model_.channels[i].observed_aps);
        lv_label_set_text(lv_obj_get_child(channel_rows_[i], 0), buffer);
        lv_bar_set_value(bars_[i], static_cast<int>(model_.channels[i].observed_aps) * 100 / maximum, LV_ANIM_OFF);
    }
    render_detail();
    render_route();
}
void View::render_detail() {
    if (!model_.selected_valid) {
        lv_label_set_text(element(Element::Detail), "No observation selected");
        return;
    }
    const auto& c = model_.selected;
    char location[96], channel[32], buffer[768];
    if (c.channel > 0) std::snprintf(channel, sizeof(channel), "%d", c.channel);
    else std::snprintf(channel, sizeof(channel), "unknown");
    if (valid(c.location)) std::snprintf(location, sizeof(location), "GNSS %.6f, %.6f", c.location.latitude, c.location.longitude);
    else std::snprintf(location, sizeof(location), "No valid GNSS location");
    std::snprintf(buffer, sizeof(buffer),
        "%s\nKey: %s\nName: %s\nAuth: %s\n%d dBm / channel %s\nSource: %s\nSightings: %llu\nFirst: %llu ms\nLast: %llu ms\n%s\nMaker hint: %s\nType hint: %s\nHeuristic, not device proof",
        c.type.c_str(), c.key.c_str(), c.name.c_str(), c.auth.c_str(), c.rssi_dbm,
        channel, c.source.c_str(),
        static_cast<unsigned long long>(c.sightings), static_cast<unsigned long long>(c.first_seen_ms),
        static_cast<unsigned long long>(c.last_seen_ms), location, c.maker.c_str(), c.category.c_str());
    lv_label_set_text(element(Element::Detail), buffer);
}
void View::render_route() {
    pixels_.fill(background_color);
    for (int x = 0; x < plot_width; ++x)
        for (int y = 0; y < plot_height; ++y)
            if (x % 32 == 0 || y % 28 == 0 || x == plot_width - 1 || y == plot_height - 1)
                pixels_[static_cast<std::size_t>(y) * plot_width + x] = grid_color;
    double min_lat = 90, max_lat = -90, min_lon = 180, max_lon = -180;
    bool any = false;
    for (std::size_t i = 0; i < model_.route_count; ++i) {
        const auto p = model_.route[i];
        if (!valid(p)) continue;
        any = true;
        min_lat = std::min(min_lat, p.latitude); max_lat = std::max(max_lat, p.latitude);
        min_lon = std::min(min_lon, p.longitude); max_lon = std::max(max_lon, p.longitude);
    }
    char buffer[160];
    if (!any) std::snprintf(buffer, sizeof(buffer), "No valid GNSS points");
    else std::snprintf(buffer, sizeof(buffer), "Lat %.5f to %.5f\nLon %.5f to %.5f",
                       min_lat, max_lat, min_lon, max_lon);
    lv_label_set_text(element(Element::TrackBounds), buffer);
    bool previous = false;
    int previous_x = 0, previous_y = 0, last_x = 0, last_y = 0;
    double previous_lon = 0;
    auto pixel = [this](int x, int y, std::uint16_t color) {
        pixels_[static_cast<std::size_t>(y) * plot_width + x] = color;
    };
    for (std::size_t i = 0; i < model_.route_count; ++i) {
        const auto p = model_.route[i];
        if (!valid(p)) { previous = false; continue; }
        const int x = max_lon > min_lon ?
            static_cast<int>((p.longitude - min_lon) / (max_lon - min_lon) * (plot_width - 1)) : plot_width / 2;
        const int y = max_lat > min_lat ?
            static_cast<int>((max_lat - p.latitude) / (max_lat - min_lat) * (plot_height - 1)) : plot_height / 2;
        // A raw longitude wrap is a visible discontinuity, not a line across a map.
        if (previous && std::abs(p.longitude - previous_lon) <= 180) {
            int x0 = previous_x, y0 = previous_y;
            const int dx = std::abs(x - x0), sx = x0 < x ? 1 : -1;
            const int dy = -std::abs(y - y0), sy = y0 < y ? 1 : -1;
            int error = dx + dy;
            for (;;) {
                pixel(x0, y0, track_color);
                if (x0 == x && y0 == y) break;
                const int twice = error * 2;
                if (twice >= dy) { error += dy; x0 += sx; }
                if (twice <= dx) { error += dx; y0 += sy; }
            }
        } else pixel(x, y, track_color);
        last_x = previous_x = x; last_y = previous_y = y;
        previous_lon = p.longitude;
        previous = true;
    }
    if (any) pixel(last_x, last_y, latest_color);
    auto* canvas = element(Element::Canvas);
    lv_draw_buf_flush_cache(lv_canvas_get_draw_buf(canvas), nullptr);
    lv_obj_invalidate(canvas);
}
void View::event(lv_event_t* e) {
    auto* self = static_cast<View*>(lv_event_get_user_data(e));
    auto* target = lv_event_get_target_obj(e);
    if (lv_event_get_code(e) == LV_EVENT_DELETE && target == self->root_) {
        self->root_ = nullptr;
        self->elements_.fill(nullptr); self->pages_.fill(nullptr); self->rows_.fill(nullptr);
        self->channel_rows_.fill(nullptr); self->bars_.fill(nullptr);
        return;
    }
    if (lv_event_get_code(e) != LV_EVENT_CLICKED || !self->root_ ||
        !lv_obj_is_visible(target) || lv_obj_has_state(target, LV_STATE_DISABLED)) return;
    Action action;
    action.page = self->model_.page_index;
    if (target == self->element(Element::Home)) action.kind = Kind::Home;
    else if (target == self->element(Element::Back)) action.kind = Kind::BackToDashboard;
    else if (target == self->element(Element::Previous) && self->model_.page_index > 0) {
        action.kind = Kind::SelectPage; --action.page;
    } else if (target == self->element(Element::Next) && self->model_.page_index + 1 < self->model_.page_count) {
        action.kind = Kind::SelectPage; ++action.page;
    } else if (target == self->element(Element::ContactsTab) ||
               target == self->element(Element::ChannelsTab) || target == self->element(Element::TrackTab)) {
        action.kind = Kind::TabChanged;
        action.tab = target == self->element(Element::ContactsTab) ? Tab::Contacts :
                     target == self->element(Element::ChannelsTab) ? Tab::Channels : Tab::Track;
        self->show(action.tab);
    } else {
        bool found = false;
        for (std::size_t i = 0; i < self->model_.row_count; ++i) if (target == self->rows_[i]) {
            action.kind = Kind::SelectContact;
            action.tab = Tab::Details;
            action.row = static_cast<std::uint8_t>(i);
            action.key = self->model_.rows[i].key;
            self->model_.selected = self->model_.rows[i];
            self->model_.selected_valid = true;
            self->render_detail();
            self->show(Tab::Details);
            found = true;
            break;
        }
        if (!found) return;
    }
    const auto callback = self->actions_;
    if (callback.enqueue) callback.enqueue(callback.context, action);
}
}
