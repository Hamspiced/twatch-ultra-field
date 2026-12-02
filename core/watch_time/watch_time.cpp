// SPDX-License-Identifier: GPL-3.0-only
#include "watch_time.hpp"

#include <algorithm>
#include <limits>

namespace watch_time {
namespace {
MonoMs subtract(MonoMs value, MonoMs elapsed) {
    return elapsed >= value ? 0 : value - elapsed;
}
MonoMs add(MonoMs a, MonoMs b) {
    return b > std::numeric_limits<MonoMs>::max() - a
        ? std::numeric_limits<MonoMs>::max() : a + b;
}
void event(Output& out, Event value) {
    if (out.event_count < out.events.size()) out.events[out.event_count++] = value;
}
} // namespace

bool valid_utc(UtcSeconds utc) {
    return utc >= min_utc && utc < max_utc;
}

Policy::Policy(Config config, PersistedState persisted)
    : config_(config), persisted_(persisted) {
    config_.routine_interval_ms = std::clamp(config_.routine_interval_ms,
                                            24 * hour_ms, 48 * hour_ms);
    config_.acquisition_timeout_ms = std::max<MonoMs>(1, config_.acquisition_timeout_ms);
    config_.retry_backoff_ms = std::max<MonoMs>(1, config_.retry_backoff_ms);
    config_.fresh_for_ms = std::max<MonoMs>(1, config_.fresh_for_ms);
    if (persisted_.version != 1 ||
        (persisted_.has_last_success && !valid_utc(persisted_.last_success_utc))) {
        persisted_ = {};
        reject_persistence_ = true;
    }
}

Output Policy::update(const Input& in) {
    Output out;
    const bool rtc_valid = in.rtc_utc && valid_utc(*in.rtc_utc);
    const auto rtc = rtc_valid ? in.rtc_utc : std::nullopt;
    const bool reset = initialized_ && in.now_ms < previous_ms_;
    MonoMs elapsed = initialized_ && !reset ? in.now_ms - previous_ms_ : 0;
    if (initialized_ && previous_rtc_ && rtc && !reset) {
        const auto discrepancy = *rtc - *previous_rtc_ -
            static_cast<std::int64_t>(elapsed / 1000);
        if (discrepancy < -2 || discrepancy > 2) {
            age_known_ = false;
            event(out, Event::RtcChanged);
        }
    }
    if (initialized_ && !rtc) age_known_ = false;
    previous_rtc_ = rtc;
    if (!initialized_) {
        routine_remaining_ms_ = config_.routine_interval_ms;
        if (rtc && persisted_.has_last_success && *rtc >= persisted_.last_success_utc) {
            sync_age_ms_ = static_cast<MonoMs>(*rtc - persisted_.last_success_utc) * 1000;
            age_known_ = true;
            routine_remaining_ms_ = subtract(config_.routine_interval_ms, sync_age_ms_);
        }
        initialized_ = true;
    }
    previous_ms_ = in.now_ms;
    routine_remaining_ms_ = subtract(routine_remaining_ms_, elapsed);
    retry_remaining_ms_ = subtract(retry_remaining_ms_, elapsed);
    if (age_known_) sync_age_ms_ = add(sync_age_ms_, elapsed);
    if (state_ == State::Acquiring) {
        acquisition_elapsed_ms_ = add(acquisition_elapsed_ms_, elapsed);
    }
    if (reject_persistence_) {
        event(out, Event::PersistenceRejected);
        out.persistence_dirty = true;
        reject_persistence_ = false;
    }
    auto backoff = [&] {
        state_ = State::Backoff;
        retry_remaining_ms_ = config_.retry_backoff_ms;
        acquisition_elapsed_ms_ = 0;
    };
    if (reset) {
        event(out, Event::MonotonicReset);
        if (state_ == State::Acquiring) backoff();
    }
    if (in.manual_sync && state_ != State::Acquiring) manual_pending_ = true;
    if (in.cancel) {
        manual_pending_ = false;
        retry_pending_ = false;
        event(out, Event::Cancelled);
        backoff();
    }
    const bool suppressed = in.low_battery || !in.acquisition_allowed;
    if (state_ == State::Acquiring && suppressed) {
        event(out, Event::Suppressed);
        backoff();
    }
    if (state_ == State::Backoff && retry_remaining_ms_ == 0) state_ = State::Idle;
    const bool wanted = manual_pending_ || retry_pending_ ||
                        !rtc_valid || routine_remaining_ms_ == 0;
    if (!in.cancel && !reset && wanted && !suppressed &&
        state_ != State::Acquiring && (retry_remaining_ms_ == 0 || in.manual_sync)) {
        state_ = State::Acquiring;
        acquisition_elapsed_ms_ = 0;
        attempt_start_ms_ = in.now_ms;
        retry_remaining_ms_ = 0;
        manual_pending_ = false;
        retry_pending_ = true;
        event(out, Event::Started);
    }
    if (state_ == State::Acquiring) {
        // The exact deadline is expired, even if a sample arrives in that update.
        if (acquisition_elapsed_ms_ >= config_.acquisition_timeout_ms) {
            event(out, Event::TimedOut);
            backoff();
        } else if (in.gnss) {
            const auto& sample = *in.gnss;
            const bool stamp_valid = sample.captured_at_ms <= in.now_ms &&
                                     sample.captured_at_ms >= attempt_start_ms_;
            const MonoMs sample_age = stamp_valid ? in.now_ms - sample.captured_at_ms : 0;
            const bool sample_valid = sample.time_valid && valid_utc(sample.utc) &&
                stamp_valid && sample_age <= config_.sample_max_age_ms;
            const MonoMs advance = sample_age / 1000;
            if (sample_valid && advance < static_cast<MonoMs>(max_utc - sample.utc)) {
                const UtcSeconds accepted = sample.utc + static_cast<UtcSeconds>(advance);
                out.correction = Correction{accepted, rtc,
                    rtc ? std::optional<std::int64_t>(accepted - *rtc) : std::nullopt};
                persisted_.has_last_success = true;
                persisted_.last_success_utc = accepted;
                out.persistence_dirty = true;
                sync_age_ms_ = 0;
                age_known_ = true;
                routine_remaining_ms_ = config_.routine_interval_ms;
                state_ = State::Idle;
                manual_pending_ = false;
                retry_pending_ = false;
                previous_rtc_ = accepted;
                event(out, Event::Succeeded);
            } else {
                event(out, Event::InvalidSample);
            }
        }
    }
    out.utc = out.correction ? std::optional<UtcSeconds>(out.correction->new_utc) : rtc;
    out.quality = !out.utc ? Quality::Unset :
        age_known_ && sync_age_ms_ < config_.fresh_for_ms ? Quality::Fresh : Quality::RtcHoldover;
    out.state = state_;
    out.gnss_power_requested = state_ == State::Acquiring;
    out.acquisition_suppressed = wanted && suppressed;
    out.manual_pending = manual_pending_;
    out.routine_remaining_ms = routine_remaining_ms_;
    out.retry_remaining_ms = retry_remaining_ms_;
    out.acquisition_remaining_ms = state_ == State::Acquiring
        ? subtract(config_.acquisition_timeout_ms, acquisition_elapsed_ms_) : 0;
    out.persistence = persisted_;
    return out;
}
} // namespace watch_time
