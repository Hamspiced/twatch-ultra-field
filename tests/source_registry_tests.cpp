// SPDX-License-Identifier: GPL-3.0-only
#include "registry.hpp"
#include <cassert>
#include <string>
using namespace field::sources;
int main() {
    std::size_t count = 0;
    const auto* descriptors = usb_descriptors(count);
    assert(count == 15);
    for (std::size_t i = 0; i < count; ++i) {
        assert(!descriptors[i].native_driver);
        assert(!descriptors[i].requirement.empty());
        assert(usb_candidate(descriptors[i].vid, descriptors[i].pid) == descriptors + i);
    }
    assert(!usb_candidate(0x0bda, 0x2838)); // RTL-SDR is not RTL Wi-Fi.
    assert(!usb_candidate(0x0bda, 0x1234));
    assert(!usb_candidate(0, 0));
    assert(!usb_candidate(0x0bda, 0x8812)->upstream_dispatch);
    assert(identify_console("> # CLI Ready") == Console::Unknown);
    assert(identify_console("Ghost ESP") == Console::GhostEsp);
    assert(identify_console("Marauder 1.0") == Console::Marauder);
    assert(identify_console("FREE-WILi 2") == Console::FreeWili);
    assert(identify_console("Ghost ESP Marauder") == Console::Unknown);
    assert(identify_console(std::string(2049, 'x')) == Console::Unknown);
}
