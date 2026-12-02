// SPDX-License-Identifier: GPL-3.0-only
#include "manual_time.hpp"
#include <limits>

namespace manual_time {
namespace {
Mono remaining(Mono value, Mono elapsed) { return elapsed >= value ? 0 : value - elapsed; }
bool same_utc(Utc actual, Utc expected) {
    return watch_time::valid_utc(actual) && actual >= expected - 1 && actual <= expected + 1;
}
} // namespace
Service::Service(watch_time::Config config, watch_time::PersistedState gps, Metadata metadata)
    : config_(config), gps_(gps), metadata_(metadata), policy_(config, gps) {
    config_ = policy_.config();
    if (gps_.version != 1 || (gps_.has_last_success ? !watch_time::valid_utc(gps_.last_success_utc)
                                                 : gps_.last_success_utc != 0)) {
        gps_ = {};
        dirty_ = true;
    }
    if (!valid_metadata(metadata_) || (metadata_.source == Source::Gps && !gps_.has_last_success)) {
        metadata_ = {};
        dirty_ = true;
    }
    policy_ = watch_time::Policy(config_, gps_);
    manual_due_armed_ = metadata_.source == Source::Manual;
}
bool Service::manual_applied(AcceptedManual accepted) {
    if (!watch_time::valid_utc(accepted.utc) || (initialized_ && accepted.at_ms < previous_)) return false;
    metadata_ = {Source::Manual, true, accepted.utc};
    initialized_ = true;
    previous_ = accepted.at_ms;
    hold_remaining_ = config_.routine_interval_ms;
    manual_age_ = 0;
    retry_remaining_ = 0;
    pending_.reset();
    manual_due_armed_ = true;
    retry_armed_ = false;
    explicit_override_ = false;
    manual_busy_ = false;
    policy_ = watch_time::Policy(config_, gps_); // Discard any already-overdue acquisition.
    dirty_ = true;
    return true;
}
void Service::set_manual_busy(bool busy) {
    manual_busy_ = busy;
    if (busy) {
        pending_.reset();
        explicit_override_ = false;
        policy_ = watch_time::Policy(config_, gps_);
    }
}
bool Service::set_interval_hours(unsigned hours) {
    if (hours != 24 && hours != 48) return false;
    config_.routine_interval_ms = hours * watch_time::hour_ms;
    if (metadata_.source == Source::Manual) {
        hold_remaining_ = remaining(config_.routine_interval_ms, manual_age_);
        manual_due_armed_ = true;
    }
    if (explicit_override_) retry_armed_ = true;
    policy_ = watch_time::Policy(config_, gps_);
    dirty_ = true;
    return true;
}
void Service::invalidate_source() {
    metadata_ = {Source::RtcHoldover, false, 0};
    hold_remaining_ = manual_age_ = 0;
    manual_due_armed_ = explicit_override_ = false;
    manual_busy_ = false;
    failed_proposal();
    dirty_ = true;
}
void Service::failed_proposal() {
    pending_.reset();
    retry_remaining_ = config_.retry_backoff_ms;
    retry_armed_ = true;
    policy_ = watch_time::Policy(config_, gps_);
}
void Service::gps_failed(std::uint64_t token) {
    if (pending_ && token == pending_->token) failed_proposal();
}
bool Service::gps_applied(std::uint64_t token, Utc utc, Mono now) {
    if (!pending_ || token != pending_->token || now < pending_->at_ms || (initialized_ && now < previous_) ||
        now - pending_->at_ms >= 10000 ||
        !same_utc(utc, pending_->utc + static_cast<Utc>((now - pending_->at_ms) / 1000))) return false;
    gps_ = {1, true, utc};
    metadata_ = {Source::Gps, false, 0};
    pending_.reset();
    manual_due_armed_ = retry_armed_ = false;
    hold_remaining_ = retry_remaining_ = 0;
    manual_age_ = 0;
    explicit_override_ = false;
    previous_ = now;
    policy_ = watch_time::Policy(config_, gps_);
    dirty_ = true;
    return true;
}
SyncOutput Service::update(const SyncInput& input) {
    SyncOutput out;
    if (input.sync_now && !manual_busy_) explicit_override_ = true;
    const bool rtc_valid = input.rtc_utc && watch_time::valid_utc(*input.rtc_utc);
    if (!initialized_) {
        hold_remaining_ = metadata_.source == Source::Manual ? config_.routine_interval_ms : 0;
        if (metadata_.source == Source::Manual && rtc_valid && *input.rtc_utc >= metadata_.manual_anchor_utc) {
            const auto age = static_cast<Mono>(*input.rtc_utc - metadata_.manual_anchor_utc) * 1000;
            manual_age_ = age;
            hold_remaining_ = remaining(config_.routine_interval_ms, age);
        }
        previous_ = input.now_ms;
        initialized_ = true;
    }
    const bool reset = input.now_ms < previous_;
    const auto elapsed = reset ? 0 : input.now_ms - previous_;
    previous_ = input.now_ms;
    if (metadata_.source == Source::Manual) {
        manual_age_ = elapsed > std::numeric_limits<Mono>::max() - manual_age_
            ? std::numeric_limits<Mono>::max() : manual_age_ + elapsed;
        hold_remaining_ = remaining(config_.routine_interval_ms, manual_age_);
    }
    retry_remaining_ = remaining(retry_remaining_, elapsed);
    if (reset) {
        failed_proposal();
        out.error = Error::ClockReset;
    }
    if (pending_ && (input.now_ms < pending_->at_ms || input.now_ms - pending_->at_ms >= 10000)) {
        failed_proposal();
        out.error = Error::Timeout;
    }
    const bool held = metadata_.source == Source::Manual && hold_remaining_ && rtc_valid;
    watch_time::Input policy_input;
    policy_input.now_ms = input.now_ms;
    policy_input.rtc_utc = input.rtc_utc;
    policy_input.gnss = input.gnss;
    policy_input.low_battery = input.low_battery;
    policy_input.acquisition_allowed = !manual_busy_ && input.acquisition_allowed && retry_remaining_ == 0 &&
        !pending_ && (!held || explicit_override_);
    const bool due = !hold_remaining_ && manual_due_armed_;
    const bool pulse = !manual_busy_ && !reset && !pending_ && retry_remaining_ == 0 &&
        input.acquisition_allowed && !input.low_battery && (due || retry_armed_);
    policy_input.manual_sync = (input.sync_now && !manual_busy_) || pulse;
    if (pulse) manual_due_armed_ = retry_armed_ = false;
    const auto update = policy_.update(policy_input);
    if (update.correction && !pending_ && next_proposal_ < std::numeric_limits<std::uint64_t>::max()) {
        pending_ = GpsProposal{next_proposal_++, update.correction->new_utc, input.now_ms};
    }
    out.utc = rtc_valid ? input.rtc_utc : std::nullopt;
    out.source = !rtc_valid ? Source::Unset : manual_busy_ ? Source::RtcHoldover :
        metadata_.source == Source::Unset ? Source::RtcHoldover : metadata_.source;
    out.state = update.state;
    out.gnss_power_requested = update.gnss_power_requested && !pending_;
    out.routine_held = held && !explicit_override_;
    out.routine_hold_remaining_ms = hold_remaining_;
    out.gps_proposal = pending_;
    out.persistence_dirty = dirty_;
    dirty_ = false;
    return out;
}
} // namespace manual_time
