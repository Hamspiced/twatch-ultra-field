// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_map/frame.hpp"
#include "field_map/tile_job.hpp"
#include "wardrive/privacy.hpp"
#include "classify/classify.hpp"
#include <cstdio>
#include <cstring>

namespace field_map {
// SD worker only. Tile reader, its PSRAM buffers and scene outlive borrowed
// Frames. Publish a pinned/copy snapshot before the UI consumes pixels; mutation
// must not race View::update. No task, stack, RTOS control or network is owned.
class Scene {
public:
    struct Selection {std::array<char,65> key{};wardrive::SignalType type=wardrive::SignalType::Wifi;};
    explicit Scene(TileJob<2>& tiles,const char* attribution):tiles_(tiles) {
        std::snprintf(attribution_.data(),attribution_.size(),"%s",attribution?attribution:"Offline SD raster tiles");
    }
    bool begin(std::uint64_t generation,std::uint64_t privacy_revision) {
        if(content_revision_==UINT64_MAX)return false;
        generation_=generation;privacy_revision_=privacy_revision;++content_revision_;
        ready_=false;cells_.fill({});selections_.fill({});visible_=0;
        return tiles_.begin(viewport_,generation,privacy_revision);
    }
    bool command(Action action,std::uint64_t generation,std::uint64_t privacy_revision) {
        switch(action.kind) {
            case Kind::Pan:viewport_.pan(action.dx,action.dy);break;
            case Kind::ZoomIn:viewport_.zoom(std::min(20u,viewport_.zoom()+1));break;
            case Kind::ZoomOut:viewport_.zoom(viewport_.zoom()?viewport_.zoom()-1:0);break;
            case Kind::Follow:viewport_.follow(true);viewport_.location(location_);break;
            case Kind::Layers:type_layers_=type_layers_==7?1:type_layers_==1?2:type_layers_==2?4:7;break;
            default:return false;
        }
        return begin(generation,privacy_revision);
    }
    bool layers(std::uint32_t types,std::uint32_t categories,std::uint64_t generation,std::uint64_t revision) {
        if(!(types&7))return false;
        type_layers_=types&7;category_layers_=categories;return begin(generation,revision);
    }
    bool location(Geo position,std::uint64_t generation,std::uint64_t revision) {
        if(!valid(position))return false;
        const bool unchanged=valid(location_)&&position.latitude==location_.latitude&&position.longitude==location_.longitude;
        location_=position;
        if(!viewport_.following())return generation!=generation_||revision!=privacy_revision_?begin(generation,revision):true;
        if(unchanged&&generation==generation_&&revision==privacy_revision_)return true;
        viewport_.location(position);return begin(generation,revision);
    }
    TileState tick_tiles(std::uint64_t generation,std::uint64_t revision) {
        const auto state=tiles_.tick(generation,revision,1);
        if(state!=TileState::Ready)ready_=false;
        return state;
    }
    // Stream every policy-eligible unique PersistentStore query row, across all
    // eight-row pages, after tiles become ready. Twenty fixed screen cells
    // represent arbitrarily many rows without a 64/128-contact truncation.
    bool observation(const wardrive::Observation& o,const wardrive::PrivacyPolicy& privacy,
                     const wardrive::classify::Result* classification=nullptr) {
        if(tiles_.state()!=TileState::Ready||ready_||privacy.revision()!=privacy_revision_)return false;
        if(!privacy.allows(o)||!o.location)return true;
        const auto type=static_cast<unsigned>(o.type);
        const auto category=classification?static_cast<unsigned>(classification->category):0;
        if(type>2||!(type_layers_&(1u<<type))||category>31||!(category_layers_&(1u<<category)))return true;
        const auto point=viewport_.screen({o.location->latitude,o.location->longitude,true});
        if(!std::isfinite(point.x)||!std::isfinite(point.y)||point.x<0||point.y<0||point.x>=410||point.y>=330)return true;
        const auto cell=static_cast<unsigned>(point.x)/83+(static_cast<unsigned>(point.y)/83)*5;
        auto& cluster=cells_[cell];
        if(!cluster.count) {
            cluster.first_key=cell;
            auto& selection=selections_[cell];selection.type=o.type;
            std::snprintf(selection.key.data(),selection.key.size(),"%s",o.key.c_str());
        }
        if(cluster.count==UINT32_MAX)return true;
        cluster.pixel.x=(cluster.pixel.x*cluster.count+point.x)/(cluster.count+1.0);
        cluster.pixel.y=(cluster.pixel.y*cluster.count+point.y)/(cluster.count+1.0);
        ++cluster.count;++visible_;return true;
    }
    bool track(const TrackPoint* points,std::size_t count,const wardrive::PrivacyPolicy& privacy) {
        if(tiles_.state()!=TileState::Ready||ready_||privacy.revision()!=privacy_revision_)return false;
        draw_track(viewport_,points,count,tiles_.pixels(),410*330);return true;
    }
    void finish_observations(std::uint64_t generation,std::uint64_t revision) {
        if(!ready_&&generation==generation_&&revision==privacy_revision_&&tiles_.state()==TileState::Ready) {
            ready_=true;if(content_revision_!=UINT64_MAX)++content_revision_;
        }
    }
    const Selection* selection(std::uint64_t cell,std::uint64_t content_revision) const {
        return ready_&&tiles_.state()==TileState::Ready&&content_revision==content_revision_&&cell<cells_.size()&&cells_[cell].count?
            &selections_[cell]:nullptr;
    }
    Frame frame() {
        Frame frame;frame.generation=generation_;frame.privacy_revision=privacy_revision_;
        frame.content_revision=content_revision_;frame.type_layers=type_layers_;frame.category_layers=category_layers_;
        frame.following=viewport_.following();frame.attribution=attribution_.data();
        frame.location_known=valid(location_);
        if(generation_&&tiles_.output_capacity()>=410*330&&
           (tiles_.state()==TileState::Pending||tiles_.state()==TileState::Ready)) {
            frame.pixels=tiles_.pixels();frame.pixel_count=410*330;
        }
        std::snprintf(status_.data(),status_.size(),"%s / %zu missing SD tiles / %llu visible",
            tiles_.state()==TileState::Cancelled?"Cancelled":ready_?"Offline geographic map":"Loading SD tiles/observations",
            tiles_.missing(),static_cast<unsigned long long>(visible_));
        frame.status=status_.data();
        if(ready_&&tiles_.state()==TileState::Ready)for(const auto& cell:cells_)if(cell.count)frame.clusters[frame.cluster_count++]=cell;
        return frame;
    }
    const Viewport& viewport() const{return viewport_;}
    void cancel(std::uint64_t generation){tiles_.cancel(generation);ready_=false;}
    void clear(){
        tiles_.media_changed();cells_.fill({});selections_.fill({});location_={};
        generation_=privacy_revision_=visible_=0;ready_=false;
        if(tiles_.pixels()&&tiles_.output_capacity()>=410*330)std::fill_n(tiles_.pixels(),410*330,0);
    }
private:
    TileJob<2>& tiles_;
    Viewport viewport_{410,330};
    Geo location_;
    std::array<Cluster,20> cells_{};
    std::array<Selection,20> selections_{};
    std::array<char,128> attribution_{};
    std::array<char,128> status_{};
    std::uint64_t generation_=0,privacy_revision_=0,content_revision_=0,visible_=0;
    std::uint32_t type_layers_=7,category_layers_=UINT32_MAX;
    bool ready_=false;
};
}
