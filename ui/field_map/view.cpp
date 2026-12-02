// SPDX-License-Identifier: GPL-3.0-only
#include "field_map/view.hpp"
#include "field_ui/font.hpp"
#include <cstdio>
#include <cstring>

namespace field_map {
namespace {
void place(lv_obj_t* o, int x, int y, int w, int h) {
    lv_obj_set_pos(o,x,y); lv_obj_set_size(o,w,h);
    lv_obj_set_style_pad_all(o,0,0); lv_obj_set_style_border_width(o,0,0);
    lv_obj_set_style_radius(o,0,0); lv_obj_set_style_shadow_width(o,0,0);
    lv_obj_set_style_text_color(o,lv_color_hex(0xe5edf7),0);
    lv_obj_remove_flag(o,LV_OBJ_FLAG_SCROLLABLE);
}
lv_obj_t* label(lv_obj_t* p, const char* text, int x,int y,int w,int h) {
    auto* o=lv_label_create(p); place(o,x,y,w,h);
    lv_label_set_long_mode(o,LV_LABEL_LONG_DOT); lv_label_set_text(o,text); return o;
}
}
void View::text_size(unsigned percent) {
    if(!root_)return;
    lv_obj_set_style_text_font(root_,field_ui::public_font(percent),0);
    for(auto id:{Element::Back,Element::Home,Element::ZoomIn,Element::ZoomOut,Element::Follow,Element::Layers})
        lv_obj_center(lv_obj_get_child(element(id),0));
    for(auto* marker:markers_)lv_obj_center(lv_obj_get_child(marker,0));
}
View::View(lv_obj_t* parent, Actions actions) : actions_(actions) {
    root_=lv_obj_create(parent); place(root_,0,0,410,502);
    lv_obj_remove_flag(root_,LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_set_style_bg_color(root_,lv_color_hex(0x080d16),0);
    lv_obj_add_event_cb(root_,event,LV_EVENT_DELETE,this);
    auto set=[&](Element id,lv_obj_t* o) { elements_[static_cast<std::size_t>(id)]=o; return o; };
    auto button=[&](Element id,const char* text,int x,int y,int w) {
        auto* o=set(id,lv_button_create(root_)); place(o,x,y,w,48);
        lv_obj_set_style_bg_color(o,lv_color_hex(0x183343),0);
        auto* caption=label(o,text,0,0,w-4,LV_SIZE_CONTENT); lv_obj_center(caption);
        lv_label_set_long_mode(caption,LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(caption,LV_TEXT_ALIGN_CENTER,0);
        lv_obj_add_event_cb(o,event,LV_EVENT_CLICKED,this);
    };
    button(Element::Back,"Back",4,2,92); button(Element::Home,"Home",314,2,92);
    label(root_,"SD MAP",102,15,206,LV_SIZE_CONTENT);
    auto* canvas=set(Element::Canvas,lv_canvas_create(root_));
    lv_obj_remove_flag(canvas,LV_OBJ_FLAG_GESTURE_BUBBLE);
    place(canvas,0,54,width,height);
    pixels_=static_cast<std::uint16_t*>(lv_malloc(width*height*sizeof(std::uint16_t)));
    if (pixels_) {
        std::fill_n(pixels_,width*height,0x1082);
        lv_canvas_set_buffer(canvas,pixels_,width,height,LV_COLOR_FORMAT_RGB565);
    }
    lv_obj_add_flag(canvas,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(canvas,event,LV_EVENT_PRESSING,this);
    for(auto& marker:markers_) {
        marker=lv_button_create(root_); place(marker,0,54,44,44);
        lv_obj_set_style_bg_color(marker,lv_color_hex(0x124e55),0);
        auto* caption=label(marker,"",0,0,42,LV_SIZE_CONTENT); lv_obj_center(caption);
        lv_obj_add_event_cb(marker,event,LV_EVENT_CLICKED,this);
        lv_obj_add_flag(marker,LV_OBJ_FLAG_HIDDEN);
    }
    set(Element::Status,label(root_,"SD tiles unavailable",6,386,398,26));
    set(Element::Attribution,label(root_,"",6,414,398,26));
    button(Element::ZoomOut,"-",4,446,64); button(Element::ZoomIn,"+",74,446,64);
    button(Element::Follow,"Follow",144,446,126); button(Element::Layers,"Layers",276,446,130);
    if(!pixels_) lv_label_set_text(element(Element::Status),"Map unavailable: PSRAM allocation failed");
}
View::~View() {
    if(root_) lv_obj_delete(root_);
    if(pixels_) lv_free(pixels_);
}
void View::update(const Frame& frame) {
    if(!root_) return;
    content_revision_=frame.content_revision;
    if(pixels_ && frame.pixels && frame.pixel_count>=width*height) {
        std::memcpy(pixels_,frame.pixels,width*height*sizeof(std::uint16_t));
        lv_obj_invalidate(element(Element::Canvas));
    } else if(pixels_) {
        std::fill_n(pixels_,width*height,0x1082); lv_obj_invalidate(element(Element::Canvas));
    }
    lv_label_set_text(element(Element::Status),pixels_ ? (frame.status?frame.status:"") : "Map unavailable: PSRAM allocation failed");
    lv_label_set_text(element(Element::Attribution),frame.attribution?frame.attribution:"");
    lv_label_set_text(lv_obj_get_child(element(Element::Follow),0),
        frame.following?(frame.location_known?"Following":"No fix"):"Follow");
    for(std::size_t i=0;i<markers_.size();++i) {
        const bool show=i<std::min(frame.cluster_count,markers_.size()) && frame.clusters[i].count &&
            std::isfinite(frame.clusters[i].pixel.x) && std::isfinite(frame.clusters[i].pixel.y) &&
            frame.clusters[i].pixel.x>=0 && frame.clusters[i].pixel.x<width &&
            frame.clusters[i].pixel.y>=0 && frame.clusters[i].pixel.y<height;
        if(!show) { lv_obj_add_flag(markers_[i],LV_OBJ_FLAG_HIDDEN); continue; }
        const auto& c=frame.clusters[i]; keys_[i]=c.first_key;
        lv_obj_set_pos(markers_[i],std::clamp(static_cast<int>(c.pixel.x)-22,0,width-44),
                       54+std::clamp(static_cast<int>(c.pixel.y)-22,0,height-44));
        char text[16]; std::snprintf(text,sizeof(text),"%u",static_cast<unsigned>(c.count));
        lv_label_set_text(lv_obj_get_child(markers_[i],0),text);
        lv_obj_remove_flag(markers_[i],LV_OBJ_FLAG_HIDDEN);
    }
}
void View::emit(Action action) {
    // The callback may synchronously destroy this view.
    const auto cb=actions_.enqueue; const auto ctx=actions_.context;
    if(cb) cb(ctx,action);
}
void View::event(lv_event_t* e) {
    auto* self=static_cast<View*>(lv_event_get_user_data(e));
    auto* target=lv_event_get_target_obj(e);
    if(lv_event_get_code(e)==LV_EVENT_DELETE) { self->root_=nullptr; self->elements_.fill(nullptr); self->markers_.fill(nullptr); return; }
    if(!self->root_ || !lv_obj_is_visible(target) || lv_obj_has_state(target,LV_STATE_DISABLED)) return;
    if(lv_event_get_code(e)==LV_EVENT_PRESSING) {
        auto* input=lv_indev_active(); if(!input) return;
        lv_point_t delta; lv_indev_get_vect(input,&delta);
        if(delta.x || delta.y) self->emit({Kind::Pan,delta.x,delta.y,0});
        return;
    }
    constexpr std::array<Element,6> ids{Element::Back,Element::Home,Element::ZoomIn,Element::ZoomOut,Element::Follow,Element::Layers};
    constexpr std::array<Kind,6> kinds{Kind::Back,Kind::Home,Kind::ZoomIn,Kind::ZoomOut,Kind::Follow,Kind::Layers};
    for(std::size_t i=0;i<ids.size();++i) if(target==self->element(ids[i])) { self->emit({kinds[i]}); return; }
    for(std::size_t i=0;i<self->markers_.size();++i) if(target==self->markers_[i]) {
        self->emit({Kind::Select,0,0,self->keys_[i],self->content_revision_});return;
    }
}
}
