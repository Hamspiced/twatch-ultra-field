// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "manual_clock_controller.hpp"
#include "timezone.hpp"

namespace field::arduino {
class UltraBoard;
class UltraBoardClockIo final : public ClockIo {
public:
    UltraBoardClockIo(UltraBoard& board, timepieces::Timezone& shared_alarm_timezone)
        : board_(board), timezone_(shared_alarm_timezone) {}
    std::optional<manual_time::Utc> read_rtc() override;
    bool write_rtc(manual_time::Utc utc) override;
    std::optional<manual_time::Utc> read_sdk() override;
    bool write_sdk(manual_time::Utc utc) override;
    std::optional<watch_time::GnssSample> gnss_sample() const override;
    bool apply_timezone(std::string_view rule) override;
    void accept_utc(manual_time::Utc utc, manual_time::Mono now) override;
    void invalidate_utc() override;
private:
    UltraBoard& board_;
    timepieces::Timezone& timezone_;
};
} // namespace field::arduino
