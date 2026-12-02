// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <algorithm>
#include <cstddef>
#include <cstdint>

namespace ui_framework {
enum class ApplicationId : std::uint8_t {Watch,Wardrive,Spectrum,Timepieces,ManualTime,Services};
enum class LifecycleEvent : std::uint8_t {Enter,Leave,Suspend,Resume};
struct LifecycleHooks {
    void* context=nullptr;
    void(*notify)(void*,ApplicationId,LifecycleEvent)=nullptr;
};
class Lifecycle {
public:
    explicit Lifecycle(LifecycleHooks hooks={}):hooks_(hooks){}
    void transition(ApplicationId app){
        if(active_&&app_==app)return;
        if(active_)emit(LifecycleEvent::Leave);
        app_=app;active_=true;suspended_=false;emit(LifecycleEvent::Enter);
    }
    void suspend(){if(active_&&!suspended_){suspended_=true;emit(LifecycleEvent::Suspend);}}
    void resume(){if(active_&&suspended_){suspended_=false;emit(LifecycleEvent::Resume);}}
    ApplicationId application()const{return app_;}
    bool suspended()const{return suspended_;}
private:
    void emit(LifecycleEvent event){if(hooks_.notify)hooks_.notify(hooks_.context,app_,event);}
    LifecycleHooks hooks_;
    ApplicationId app_=ApplicationId::Watch;
    bool active_=false,suspended_=false;
};
template<class Route,std::size_t Depth=16>class Navigator {
public:
    explicit Navigator(Route root,std::uint64_t generation=1):root_(root),route_(root),generation_(generation?generation:1){}
    Route route()const{return route_;}
    std::uint64_t generation()const{return generation_;}
    std::size_t depth()const{return depth_;}
    bool open(Route route){
        if(route>=Route::Count||route==route_||!invalidate())return false;
        push();route_=route;return true;
    }
    // Only the current command's acknowledged business transition may adopt.
    bool adopt(Route route,std::uint64_t scope){
        if(scope!=generation_||route>=Route::Count||route==route_)return false;
        push();route_=route;return true;
    }
    bool back(){
        if(!depth_||!invalidate())return false;
        route_=back_[--depth_];return true;
    }
    bool home(){
        if(!invalidate())return false;
        route_=root_;depth_=0;return true;
    }
    bool invalidate(){
        if(generation_==UINT64_MAX)return false;
        ++generation_;return true;
    }
private:
    static_assert(Depth>0);
    void push(){
        if(depth_==Depth){std::move(back_.begin()+1,back_.end(),back_.begin());--depth_;}
        back_[depth_++]=route_;
    }
    Route root_,route_;
    std::array<Route,Depth> back_{};
    std::size_t depth_=0;
    std::uint64_t generation_=1;
};
}
