// SPDX-License-Identifier: GPL-3.0-only
#include "timezone.hpp"
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>

namespace timepieces {
namespace {
bool digit(char c) { return c >= '0' && c <= '9'; }
bool letter(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
class Parser {
public:
    explicit Parser(std::string_view text) : text_(text) {}
    bool parse() {
        if (text_.empty() || text_.size() > 63 || !name() || !hms(24, 2)) return false;
        if (end()) return true;
        if (!name()) return false;
        if (peek() != ',' && !hms(24, 2)) return false;
        return take(',') && transition() && take(',') && transition() && end();
    }
private:
    bool end() const { return cursor_ == text_.size(); }
    char peek() const { return end() ? '\0' : text_[cursor_]; }
    bool take(char c) {
        if (peek() != c) return false;
        ++cursor_;
        return true;
    }
    bool number(unsigned low, unsigned high, unsigned max_digits, unsigned exact_digits = 0) {
        unsigned value = 0, count = 0;
        while (digit(peek())) {
            const auto next = static_cast<unsigned>(peek() - '0');
            if (++count > max_digits || value > high / 10 ||
                (value == high / 10 && next > high % 10)) return false;
            value = value * 10 + next;
            ++cursor_;
        }
        return count && (!exact_digits || count == exact_digits) && value >= low && value <= high;
    }
    bool name() {
        unsigned count = 0;
        if (take('<')) {
            while (letter(peek()) || digit(peek()) || peek() == '+' || peek() == '-') {
                ++count;
                ++cursor_;
            }
            return count >= 3 && take('>');
        }
        while (letter(peek())) { ++count; ++cursor_; }
        return count >= 3;
    }
    bool hms(unsigned max_hour, unsigned hour_digits) {
        if (peek() == '+' || peek() == '-') ++cursor_;
        if (!number(0, max_hour, hour_digits)) return false;
        if (take(':')) {
            if (!number(0, 59, 2, 2)) return false;
            if (take(':') && !number(0, 59, 2, 2)) return false;
        }
        return true;
    }
    bool transition() {
        if (take('M')) {
            if (!number(1, 12, 2) || !take('.') || !number(1, 5, 1) ||
                !take('.') || !number(0, 6, 1)) return false;
        } else if (take('J')) {
            if (!number(1, 365, 3)) return false;
        } else if (!number(0, 365, 3)) return false;
        return !take('/') || hms(167, 3);
    }
    std::string_view text_;
    std::size_t cursor_ = 0;
};
bool valid_date(CivilDate date) {
    if (date.year < 1970 || date.year > 9999 || date.month < 1 || date.month > 12) return false;
    constexpr unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = date.year % 4 == 0 && (date.year % 100 != 0 || date.year % 400 == 0);
    const auto limit = days[date.month - 1] + (date.month == 2 && leap ? 1u : 0u);
    return date.day >= 1 && date.day <= limit;
}
bool to_time(std::int64_t utc, std::time_t& result) {
    static_assert(sizeof(std::time_t) <= sizeof(std::int64_t), "time_t wider than supported UTC");
    if constexpr (!std::numeric_limits<std::time_t>::is_signed) {
        if (utc < 0) return false;
    }
    if constexpr (sizeof(std::time_t) < sizeof(std::int64_t)) {
        if (utc < static_cast<std::int64_t>(std::numeric_limits<std::time_t>::lowest()) ||
            utc > static_cast<std::int64_t>(std::numeric_limits<std::time_t>::max())) return false;
    }
    result = static_cast<std::time_t>(utc);
    return true;
}
bool from_time(std::time_t value, std::int64_t& result) {
    if constexpr (!std::numeric_limits<std::time_t>::is_signed) {
        if (value > static_cast<std::time_t>(std::numeric_limits<std::int64_t>::max())) return false;
    }
    result = static_cast<std::int64_t>(value);
    return true;
}
}

bool Timezone::validate_rule(std::string_view rule) { return Parser(rule).parse(); }

TimezoneStatus Timezone::configure(std::string_view rule) {
    if (!validate_rule(rule)) return TimezoneStatus::InvalidRule;
    std::array<char, 64> copy{};
    std::memcpy(copy.data(), rule.data(), rule.size());
    if (::setenv("TZ", copy.data(), 1) != 0) return TimezoneStatus::EnvironmentError;
    ::tzset();
    rule_ = copy;
    configured_ = true;
    return TimezoneStatus::Ok;
}

TimezoneStatus Timezone::active() const {
    if (!configured_) return TimezoneStatus::NotConfigured;
    const char* current = std::getenv("TZ");
    return current && std::strcmp(current, rule_.data()) == 0 ?
           TimezoneStatus::Ok : TimezoneStatus::GlobalTimezoneChanged;
}

TimezoneStatus Timezone::resolve(CivilDate date, unsigned hour, unsigned minute,
                                 std::uint32_t revision, DailyOccurrence& output) const {
    output = {};
    const auto status = active();
    if (status != TimezoneStatus::Ok) return status;
    if (!valid_date(date)) return TimezoneStatus::InvalidDate;
    if (hour > 23 || minute > 59) return TimezoneStatus::InvalidTime;
    output.day_id = static_cast<std::int64_t>(date.year) * 10000 + date.month * 100 + date.day;
    output.config_revision = revision;
    bool conversion_error = false;
    for (const int dst : {0, 1}) {
        std::tm request{};
        request.tm_year = date.year - 1900;
        request.tm_mon = static_cast<int>(date.month) - 1;
        request.tm_mday = static_cast<int>(date.day);
        request.tm_hour = static_cast<int>(hour);
        request.tm_min = static_cast<int>(minute);
        request.tm_isdst = dst;
        errno = 0;
        const std::time_t candidate = std::mktime(&request);
        if (candidate == static_cast<std::time_t>(-1) && errno == EOVERFLOW) {
            conversion_error = true;
            continue;
        }
        std::tm back{};
        if (!::localtime_r(&candidate, &back)) { conversion_error = true; continue; }
        if (back.tm_year != date.year - 1900 || back.tm_mon != static_cast<int>(date.month) - 1 ||
            back.tm_mday != static_cast<int>(date.day) || back.tm_hour != static_cast<int>(hour) ||
            back.tm_min != static_cast<int>(minute) || back.tm_sec != 0) continue;
        std::int64_t utc = 0;
        if (!from_time(candidate, utc)) { conversion_error = true; continue; }
        if (!output.valid || utc < output.due_utc_seconds) {
            output.valid = true;
            output.due_utc_seconds = utc;
        }
    }
    return output.valid ? TimezoneStatus::Ok :
           conversion_error ? TimezoneStatus::ConversionFailed : TimezoneStatus::NonexistentLocalTime;
}

TimezoneStatus Timezone::local_date(std::int64_t utc, CivilDate& output) const {
    output = {};
    const auto status = active();
    if (status != TimezoneStatus::Ok) return status;
    std::time_t candidate{};
    std::tm local{};
    if (!to_time(utc, candidate) || !::localtime_r(&candidate, &local))
        return TimezoneStatus::ConversionFailed;
    // Check libc's year before adding 1900 to avoid integer overflow at extremes.
    if (local.tm_year < 70 || local.tm_year > 8099) return TimezoneStatus::InvalidDate;
    output = {local.tm_year + 1900, static_cast<unsigned>(local.tm_mon + 1),
              static_cast<unsigned>(local.tm_mday)};
    return valid_date(output) ? TimezoneStatus::Ok : TimezoneStatus::InvalidDate;
}

TimezoneStatus Timezone::resolve_for_utc(std::int64_t utc, unsigned hour, unsigned minute,
                                        std::uint32_t revision, DailyOccurrence& output) const {
    output = {};
    CivilDate date;
    const auto status = local_date(utc, date);
    return status == TimezoneStatus::Ok ? resolve(date, hour, minute, revision, output) : status;
}
}
