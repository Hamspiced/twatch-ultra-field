// SPDX-License-Identifier: GPL-3.0-only
#include "field_map/map.hpp"
#include "field_map/tile_job.hpp"
#include <cstdlib>
#include <iostream>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace field_map;
struct Reader {
    unsigned calls = 0;
    bool missing = false;
    static bool read(void* ctx, Tile t, std::uint16_t* out, std::size_t n) {
        auto& self = *static_cast<Reader*>(ctx); ++self.calls;
        CHECK(n == 65536); CHECK(t.z <= 20);
        if (self.missing) return false;
        for (unsigned i = 0; i < n; ++i) out[i] = static_cast<std::uint16_t>((t.x + t.y * 3) % 60000 + 100);
        return true;
    }
};
int main() {
    for (unsigned z : {0u, 1u, 14u, 20u})
        for (double lat : {-85.0, -40.0, 0.0, 40.0, 85.0})
            for (double lon : {-179.0, 0.0, 179.0}) {
                auto p = unproject(project({lat,lon,true}, z), z);
                CHECK(std::abs(p.latitude-lat) < 1e-8);
                CHECK(std::abs(p.longitude-lon) < 1e-8);
            }
    CHECK(std::isnan(project({91,0,true}, 20).x));
    CHECK(!unproject({NAN,0}, 20).valid);
    Viewport view(410,330); view.center({40,-74,true});
    auto mid = view.screen(view.center()); CHECK(std::abs(mid.x-205) < 1e-7);
    const auto before = view.center();
    view.pan(100,0); CHECK(!view.following()); CHECK(view.center().longitude < before.longitude);
    const auto panned = view.center(); view.location({0,0,true});
    CHECK(view.center().longitude == panned.longitude);
    view.follow(true); view.location({0,0,true}); CHECK(std::abs(view.center().latitude) < 1e-7);
    view.zoom(999); CHECK(view.zoom()==20);
    view.zoom(4); view.center({0,179,true});
    CHECK(std::abs(view.screen({0,-179,true}).x - 205) < 30);
    std::array<Marker,4> markers{{{{0,179,true},1,1},{{0,179,true},2,1},{{0,179,true},3,2},{{0,0,false},4,1}}};
    std::array<Cluster,4> clusters{};
    CHECK(cluster(view,markers.data(),markers.size(),1,clusters)==1);
    CHECK(clusters[0].count==2 && clusters[0].first_key==1);
    CHECK(cluster(view,markers.data(),markers.size(),2,clusters)==1 && clusters[0].count==1);
    std::vector<std::uint16_t> storage(2*65536), output(410*330);
    Reader reader; TileCache<2> cache(storage.data(),storage.size(),{Reader::read,&reader});
    CHECK(cache.get({1,1,4})); CHECK(cache.get({1,1,4})); CHECK(reader.calls==1);
    CHECK(cache.get({2,1,4})); CHECK(cache.get({1,1,4})); CHECK(reader.calls==2);
    CHECK(cache.get({3,1,4})); CHECK(cache.get({2,1,4})); CHECK(reader.calls==4);
    auto result = render(view,cache,output.data(),output.size());
    CHECK(result.valid && result.tiles>=4 && result.missing==0);
    for (auto pixel:output) CHECK(pixel>=100);
    CHECK(!render(view,cache,output.data(),1).valid);
    reader.missing=true; cache.invalidate();
    result=render(view,cache,output.data(),output.size()); CHECK(result.missing==result.tiles);
    reader.missing=false; cache.invalidate(); view.center({90,0,true}); view.zoom(1);
    result=render(view,cache,output.data(),output.size()); CHECK(result.missing>0 && result.missing<result.tiles);
    for (auto pixel:output) CHECK(pixel!=0);
    TileCache<1> short_cache(storage.data(),1,{Reader::read,&reader}); CHECK(!short_cache.get({0,0,0}));
    for (int rssi : {-120,-80,-35,20}) {
        auto p=radar(123,rssi,100); CHECK(std::hypot(p.x,p.y)<=100.00001);
    }
    view.zoom(14); view.center({0,0,true});
    std::fill(output.begin(),output.end(),0);
    std::array<TrackPoint,2> track{{{view.at({-100,165}),0,false},{view.at({500,165}),1000,false}}};
    draw_track(view,track.data(),2,output.data(),output.size());
    CHECK(output[165*410] == 0x07ff && output[165*410+409] == 0x07ff);
    std::fill(output.begin(),output.end(),0); track[1].gap_before=true;
    draw_track(view,track.data(),2,output.data(),output.size());
    for(auto pixel:output) CHECK(pixel==0);
    std::vector<std::uint16_t> progressive(output.size());
    TileJob<2> job(storage.data(),storage.size(),{Reader::read,&reader},progressive.data(),progressive.size());
    CHECK(job.begin(view,17,9));unsigned ticks=0;
    while(job.state()==TileState::Pending) {
        const auto calls=reader.calls;job.tick(17,9);CHECK(reader.calls-calls<=1);CHECK(++ticks<=9);
    }
    CHECK(job.state()==TileState::Ready&&job.missing()==0);
    CHECK(job.begin(view,18,9));CHECK(job.tick(18,10)==TileState::Cancelled);
    CHECK(job.begin(view,19,10));job.cancel(18);CHECK(job.state()==TileState::Pending);
    job.cancel(19);CHECK(job.state()==TileState::Cancelled);
    track[1].gap_before=false; track[1].timestamp_ms=130000;
    draw_track(view,track.data(),2,output.data(),output.size());
    for(auto pixel:output) CHECK(pixel==0);
    std::cout << "Mercator/tile bounds, offline failures, follow/pan, dateline, clustering, cache LRU and radar passed\n";
}
