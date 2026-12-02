// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/routes.hpp"
#include <algorithm>

namespace field_ui {
class Navigation {
public:
    Route route() const{return route_;}
    // A view-only projection; never used to authorize a backend command.
    void present(Route route,std::uint64_t generation,std::uint64_t privacy){
        route_=route;generation_=generation;privacy_revision_=privacy;depth_=0;token_=confirmed_id_=0;
    }
    std::uint64_t generation() const{return generation_;}
    std::uint64_t privacy_revision() const{return privacy_revision_;}
    bool accepts(const Action& action) const {
        return action.kind==Kind::Home || action.kind==Kind::Back ||
            (action.generation==generation_ && action.privacy_revision==privacy_revision_ &&
             action.route==route_);
    }
    void navigate(Route next) {
        if(next>=Route::Count || next==route_)return;
        if(depth_==stack_.size()) {
            std::move(stack_.begin()+1,stack_.end(),stack_.begin());--depth_;
        }
        stack_[depth_++]=route_;route_=next;invalidate();
    }
    void back() {
        route_=depth_?stack_[--depth_]:Route::Dashboard;invalidate();
    }
    void home() {depth_=0;route_=Route::Dashboard;invalidate();}
    void privacy_revision(std::uint64_t revision) {
        if(revision!=privacy_revision_) {privacy_revision_=revision;invalidate();}
    }
    void invalidate() {
        ++generation_;if(!generation_)++generation_;
        token_=0;confirmed_id_=0;
    }
    void confirmation(std::uint64_t id,std::uint64_t token) {confirmed_id_=id;token_=token;}
    bool consume_confirmation(const Action& a) {
        if(!accepts(a)||!token_||a.id!=confirmed_id_||a.token!=token_)return false;
        token_=0;return true;
    }
    std::uint64_t token() const{return token_;}
private:
    Route route_=Route::Dashboard;
    std::array<Route,16> stack_{};
    std::size_t depth_=0;
    std::uint64_t generation_=1,privacy_revision_=0,token_=0,confirmed_id_=0;
};
}
