// SPDX-License-Identifier: GPL-3.0-only
#include "ultra_clock_io.hpp"
#include "ultra_board.hpp"
#include <ctime>
#include <limits>
#include <sys/time.h>

namespace field::arduino {
std::optional<manual_time::Utc> UltraBoardClockIo::read_rtc() { return board_.read_rtc_utc(); }
bool UltraBoardClockIo::write_rtc(manual_time::Utc utc) { return board_.write_rtc_utc(utc); }
std::optional<manual_time::Utc> UltraBoardClockIo::read_sdk() {
    const auto value = std::time(nullptr);
    return watch_time::valid_utc(static_cast<std::int64_t>(value))
        ? std::optional<manual_time::Utc>(static_cast<manual_time::Utc>(value)) : std::nullopt;
}
bool UltraBoardClockIo::write_sdk(manual_time::Utc utc) {
    if (!watch_time::valid_utc(utc)) return false;
    if constexpr (sizeof(std::time_t) < sizeof(manual_time::Utc)) {
        if (utc > static_cast<manual_time::Utc>(std::numeric_limits<std::time_t>::max())) return false;
    }
    timeval value{};
    value.tv_sec = static_cast<std::time_t>(utc);
    return ::settimeofday(&value,nullptr) == 0;
}
std::optional<watch_time::GnssSample> UltraBoardClockIo::gnss_sample() const {
    const auto& fix = board_.latest_fix();
    if (!fix) return {};
    return watch_time::GnssSample{watch_time::valid_utc(fix->utc),fix->utc,fix->location.captured_ms};
}
bool UltraBoardClockIo::apply_timezone(std::string_view rule) {
    return timezone_.configure(rule) == timepieces::TimezoneStatus::Ok;
}
void UltraBoardClockIo::accept_utc(manual_time::Utc utc, manual_time::Mono now) { board_.accept_utc(utc,now); }
void UltraBoardClockIo::invalidate_utc() { board_.invalidate_utc(); }
} // namespace field::arduino
