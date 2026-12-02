// SPDX-License-Identifier: GPL-3.0-only
#include "watch_time.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

using namespace watch_time;
namespace {
constexpr UtcSeconds base = 1760000000;
int checks = 0;
void check(bool ok, int line) {
    ++checks;
    if (!ok) {
        std::cerr << "Check failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)
bool has(const Output& out, Event value) {
    for (std::size_t i = 0; i < out.event_count; ++i) {
        if (out.events[i] == value) return true;
    }
    return false;
}
Input at(MonoMs now, std::optional<UtcSeconds> utc = base) {
    Input in;
    in.now_ms = now;
    in.rtc_utc = utc;
    return in;
}
PersistedState saved(UtcSeconds utc = base) {
    return {1, true, utc};
}
void boundaries() {
    for (const MonoMs hours : {24, 48}) {
        Config config;
        config.routine_interval_ms = hours * hour_ms;
        Policy policy(config, saved());
        CHECK(!policy.update(at(100)).gnss_power_requested);
        auto out = policy.update(at(100 + hours * hour_ms - 1,
            base + static_cast<UtcSeconds>(hours * 3600) - 1));
        CHECK(!out.gnss_power_requested);
        CHECK(out.routine_remaining_ms == 1);
        out = policy.update(at(100 + hours * hour_ms,
            base + static_cast<UtcSeconds>(hours * 3600)));
        CHECK(out.gnss_power_requested);
        CHECK(has(out, Event::Started));
        CHECK(out.acquisition_remaining_ms == config.acquisition_timeout_ms);
    }
    Config config;
    config.routine_interval_ms = 1;
    CHECK(Policy(config).config().routine_interval_ms == 24 * hour_ms);
    config.routine_interval_ms = std::numeric_limits<MonoMs>::max();
    CHECK(Policy(config).config().routine_interval_ms == 48 * hour_ms);
}
void restart() {
    Policy policy({}, saved());
    auto out = policy.update(at(0, base + 23 * 3600));
    CHECK(out.routine_remaining_ms == hour_ms);
    CHECK(out.quality == Quality::Fresh);
    CHECK(policy.update(at(hour_ms, base + 24 * 3600)).gnss_power_requested);
    Policy overdue({}, saved());
    CHECK(overdue.update(at(0, base + 25 * 3600)).gnss_power_requested);
    Policy future({}, saved(base + 3600));
    out = future.update(at(0));
    CHECK(out.quality == Quality::RtcHoldover);
    CHECK(out.routine_remaining_ms == 24 * hour_ms);
    CHECK(!out.gnss_power_requested);
    Policy no_history;
    out = no_history.update(at(0));
    CHECK(out.quality == Quality::RtcHoldover);
    CHECK(!out.gnss_power_requested);
    for (const auto bad : {PersistedState{2, true, base}, saved(0),
                           saved(std::numeric_limits<UtcSeconds>::max())}) {
        Policy invalid({}, bad);
        out = invalid.update(at(0));
        CHECK(has(out, Event::PersistenceRejected));
        CHECK(out.persistence_dirty);
        CHECK(!out.persistence.has_last_success);
        CHECK(!invalid.update(at(1)).persistence_dirty);
    }
}
void invalid_time() {
    CHECK(!valid_utc(min_utc - 1));
    CHECK(valid_utc(min_utc));
    CHECK(valid_utc(max_utc - 1));
    CHECK(!valid_utc(max_utc));
    for (const auto rtc : {std::optional<UtcSeconds>{}, std::optional<UtcSeconds>{0},
                           std::optional<UtcSeconds>{max_utc}}) {
        Policy policy;
        const auto out = policy.update(at(0, rtc));
        CHECK(out.quality == Quality::Unset);
        CHECK(!out.utc);
        CHECK(out.gnss_power_requested);
    }
    for (const auto utc : {min_utc - 1, max_utc,
                           std::numeric_limits<UtcSeconds>::min(),
                           std::numeric_limits<UtcSeconds>::max()}) {
        Policy policy;
        auto in = at(0, std::nullopt);
        in.gnss = GnssSample{true, utc, 0};
        auto out = policy.update(in);
        CHECK(has(out, Event::InvalidSample));
        CHECK(!out.correction);
        CHECK(!out.persistence_dirty);
        CHECK(out.gnss_power_requested);
    }
}
void samples_and_correction() {
    Policy policy;
    auto in = at(100);
    in.manual_sync = true;
    CHECK(policy.update(in).gnss_power_requested);
    in = at(1100);
    in.gnss = GnssSample{false, base, 1100};
    CHECK(has(policy.update(in), Event::InvalidSample));
    in.gnss = GnssSample{true, base, 1101};
    CHECK(has(policy.update(in), Event::InvalidSample));
    in.gnss = GnssSample{true, base, 99};
    CHECK(has(policy.update(in), Event::InvalidSample));
    in = at(3101);
    in.gnss = GnssSample{true, base, 1100};
    CHECK(has(policy.update(in), Event::InvalidSample));
    in = at(4100, base + 4);
    in.gnss = GnssSample{true, base + 10, 2100};
    auto out = policy.update(in);
    CHECK(out.correction && out.correction->new_utc == base + 12);
    CHECK(out.correction->previous_utc == base + 4);
    CHECK(out.correction->delta_seconds == 8);
    CHECK(out.utc == base + 12 && out.quality == Quality::Fresh);
    CHECK(out.persistence_dirty && out.persistence.last_success_utc == base + 12);
    CHECK(!out.gnss_power_requested && has(out, Event::Succeeded));
    out = policy.update(at(5100, base + 13));
    CHECK(!out.correction && !out.persistence_dirty);
    CHECK(out.quality == Quality::Fresh);
    Policy restored({}, saved(base + 12));
    CHECK(restored.update(at(0, base + 13)).routine_remaining_ms == 24 * hour_ms - 1000);
    Policy unset;
    in = at(0, std::nullopt);
    in.gnss = GnssSample{true, base, 0};
    out = unset.update(in);
    CHECK(out.correction && !out.correction->delta_seconds);
    CHECK(!out.correction->previous_utc);
    Policy overflow;
    overflow.update(at(0, std::nullopt));
    in = at(2000, std::nullopt);
    in.gnss = GnssSample{true, max_utc - 1, 0};
    CHECK(has(overflow.update(in), Event::InvalidSample));
}
void timeout_backoff_manual() {
    Config config;
    config.acquisition_timeout_ms = 100;
    config.retry_backoff_ms = 200;
    Policy policy(config);
    auto in = at(10);
    in.manual_sync = true;
    CHECK(policy.update(in).gnss_power_requested);
    in = at(109);
    CHECK(policy.update(in).acquisition_remaining_ms == 1);
    in = at(110);
    in.gnss = GnssSample{true, base, 110};
    auto out = policy.update(in);
    CHECK(has(out, Event::TimedOut) && !out.correction);
    CHECK(out.retry_remaining_ms == 200 && !out.gnss_power_requested);
    CHECK(!policy.update(at(309)).gnss_power_requested);
    CHECK(policy.update(at(310)).gnss_power_requested); // Retry manual acquisition.
    CHECK(has(policy.update(at(410)), Event::TimedOut));
    in = at(411);
    in.manual_sync = true;
    CHECK(policy.update(in).gnss_power_requested); // Explicit override of backoff.
    in = at(420);
    in.manual_sync = true;
    CHECK(policy.update(in).acquisition_remaining_ms == 91); // Does not restart.
    in = at(421);
    in.cancel = true;
    in.manual_sync = true;
    out = policy.update(in);
    CHECK(has(out, Event::Cancelled) && !out.gnss_power_requested);
    CHECK(!out.manual_pending);
    CHECK(!policy.update(at(621)).gnss_power_requested); // Cancel clears manual intent.
}
void suppression_and_reset() {
    Config config;
    config.retry_backoff_ms = 100;
    Policy policy(config);
    auto in = at(100);
    in.manual_sync = true;
    in.low_battery = true;
    auto out = policy.update(in);
    CHECK(out.manual_pending && out.acquisition_suppressed);
    CHECK(!out.gnss_power_requested);
    in = at(110);
    in.acquisition_allowed = false;
    CHECK(!policy.update(in).gnss_power_requested);
    CHECK(policy.update(at(120)).gnss_power_requested);
    in = at(130);
    in.low_battery = true;
    out = policy.update(in);
    CHECK(has(out, Event::Suppressed) && !out.gnss_power_requested);
    CHECK(!policy.update(at(229)).gnss_power_requested);
    CHECK(policy.update(at(230)).gnss_power_requested);
    out = policy.update(at(10));
    CHECK(has(out, Event::MonotonicReset) && !out.gnss_power_requested);
    CHECK(out.retry_remaining_ms == 100);
    CHECK(!policy.update(at(109)).gnss_power_requested);
    CHECK(policy.update(at(110)).gnss_power_requested);
}
void clock_changes_and_freshness() {
    Policy policy({}, saved());
    policy.update(at(100));
    auto out = policy.update(at(1100, base - 100000));
    CHECK(out.routine_remaining_ms == 24 * hour_ms - 1000);
    CHECK(out.quality == Quality::RtcHoldover && has(out, Event::RtcChanged));
    out = policy.update(at(2100, base + 100000));
    CHECK(out.routine_remaining_ms == 24 * hour_ms - 2000);
    CHECK(!out.gnss_power_requested);
    Config config;
    config.fresh_for_ms = 1000;
    Policy expiry(config, saved());
    CHECK(expiry.update(at(0)).quality == Quality::Fresh);
    CHECK(expiry.update(at(999)).quality == Quality::Fresh);
    CHECK(expiry.update(at(1000, base + 1)).quality == Quality::RtcHoldover);
    Policy large({}, saved());
    large.update(at(std::numeric_limits<MonoMs>::max() - 10));
    CHECK(large.update(at(std::numeric_limits<MonoMs>::max())).routine_remaining_ms
          == 24 * hour_ms - 10);
    out = large.update(at(0));
    CHECK(has(out, Event::MonotonicReset));
    CHECK(out.routine_remaining_ms == 24 * hour_ms - 10);
}
void bounded_trace() {
    Policy policy;
    std::uint32_t random = 1;
    MonoMs now = 0;
    for (int i = 0; i < 10000; ++i) {
        random = random * 1664525U + 1013904223U;
        now += random % 100000;
        auto in = at(now, base + static_cast<UtcSeconds>(now / 1000));
        in.low_battery = random % 13 == 0;
        in.acquisition_allowed = random % 17 != 0;
        in.manual_sync = random % 19 == 0;
        in.cancel = random % 23 == 0;
        if (random % 7 == 0) in.gnss = GnssSample{true, *in.rtc_utc, now};
        const auto out = policy.update(in);
        CHECK(out.event_count <= out.events.size());
        CHECK(out.gnss_power_requested == (out.state == State::Acquiring));
        CHECK(!out.gnss_power_requested || (!in.low_battery && in.acquisition_allowed));
        CHECK(out.routine_remaining_ms <= 24 * hour_ms);
        CHECK(!out.correction || (out.persistence_dirty && valid_utc(out.correction->new_utc)));
    }
}
} // namespace

int main() {
    boundaries();
    restart();
    invalid_time();
    samples_and_correction();
    timeout_backoff_manual();
    suppression_and_reset();
    clock_changes_and_freshness();
    bounded_trace();
    std::cout << checks << " checks passed\n";
}
