// SPDX-License-Identifier: GPL-3.0-only
#include "browser.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <memory>
#include <string>

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace wardrive_browser;
namespace {
struct Queue {
    std::array<Action, 64> actions{};
    std::size_t count = 0;
    static void enqueue(void* context, const Action& action) {
        auto& q = *static_cast<Queue*>(context);
        CHECK(q.count < q.actions.size());
        q.actions[q.count++] = action;
    }
    const Action& last() const { CHECK(count); return actions[count - 1]; }
};
void click(View& v, Element id) { lv_obj_send_event(v.element(id), LV_EVENT_CLICKED, nullptr); }
std::string text(View& v, Element id) { return lv_label_get_text(v.element(id)); }
std::size_t widgets(lv_obj_t* o) {
    std::size_t n = 1;
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(o); ++i)
        n += widgets(lv_obj_get_child(o, static_cast<int32_t>(i)));
    return n;
}
void bounds(lv_obj_t* root, lv_obj_t* o) {
    if (!lv_obj_is_visible(o)) return;
    lv_area_t a, b;
    lv_obj_get_coords(root, &a); lv_obj_get_coords(o, &b);
    CHECK(b.x1 >= a.x1 && b.y1 >= a.y1 && b.x2 <= a.x2 && b.y2 <= a.y2);
    CHECK((lv_color_to_u32(lv_obj_get_style_text_color(o, LV_PART_MAIN)) & 0xffffffu) == 0xe5edf7);
    for (std::uint32_t i = 0; i < lv_obj_get_child_count(o); ++i)
        bounds(root, lv_obj_get_child(o, static_cast<int32_t>(i)));
}
const std::uint16_t* pixels(View& v) {
    auto* canvas = v.element(Element::Canvas);
    const auto* image = lv_canvas_get_image(canvas);
    CHECK(image->header.w == plot_width && image->header.h == plot_height);
    CHECK(image->header.stride == plot_width * 2);
    return static_cast<const std::uint16_t*>(lv_canvas_get_buf(canvas));
}
void navigation(lv_obj_t* screen) {
    Queue q;
    View v(screen, {Queue::enqueue, &q});
    const auto count = widgets(v.root());
    CHECK(v.tab() == Tab::Contacts && q.count == 0);
    CHECK(!lv_obj_has_flag(v.element(Element::EmptyContacts), LV_OBJ_FLAG_HIDDEN));
    click(v, Element::Previous); click(v, Element::Next);
    lv_obj_send_event(v.row(31), LV_EVENT_CLICKED, nullptr);
    CHECK(q.count == 0);
    Model m;
    m.row_count = max_rows;
    m.page_count = 2;
    for (std::size_t i = 0; i < max_rows; ++i) {
        auto& c = m.rows[i];
        c.name = "Network";
        c.key = std::string("key-") + std::to_string(i);
        c.auth = "WPA2";
        c.source = "Internal Wi-Fi";
        c.type = "Wi-Fi AP";
        c.rssi_dbm = -42;
        c.channel = 6;
        c.sightings = 99;
        c.location = {40, -74, true};
    }
    v.update(m);
    m.rows[0].name = "mutated";
    CHECK(std::string(lv_label_get_text(lv_obj_get_child(v.row(0), 0))) == "Network");
    CHECK(std::string(lv_label_get_text(lv_obj_get_child(v.row(0), 1))) == "key-0");
    CHECK(std::string(lv_label_get_text(lv_obj_get_child(v.row(0), 2))).find("-42 dBm  ch 6") != std::string::npos);
    click(v, Element::Next);
    CHECK(q.last().kind == Kind::SelectPage && q.last().page == 1);
    lv_obj_send_event(v.row(0), LV_EVENT_CLICKED, nullptr);
    CHECK(v.tab() == Tab::Details && q.last().kind == Kind::SelectContact);
    CHECK(q.last().row == 0 && std::string(q.last().key.c_str()) == "key-0");
    CHECK(text(v, Element::Detail).find("WPA2") != std::string::npos);
    CHECK(text(v, Element::Detail).find("GNSS 40.000000, -74.000000") != std::string::npos);
    click(v, Element::ContactsTab);
    CHECK(v.tab() == Tab::Contacts && q.last().kind == Kind::TabChanged);
    lv_obj_scroll_to_view(v.row(31), LV_ANIM_OFF);
    lv_obj_update_layout(v.root());
    CHECK(lv_obj_is_visible(v.row(31)));
    lv_obj_send_event(v.row(31), LV_EVENT_CLICKED, nullptr);
    CHECK(q.last().row == 31 && std::string(q.last().key.c_str()) == "key-31");
    click(v, Element::ContactsTab);
    m.page_index = 1;
    v.update(m);
    lv_obj_update_layout(v.root());
    CHECK(lv_obj_get_scroll_y(lv_obj_get_parent(v.row(0))) == 0);
    const auto before = q.count;
    click(v, Element::Next); CHECK(q.count == before);
    click(v, Element::Previous); CHECK(q.last().page == 0);
    for (auto tab : {Tab::Contacts, Tab::Details, Tab::Channels, Tab::Track}) {
        v.show(tab);
        lv_obj_update_layout(v.root());
        bounds(v.root(), v.root());
    }
    for (const auto id : {Element::ContactsTab, Element::ChannelsTab, Element::TrackTab,
                          Element::Previous, Element::Next, Element::Back, Element::Home})
        CHECK(lv_obj_get_height(v.element(id)) >= 44);
    CHECK(lv_obj_get_height(v.row(0)) >= 44);
    CHECK(lv_image_get_scale(v.element(Element::Canvas)) == 512);
    CHECK(77 + 2 * plot_width < 410 && 100 + 18 + 2 * plot_height < 396);
    click(v, Element::Back); CHECK(q.last().kind == Kind::BackToDashboard);
    click(v, Element::Home); CHECK(q.last().kind == Kind::Home);
    CHECK(widgets(v.root()) == count);
    CHECK(!v.row(max_rows) && !v.channel_bar(max_channels) && !v.element(Element::Count));
}
void channel_and_route(lv_obj_t* screen) {
    View v(screen);
    Model m;
    m.channel_count = 3;
    m.channels[0] = {Text<20>{"ch 1"}, 0};
    m.channels[1] = {Text<20>{"ch 6"}, 2};
    m.channels[2] = {Text<20>{"ch 11"}, 4};
    v.update(m);
    CHECK(lv_bar_get_value(v.channel_bar(0)) == 0);
    CHECK(lv_bar_get_value(v.channel_bar(1)) == 50);
    CHECK(lv_bar_get_value(v.channel_bar(2)) == 100);
    CHECK(text(v, Element::ChannelNote) == "Observed AP counts - not RF spectrum");
    v.show(Tab::Channels);
    lv_obj_update_layout(v.root());
    bounds(v.root(), v.root());
    CHECK(text(v, Element::TrackBounds) == "No valid GNSS points");
    m.route_count = 2;
    m.route[0] = {10, 20, true};
    m.route[1] = {11, 21, true};
    const auto* buffer = pixels(v);
    v.update(m);
    CHECK(pixels(v) == buffer);
    CHECK(buffer[111 * plot_width] == View::track_color);
    CHECK(buffer[127] == View::latest_color);
    CHECK(buffer[56 * plot_width + 63] == View::track_color);
    CHECK(text(v, Element::TrackBounds).find("10.00000") != std::string::npos);
    m.route_count = 3;
    m.route[2] = m.route[1];
    m.route[1] = {};
    v.update(m);
    CHECK(buffer[56 * plot_width + 63] != View::track_color); // gap not joined
    m.route_count = 2;
    m.route[0] = {-1, 179, true};
    m.route[1] = {1, -179, true};
    v.update(m);
    CHECK(buffer[56 * plot_width + 63] != View::track_color); // dateline not joined
    m.route_count = 1;
    m.route[0] = {1, 2, true};
    v.update(m);
    CHECK(buffer[56 * plot_width + 64] == View::latest_color);
    m.route[0].latitude = std::numeric_limits<double>::quiet_NaN();
    v.update(m);
    CHECK(text(v, Element::TrackBounds) == "No valid GNSS points");
    for (int i = 0; i < plot_width * plot_height; ++i)
        CHECK(buffer[i] != View::track_color && buffer[i] != View::latest_color);
    m.route[0] = {91, 180, true};
    v.update(m);
    CHECK(text(v, Element::TrackBounds) == "No valid GNSS points");
    m.route_count = max_points + 1;
    m.channel_count = max_channels + 1;
    m.row_count = max_rows + 1;
    m.page_count = 0; m.page_index = 65535;
    const auto count = widgets(v.root());
    for (int i = 0; i < 100; ++i) v.update(m);
    CHECK(widgets(v.root()) == count);
    CHECK(text(v, Element::PageLabel) == "Page 1 / 1");
    CHECK(std::string(Text<48>{std::string(1000, 'X')}.c_str()).size() == 47);
}
void lifetime(lv_obj_t* screen) {
    {
        auto* parent = lv_obj_create(screen);
        View v(parent);
        lv_obj_delete(parent);
        CHECK(!v.root() && !v.row(0) && !v.channel_bar(0));
        v.update({}); v.show(Tab::Track);
    }
    {
        Queue q;
        View v(screen, {Queue::enqueue, &q});
        lv_obj_add_flag(v.root(), LV_OBJ_FLAG_HIDDEN);
        click(v, Element::Home);
        CHECK(q.count == 0);
    }
    {
        auto* parent = lv_obj_create(screen);
        lv_obj_set_size(parent, 410, 502);
        lv_obj_set_style_pad_all(parent, 0, 0);
        View v(parent, {[](void* context, const Action&) {
            lv_obj_delete(static_cast<lv_obj_t*>(context));
        }, parent});
        click(v, Element::Home);
        CHECK(!v.root());
    }
    for (const auto kind : {Kind::Home, Kind::BackToDashboard, Kind::SelectContact, Kind::SelectPage, Kind::TabChanged}) {
        std::unique_ptr<View> v;
        v = std::make_unique<View>(screen, Actions{[](void* context, const Action&) {
            static_cast<std::unique_ptr<View>*>(context)->reset();
        }, &v});
        Model m;
        m.row_count = 1; m.page_count = 2; m.rows[0].key = "key";
        v->update(m);
        if (kind == Kind::SelectContact) lv_obj_send_event(v->row(0), LV_EVENT_CLICKED, nullptr);
        else if (kind == Kind::SelectPage) click(*v, Element::Next);
        else if (kind == Kind::TabChanged) click(*v, Element::TrackTab);
        else if (kind == Kind::BackToDashboard) click(*v, Element::Back);
        else click(*v, Element::Home);
        CHECK(!v);
    }
}
}
int main() {
    lv_init();
    auto* display = lv_display_create(410, 502);
    CHECK(display);
    auto* screen = lv_screen_active();
    navigation(screen);
    channel_and_route(screen);
    lifetime(screen);
    CHECK(lv_obj_get_child_count(screen) == 0);
    lv_display_delete(display);
    lv_deinit();
    std::cout << "Contacts/details/pages, AP bars, GNSS pixels, dark layout and lifetime passed; Model="
              << sizeof(Model) << " View=" << sizeof(View) << " bytes excluding widgets\n";
}
