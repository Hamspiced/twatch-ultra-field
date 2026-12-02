// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/presentation.hpp"
#include <cstdio>
#include <string>

namespace field_ui {
void present_menu(Surface& surface) {
    for(auto route:{Route::Radar,Route::Observations,Route::Statistics,Route::Map,Route::Channels,
                   Route::Privacy,Route::Sessions,Route::Providers,Route::Gnss,
                   Route::Sources,Route::Analysis,Route::Themes})
        surface.route(title(route),route);
}
void present_themes(Surface& s,const PublicSettings& settings) {
    s.note("Public display settings; secrets remain in the dedicated masked service editor.");
    for(std::size_t i=0;i<theme_names.size();++i) {
        std::string name=static_cast<unsigned>(settings.theme)==i?"Selected: ":"";
        name+=theme_names[i];s.button(name.c_str(),Kind::SetTheme,i);
    }
    s.choice("Workspace text size",Field::TextScale,"100%\n125%\n150%",settings.text_percent>=150?2:settings.text_percent>=125?1:0);
    s.toggle("Metric units",Field::Units,settings.metric);
    s.toggle("Reduce motion",Field::ReducedMotion,settings.reduced_motion);
}
void present_sources(Surface& s,const wardrive::SourceInfo* sources,std::size_t count,
                     unsigned selected,bool reconnect_supported,const char* status) {
    s.note(status?status:"No source diagnostics published");
    for(std::size_t i=0;sources && i<std::min<std::size_t>(count,16);++i) {
        char text[128];
        std::snprintf(text,sizeof(text),"%s%.*s%s",sources[i].id==selected?"Selected: ":"",
            static_cast<int>(sources[i].label.size()),sources[i].label.data(),
            sources[i].available?"":" - unavailable");
        s.button(text,Kind::SourceSelect,sources[i].id,sources[i].available);
    }
    s.button("Reconnect selected source",Kind::SourceReconnect,selected,reconnect_supported);
    if(!reconnect_supported)s.note("Reconnect unavailable for this source; no active command is sent.");
    s.note("Internal radio: 2.4GHz only. External registry entries do not prove a watch driver, firmware or USB power compatibility.");
}
void present_analysis(Surface& s,const spectrum_view::Frame& frame,
                      bool can_peak,bool can_floor,bool can_occupancy) {
    s.note(frame.status.c_str());s.note(frame.esp_status.c_str());
    s.note(frame.frequency.c_str());s.note(frame.level_range.c_str());
    s.button(frame.frozen?"Resume live frames":"Hold displayed frames",Kind::AnalysisOption,0);
    s.button("Toggle peak hold",Kind::AnalysisOption,1,can_peak);
    s.button("Toggle noise floor",Kind::AnalysisOption,2,can_floor);
    s.button("Toggle measured occupancy",Kind::AnalysisOption,3,can_occupancy);
    if(!can_peak||!can_floor||!can_occupancy)
        s.note("Disabled options require a real published backend capability, not synthetic counters.");
    s.note(frame.source==spectrum_view::Source::LoRaRssi?
        "LoRa survey is separate from ESP-SDR. CAD depends on the configured spreading factor and bandwidth.":
        "FFT values retain their published calibrated/relative units and capture gaps.");
}
void present_gnss(Surface& s,const watch_time::Output& output,const char* actual_receiver_status) {
    s.note(actual_receiver_status?actual_receiver_status:"Receiver status unavailable");
    char text[192];
    std::snprintf(text,sizeof(text),"UTC %s / policy %u / quality %u",
        output.utc?"known":"unknown",static_cast<unsigned>(output.state),static_cast<unsigned>(output.quality));
    s.note(text);
    std::snprintf(text,sizeof(text),"Routine due in %llu s; retry in %llu s; GNSS request %s",
        static_cast<unsigned long long>(output.routine_remaining_ms/1000),
        static_cast<unsigned long long>(output.retry_remaining_ms/1000),
        output.gnss_power_requested?"on":"off");
    s.note(text);s.route("Satellite measurements",Route::Satellites);
    s.note("Time policy and 24/48h priorities remain with the watch clock owner; this page never changes the RTC.");
}
}
