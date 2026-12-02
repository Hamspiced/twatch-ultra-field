// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "framework/capability.hpp"
#include "runtime.hpp"
#include "spectrum_view/spectrum_view.hpp"

namespace wardrive_ui {
enum class Intent {Start,Stop,BackgroundOn,BackgroundOff,SelectSource,StartEsp,StartLoRa,StopSpectrum};
struct Ports {
    void* context=nullptr;
    bool(*runtime)(void*,watch::CommandType)=nullptr;
    bool(*source)(void*,unsigned)=nullptr;
    bool(*spectrum)(void*,spectrum_view::Action)=nullptr;
};
inline ui_framework::Availability dispatch(Ports ports,Intent intent,
                                           const ui_framework::Conditions& state,unsigned source=0,
                                           bool source_available=true,bool esp_available=true,bool lora_available=true){
    using ui_framework::Availability;using ui_framework::Reason;
    Availability allowed;
    switch(intent){
    case Intent::Start:case Intent::BackgroundOn:allowed=ui_framework::scan_availability(state);break;
    case Intent::SelectSource:allowed=ui_framework::radio_availability(state);if(allowed&&!source_available)allowed={Reason::HardwareUnavailable};break;
    case Intent::StartEsp:allowed=ui_framework::radio_availability(state);if(allowed&&!esp_available)allowed={Reason::BuildUnavailable};break;
    case Intent::StartLoRa:allowed=ui_framework::radio_availability(state);if(allowed&&!lora_available)allowed={Reason::HardwareUnavailable};break;
    default:break; // Stop and disabling background remain available during preemption.
    }
    if(!allowed)return allowed;
    bool accepted=false;
    if(intent==Intent::SelectSource)accepted=ports.source&&ports.source(ports.context,source);
    else if(intent==Intent::StartEsp)accepted=ports.spectrum&&ports.spectrum(ports.context,spectrum_view::Action::StartEsp);
    else{
        const auto command=intent==Intent::Start?watch::CommandType::StartWardrive:
            intent==Intent::Stop?watch::CommandType::StopWardrive:
            intent==Intent::BackgroundOn?watch::CommandType::BackgroundOn:
            intent==Intent::BackgroundOff?watch::CommandType::BackgroundOff:
            intent==Intent::StartLoRa?watch::CommandType::StartLoRaSurvey:watch::CommandType::StopSpectrum;
        accepted=ports.runtime&&ports.runtime(ports.context,command);
    }
    return accepted?Availability{}:Availability{Reason::Rejected};
}
}
