// SPDX-License-Identifier: GPL-3.0-only
#include "spectrum_view.hpp"
#include <cassert>
#include <iostream>
#include <string>
using namespace spectrum_view;
namespace {
struct Queue {
    std::array<Action,32> actions{}; std::size_t count = 0;
    static void push(void* p, Action a) {
        auto& q = *static_cast<Queue*>(p); assert(q.count < q.actions.size()); q.actions[q.count++] = a;
    }
};
void click(View& v, Element e) { lv_obj_send_event(v.element(e), LV_EVENT_CLICKED, nullptr); }
std::string caption(View& v, Element e) { return lv_label_get_text(lv_obj_get_child(v.element(e),0)); }
void no_pixels(View& v, std::uint16_t color) {
    const auto* p = static_cast<const std::uint16_t*>(lv_canvas_get_buf(v.element(Element::Canvas)));
    for (std::size_t n=0;n<bin_count*canvas_height;++n) assert(p[n]==color);
}
}
int main() {
    lv_init();
    auto* display = lv_display_create(410,502);
    static std::array<std::uint8_t,410*502*2> buffer{};
    lv_display_set_buffers(display,buffer.data(),nullptr,buffer.size(),LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(display,[](lv_display_t* d,const lv_area_t*,std::uint8_t*) { lv_display_flush_ready(d); });
    {
        Queue q; View view(lv_screen_active(),{Queue::push,&q});
        Frame frame;
        frame.lora_available=true; frame.lora_band_mhz=915; frame.esp_available=true;
        view.update(frame);
        assert(caption(view,Element::StartLoRa)=="Start LoRa");
        assert(caption(view,Element::StartEsp)=="Start ESP-SDR");
        assert(lv_obj_is_visible(view.element(Element::StartEsp)));
        click(view,Element::StartEsp);
        assert(q.count==1&&q.actions[0]==Action::StartEsp);
        q.count=0;
        frame.transitioning=true;frame.control_status="Preparing ESP-SDR: draining workers";view.update(frame);
        click(view,Element::StartEsp);click(view,Element::StartLoRa);assert(q.count==0);
        assert(caption(view,Element::Stop)=="Cancel");
        click(view,Element::Stop);assert(q.count==1&&q.actions[0]==Action::Stop);q.count=0;
        frame.transitioning=false;view.update(frame);
        click(view,Element::SourceChooser);
        assert(!lv_obj_has_flag(view.element(Element::SourceModal),LV_OBJ_FLAG_HIDDEN));
        click(view,Element::StartLoRa); assert(q.count==0); // Modal blocks underlay.
        assert(lv_obj_has_state(view.element(Element::ChooseRtl),LV_STATE_DISABLED));
        click(view,Element::ChooseRtl); assert(q.count==0);
        click(view,Element::ChooseEsp);
        assert(q.count==1 && q.actions[0]==Action::SelectEsp);
        click(view,Element::StartLoRa); assert(q.count==1); // Wait parent ACK.
        frame.selected_source=SelectedSource::EspSdr; frame.source=Source::Fft;
        view.update(frame);
        assert(caption(view,Element::StartEsp)=="Start ESP-SDR");
        assert(std::string(lv_label_get_text(view.element(Element::Source))).find("ADC/FFT")!=std::string::npos);
        assert(std::string(lv_label_get_text(view.element(Element::LevelRange))).find("dBFS")!=std::string::npos);
        no_pixels(view,View::gap_color); // No manufactured measurements.
        click(view,Element::StartEsp);
        assert(q.count==2 && q.actions[1]==Action::StartEsp);
        click(view,Element::SourceChooser);
        click(view,Element::ChannelDown); click(view,Element::ChannelUp);
        assert(q.count==4 && q.actions[2]==Action::ChannelDown && q.actions[3]==Action::ChannelUp);
        frame.esp_channel=1; view.update(frame);
        click(view,Element::ChannelDown); assert(q.count==4);
        frame.esp_channel=13; view.update(frame);
        click(view,Element::ChannelUp); assert(q.count==4);
        frame.running=true; view.update(frame);
        click(view,Element::ChooseEsp); click(view,Element::ChooseLoRa);
        assert(q.count==4);
        click(view,Element::CloseSource);
        click(view,Element::Stop); assert(q.count==5 && q.actions[4]==Action::Stop);
        frame.running=false; frame.source=Source::LoRaRssi; frame.has_samples=true;
        frame.trace.fill({255,255}); frame.waterfall.fill({255,255});
        view.update(frame);
        no_pixels(view,View::unavailable_color); // Never relabel LoRa as ADC data.
        frame.esp_available=false; view.update(frame);
        click(view,Element::StartEsp); assert(q.count==5);
        lv_obj_update_layout(view.root());
        for (auto e : {Element::SourceChooser,Element::Home,Element::ChannelDown,Element::ChannelUp})
            assert(lv_obj_get_height(view.element(e))>=44);
        assert(lv_obj_get_height(view.element(Element::ChooseEsp))>=60);
        assert(lv_obj_get_height(view.element(Element::ChooseLoRa))>=60);
    }
    lv_display_delete(display); lv_deinit();
    std::cout<<"Visible source/channel selection, no auto-start, no LoRa fallback and touch bounds passed\n";
}
