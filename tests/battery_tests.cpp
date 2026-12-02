// SPDX-License-Identifier: GPL-3.0-only
#include "watch_control/battery.hpp"
#include <cassert>
#include <limits>
int main() {
    watch::BatteryGuard guard;
    guard.observe(8);
    assert(guard.critical());
    guard.observe({});
    assert(guard.critical() && *guard.percent() == 8);
    guard.observe(std::numeric_limits<float>::quiet_NaN());
    assert(guard.critical());
    guard.observe(12);
    assert(guard.critical());
    guard.observe(15);
    assert(!guard.critical());
    guard.observe(-1);
    assert(*guard.percent() == 15);
}
