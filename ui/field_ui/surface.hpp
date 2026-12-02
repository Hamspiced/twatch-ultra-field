// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/routes.hpp"
#include "field_ui/settings.hpp"
#include "framework/scaffold.hpp"
#include <lvgl.h>
#include <array>

namespace field_ui {
// One active public workflow. Renderers consume actual backend snapshots directly;
// this owns widgets and bindings, never a parallel observation/service model.
class Surface {
public:
    static constexpr std::size_t max_bindings=64;
    Surface(lv_obj_t*,Actions);
    ~Surface();
    Surface(const Surface&)=delete;
    Surface& operator=(const Surface&)=delete;
    void begin(Route,std::uint64_t generation,std::uint64_t privacy_revision);
    void theme(const PublicSettings&);
    void note(const char*);
    void heading(const char* text){if(header_)lv_label_set_text(header_,text);}
    void card(const char* title,const char* value);
    lv_obj_t* button(const char*,Kind,std::uint64_t id=0,bool enabled=true);
    lv_obj_t* route(const char*,Route,std::uint64_t id=0);
    lv_obj_t* command(const char*,Action,bool enabled=true);
    lv_obj_t* canvas(std::uint16_t* borrowed_pixels,unsigned width,unsigned height);
    void bar(const char*,unsigned value,unsigned maximum);
    bool editing() const{return keyboard_&&!lv_obj_has_flag(keyboard_,LV_OBJ_FLAG_HIDDEN);}
    bool needs_reload() const{return rejected_;}
    lv_obj_t* edit(const char* caption,Field,const char* value,std::size_t maximum=128);
    lv_obj_t* choice(const char* caption,Field,const char* options,unsigned selected);
    lv_obj_t* toggle(const char* caption,Field,bool checked,std::uint64_t id=0,bool enabled=true);
    void finish();
    void retag_inputs(std::uint64_t generation,std::uint64_t privacy_revision);
    void scroll_to(int y){restore_scroll_=y;if(body_)lv_obj_scroll_to_y(body_,y,LV_ANIM_OFF);}
    lv_obj_t* root() const{return root_;}
    lv_obj_t* body() const{return body_;}
    lv_obj_t* home() const{return home_;}
    lv_obj_t* back() const{return back_;}
    lv_obj_t* control(std::size_t i) const{return root_&&i<used_?bindings_[i].object:nullptr;}
    std::size_t controls() const{return used_;}
private:
    struct Binding { Surface* self=nullptr; lv_obj_t* object=nullptr; Action action; };
    static void event(lv_event_t*);
    static void root_event(lv_event_t*);
    static void keyboard_event(lv_event_t*);
    Binding* bind(lv_obj_t*,Action);
    bool send(Action);
    ui_framework::Scaffold scaffold_;
    lv_obj_t* root_=nullptr,*body_=nullptr,*header_=nullptr,*home_=nullptr,*back_=nullptr,*keyboard_=nullptr;
    Actions actions_;
    Route route_=Route::Dashboard;
    std::uint64_t generation_=0,privacy_revision_=0;
    std::array<Binding,max_bindings> bindings_{};
    std::size_t used_=0;
    int y_=0;
    int body_top_=36,body_height_=410;
    const lv_font_t* font_=nullptr;
    std::uint32_t panel_=0x183343;
    bool rejected_=false;
    int restore_scroll_=0;
};
}
