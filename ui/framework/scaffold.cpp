// SPDX-License-Identifier: GPL-3.0-only
#include "framework/scaffold.hpp"
#include <initializer_list>

namespace ui_framework {
namespace {
void place(lv_obj_t* object,int x,int y,int width,int height){
    lv_obj_set_pos(object,x,y);lv_obj_set_size(object,width,height);
    lv_obj_set_style_pad_all(object,0,0);lv_obj_set_style_border_width(object,0,0);
    lv_obj_set_style_radius(object,0,0);lv_obj_set_style_shadow_width(object,0,0);
    lv_obj_remove_flag(object,LV_OBJ_FLAG_SCROLLABLE);
}
}
Scaffold::Scaffold(lv_obj_t* parent,NavigationActions actions):actions_(actions){
    root_=lv_obj_create(parent);place(root_,0,0,410,502);
    lv_obj_add_event_cb(root_,event,LV_EVENT_DELETE,this);
    header_=lv_label_create(root_);place(header_,10,6,390,24);
    body_=lv_obj_create(root_);place(body_,0,36,410,410);
    lv_obj_add_flag(body_,LV_OBJ_FLAG_SCROLLABLE);lv_obj_set_scroll_dir(body_,LV_DIR_VER);
    auto navigation=[&](const char* text,int x){
        auto* button=lv_button_create(root_);place(button,x,450,194,48);
        auto* label=lv_label_create(button);place(label,0,0,190,LV_SIZE_CONTENT);
        lv_label_set_text(label,text);lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_CENTER,0);lv_obj_center(label);
        lv_obj_add_event_cb(button,event,LV_EVENT_CLICKED,this);return button;
    };
    back_=navigation("Back",6);home_=navigation("Home",210);
    theme(LV_FONT_DEFAULT,{});
}
void Scaffold::clear(){if(root_)lv_obj_delete(root_);}
void Scaffold::theme(const lv_font_t* font,Colors colors,bool editing){
    if(!root_)return;
    lv_obj_set_style_text_font(root_,font,0);
    lv_obj_set_style_text_color(root_,lv_color_hex(colors.ink),0);
    lv_obj_set_style_bg_color(root_,lv_color_hex(colors.background),0);
    lv_obj_set_style_bg_color(body_,lv_color_hex(colors.background),0);
    lv_obj_set_style_text_color(header_,lv_color_hex(colors.accent),0);
    const int line=lv_font_get_line_height(font);body_top_=line+18;
    lv_obj_set_height(header_,line+6);lv_obj_set_y(body_,body_top_);
    lv_obj_set_height(body_,editing?254-body_top_:body_height());
    for(auto* button:{back_,home_}){
        lv_obj_set_style_bg_color(button,lv_color_hex(colors.panel),0);
        auto* text=lv_obj_get_child(button,0);lv_obj_set_height(text,LV_SIZE_CONTENT);lv_obj_center(text);
    }
}
void Scaffold::event(lv_event_t* event){
    auto& self=*static_cast<Scaffold*>(lv_event_get_user_data(event));
    auto* target=lv_event_get_target_obj(event);
    if(lv_event_get_code(event)==LV_EVENT_DELETE&&target==self.root_){
        self.root_=self.body_=self.header_=self.home_=self.back_=nullptr;return;
    }
    if(!self.root_||!lv_obj_is_visible(target)||lv_obj_has_state(target,LV_STATE_DISABLED))return;
    if(lv_event_get_code(event)!=LV_EVENT_CLICKED||!self.actions_.invoke)return;
    const auto callback=self.actions_;
    callback.invoke(callback.context,target==self.home_?NavigationAction::Home:NavigationAction::Back);
}
}
