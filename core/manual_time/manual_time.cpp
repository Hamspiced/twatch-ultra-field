// SPDX-License-Identifier: GPL-3.0-only
#include "manual_time.hpp"
#include "timezone.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <limits>

namespace manual_time {
namespace {
bool leap(unsigned year) { return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0); }
unsigned days(unsigned year, unsigned month) {
    constexpr unsigned lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return month >= 1 && month <= 12 ? lengths[month - 1] + (month == 2 && leap(year) ? 1u : 0u) : 0;
}
std::optional<Utc> utc_civil(Civil civil) {
    if (!valid_civil(civil)) return {};
    Utc total = 0;
    for (unsigned year = 1970; year < civil.year; ++year) total += leap(year) ? 366 : 365;
    for (unsigned month = 1; month < civil.month; ++month) total += days(civil.year, month);
    return (total + civil.day - 1) * 86400 + civil.hour * 3600 + civil.minute * 60 + civil.second;
}
bool digits(std::string_view text, unsigned& result) {
    result = 0;
    for (const auto c : text) {
        if (c < '0' || c > '9') return false;
        result = result * 10 + static_cast<unsigned>(c - '0');
    }
    return !text.empty();
}
bool same(const std::tm& back, Civil civil) {
    return back.tm_year == static_cast<int>(civil.year) - 1900 &&
        back.tm_mon == static_cast<int>(civil.month) - 1 && back.tm_mday == static_cast<int>(civil.day) &&
        back.tm_hour == static_cast<int>(civil.hour) && back.tm_min == static_cast<int>(civil.minute) &&
        back.tm_sec == static_cast<int>(civil.second);
}
class ZoneGuard {
public:
    bool set(std::string_view zone) {
        const auto* current = std::getenv("TZ");
        existed_ = current != nullptr;
        if (current) {
            std::size_t length = 0;
            while (length < previous_.size() && current[length]) ++length;
            if (length == previous_.size()) return false;
            std::memcpy(previous_.data(), current, length);
        }
        std::array<char, 64> value{};
        std::copy(zone.begin(), zone.end(), value.begin());
        if (::setenv("TZ", value.data(), 1) != 0) return false;
        ::tzset();
        active_ = true;
        return true;
    }
    bool restore() {
        if (!active_) return true;
        const auto status = existed_ ? ::setenv("TZ", previous_.data(), 1) : ::unsetenv("TZ");
        if (status != 0) return false;
        ::tzset();
        active_ = false;
        return true;
    }
    ~ZoneGuard() { restore(); }
private:
    std::array<char, 64> previous_{};
    bool existed_ = false, active_ = false;
};
bool matches(Utc actual, Utc expected) {
    return watch_time::valid_utc(actual) && actual >= expected - 1 && actual <= expected + 1;
}
} // namespace

bool valid_civil(Civil civil) {
    return civil.year >= 2020 && civil.year <= 2099 && civil.day >= 1 &&
        civil.day <= days(civil.year, civil.month) && civil.hour < 24 && civil.minute < 60 && civil.second < 60;
}
Error parse_form(std::string_view date, std::string_view time, std::string_view zone,
                 Fold fold, Basis basis, Request& output) {
    Request request;
    if (date.size() != 10 || date[4] != '-' || date[7] != '-' ||
        !digits(date.substr(0, 4), request.civil.year) || !digits(date.substr(5, 2), request.civil.month) ||
        !digits(date.substr(8, 2), request.civil.day)) return Error::InvalidDate;
    if (time.size() != 8 || time[2] != ':' || time[5] != ':' ||
        !digits(time.substr(0, 2), request.civil.hour) || !digits(time.substr(3, 2), request.civil.minute) ||
        !digits(time.substr(6, 2), request.civil.second)) return Error::InvalidTime;
    if (request.civil.hour > 23 || request.civil.minute > 59 || request.civil.second > 59) return Error::InvalidTime;
    if (!valid_civil(request.civil)) return Error::InvalidDate;
    if (!timepieces::Timezone::validate_rule(zone)) return Error::InvalidZone;
    if (fold > Fold::Later || basis > Basis::Utc) return Error::InvalidTime;
    request.timezone.fill(0);
    std::copy(zone.begin(), zone.end(), request.timezone.begin());
    request.fold = fold;
    request.basis = basis;
    output = request;
    return Error::None;
}
Resolution resolve(const Request& request) {
    Resolution result;
    auto reject = [&](Error error) { result.error = error; return result; };
    if (request.civil.hour > 23 || request.civil.minute > 59 || request.civil.second > 59) return reject(Error::InvalidTime);
    if (!valid_civil(request.civil)) return reject(Error::InvalidDate);
    const auto end = std::find(request.timezone.begin(), request.timezone.end(), '\0');
    if (end == request.timezone.end() ||
        !timepieces::Timezone::validate_rule(std::string_view(request.timezone.data(), end - request.timezone.begin()))) return reject(Error::InvalidZone);
    if (request.fold > Fold::Later || request.basis > Basis::Utc) return reject(Error::InvalidTime);
    if (request.basis == Basis::Utc) {
        const auto utc = utc_civil(request.civil);
        if (!utc || !watch_time::valid_utc(*utc)) return reject(Error::OutOfRange);
        result.candidates[0] = *utc;
        result.count = 1;
        result.selected = utc;
        return result;
    }
    ZoneGuard guard;
    if (!guard.set(std::string_view(request.timezone.data(), end - request.timezone.begin()))) return reject(Error::Environment);
    bool outside_range = false;
    for (const int dst : {0, 1}) {
        std::tm value{};
        value.tm_year = static_cast<int>(request.civil.year) - 1900;
        value.tm_mon = static_cast<int>(request.civil.month) - 1;
        value.tm_mday = static_cast<int>(request.civil.day);
        value.tm_hour = static_cast<int>(request.civil.hour);
        value.tm_min = static_cast<int>(request.civil.minute);
        value.tm_sec = static_cast<int>(request.civil.second);
        value.tm_isdst = dst;
        errno = 0;
        const auto epoch = std::mktime(&value);
        if (epoch == static_cast<std::time_t>(-1) && errno == EOVERFLOW) {
            outside_range = true;
            continue;
        }
        std::tm back{};
        if (!::localtime_r(&epoch, &back) || !same(back, request.civil)) continue;
        const auto utc = static_cast<Utc>(epoch);
        if (!watch_time::valid_utc(utc)) { outside_range = true; continue; }
        if (result.count == 0 || result.candidates[0] != utc) result.candidates[result.count++] = utc;
    }
    if (!guard.restore()) return reject(Error::Environment);
    if (result.count == 0) return reject(outside_range ? Error::OutOfRange : Error::Gap);
    if (result.count == 2 && result.candidates[0] > result.candidates[1]) std::swap(result.candidates[0], result.candidates[1]);
    if (result.count == 2 && request.fold == Fold::Unspecified) return reject(Error::FoldChoiceRequired);
    result.selected = result.candidates[request.fold == Fold::Later && result.count == 2 ? 1 : 0];
    return result;
}
Error local_civil(Utc utc, std::string_view zone, Civil& output) {
    if (!watch_time::valid_utc(utc)) return Error::OutOfRange;
    if constexpr (sizeof(std::time_t) < sizeof(Utc)) {
        if (utc > static_cast<Utc>(std::numeric_limits<std::time_t>::max())) return Error::OutOfRange;
    }
    if (!timepieces::Timezone::validate_rule(zone)) return Error::InvalidZone;
    ZoneGuard guard;
    if (!guard.set(zone)) return Error::Environment;
    const auto epoch = static_cast<std::time_t>(utc);
    std::tm local{};
    const bool ok = ::localtime_r(&epoch, &local) != nullptr;
    if (!guard.restore()) return Error::Environment;
    if (!ok) return Error::Environment;
    Civil candidate{static_cast<unsigned>(local.tm_year + 1900), static_cast<unsigned>(local.tm_mon + 1),
        static_cast<unsigned>(local.tm_mday), static_cast<unsigned>(local.tm_hour),
        static_cast<unsigned>(local.tm_min), static_cast<unsigned>(local.tm_sec)};
    if (!valid_civil(candidate)) return Error::OutOfRange;
    output = candidate;
    return Error::None;
}
const char* source_text(Source source) {
    switch (source) {
    case Source::Unset: return "Unset";
    case Source::RtcHoldover: return "RTC holdover";
    case Source::Gps: return "GPS";
    case Source::Manual: return "Manual";
    }
    return "Unknown";
}
const char* error_text(Error error) {
    switch (error) {
    case Error::None: return "Ready";
    case Error::InvalidDate: return "Invalid calendar date (2020-2099)";
    case Error::InvalidTime: return "Use HH:MM:SS (00:00:00-23:59:59)";
    case Error::InvalidZone: return "Invalid POSIX timezone rule";
    case Error::Gap: return "This local time does not exist (DST gap)";
    case Error::FoldChoiceRequired: return "This time occurs twice: choose Earlier or Later";
    case Error::OutOfRange: return "UTC is outside supported RTC range";
    case Error::Environment: return "Timezone conversion unavailable";
    case Error::RtcWrite: return "RTC write failed; time was not saved";
    case Error::RtcRead: return "RTC readback failed";
    case Error::RtcMismatch: return "RTC readback does not match";
    case Error::SdkWrite: return "RTC changed, but system clock write failed";
    case Error::SdkRead: return "RTC changed, but system clock readback failed";
    case Error::SdkMismatch: return "System clock readback does not match RTC";
    case Error::Timeout: return "Clock operation timed out";
    case Error::ClockReset: return "Monotonic clock reset; retry setting time";
    case Error::Cancelled: return "Cancelled";
    case Error::QueueFull: return "Command queue full; retry";
    case Error::Storage: return "Manual time active, but settings were not saved";
    }
    return "Unknown error";
}
std::optional<Utc> write_value(Action action, Mono now) {
    if ((action.kind != ActionKind::WriteRtc && action.kind != ActionKind::WriteSdk) ||
        !watch_time::valid_utc(action.utc) ||
        now < action.reference_ms || now - action.reference_ms >= 10000) return {};
    const auto value = action.utc + static_cast<Utc>((now - action.reference_ms) / 1000);
    return watch_time::valid_utc(value) ? std::optional<Utc>(value) : std::nullopt;
}
void Commit::next(ActionKind kind, Utc utc, Mono at) { snapshot_.pending = {kind, next_token_++, utc, at}; }
void Commit::fail(Error error) {
    snapshot_.pending = {};
    snapshot_.error = error;
    snapshot_.invalidate_context = snapshot_.rtc_touched;
}
bool Commit::begin(Utc utc, Mono now) {
    if (!watch_time::valid_utc(utc) || snapshot_.pending.kind != ActionKind::None || success_ ||
        next_token_ > std::numeric_limits<std::uint64_t>::max() - 8) return false;
    snapshot_ = {};
    requested_utc_ = utc;
    began_ = previous_ = now;
    transaction_ = next_token_;
    snapshot_.rtc_touched = true; // An issued write may change hardware even if its acknowledgement fails.
    next(ActionKind::WriteRtc, utc, now);
    return true;
}
void Commit::tick(Mono now) {
    if (snapshot_.pending.kind == ActionKind::None) return;
    if (now < previous_) fail(Error::ClockReset);
    else if (now - began_ >= 10000) fail(Error::Timeout);
    previous_ = now;
}
bool Commit::reply(Reply reply, Mono now) {
    tick(now);
    const auto pending = snapshot_.pending;
    if (pending.kind == ActionKind::None || reply.token != pending.token) return false;
    switch (pending.kind) {
    case ActionKind::WriteRtc:
        if (!reply.ok) { fail(Error::RtcWrite); break; }
        snapshot_.rtc_touched = true;
        next(ActionKind::ReadRtc);
        break;
    case ActionKind::ReadRtc:
        if (!reply.ok || !reply.readback) { fail(Error::RtcRead); break; }
        if (!matches(*reply.readback, requested_utc_ + static_cast<Utc>((now - began_) / 1000))) { fail(Error::RtcMismatch); break; }
        verified_rtc_ = *reply.readback;
        rtc_at_ = now;
        snapshot_.sdk_touched = true;
        next(ActionKind::WriteSdk, verified_rtc_, rtc_at_);
        break;
    case ActionKind::WriteSdk:
        if (!reply.ok) { fail(Error::SdkWrite); break; }
        snapshot_.sdk_touched = true;
        next(ActionKind::ReadSdk);
        break;
    case ActionKind::ReadSdk:
        if (!reply.ok || !reply.readback) { fail(Error::SdkRead); break; }
        if (!matches(*reply.readback, verified_rtc_ + static_cast<Utc>((now - rtc_at_) / 1000))) { fail(Error::SdkMismatch); break; }
        snapshot_.pending = {};
        snapshot_.complete = true;
        success_ = AcceptedManual{*reply.readback, now, transaction_};
        break;
    case ActionKind::None: return false;
    }
    return true;
}
void Commit::cancel() {
    if (snapshot_.pending.kind != ActionKind::None) fail(Error::Cancelled);
}
std::optional<AcceptedManual> Commit::take_success() {
    const auto value = success_;
    success_.reset();
    return value;
}
bool valid_metadata(const Metadata& metadata) {
    if (metadata.source > Source::Manual) return false;
    return metadata.source == Source::Manual
        ? metadata.has_manual_anchor && watch_time::valid_utc(metadata.manual_anchor_utc)
        : !metadata.has_manual_anchor && metadata.manual_anchor_utc == 0;
}
} // namespace manual_time
