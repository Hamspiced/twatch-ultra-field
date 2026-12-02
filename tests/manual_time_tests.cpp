// SPDX-License-Identifier: GPL-3.0-only
#include "manual_time.hpp"
#include "state_codec.hpp"
#include "timezone.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>

using namespace manual_time;
namespace {
unsigned checks = 0;
void check(bool ok, int line) {
    ++checks;
    if (!ok) { std::cerr << "Check failed at line " << line << '\n'; std::exit(1); }
}
void checksum(Encoded& bytes) {
    std::uint32_t value = 0xffffffff;
    for (unsigned i = 0; i < 140; ++i) {
        value ^= bytes[i];
        for (unsigned j = 0; j < 8; ++j) value = (value >> 1) ^ ((value & 1) ? 0xedb88320 : 0);
    }
    value ^= 0xffffffff;
    for (unsigned i = 0; i < 4; ++i) bytes[140 + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), __LINE__)
constexpr Utc base = 1760000000;
constexpr auto hour = watch_time::hour_ms;
constexpr const char* eastern = "EST5EDT,M3.2.0/2,M11.1.0/2";
Request request(std::string_view date, std::string_view time, const char* zone = "UTC0",
                Fold fold = Fold::Unspecified, Basis basis = Basis::Local) {
    Request result;
    CHECK(parse_form(date, time, zone, fold, basis, result) == Error::None);
    return result;
}
SyncInput at(Mono now, std::optional<Utc> utc = base) {
    SyncInput input;
    input.now_ms = now;
    input.rtc_utc = utc;
    return input;
}
void conversion() {
    CHECK(!valid_civil({2026,2,29,0,0,0}));
    CHECK(valid_civil({2024,2,29,23,59,59}));
    CHECK(!valid_civil({2099,13,1,0,0,0}));
    CHECK(!valid_civil({2026,1,0,0,0,0}));
    CHECK(!valid_civil({2026,1,1,24,0,0}));
    CHECK(!valid_civil({2026,1,1,23,59,60}));
    Request untouched;
    untouched.civil.year = 2033;
    CHECK(parse_form("2026-02-30", "01:02:03", "UTC0", {}, {}, untouched) == Error::InvalidDate);
    CHECK(untouched.civil.year == 2033);
    CHECK(parse_form("2026-01-01", "99:02:03", "UTC0", {}, {}, untouched) == Error::InvalidTime);
    CHECK(parse_form("2026-01-01", "01:02:03", "America/New_York", {}, {}, untouched) == Error::InvalidZone);
    CHECK(parse_form("2026-01-01junk", "01:02:03", "UTC0", {}, {}, untouched) == Error::InvalidDate);
    auto utc = resolve(request("2026-01-01", "00:00:00", eastern, {}, Basis::Utc));
    CHECK(utc.selected == 1767225600 && utc.count == 1);
    auto local = resolve(request("2026-01-01", "00:00:00", eastern));
    CHECK(local.selected == 1767243600);
    CHECK(resolve(request("2026-03-08", "02:30:00", eastern)).error == Error::Gap);
    auto fold = resolve(request("2026-11-01", "01:30:00", eastern));
    CHECK(fold.error == Error::FoldChoiceRequired && !fold.selected && fold.count == 2);
    const auto earlier = resolve(request("2026-11-01", "01:30:00", eastern, Fold::Earlier));
    const auto later = resolve(request("2026-11-01", "01:30:00", eastern, Fold::Later));
    CHECK(earlier.selected && later.selected && *later.selected - *earlier.selected == 3600);
    constexpr auto lord_howe = "LHST-10:30LHDT-11,M10.1.0/2,M4.1.0/2";
    CHECK(resolve(request("2026-10-04", "02:15:00", lord_howe)).error == Error::Gap);
    fold = resolve(request("2026-04-05", "01:45:00", lord_howe));
    CHECK(fold.error == Error::FoldChoiceRequired && fold.candidates[1] - fold.candidates[0] == 1800);
    CHECK(resolve(request("2020-01-01", "00:00:00", "XXX-14")).error == Error::OutOfRange);
    ::setenv("TZ", "UTC0", 1); ::tzset();
    timepieces::Timezone active;
    CHECK(active.configure("UTC0") == timepieces::TimezoneStatus::Ok);
    resolve(request("2026-11-01", "01:30:00", eastern, Fold::Later));
    CHECK(std::string(std::getenv("TZ")) == "UTC0");
    timepieces::DailyOccurrence occurrence;
    CHECK(active.resolve({2026,1,1}, 7, 0, 1, occurrence) == timepieces::TimezoneStatus::Ok);
    ::unsetenv("TZ"); ::tzset();
    resolve(request("2026-01-01", "12:00:00", eastern));
    CHECK(std::getenv("TZ") == nullptr);
    ::setenv("TZ", "UTC0", 1); ::tzset();
    Civil back;
    CHECK(local_civil(*later.selected, eastern, back) == Error::None);
    CHECK(back.year == 2026 && back.month == 11 && back.day == 1 && back.hour == 1 && back.minute == 30);
    for (unsigned year = 2020; year <= 2099; ++year) {
        for (unsigned month = 1; month <= 12; ++month) {
            Request r;
            r.civil = {year,month,1,12,34,56};
            r.basis = Basis::Utc;
            const auto out = resolve(r);
            CHECK(out.selected);
            CHECK(local_civil(*out.selected, "UTC0", back) == Error::None);
            CHECK(back.year == year && back.month == month && back.day == 1 && back.second == 56);
        }
    }
}
void commit() {
    Commit transaction;
    CHECK(!transaction.begin(0, 0));
    CHECK(!write_value({ActionKind::WriteRtc,1,std::numeric_limits<Utc>::max(),0},1));
    CHECK(transaction.begin(base, 100));
    const auto first = transaction.snapshot().pending;
    CHECK(first.kind == ActionKind::WriteRtc && write_value(first, 2100) == base + 2);
    CHECK(!transaction.reply({first.token + 1, true, {}}, 100));
    CHECK(!transaction.begin(base, 100));
    CHECK(transaction.reply({first.token, true, {}}, 2100));
    auto action = transaction.snapshot().pending;
    CHECK(action.kind == ActionKind::ReadRtc);
    CHECK(!transaction.reply({first.token, true, base}, 2100)); // Old write reply cannot advance read.
    CHECK(transaction.reply({action.token, true, base + 2}, 2100));
    action = transaction.snapshot().pending;
    CHECK(action.kind == ActionKind::WriteSdk && write_value(action, 4100) == base + 4);
    CHECK(transaction.reply({action.token, true, {}}, 4100));
    action = transaction.snapshot().pending;
    CHECK(transaction.reply({action.token, true, base + 4}, 4100));
    CHECK(transaction.snapshot().complete && !transaction.snapshot().invalidate_context);
    const auto accepted = transaction.take_success();
    CHECK(accepted && accepted->utc == base + 4 && accepted->at_ms == 4100);
    CHECK(!transaction.take_success());
    for (unsigned failure = 0; failure < 6; ++failure) {
        Commit t;
        t.begin(base, 0);
        auto a = t.snapshot().pending;
        if (failure == 0) t.reply({a.token, false, {}}, 1);
        else {
            t.reply({a.token, true, {}}, 1);
            a = t.snapshot().pending;
            if (failure == 1) t.reply({a.token, false, {}}, 2);
            else if (failure == 2) t.reply({a.token, true, base + 100}, 2);
            else {
                t.reply({a.token, true, base}, 2);
                a = t.snapshot().pending;
                if (failure == 3) t.reply({a.token, false, {}}, 3);
                else {
                    t.reply({a.token, true, {}}, 3);
                    a = t.snapshot().pending;
                    t.reply({a.token, failure != 4, base + 100}, 4);
                }
            }
        }
        CHECK(t.snapshot().error != Error::None && !t.take_success());
        CHECK(t.snapshot().invalidate_context);
    }
    Commit timed;
    timed.begin(base, 0);
    timed.tick(9999); CHECK(timed.snapshot().error == Error::None);
    timed.tick(10000); CHECK(timed.snapshot().error == Error::Timeout);
    CHECK(timed.begin(base, 20000));
    timed.tick(19999); CHECK(timed.snapshot().error == Error::ClockReset);
    CHECK(timed.begin(base, 30000));
    timed.cancel(); CHECK(timed.snapshot().error == Error::Cancelled);
}
void hold() {
    for (unsigned hours : {24,48}) {
        watch_time::Config config;
        config.routine_interval_ms = hours * hour;
        config.acquisition_timeout_ms = 100;
        config.retry_backoff_ms = 200;
        const watch_time::PersistedState old{1,true,base - 3 * 86400};
        Service service(config, old, {Source::Gps,false,0});
        CHECK(service.update(at(0)).gnss_power_requested); // Already overdue.
        service.set_manual_busy(true);
        auto blocked = at(500);
        blocked.sync_now = true;
        blocked.gnss = watch_time::GnssSample{true,base,500};
        const auto during = service.update(blocked);
        CHECK(!during.gps_proposal && !during.gnss_power_requested && during.source == Source::RtcHoldover);
        CHECK(service.manual_applied({base,1000,1}));
        auto input = at(1000);
        input.gnss = watch_time::GnssSample{true,base + 5,1000};
        auto out = service.update(input);
        CHECK(out.source == Source::Manual && out.routine_held && !out.gnss_power_requested && !out.gps_proposal);
        CHECK(out.persistence_dirty && service.gps_state().last_success_utc == old.last_success_utc);
        out = service.update(at(1000 + hours * hour - 1, base + static_cast<Utc>(hours * 3600) - 1));
        CHECK(out.routine_hold_remaining_ms == 1 && !out.gnss_power_requested);
        const auto due = 1000 + hours * hour;
        CHECK(service.update(at(due, base + hours * 3600)).gnss_power_requested);
        CHECK(!service.update(at(due + 100, base + hours * 3600)).gnss_power_requested);
        CHECK(!service.update(at(due + 299, base + hours * 3600)).gnss_power_requested);
        CHECK(service.update(at(due + 300, base + hours * 3600)).gnss_power_requested);
        Service reboot(config, old, {Source::Manual,true,base});
        out = reboot.update(at(0, base + static_cast<Utc>(hours * 3600) - 3600));
        CHECK(out.source == Source::Manual && out.routine_hold_remaining_ms == hour);
        CHECK(reboot.update(at(hour, base + hours * 3600)).gnss_power_requested);
    }
    Service clock_changes({}, {1,true,base + 86400}, {Source::Manual,true,base});
    CHECK(clock_changes.update(at(0, base + 23 * 3600)).routine_hold_remaining_ms == hour);
    CHECK(clock_changes.update(at(1000, base - 86400)).routine_hold_remaining_ms == hour - 1000);
    CHECK(clock_changes.update(at(2000, base + 5 * 86400)).routine_hold_remaining_ms == hour - 2000);
    CHECK(clock_changes.update(at(hour, base + 5 * 86400)).gnss_power_requested);
    Service unset({}, {}, {Source::Manual,true,base});
    auto out = unset.update(at(0, {}));
    CHECK(out.source == Source::Unset && out.gnss_power_requested && !out.routine_held);
    Service explicit_sync({}, {1,true,base - 5 * 86400}, {Source::Manual,true,base});
    auto input = at(0);
    input.sync_now = true;
    CHECK(explicit_sync.update(input).gnss_power_requested);
    input = at(1);
    CHECK(explicit_sync.update(input).gnss_power_requested); // One pulse overrides whole acquisition.
    input = at(2);
    input.gnss = watch_time::GnssSample{true,base + 100,2};
    out = explicit_sync.update(input);
    CHECK(out.gps_proposal && out.source == Source::Manual && !out.gnss_power_requested);
    CHECK(explicit_sync.gps_state().last_success_utc == base - 5 * 86400);
    const auto proposal = *out.gps_proposal;
    CHECK(!explicit_sync.gps_applied(proposal.token + 1, base + 100, 2));
    CHECK(!explicit_sync.gps_applied(proposal.token, base + 1000, 2));
    CHECK(explicit_sync.gps_applied(proposal.token, base + 100, 2));
    out = explicit_sync.update(at(3, base + 100));
    CHECK(out.source == Source::Gps && out.persistence_dirty && !explicit_sync.metadata().has_manual_anchor);
    CHECK(explicit_sync.gps_state().last_success_utc == base + 100);
    Service suppressed({}, {}, {Source::Manual,true,base});
    input = at(0);
    input.sync_now = true;
    input.low_battery = true;
    CHECK(!suppressed.update(input).gnss_power_requested);
    input = at(1);
    CHECK(suppressed.update(input).gnss_power_requested);
    Service changed({}, {}, {Source::Manual,true,base});
    changed.update(at(0,base + 30 * 3600));
    CHECK(changed.set_interval_hours(48));
    CHECK(changed.update(at(1,base + 30 * 3600)).routine_hold_remaining_ms == 18 * hour - 1);
    CHECK(!changed.set_interval_hours(36));
    changed.invalidate_source();
    CHECK(changed.update(at(2)).source == Source::RtcHoldover);
    CHECK(!changed.metadata().has_manual_anchor);
    watch_time::Config short_retry;
    short_retry.retry_backoff_ms = 200;
    Service pending(short_retry, {}, {Source::Manual,true,base});
    input = at(0);
    input.sync_now = true;
    input.gnss = watch_time::GnssSample{true,base,0};
    auto proposed = pending.update(input);
    CHECK(proposed.gps_proposal && pending.metadata().source == Source::Manual);
    CHECK(!pending.gps_state().has_last_success);
    CHECK(pending.update(at(9999)).gps_proposal);
    const auto expired = pending.update(at(10000));
    CHECK(!expired.gps_proposal && expired.error == Error::Timeout && !expired.gnss_power_requested);
    CHECK(pending.metadata().source == Source::Manual && !pending.gps_state().has_last_success);
    CHECK(!pending.gps_applied(proposed.gps_proposal->token,base,10001));
    CHECK(pending.update(at(10200)).gnss_power_requested);
}
void migration() {
    watch_state::State old;
    old.settings.set_timezone_rule(eastern);
    old.settings.set_gps_interval(48);
    old.settings.set_brightness(80);
    old.alarm = {true,23,59,15,300};
    old.alarm_memory = {true,20261101};
    old.clock = {1,true,base - 86400};
    watch_state::Encoded legacy;
    CHECK(watch_state::encode(old, legacy) == watch_state::Status::Ok);
    State migrated;
    const auto status = decode(legacy.data(), legacy.size(), migrated);
    CHECK(status.code == CodecStatus::Ok && status.migrated_v1);
    CHECK(migrated.manual.source == Source::Gps && !migrated.manual.has_manual_anchor);
    CHECK(migrated.watch.alarm_memory.day_id == 20261101);
    CHECK(migrated.watch.settings.gps_interval_hours == 48 && migrated.watch.settings.brightness_percent == 80);
    migrated.manual = {Source::Manual,true,base};
    Encoded encoded;
    CHECK(encode(migrated, encoded) == CodecStatus::Ok);
    CHECK(std::equal(legacy.begin(), legacy.end(), encoded.begin() + 8)); // Exact112B survives.
    State restored;
    CHECK(decode(encoded.data(), encoded.size(), restored).code == CodecStatus::Ok);
    CHECK(restored.manual.source == Source::Manual && restored.manual.manual_anchor_utc == base);
    CHECK(restored.watch.clock.last_success_utc == old.clock.last_success_utc);
    CHECK(std::string(restored.watch.settings.timezone_rule.data()) == eastern);
    for (const auto field : {120,121,122,132}) {
        auto invalid = encoded;
        invalid[field] = 255;
        checksum(invalid);
        CHECK(decode(invalid.data(),invalid.size(),restored).code != CodecStatus::Ok);
        CHECK(restored.manual.source == Source::Manual);
    }
    for (std::size_t offset = 0; offset < encoded.size(); ++offset) {
        auto broken = encoded;
        broken[offset] ^= 1;
        State unchanged = restored;
        CHECK(decode(broken.data(), broken.size(), unchanged).code != CodecStatus::Ok);
        CHECK(unchanged.manual.manual_anchor_utc == base && unchanged.watch.alarm_memory.day_id == 20261101);
    }
    auto untouched = encoded;
    restored.manual.has_manual_anchor = false;
    CHECK(encode(restored, encoded) == CodecStatus::InvalidMetadata && encoded == untouched);
    CHECK(decode(nullptr, 144, restored).code == CodecStatus::NullBuffer);
    CHECK(decode(legacy.data(), 111, restored).code == CodecStatus::InvalidSize);
    timepieces::Engine pieces;
    CHECK(pieces.configure_alarm(migrated.watch.alarm));
    pieces.restore_alarm_memory(migrated.watch.alarm_memory);
    const auto revision = pieces.snapshot().alarm_revision;
    CHECK(!pieces.tick(0, base, {true,20261101,base,revision}).daily_alarm);
    CHECK(!pieces.tick(1,base,{true,20261101,base,revision}).daily_alarm);
    CHECK(!pieces.snapshot().ringing);
    pieces.start_countdown(10000);
    pieces.start_stopwatch();
    pieces.tick(1001, base + 100000, {});
    CHECK(pieces.snapshot().stopwatch_elapsed_ms == 1000);
    CHECK(pieces.snapshot().countdown_remaining_ms == 9000);
    std::uint32_t random = 7;
    for (unsigned i = 0; i < 10000; ++i) {
        auto invalid = untouched;
        random = random * 1664525u + 1013904223u;
        invalid[random % invalid.size()] ^= static_cast<std::uint8_t>(1 + random % 255);
        State candidate = migrated;
        CHECK(decode(invalid.data(),invalid.size(),candidate).code != CodecStatus::Ok);
        CHECK(candidate.manual.manual_anchor_utc == base && candidate.watch.alarm_memory.day_id == 20261101);
    }
}
} // namespace
int main() {
    conversion();
    commit();
    hold();
    migration();
    std::cout << checks << " checks passed\n";
}
