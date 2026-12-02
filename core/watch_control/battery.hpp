// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cmath>
#include <optional>
namespace watch {
class BatteryGuard {
public:
    void observe(std::optional<float> percent) {
        if (!percent || !std::isfinite(*percent) || *percent < 0 || *percent > 100) return;
        percent_ = percent;
        if (*percent <= 10) critical_ = true;
        else if (*percent >= 15) critical_ = false;
    }
    std::optional<float> percent() const { return percent_; }
    bool critical() const { return critical_; }
private:
    std::optional<float> percent_;
    bool critical_ = false;
};
}
