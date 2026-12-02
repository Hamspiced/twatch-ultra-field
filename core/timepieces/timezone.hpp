// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "timepieces.hpp"
#include <array>
#include <cstdint>
#include <string_view>

namespace timepieces {
struct CivilDate {
    int year = 1970;
    unsigned month = 1;
    unsigned day = 1;
};
enum class TimezoneStatus {
    Ok, InvalidRule, NotConfigured, GlobalTimezoneChanged,
    InvalidDate, InvalidTime, NonexistentLocalTime, ConversionFailed, EnvironmentError
};

// Serialized task only: configure owns process-global TZ/tzset, not a per-object
// timezone. No other task may call setenv(TZ), tzset, mktime or timezone conversion
// concurrently. RTC raw UTC decoding is independent of this helper.
class Timezone {
public:
    // Supported bounded POSIX grammar:
    // std offset [dst [offset],start[/time],end[/time]]
    // Names: >=3 ASCII letters, or angle-bracketed >=3 alphanumeric/+/- chars.
    // Offset hours 0..24, transition hours 0..167, optional sign; :mm[:ss]
    // uses two-digit minute/second fields 00..59. Rules: J1..365, 0..365,
    // M1..12.1..5.0..6. Explicit DST rules are required (no host default rules).
    // Zoneinfo paths, colon-prefixed file syntax and whitespace are unsupported.
    static bool validate_rule(std::string_view rule);
    TimezoneStatus configure(std::string_view rule);
    const char* rule() const { return rule_.data(); }
    // Civil dates 1970..9999; ordered day identity YYYYMMDD. The caller's persisted
    // AlarmMemory MUST use this same identity scheme, not epoch-day serials.
    // Gap: output.valid=false. Fold: choose earliest matching UTC occurrence.
    // Revision is copied unchanged from Engine::snapshot().alarm_revision.
    TimezoneStatus resolve(CivilDate date, unsigned hour, unsigned minute,
                           std::uint32_t revision, DailyOccurrence& output) const;
    TimezoneStatus local_date(std::int64_t utc_seconds, CivilDate& output) const;
    TimezoneStatus resolve_for_utc(std::int64_t utc_seconds, unsigned hour, unsigned minute,
                                  std::uint32_t revision, DailyOccurrence& output) const;
private:
    TimezoneStatus active() const;
    bool configured_ = false;
    std::array<char, 64> rule_{};
};
}
