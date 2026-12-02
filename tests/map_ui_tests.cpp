// SPDX-License-Identifier: GPL-3.0-only
#include "field_map/view.hpp"
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace field_map;
struct Controller {
    Viewport viewport{410,330};
    Action last;
    unsigned calls=0;
    static bool enqueue(void* ctx,const Action& a) {
        auto& c=*static_cast<Controller*>(ctx); c.last=a; ++c.calls;
        switch(a.kind) {
            case Kind::ZoomIn: c.viewport.zoom(c.viewport.zoom()+1); break;
            case Kind::ZoomOut: c.viewport.zoom(c.viewport.zoom()-1); break;
            case Kind::Pan: c.viewport.pan(a.dx,a.dy); break;
            case Kind::Follow: c.viewport.follow(true); break;
            default: break;
        }
        return true;
    }
};
void bounds(lv_obj_t* o) {
    if(!lv_obj_is_visible(o)) return;
    lv_area_t a; lv_obj_get_coords(o,&a);
    CHECK(a.x1>=0 && a.y1>=0 && a.x2<410 && a.y2<502);
    for(unsigned i=0;i<lv_obj_get_child_count(o);++i) bounds(lv_obj_get_child(o,i));
}
int main() {
    lv_init(); auto* display=lv_display_create(410,502);
    {
        Controller c; View view(lv_screen_active(),{Controller::enqueue,&c});
        auto click=[&](Element e) { lv_obj_send_event(view.element(e),LV_EVENT_CLICKED,nullptr); };
        lv_obj_update_layout(view.root()); bounds(view.root());
        const auto count=lv_obj_get_child_count(view.root());
        CHECK(!lv_obj_has_flag(view.root(),LV_OBJ_FLAG_GESTURE_BUBBLE));
        CHECK(!lv_obj_has_flag(view.element(Element::Canvas),LV_OBJ_FLAG_GESTURE_BUBBLE));
        CHECK(!view.element(Element::Count));
        for(auto e:{Element::Back,Element::Home,Element::ZoomIn,Element::ZoomOut,Element::Follow,Element::Layers}) {
            CHECK(lv_obj_get_height(view.element(e))>=44);
            click(e);
        }
        CHECK(c.calls==6 && c.last.kind==Kind::Layers && c.viewport.zoom()==14);
        std::vector<std::uint16_t> pixels(410*330,0x1234);
        Frame frame; frame.pixels=pixels.data(); frame.pixel_count=pixels.size();
        frame.status="DUMMY ONLY - geographic SD tiles"; frame.attribution="Synthetic fixture - not provider data";
        frame.cluster_count=999; frame.clusters[0]={{0,0},999,2};
        for(unsigned i=0;i<100;++i) view.update(frame);
        lv_obj_update_layout(view.root()); bounds(view.root());
        CHECK(lv_obj_get_child_count(view.root())==count);
        const auto* canvas=static_cast<const std::uint16_t*>(lv_canvas_get_buf(view.element(Element::Canvas)));
        pixels[0]=0; CHECK(canvas[0]==0x1234);
        lv_obj_add_flag(view.root(),LV_OBJ_FLAG_HIDDEN); click(Element::Home); CHECK(c.calls==6);
        lv_obj_remove_flag(view.root(),LV_OBJ_FLAG_HIDDEN);
        lv_obj_delete(view.root()); CHECK(!view.root()); view.update(frame);
    }
    {
        std::unique_ptr<View> view;
        view=std::make_unique<View>(lv_screen_active(),Actions{[](void* ctx,const Action&) {
            static_cast<std::unique_ptr<View>*>(ctx)->reset(); return true;
        },&view});
        lv_obj_update_layout(view->root());
        lv_obj_send_event(view->element(Element::Home),LV_EVENT_CLICKED,nullptr); CHECK(!view);
    }
    for(unsigned i=0;i<50;++i) { View view(lv_screen_active()); }
    lv_display_delete(display); lv_deinit();
    std::cout<<"Map controls to real viewport, bounded layout/model, copied frame and callback-deletion lifetime passed\n";
}
