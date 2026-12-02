// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_map/map.hpp"

namespace field_map {
enum class Kind { Home, Back, Pan, ZoomIn, ZoomOut, Follow, Layers, Select };
struct Action {
    Kind kind=Kind::Home;
    int dx=0,dy=0;
    std::uint64_t key=0,content_revision=0;
};
struct Actions {bool(*enqueue)(void*,const Action&)=nullptr;void* context=nullptr;};
struct Frame {
    std::uint64_t generation=0,privacy_revision=0,content_revision=0;
    const std::uint16_t* pixels=nullptr;
    std::size_t pixel_count=0;
    const char* status="SD tiles unavailable";
    const char* attribution="";
    std::array<Cluster,32> clusters{};
    std::size_t cluster_count=0;
    std::uint32_t type_layers=7,category_layers=UINT32_MAX;
    bool following=true,location_known=false;
};
}
