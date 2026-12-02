// SPDX-License-Identifier: GPL-3.0-only
#include "manual_clock_controller.hpp"
#include <algorithm>
#include <limits>

namespace field::arduino {
namespace {
using namespace manual_time;
bool close(Utc a, Utc b) { return watch_time::valid_utc(a) && a >= b - 1 && a <= b + 1; }
bool same(const Metadata& a, const Metadata& b) {
    return a.source == b.source && a.has_manual_anchor == b.has_manual_anchor &&
        a.manual_anchor_utc == b.manual_anchor_utc;
}
bool same(const watch_time::PersistedState& a, const watch_time::PersistedState& b) {
    return a.version == b.version && a.has_last_success == b.has_last_success &&
        a.last_success_utc == b.last_success_utc;
}
std::string_view zone(const timepieces::Settings& settings) {
    const auto end = std::find(settings.timezone_rule.begin(), settings.timezone_rule.end(), '\0');
    return {settings.timezone_rule.data(), static_cast<std::size_t>(end - settings.timezone_rule.begin())};
}
} // namespace
bool ManualClockController::begin(FirmwareClockState& state) {
    if (initialized_) return false;
    manual_time::Encoded check;
    if (manual_time::encode(state, check) != manual_time::CodecStatus::Ok ||
        !io_.apply_timezone(zone(state.watch.settings))) {
        operation_error_ = Error::Environment;
        model_.error = operation_error_;
        return false;
    }
    state_ = &state;
    watch_time::Config config;
    config.routine_interval_ms = state.watch.settings.gps_interval_hours * watch_time::hour_ms;
    service_ = Service(config, state.watch.clock, state.manual);
    initialized_ = true;
    refresh_model();
    return true;
}
bool ManualClockController::submit(const manual_time_ui::Command& value) {
    if (!initialized_ || count_ == commands_.size() ||
        (purpose_ == Purpose::Manual && value.kind != manual_time_ui::Kind::Cancel)) {
        ++queue_drops_;
        return false;
    }
    commands_[(head_ + count_) % commands_.size()] = value;
    ++count_;
    return true;
}
std::optional<Utc> ManualClockController::extrapolate(const std::optional<Anchor>& value, Mono now) {
    if (!value || now < value->at || !watch_time::valid_utc(value->utc)) return {};
    const auto seconds = (now - value->at) / 1000;
    if (seconds >= static_cast<Mono>(watch_time::max_utc - value->utc)) return {};
    return value->utc + static_cast<Utc>(seconds);
}
std::optional<Utc> ManualClockController::utc() const { return extrapolate(trusted_, now_); }
std::optional<Utc> ManualClockController::raw_utc() const {
    return raw_ && now_ >= raw_->at && now_ - raw_->at <= 3000 ? extrapolate(raw_, now_) : std::nullopt;
}
Source ManualClockController::source() const {
    if (!utc()) return Source::Unset;
    if (purpose_ == Purpose::Manual || purpose_ == Purpose::RepairSdk || !raw_utc()) return Source::RtcHoldover;
    return sync_.source == Source::Unset ? Source::RtcHoldover : sync_.source;
}
void ManualClockController::trust(Utc utc) {
    trusted_ = Anchor{utc,now_};
    io_.accept_utc(utc,now_);
}
void ManualClockController::invalidate() {
    trusted_.reset();
    io_.invalidate_utc();
}
void ManualClockController::changed() {
    dirty_ = true;
    if (revision_ != std::numeric_limits<std::uint64_t>::max()) ++revision_;
}
void ManualClockController::collect_state() {
    if (!state_) return;
    if (!same(state_->manual, service_.metadata()) || !same(state_->watch.clock, service_.gps_state())) {
        state_->manual = service_.metadata();
        state_->watch.clock = service_.gps_state();
        changed();
    }
}
void ManualClockController::mark_persisted(bool ok) { mark_persisted(ok,revision_); }
void ManualClockController::mark_persisted(bool ok, std::uint64_t revision) {
    if (revision != revision_) return;
    dirty_ = !ok;
    storage_failed_ = !ok;
    refresh_model();
}
bool ManualClockController::set_interval_hours(unsigned hours) {
    if (!initialized_ || !service_.set_interval_hours(hours)) return false;
    state_->watch.settings.set_gps_interval(hours);
    changed();
    return true;
}
void ManualClockController::command(const manual_time_ui::Command& value) {
    using K = manual_time_ui::Kind;
    if (value.kind == K::Cancel) {
        if (purpose_ == Purpose::Manual) {
            commit_.cancel();
            fail_commit(Error::Cancelled);
        }
        return;
    }
    if (value.kind == K::SyncGpsNow) {
        if (purpose_ != Purpose::Manual) { sync_now_ = true; operation_error_ = Error::None; }
        return;
    }
    if (value.kind != K::Save || purpose_ == Purpose::Manual) return;
    const auto prepared = manual_time::resolve(value.request);
    if (prepared.error != Error::None || !prepared.selected) {
        operation_error_ = prepared.error;
        manual_saved_ = false;
        return;
    }
    if (purpose_ == Purpose::Gps) {
        commit_.cancel();
        fail_commit(Error::Cancelled);
    } else if (purpose_ == Purpose::RepairSdk) {
        purpose_ = Purpose::None;
        repair_anchor_.reset();
    }
    service_.set_manual_busy(true);
    sync_now_ = false;
    if (!commit_.begin(*prepared.selected,now_)) {
        service_.set_manual_busy(false);
        operation_error_ = Error::ClockReset;
        return;
    }
    manual_request_ = value.request;
    purpose_ = Purpose::Manual;
    operation_error_ = Error::None;
    manual_saved_ = false;
}
void ManualClockController::probe_rtc() {
    last_probe_ = now_;
    probed_ = true;
    const auto rtc = io_.read_rtc();
    const auto sdk = io_.read_sdk();
    if (!rtc || !watch_time::valid_utc(*rtc)) {
        raw_.reset();
        probe_error_ = Error::RtcRead;
        const auto prior = utc();
        if (prior && sdk && close(*sdk,*prior)) trust(*sdk);
        else invalidate();
        return;
    }
    raw_ = Anchor{*rtc,now_};
    if (sdk && close(*sdk,*rtc)) {
        trust(*sdk);
        probe_error_ = Error::None;
    } else {
        repair_anchor_ = raw_;
        repair_at_ = now_;
        repair_phase_ = Repair::Write;
        purpose_ = Purpose::RepairSdk;
        // Keep any previously checked monotonic UTC while repair is pending.
    }
}
void ManualClockController::advance_repair() {
    if (!repair_anchor_ || now_ < repair_at_ || now_ - repair_at_ >= 5000) {
        probe_error_ = Error::Timeout;
        purpose_ = Purpose::None;
        repair_anchor_.reset();
        invalidate();
        return;
    }
    const auto expected = extrapolate(repair_anchor_,now_);
    if (!expected) { probe_error_ = Error::OutOfRange; purpose_ = Purpose::None; invalidate(); return; }
    if (repair_phase_ == Repair::Write) {
        if (!io_.write_sdk(*expected)) {
            probe_error_ = Error::SdkWrite;
            purpose_ = Purpose::None;
            invalidate();
        } else repair_phase_ = Repair::Read;
    } else {
        const auto sdk = io_.read_sdk();
        if (!sdk || !close(*sdk,*expected)) {
            probe_error_ = sdk ? Error::SdkMismatch : Error::SdkRead;
            invalidate();
        } else {
            probe_error_ = Error::None;
            trust(*sdk);
        }
        purpose_ = Purpose::None;
        repair_anchor_.reset();
    }
}
void ManualClockController::finish_commit(AcceptedManual accepted) {
    const auto completed = purpose_;
    bool valid = false;
    if (completed == Purpose::Manual) {
        valid = service_.manual_applied(accepted);
        if (valid) {
            const auto end = std::find(manual_request_.timezone.begin(),manual_request_.timezone.end(),'\0');
            const std::string_view requested_zone(manual_request_.timezone.data(),
                static_cast<std::size_t>(end - manual_request_.timezone.begin()));
            if (io_.apply_timezone(requested_zone)) {
                state_->watch.settings.set_timezone_rule(requested_zone);
                operation_error_ = Error::None;
                manual_saved_ = true;
            } else operation_error_ = Error::Environment;
            last_display_utc_.reset();
        }
    } else if (completed == Purpose::Gps && gps_proposal_) {
        valid = service_.gps_applied(gps_proposal_->token,accepted.utc,now_);
        manual_saved_ = false;
        if (valid) operation_error_ = Error::None;
    }
    if (valid) {
        raw_ = Anchor{accepted.utc,now_};
        trust(accepted.utc);
        probe_error_ = Error::None;
        collect_state();
        changed();
    } else {
        service_.invalidate_source();
        operation_error_ = Error::RtcMismatch;
        invalidate();
    }
    service_.set_manual_busy(false);
    gps_proposal_.reset();
    purpose_ = Purpose::None;
}
void ManualClockController::fail_commit(Error error) {
    if (purpose_ == Purpose::Gps && gps_proposal_) service_.gps_failed(gps_proposal_->token);
    if (commit_.snapshot().invalidate_context) {
        service_.invalidate_source();
        raw_.reset();
        invalidate();
    }
    service_.set_manual_busy(false);
    gps_proposal_.reset();
    purpose_ = Purpose::None;
    operation_error_ = error;
    manual_saved_ = false;
    collect_state();
}
void ManualClockController::advance_commit() {
    commit_.tick(now_);
    auto snapshot = commit_.snapshot();
    if (snapshot.error != Error::None) { fail_commit(snapshot.error); return; }
    const auto action = snapshot.pending;
    if (action.kind == ActionKind::None) return;
    Reply result{action.token,false,{}};
    switch (action.kind) {
    case ActionKind::WriteRtc: {
        const auto value = manual_time::write_value(action,now_);
        result.ok = value && io_.write_rtc(*value);
        break;
    }
    case ActionKind::ReadRtc:
        result.readback = io_.read_rtc();
        result.ok = result.readback.has_value();
        break;
    case ActionKind::WriteSdk: {
        const auto value = manual_time::write_value(action,now_);
        result.ok = value && io_.write_sdk(*value);
        break;
    }
    case ActionKind::ReadSdk:
        result.readback = io_.read_sdk();
        result.ok = result.readback.has_value();
        break;
    case ActionKind::None: return;
    }
    commit_.reply(result,now_);
    snapshot = commit_.snapshot();
    if (snapshot.error != Error::None) fail_commit(snapshot.error);
    else if (const auto accepted = commit_.take_success()) finish_commit(*accepted);
}
void ManualClockController::refresh_model() {
    if (!state_) return;
    model_.timezone = state_->watch.settings.timezone_rule;
    model_.routine_hours = state_->watch.settings.gps_interval_hours;
    model_.source = source();
    model_.hold_remaining_ms = sync_.routine_hold_remaining_ms;
    model_.busy = purpose_ != Purpose::None;
    model_.saved = manual_saved_;
    model_.persistent = !dirty_ && !storage_failed_;
    model_.error = operation_error_ != Error::None ? operation_error_ :
        storage_failed_ ? Error::Storage : probe_error_;
    const auto value = utc();
    if (value && value != last_display_utc_) {
        Civil civil;
        if (manual_time::local_civil(*value,zone(state_->watch.settings),civil) == Error::None) {
            model_.displayed = civil;
            last_display_utc_ = value;
        }
    }
}
void ManualClockController::tick(Mono now, bool low_battery) {
    if (!initialized_) return;
    now_ = now;
    if (ticked_ && now < previous_) {
        if (purpose_ == Purpose::Manual || purpose_ == Purpose::Gps) {
            commit_.cancel();
            fail_commit(Error::ClockReset);
        } else {
            purpose_ = Purpose::None;
            service_.invalidate_source();
            operation_error_ = Error::ClockReset;
            invalidate();
        }
        raw_.reset();
        probed_ = false;
    }
    previous_ = now;
    ticked_ = true;
    if (count_) {
        const auto value = commands_[head_];
        head_ = (head_ + 1) % commands_.size();
        --count_;
        command(value);
    }
    const auto before = purpose_;
    if (before == Purpose::Manual || before == Purpose::Gps) advance_commit();
    else if (before == Purpose::RepairSdk) advance_repair();
    else if (!probed_ || now - last_probe_ >= 1000) probe_rtc();
    SyncInput input;
    input.now_ms = now_;
    input.rtc_utc = raw_utc();
    input.gnss = io_.gnss_sample();
    input.low_battery = low_battery;
    input.acquisition_allowed = purpose_ == Purpose::None;
    input.sync_now = sync_now_;
    sync_now_ = false;
    sync_ = service_.update(input);
    if (sync_.error != Error::None && operation_error_ == Error::None) operation_error_ = sync_.error;
    if (sync_.gps_proposal && purpose_ == Purpose::None) {
        gps_proposal_ = sync_.gps_proposal;
        if (commit_.begin(gps_proposal_->utc,now_)) purpose_ = Purpose::Gps;
        else {
            service_.gps_failed(gps_proposal_->token);
            operation_error_ = Error::ClockReset;
        }
    }
    collect_state();
    refresh_model();
}
} // namespace field::arduino
