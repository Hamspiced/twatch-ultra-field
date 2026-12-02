// SPDX-License-Identifier: GPL-3.0-only
#include "survey.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace lora_survey {
bool Survey::start(Config config) {
    stop();
    if (!radio_.released()) return false;
    const std::uint64_t last = std::uint64_t{config.start_hz} +
        std::uint64_t{config.step_hz} * (config.bins ? config.bins - 1 : 0);
    if (!profile_.hardware_verified || profile_.minimum_hz > profile_.maximum_hz ||
        config.bins == 0 || config.bins > 256 ||
        (config.bins > 1 && config.step_hz == 0) ||
        config.start_hz < profile_.minimum_hz || last > profile_.maximum_hz ||
        config.receive_bandwidth_hz == 0 ||
        config.settle_ms == 0 || config.settle_ms > 60000 ||
        config.dwell_ms == 0 || config.dwell_ms > 60000 ||
        config.sample_period_ms == 0 || config.sample_period_ms > config.dwell_ms ||
        !std::isfinite(config.threshold_dbm) ||
        config.threshold_dbm < -200 || config.threshold_dbm > 20) return false;
    config_ = config;
    points_.assign(config.bins, {});
    for (std::size_t i = 0; i < points_.size(); ++i)
        points_[i].frequency_hz = config.start_hz + std::uint64_t{config.step_hz} * i;
    owns_radio_ = true;
    if (!radio_.begin_survey(config.receive_bandwidth_hz)) { fail(); return false; }
    state_ = State::Tune;
    clock_started_ = false;
    bin_ = 0;
    sweeps_ = invalid_ = last_sweep_ms_ = 0;
    return true;
}
void Survey::stop() {
    if (owns_radio_) radio_.restore();
    owns_radio_ = false;
    state_ = State::Stopped;
}
void Survey::fail() {
    stop();
    state_ = State::Error;
}
void Survey::tick(std::uint64_t now) {
    if (state_ == State::Stopped || state_ == State::Error) return;
    if (clock_started_ && now < last_tick_) { fail(); return; }
    if (!clock_started_) { sweep_start_ = now; clock_started_ = true; }
    last_tick_ = now;
    if (state_ == State::Tune) {
        if (!radio_.tune_receive(points_[bin_].frequency_hz)) { fail(); return; }
        phase_start_ = std::max(now, radio_.clock_ms().value_or(now));
        state_ = State::Settle;
        return;
    }
    if (state_ == State::Settle) {
        if (now < phase_start_ || now - phase_start_ < config_.settle_ms) return;
        phase_start_ = next_sample_ = now;
        state_ = State::Sample;
        return;
    }
    if (now - phase_start_ >= config_.dwell_ms) {
        ++bin_;
        if (bin_ == points_.size()) {
            bin_ = 0;
            ++sweeps_;
            last_sweep_ms_ = now - sweep_start_;
            sweep_start_ = now;
        }
        state_ = State::Tune;
        return;
    }
    if (now < next_sample_) return;
    const auto value = radio_.instantaneous_rssi_dbm();
    const auto captured = std::max(now, radio_.clock_ms().value_or(now));
    next_sample_ = captured > std::numeric_limits<std::uint64_t>::max() -
        config_.sample_period_ms ? std::numeric_limits<std::uint64_t>::max() :
        captured + config_.sample_period_ms;
    if (!value || !std::isfinite(*value) || *value < -200 || *value > 20) {
        ++invalid_;
        return;
    }
    auto& p = points_[bin_];
    if (!p.sample_count) p.first_sample_ms = captured;
    p.last_sample_ms = captured;
    if (p.sample_count == std::numeric_limits<std::uint64_t>::max()) return;
    ++p.sample_count;
    if (*value >= config_.threshold_dbm) ++p.threshold_hits;
    const double mw = std::pow(10.0, *value / 10.0);
    p.mean_milliwatts += (mw - p.mean_milliwatts) / p.sample_count;
    p.peak_dbm = std::max(p.peak_dbm, *value);
    if (sink_) sink_({p.frequency_hz, captured, *value});
}
}
