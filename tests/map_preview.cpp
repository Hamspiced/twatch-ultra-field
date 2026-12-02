// SPDX-License-Identifier: GPL-3.0-only
#include "field_map/view.hpp"
#include <fstream>
#include <iostream>
#include <vector>
namespace {
std::vector<std::uint16_t> screen(410*502);
void flush(lv_display_t* d,const lv_area_t* a,std::uint8_t* data) {
    const auto* in=reinterpret_cast<const std::uint16_t*>(data);
    for(int y=a->y1;y<=a->y2;++y) for(int x=a->x1;x<=a->x2;++x) screen[y*410+x]=*in++;
    lv_display_flush_ready(d);
}
bool tile(void*,field_map::Tile t,std::uint16_t* out,std::size_t n) {
    for(std::size_t i=0;i<n;++i) {
        auto x=i%256,y=i/256;
        out[i]=x%64<3 || y%64<3 ? 0x4208 : ((t.x+t.y)%2 ? 0x18e4 : 0x2105);
    }
    return true;
}
}
int main(int argc,char** argv) {
    if(argc!=2) return 1;
    lv_init(); auto* d=lv_display_create(410,502);
    std::vector<std::uint16_t> buffer(410*40), cache_pixels(2*65536), map_pixels(410*330);
    lv_display_set_color_format(d,LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(d,buffer.data(),nullptr,buffer.size()*2,LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(d,flush);
    {
        field_map::Viewport viewport(410,330); viewport.center({40,-74,true});
        field_map::TileCache<2> cache(cache_pixels.data(),cache_pixels.size(),{tile,nullptr});
        field_map::render(viewport,cache,map_pixels.data(),map_pixels.size());
        field_map::View view(lv_screen_active());
        field_map::Frame frame;
        frame.pixels=map_pixels.data(); frame.pixel_count=map_pixels.size();
        frame.status="DUMMY ONLY - synthetic XYZ tiles";
        frame.attribution="Synthetic fixture, not geographic provider data";
        frame.clusters[0]={{205,165},1,3}; frame.cluster_count=1;
        view.update(frame);
        lv_tick_inc(200); lv_timer_handler(); lv_refr_now(d);
        std::ofstream out(argv[1],std::ios::binary); out<<"P6\n410 502\n255\n";
        for(auto rgb:screen) {
            const unsigned char c[]={static_cast<unsigned char>((rgb>>11)*255/31),
                static_cast<unsigned char>(((rgb>>5)&63)*255/63),static_cast<unsigned char>((rgb&31)*255/31)};
            out.write(reinterpret_cast<const char*>(c),3);
        }
        if(!out) return 2;
    }
    lv_display_delete(d); lv_deinit();
    std::cout<<"Synthetic map render only; no watch/provider data.\n";
}
