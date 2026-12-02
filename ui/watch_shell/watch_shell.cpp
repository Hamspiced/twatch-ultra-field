// SPDX-License-Identifier: GPL-3.0-only
#include "watch_shell.hpp"

namespace watch_shell {
namespace {
constexpr auto foreground = 0xe5edf7;
constexpr auto accent = 0x37eccb;

void base(lv_obj_t* object, int x, int y, int width, int height) {
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_pad_all(object, 0, 0);
    lv_obj_set_style_border_width(object, 0, 0);
    lv_obj_set_style_radius(object, 0, 0);
    lv_obj_remove_flag(object, LV_OBJ_FLAG_SCROLLABLE);
}

lv_obj_t* panel(lv_obj_t* parent) {
    auto* object = lv_obj_create(parent);
    base(object, 0, 0, Shell::width, 430);
    lv_obj_set_style_bg_opa(object, LV_OPA_TRANSP, 0);
    lv_obj_set_style_text_color(object, lv_color_hex(foreground), 0);
    return object;
}

lv_obj_t* label(lv_obj_t* parent, const char* text, int y, int height,
                const lv_font_t* font = &lv_font_montserrat_14) {
    auto* object = lv_label_create(parent);
    base(object, 20, y, 370, height);
    lv_obj_set_style_text_align(object, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(object, font, 0);
    lv_label_set_long_mode(object, LV_LABEL_LONG_DOT);
    lv_label_set_text(object, text);
    return object;
}

lv_obj_t* button(lv_obj_t* parent, const char* text, int y, int height) {
    auto* object = lv_button_create(parent);
    base(object, 20, y, 370, height);
    lv_obj_set_style_radius(object, 14, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x183343), 0);
    lv_obj_set_style_shadow_width(object, 0, 0);
    lv_obj_set_style_bg_color(object, lv_color_hex(0x171e26), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(object, lv_color_hex(0x79818c), LV_STATE_DISABLED);
    auto* caption = lv_label_create(object);
    lv_obj_remove_flag(caption, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_width(caption, 346);
    lv_label_set_long_mode(caption, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(caption, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(caption, text);
    lv_obj_center(caption);
    return object;
}

void availability(lv_obj_t* button, bool available, const char* ready, const char* absent) {
    if (available) lv_obj_remove_state(button, LV_STATE_DISABLED);
    else lv_obj_add_state(button, LV_STATE_DISABLED);
    lv_label_set_text(lv_obj_get_child(button, 0), available ? ready : absent);
}
}

Shell::Shell(lv_obj_t* parent, Actions actions) : actions_(actions) {
    root_ = lv_obj_create(parent);
    base(root_, 0, 0, width, height);
    lv_obj_set_style_bg_color(root_, lv_color_hex(0x080d16), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(foreground), 0);
    lv_obj_add_event_cb(root_, event, LV_EVENT_DELETE, this);
    home_page_ = panel(root_);
    launcher_page_ = panel(root_);
    auto put = [this](Element id, lv_obj_t* object) {
        elements_[static_cast<std::size_t>(id)] = object;
        return object;
    };
    put(Element::Battery, label(home_page_, "", 24, 24));
    auto* charging=put(Element::Charging,label(home_page_,"",24,24));
    lv_obj_set_pos(charging,4,24);lv_obj_set_width(charging,12);
    lv_obj_set_style_text_color(charging,lv_color_hex(accent),0);
    put(Element::Power, label(home_page_, "", 54, 36));
    auto* time = put(Element::Time, label(home_page_, "", 98, 66, &lv_font_montserrat_48));
    lv_obj_set_style_text_color(time, lv_color_hex(accent), 0);
    put(Element::Date, label(home_page_, "", 184, 44, &lv_font_montserrat_28));
    put(Element::Sync, label(home_page_, "", 246, 46));
    put(Element::Activity, label(home_page_, "", 306, 38));
    put(Element::Launcher, button(home_page_, "Tools", 368, 56));
    label(launcher_page_, "Tools", 56, 40, &lv_font_montserrat_28);
    label(launcher_page_, "Opening a tool does not start scanning", 112, 36);
    put(Element::Wardrive, button(launcher_page_, "", 174, 68));
    put(Element::Spectrum, button(launcher_page_, "", 264, 68));
    label(launcher_page_, "Tools yield to watch functions", 366, 36);
    put(Element::Home, button(root_, "Home", 444, 48));
    put(Element::Timepieces, button(root_, "Time", 444, 48));
    lv_obj_set_width(element(Element::Home), 175);
    lv_obj_set_pos(element(Element::Timepieces), 215, 444);
    lv_obj_set_width(element(Element::Timepieces), 175);
    for (auto id : {Element::Home, Element::Timepieces})
        lv_obj_set_width(lv_obj_get_child(element(id), 0), 153);
    for (auto id : {Element::Launcher, Element::Wardrive, Element::Spectrum, Element::Home,
                    Element::Timepieces})
        lv_obj_add_event_cb(element(id), event, LV_EVENT_CLICKED, this);
    lv_obj_update_layout(root_);
    render();
    set_page(Page::Home);
}

Shell::~Shell() {
    if (root_) lv_obj_delete(root_);
}

lv_obj_t* Shell::element(Element id) const {
    const auto index = static_cast<std::size_t>(id);
    return root_ && index < elements_.size() ? elements_[index] : nullptr;
}

void Shell::update(const ViewModel& model) {
    model_ = model;
    if (root_) render();
}

void Shell::render() {
    lv_label_set_text(element(Element::Time), model_.time.c_str());
    lv_label_set_text(element(Element::Date), model_.date.c_str());
    lv_label_set_text(element(Element::Battery), model_.battery.c_str());
    if(model_.charging){
        lv_label_set_text(element(Element::Charging),(lv_tick_get()/500)%2?"+":" ");
        lv_obj_remove_flag(element(Element::Charging),LV_OBJ_FLAG_HIDDEN);
    }else lv_obj_add_flag(element(Element::Charging),LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(element(Element::Power),model_.power.c_str());
    if(model_.power.c_str()[0])lv_obj_remove_flag(element(Element::Power),LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(element(Element::Power),LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text(element(Element::Sync), model_.sync.c_str());
    lv_label_set_text(element(Element::Activity), model_.activity.c_str());
    if (model_.activity.c_str()[0]) lv_obj_remove_flag(element(Element::Activity), LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(element(Element::Activity), LV_OBJ_FLAG_HIDDEN);
    availability(element(Element::Wardrive), model_.wardrive_available,
                 "Wardrive", "Wardrive - unavailable");
    availability(element(Element::Spectrum), model_.spectrum_available,
                 "Spectrum", "Spectrum - unavailable");
}

void Shell::set_page(Page page) {
    if (!root_) return;
    page_ = page;
    auto* visible = page == Page::Home ? home_page_ : launcher_page_;
    auto* hidden = page == Page::Home ? launcher_page_ : home_page_;
    lv_obj_add_flag(hidden, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(visible, LV_OBJ_FLAG_HIDDEN);
}

void Shell::show_home() { set_page(Page::Home); }
void Shell::show_launcher() { set_page(Page::Launcher); }

void Shell::event(lv_event_t* event) {
    auto* self = static_cast<Shell*>(lv_event_get_user_data(event));
    auto* target = lv_event_get_target_obj(event);
    if (lv_event_get_code(event) == LV_EVENT_DELETE && target == self->root_) {
        self->root_ = nullptr;
        self->home_page_ = nullptr;
        self->launcher_page_ = nullptr;
        self->elements_.fill(nullptr);
        return;
    }
    if (lv_event_get_code(event) != LV_EVENT_CLICKED || !self->root_) return;
    // Synthetic events also obey availability and visibility guards.
    if (!lv_obj_is_visible(target) || lv_obj_has_state(target, LV_STATE_DISABLED)) return;
    if (target == self->element(Element::Launcher)) {
        self->show_launcher();
        return;
    }
    Action action;
    if (target == self->element(Element::Home)) {
        self->show_home();
        action = Action::Home;
    } else if (target == self->element(Element::Timepieces)) {
        action = Action::OpenTimepieces;
    } else if (target == self->element(Element::Wardrive) && self->model_.wardrive_available) {
        action = Action::OpenWardrive;
    } else if (target == self->element(Element::Spectrum) && self->model_.spectrum_available) {
        action = Action::OpenSpectrum;
    } else return;
    // The callback may delete this shell or its parent; do not access either afterward.
    const auto callback = self->actions_;
    if (callback.enqueue) callback.enqueue(callback.context, action);
}
}
