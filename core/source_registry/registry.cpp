// SPDX-License-Identifier: GPL-3.0-only
#include "registry.hpp"

namespace field::sources {
namespace {
constexpr Descriptor descriptors[] = {
    {0x0cf3,0x9271,"AR9271 candidate","Ar9271Loader/MonitorCapture","htc_9271.fw",Protocol::UsbMonitor,true,false,"USB host control/bulk, exact revision, powered topology"},
    {0x0cf3,0x1006,"AR9271 candidate","Ar9271Loader/MonitorCapture","htc_9271.fw",Protocol::UsbMonitor,true,false,"USB host control/bulk, exact revision, powered topology"},
    {0x0bda,0x8187,"RTL8187 candidate","Rtl8187/MonitorCapture","",Protocol::UsbMonitor,true,false,"RTL8225 revision/EEPROM, USB host bulk"},
    {0x0bda,0x0811,"RTL8821AU candidate","Rtl8821auMonitor","",Protocol::UsbMonitor,true,false,"Exact dongle/revision, native register/table port"},
    {0x0bda,0x8813,"RTL8814AU candidate","Rtl8814auMonitor","",Protocol::UsbMonitor,true,false,"AWUS1900 revision, USB power, native RF/table port"},
    {0x0bda,0x8812,"RTL8812AU registry-only","", "",Protocol::Unknown,false,false,"Pinned upstream marks supported but has no chipset dispatch"},
    {0x0bda,0x881a,"RTL8812AU registry-only","", "",Protocol::Unknown,false,false,"Pinned upstream marks supported but has no chipset dispatch"},
    {0x0e8d,0x7612,"MT7612U candidate","Mt7612uMonitor","mt7662.bin+mt7662_rom_patch.bin",Protocol::UsbMonitor,true,false,"Exact chipset/EEPROM, firmware, USB host/power"},
    {0x0e8d,0x7610,"MT7610U candidate","Mt7612uMonitor","mt7662.bin+mt7662_rom_patch.bin",Protocol::UsbMonitor,true,false,"Upstream dispatches as MT7612U; model-specific compatibility unverified"},
    {0x148f,0x3070,"RT3070 candidate","Rt3070Monitor","rt2870.bin",Protocol::UsbMonitor,true,false,"EEPROM/RF revision, firmware, USB host/power"},
    {0x148f,0x5370,"RT5370 candidate","Rt3070Monitor","rt2870.bin",Protocol::UsbMonitor,true,false,"RF revision and firmware compatibility unverified on watch"},
    {0x148f,0x5372,"RT5372 candidate","Rt3070Monitor","rt2870.bin",Protocol::UsbMonitor,true,false,"RF revision and firmware compatibility unverified on watch"},
    {0x10c4,0xea60,"CP210x serial candidate","KokoMarauder/GhostEsp","",Protocol::Cp210xConsole,true,false,"115200 baud; firmware/version banner and passive command support required"},
    {0x303a,0x1001,"ESP32 USB serial candidate","GhostEsp","",Protocol::CdcConsole,true,false,"115200 baud; native USB descriptor does not identify GhostESP firmware"},
    {0x093c,0x205a,"FREE-WILi console candidate","FreeWili","",Protocol::CdcConsole,true,false,"115200 baud, DTR disabled, exact menu/firmware and passive scan semantics"},
};
bool contains_ci(std::string_view text, std::string_view needle) {
    for (std::size_t at = 0; at + needle.size() <= text.size(); ++at) {
        bool match = true;
        for (std::size_t i = 0; i < needle.size(); ++i) {
            auto c = text[at + i];
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
            if (c != needle[i]) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}
}
const Descriptor* usb_descriptors(std::size_t& count) {
    count = sizeof(descriptors) / sizeof(descriptors[0]);
    return descriptors;
}
const Descriptor* usb_candidate(std::uint16_t vid, std::uint16_t pid) {
    for (const auto& d : descriptors) if (d.vid == vid && d.pid == pid) return &d;
    return nullptr;
}
Console identify_console(std::string_view banner) {
    if (banner.empty() || banner.size() > 2048) return Console::Unknown;
    const bool ghost = contains_ci(banner, "ghost esp");
    const bool marauder = contains_ci(banner, "marauder");
    const bool freewili = contains_ci(banner, "free-wili");
    if (unsigned(ghost) + unsigned(marauder) + unsigned(freewili) != 1) return Console::Unknown;
    return ghost ? Console::GhostEsp : marauder ? Console::Marauder : Console::FreeWili;
}
}
