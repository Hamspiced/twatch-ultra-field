// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <cstddef>
#include <string_view>

namespace field::sources {
enum class Protocol { UsbMonitor, Cp210xConsole, CdcConsole, IosEspBle, Unknown };
struct Descriptor {
    std::uint16_t vid, pid;
    std::string_view label, upstream_driver, firmware_asset;
    Protocol protocol;
    bool upstream_dispatch;
    bool native_driver = false;
    std::string_view requirement;
};
// Descriptor matching is not device/firmware identification or capability proof.
const Descriptor* usb_candidate(std::uint16_t vid, std::uint16_t pid);
const Descriptor* usb_descriptors(std::size_t& count);
enum class Console { Unknown, GhostEsp, Marauder, FreeWili };
Console identify_console(std::string_view bounded_banner);
}
