// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_map/map.hpp"

namespace field_map {
enum class TileState { Idle, Pending, Ready, Cancelled, Invalid };
// Serialized SD-worker owner. Each tick reads/composes at most tile_budget
// tiles (default one), never from a touch callback. Bulk buffers are supplied
// by the caller from PSRAM on target; the job itself allocates nothing.
template<std::size_t CacheSlots=2> class TileJob {
public:
    TileJob(std::uint16_t* cache_pixels,std::size_t cache_capacity,TileReader reader,
            std::uint16_t* output,std::size_t output_capacity)
        :cache_(cache_pixels,cache_capacity,reader),output_(output),capacity_(output_capacity){}
    bool begin(const Viewport& viewport,std::uint64_t generation,std::uint64_t privacy_revision) {
        viewport_=viewport;generation_=generation;privacy_revision_=privacy_revision;
        cursor_=count_=missing_=0;
        if(!output_||!generation||capacity_<static_cast<std::size_t>(viewport.width())*viewport.height()) {
            state_=TileState::Invalid;return false;
        }
        auto origin=project(viewport.center(),viewport.zoom());
        left_=static_cast<int>(std::floor(origin.x-viewport.width()/2.0));
        top_=static_cast<int>(std::floor(origin.y-viewport.height()/2.0));
        const auto first_x=static_cast<int>(std::floor(static_cast<double>(left_)/tile_size));
        const auto first_y=static_cast<int>(std::floor(static_cast<double>(top_)/tile_size));
        const auto last_x=static_cast<int>(std::floor(static_cast<double>(left_+viewport.width()-1)/tile_size));
        const auto last_y=static_cast<int>(std::floor(static_cast<double>(top_+viewport.height()-1)/tile_size));
        for(int y=first_y;y<=last_y;++y)for(int x=first_x;x<=last_x;++x) {
            if(count_==tiles_.size()){state_=TileState::Invalid;return false;}
            tiles_[count_++]={x,y};
        }
        for(int y=0;y<viewport.height();++y)for(int x=0;x<viewport.width();++x)
            output_[y*viewport.width()+x]=(((x/16)^(y/16))&1)?0x2104:0x1082;
        state_=TileState::Pending;return true;
    }
    TileState tick(std::uint64_t generation,std::uint64_t privacy_revision,std::size_t tile_budget=1) {
        if(generation!=generation_||privacy_revision!=privacy_revision_) {
            state_=TileState::Cancelled;return state_;
        }
        if(state_!=TileState::Pending)return state_;
        tile_budget=std::clamp<std::size_t>(tile_budget,1,2);
        const int n=1<<viewport_.zoom(),world=n*tile_size;
        while(tile_budget--&&cursor_<count_) {
            const auto tile=tiles_[cursor_++];
            const auto* pixels=tile.y>=0&&tile.y<n?cache_.get({
                static_cast<std::uint32_t>((tile.x%n+n)%n),static_cast<std::uint32_t>(tile.y),
                static_cast<std::uint8_t>(viewport_.zoom())}):nullptr;
            if(!pixels){++missing_;continue;}
            for(int y=std::max(0,tile.y*tile_size-top_);y<std::min(viewport_.height(),(tile.y+1)*tile_size-top_);++y)
                for(int x=std::max(0,tile.x*tile_size-left_);x<std::min(viewport_.width(),(tile.x+1)*tile_size-left_);++x)
                    output_[y*viewport_.width()+x]=pixels[((top_+y)%tile_size)*tile_size+((left_+x)%world+world)%tile_size];
        }
        if(cursor_==count_)state_=TileState::Ready;
        return state_;
    }
    void cancel(std::uint64_t generation){if(generation==generation_)state_=TileState::Cancelled;}
    void media_changed(){cache_.invalidate();state_=TileState::Cancelled;}
    TileState state() const{return state_;}
    std::size_t missing() const{return missing_;}
    std::size_t completed() const{return cursor_;}
    std::size_t tiles() const{return count_;}
    std::size_t output_capacity() const{return capacity_;}
    const std::uint16_t* pixels() const{return output_;}
    std::uint16_t* pixels(){return output_;}
    const Viewport& viewport() const{return viewport_;}
private:
    struct Coordinate {int x=0,y=0;};
    std::array<Coordinate,36> tiles_{};
    TileCache<CacheSlots> cache_;
    Viewport viewport_{410,330};
    std::uint16_t* output_;
    std::size_t capacity_,count_=0,cursor_=0,missing_=0;
    std::uint64_t generation_=0,privacy_revision_=0;
    int left_=0,top_=0;
    TileState state_=TileState::Idle;
};
}
