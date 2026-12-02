// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <lvgl.h>
#include <cstdint>

namespace ui_framework {
enum class NavigationAction {Back,Home};
struct NavigationActions {
    void* context=nullptr;
    void(*invoke)(void*,NavigationAction)=nullptr;
};
struct Colors {std::uint32_t background=0x080d16,panel=0x183343,accent=0x37eccb,ink=0xe5edf7;};
class Scaffold {
public:
    explicit Scaffold(lv_obj_t*,NavigationActions={});
    ~Scaffold(){clear();}
    Scaffold(const Scaffold&)=delete;
    Scaffold& operator=(const Scaffold&)=delete;
    void clear();
    void theme(const lv_font_t*,Colors,bool editing=false);
    lv_obj_t* root()const{return root_;}
    lv_obj_t* header()const{return header_;}
    lv_obj_t* body()const{return body_;}
    lv_obj_t* back()const{return back_;}
    lv_obj_t* home()const{return home_;}
    int body_top()const{return body_top_;}
    int body_height()const{return 446-body_top_;}
private:
    static void event(lv_event_t*);
    NavigationActions actions_;
    lv_obj_t* root_=nullptr,*header_=nullptr,*body_=nullptr,*back_=nullptr,*home_=nullptr;
    int body_top_=36;
};
}
