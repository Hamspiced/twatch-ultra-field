// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>

namespace ui_framework {
enum class Reason : std::uint8_t {
    Ready,BuildUnavailable,HardwareUnavailable,StorageUnavailable,PrivacyPending,
    BatteryCritical,WatchAlert,RadioHeld,CredentialsLocked,TimeInvalid,Busy,Fault,Rejected
};
inline const char* reason_text(Reason reason){
    switch(reason){
    case Reason::Ready:return "Ready";
    case Reason::BuildUnavailable:return "Not included in this build";
    case Reason::HardwareUnavailable:return "Required hardware is unavailable";
    case Reason::StorageUnavailable:return "SD storage is not ready";
    case Reason::PrivacyPending:return "Waiting for the current privacy policy";
    case Reason::BatteryCritical:return "Low battery: wait for charging recovery";
    case Reason::WatchAlert:return "Dismiss the watch alarm or timer alert";
    case Reason::RadioHeld:return "Radio is owned by another operation";
    case Reason::CredentialsLocked:return "Unlock or configure credentials";
    case Reason::TimeInvalid:return "Set or synchronize trusted time";
    case Reason::Busy:return "Owner busy; retry after cleanup";
    case Reason::Fault:return "Owner failed; inspect status before retrying";
    case Reason::Rejected:return "Command queue or owner rejected the request";
    }
    return "Unknown capability";
}
struct Availability {
    Reason reason=Reason::Ready;
    const char* detail=nullptr;
    explicit operator bool()const{return reason==Reason::Ready;}
    const char* text()const{return detail?detail:reason_text(reason);}
};
struct Conditions {
    bool watch_alert=false,battery_critical=false,radio_held=false;
    bool storage_ready=false,privacy_ready=false;
};
inline Availability radio_availability(const Conditions& state){
    if(state.battery_critical)return {Reason::BatteryCritical};
    if(state.watch_alert)return {Reason::WatchAlert};
    if(state.radio_held)return {Reason::RadioHeld};
    return {};
}
inline Availability storage_availability(const Conditions& state){
    if(!state.privacy_ready)return {Reason::PrivacyPending};
    if(!state.storage_ready)return {Reason::StorageUnavailable};
    return {};
}
inline Availability scan_availability(const Conditions& state){
    auto radio=radio_availability(state);
    return radio?storage_availability(state):radio;
}
}
