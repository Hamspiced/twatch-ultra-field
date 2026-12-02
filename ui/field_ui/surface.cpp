// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/surface.hpp"
#include "field_ui/font.hpp"
#include <algorithm>

namespace field_ui {
namespace {
void style(lv_obj_t* o,int x,int y,int w,int h) {
    lv_obj_set_pos(o,x,y);lv_obj_set_size(o,w,h);
    lv_obj_set_style_pad_all(o,0,0);lv_obj_set_style_border_width(o,0,0);
    lv_obj_set_style_radius(o,0,0);lv_obj_set_style_shadow_width(o,0,0);
    lv_obj_set_style_text_color(o,lv_color_hex(0xe5edf7),0);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE);
}
lv_obj_t* caption(lv_obj_t* p,const char* s,int x,int y,int w,int h) {
    auto* o=lv_label_create(p);style(o,x,y,w,h);lv_label_set_long_mode(o,LV_LABEL_LONG_DOT);
    lv_label_set_text(o,s?s:"");return o;
}
}
bool Surface::send(Action action) {
    if(rejected_&&action.kind!=Kind::EditText&&action.kind!=Kind::EditChoice&&
       action.kind!=Kind::Toggle&&action.kind!=Kind::Navigate&&action.kind!=Kind::Home&&action.kind!=Kind::Back) {
        lv_label_set_text(header_,"Close keyboard to reload before saving");return false;
    }
    const auto cb=actions_.enqueue;const auto ctx=actions_.context;
    auto* root=root_;auto* header=header_;
    const bool accepted=cb&&cb(ctx,action);
    if(!accepted&&lv_obj_is_valid(root)) {
        rejected_=true;
        if(lv_obj_is_valid(header))lv_label_set_text(header,"Queue full - close keyboard to retry");
    }
    return accepted;
}
Surface::Surface(lv_obj_t* parent,Actions actions)
    :scaffold_(parent,{this,[](void* context,ui_framework::NavigationAction kind){
        auto& self=*static_cast<Surface*>(context);Action action;
        action.kind=kind==ui_framework::NavigationAction::Home?Kind::Home:Kind::Back;
        action.route=self.route_;action.generation=self.generation_;action.privacy_revision=self.privacy_revision_;
        self.send(action);
    }}),actions_(actions) {
    font_=public_font(100);
    root_=scaffold_.root();body_=scaffold_.body();header_=scaffold_.header();
    back_=scaffold_.back();home_=scaffold_.home();scaffold_.theme(font_,{});
    lv_obj_add_event_cb(root_,root_event,LV_EVENT_DELETE,this);
}
Surface::~Surface(){scaffold_.clear();}
void Surface::theme(const PublicSettings& settings) {
    font_=public_font(settings.text_percent);
    const auto index=std::min<std::size_t>(static_cast<unsigned>(settings.theme),theme_accents.size()-1);
    const auto accent=theme_accents[index];
    std::uint32_t background=0x080d16;
    panel_=((accent&0xf8f8f8)>>3);
    if(settings.theme==Theme::Wigle||settings.theme==Theme::Wighoul){background=0x0d0d0d;panel_=0x262626;}
    if(settings.theme==Theme::Bbs){background=0;panel_=0x12123a;}
    if(settings.theme==Theme::Pro){background=0x08080c;panel_=0x1a1a24;}
    if(settings.theme==Theme::Clarity){background=0;panel_=0x202020;}
    scaffold_.theme(font_,{background,panel_,accent},editing());
    body_top_=scaffold_.body_top();body_height_=scaffold_.body_height();
}
void Surface::begin(Route route,std::uint64_t generation,std::uint64_t revision) {
    if(!root_)return;
    restore_scroll_=route==route_?lv_obj_get_scroll_y(body_):0;
    if(keyboard_){lv_obj_delete(keyboard_);keyboard_=nullptr;}
    lv_obj_set_height(body_,body_height_);
    lv_obj_clean(body_);used_=0;y_=0;rejected_=false;
    route_=route;generation_=generation;privacy_revision_=revision;
    lv_label_set_text(header_,title(route));
}
Surface::Binding* Surface::bind(lv_obj_t* object,Action action) {
    if(used_==bindings_.size()) {lv_obj_add_state(object,LV_STATE_DISABLED);return nullptr;}
    action.route=route_;action.generation=generation_;action.privacy_revision=privacy_revision_;
    auto& b=bindings_[used_++];b={this,object,action};
    lv_obj_add_event_cb(object,event,LV_EVENT_ALL,&b);
    return &b;
}
void Surface::note(const char* text) {
    if(!root_)return;
    auto* o=caption(body_,text,10,y_,390,42);
    lv_label_set_long_mode(o,LV_LABEL_LONG_WRAP);lv_obj_set_height(o,LV_SIZE_CONTENT);
    lv_obj_update_layout(o);y_+=std::max(24,static_cast<int>(lv_obj_get_height(o)))+8;
}
void Surface::card(const char* title,const char* value){
    auto* panel=lv_obj_create(body_);style(panel,10,y_,386,80);
    lv_obj_set_style_bg_color(panel,lv_color_hex(panel_),0);
    auto* name=caption(panel,title,10,8,366,LV_SIZE_CONTENT);
    lv_label_set_long_mode(name,LV_LABEL_LONG_WRAP);lv_obj_update_layout(name);
    const int top=static_cast<int>(lv_obj_get_height(name))+14;
    auto* detail=caption(panel,value,10,top,366,LV_SIZE_CONTENT);
    lv_label_set_long_mode(detail,LV_LABEL_LONG_WRAP);lv_obj_update_layout(detail);
    const int height=top+static_cast<int>(lv_obj_get_height(detail))+10;
    lv_obj_set_height(panel,std::max(height,72));y_+=std::max(height,72)+8;
}
lv_obj_t* Surface::button(const char* text,Kind kind,std::uint64_t id,bool enabled) {
    auto* o=lv_button_create(body_);style(o,10,y_,386,48);
    lv_obj_set_style_bg_color(o,lv_color_hex(panel_),0);
    auto* label=caption(o,text,8,8,370,LV_SIZE_CONTENT);
    lv_label_set_long_mode(label,LV_LABEL_LONG_WRAP);lv_obj_update_layout(label);
    const int height=std::max(48,static_cast<int>(lv_obj_get_height(label))+16);
    lv_obj_set_height(o,height);y_+=height+6;
    lv_obj_set_style_text_align(label,LV_TEXT_ALIGN_LEFT,0);
    Action action;action.kind=kind;action.id=id;bind(o,action);
    if(!enabled||!actions_.enqueue)lv_obj_add_state(o,LV_STATE_DISABLED);
    return o;
}
lv_obj_t* Surface::route(const char* text,Route route,std::uint64_t id) {
    const auto before=used_;
    auto* o=button(text,Kind::Navigate,id);
    if(used_>before)bindings_[used_-1].action.value=static_cast<int>(route);
    return o;
}
lv_obj_t* Surface::command(const char* text,Action action,bool enabled) {
    const auto before=used_;
    auto* o=button(text,action.kind,action.id,enabled);
    if(used_>before) {
        action.route=route_;action.generation=generation_;action.privacy_revision=privacy_revision_;
        bindings_[used_-1].action=action;
    }
    return o;
}
lv_obj_t* Surface::canvas(std::uint16_t* pixels,unsigned width,unsigned height) {
    if(!pixels||!width||!height||width>390||height>390)return nullptr;
    auto* o=lv_canvas_create(body_);style(o,(410-width)/2,y_,width,height);y_+=height+8;
    lv_canvas_set_buffer(o,pixels,width,height,LV_COLOR_FORMAT_RGB565);return o;
}
void Surface::bar(const char* text,unsigned value,unsigned maximum) {
    note(text);
    auto* bar=lv_bar_create(body_);style(bar,10,y_,386,20);y_+=30;
    lv_bar_set_range(bar,0,100);lv_bar_set_value(bar,maximum?static_cast<int>(std::uint64_t(value)*100/maximum):0,LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar,lv_color_hex(0x37eccb),LV_PART_INDICATOR);
}
lv_obj_t* Surface::edit(const char* name,Field field,const char* value,std::size_t maximum) {
    note(name);
    const int height=std::max(48,static_cast<int>(lv_font_get_line_height(font_))+22);
    auto* o=lv_textarea_create(body_);style(o,10,y_,386,height);y_+=height+8;
    lv_obj_set_style_bg_color(o,lv_color_hex(0x183343),0);
    lv_textarea_set_one_line(o,true);lv_textarea_set_max_length(o,std::min<std::size_t>(maximum,192));
    lv_obj_set_height(o,height);
    lv_obj_set_style_pad_left(o,8,0);lv_obj_set_style_pad_right(o,8,0);
    lv_obj_set_style_pad_top(o,12,0);lv_obj_set_style_pad_bottom(o,8,0);
    lv_textarea_set_text(o,value?value:"");
    Action action;action.kind=Kind::EditText;action.field=field;bind(o,action);
    if(!actions_.enqueue)lv_obj_add_state(o,LV_STATE_DISABLED);
    return o;
}
lv_obj_t* Surface::choice(const char* name,Field field,const char* options,unsigned selected) {
    note(name);
    const int height=std::max(48,static_cast<int>(lv_font_get_line_height(font_))+18);
    auto* o=lv_dropdown_create(body_);style(o,10,y_,386,height);y_+=height+8;
    lv_obj_set_style_text_font(o,font_,0);
    lv_obj_set_style_pad_left(o,8,0);lv_obj_set_style_pad_right(o,8,0);
    lv_obj_set_style_bg_color(o,lv_color_hex(panel_),0);
    lv_dropdown_set_options(o,options);lv_dropdown_set_selected(o,selected);
    if(auto* list=lv_dropdown_get_list(o)){
        lv_obj_set_style_text_font(list,font_,LV_PART_MAIN);
        lv_obj_set_style_max_height(list,330,0);
        lv_obj_set_style_text_line_space(list,std::max(0,44-static_cast<int>(lv_font_get_line_height(font_))),0);
        lv_obj_set_style_bg_color(list,lv_color_hex(0x122536),0);
        lv_obj_set_style_text_color(list,lv_color_hex(0xe5edf7),LV_PART_MAIN);
        lv_obj_set_style_bg_color(list,lv_color_hex(0x275369),LV_PART_SELECTED);
        lv_obj_set_style_text_color(list,lv_color_white(),LV_PART_SELECTED);
    }
    Action action;action.kind=Kind::EditChoice;action.field=field;bind(o,action);
    if(!actions_.enqueue)lv_obj_add_state(o,LV_STATE_DISABLED);
    return o;
}
lv_obj_t* Surface::toggle(const char* text,Field field,bool checked,std::uint64_t id,bool enabled) {
    const auto before=used_;
    auto* o=button(text,Kind::Toggle,id,enabled);lv_obj_add_flag(o,LV_OBJ_FLAG_CHECKABLE);
    if(checked)lv_obj_add_state(o,LV_STATE_CHECKED);
    if(used_>before)bindings_[used_-1].action.field=field;
    return o;
}
void Surface::finish() {if(root_) {lv_obj_update_layout(root_);lv_obj_scroll_to_y(body_,restore_scroll_,LV_ANIM_OFF);}}
void Surface::retag_inputs(std::uint64_t generation,std::uint64_t revision){
    if(revision!=privacy_revision_)return;
    for(std::size_t i=0;i<used_;++i){
        auto& action=bindings_[i].action;
        if(action.kind==Kind::EditText||action.kind==Kind::EditChoice||action.kind==Kind::Toggle)
            action.generation=generation;
    }
    generation_=generation;
}
void Surface::root_event(lv_event_t* e) {
    auto* self=static_cast<Surface*>(lv_event_get_user_data(e));
    self->root_=nullptr;self->body_=nullptr;self->keyboard_=nullptr;
}
void Surface::keyboard_event(lv_event_t* e) {
    auto* self=static_cast<Surface*>(lv_event_get_user_data(e));
    const auto code=lv_event_get_code(e);
    if(code!=LV_EVENT_READY && code!=LV_EVENT_CANCEL)return;
    lv_obj_add_flag(self->keyboard_,LV_OBJ_FLAG_HIDDEN);
    lv_keyboard_set_textarea(self->keyboard_,nullptr);
    lv_obj_set_height(self->body_,self->body_height_);
}
void Surface::event(lv_event_t* e) {
    if(lv_event_get_code(e)==LV_EVENT_DELETE)return;
    auto* object=lv_event_get_target_obj(e);
    auto* binding=static_cast<Binding*>(lv_event_get_user_data(e));
    auto* self=binding->self;auto action=binding->action;
    const auto code=lv_event_get_code(e);
    if(!self->root_ || !lv_obj_is_visible(object)||lv_obj_has_state(object,LV_STATE_DISABLED))return;
    if(action.kind==Kind::EditText && code==LV_EVENT_CLICKED) {
        if(!self->keyboard_) {
            self->keyboard_=lv_keyboard_create(self->root_);style(self->keyboard_,0,254,410,192);
            lv_obj_set_style_text_font(self->keyboard_,self->font_,LV_PART_ITEMS);
            lv_obj_set_style_pad_row(self->keyboard_,4,0);
            lv_obj_add_event_cb(self->keyboard_,keyboard_event,LV_EVENT_ALL,self);
        }
        lv_obj_remove_flag(self->keyboard_,LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_height(self->body_,254-self->body_top_);
        lv_keyboard_set_textarea(self->keyboard_,object);
        lv_obj_scroll_to_view(object,LV_ANIM_OFF);return;
    }
    if(action.kind==Kind::EditText) {
        if(code!=LV_EVENT_VALUE_CHANGED)return;
        action.assign(lv_textarea_get_text(object));
    } else if(action.kind==Kind::EditChoice&&lv_obj_check_type(object,&lv_dropdown_class)) {
        if(code!=LV_EVENT_VALUE_CHANGED)return;
        action.value=lv_dropdown_get_selected(object);
    } else {
        if(code!=LV_EVENT_CLICKED)return;
        if(action.kind==Kind::Toggle)action.value=lv_obj_has_state(object,LV_STATE_CHECKED);
    }
    self->send(action);
}
}
