// SPDX-License-Identifier: GPL-3.0-only
#include "session.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace watch {
LoRaSpectrum::LoRaSpectrum(lora_survey::Radio& radio, lora_survey::BandProfile band)
    : radio_(radio), band_(band),
      history_({bins, 12, 4, 1, 100000, 64}),
      survey_(radio, band, [this](const auto& point) { sample(point); }) {
    config_.start_hz = band.minimum_hz;
    config_.step_hz = band.maximum_hz > band.minimum_hz ?
        (band.maximum_hz - band.minimum_hz) / (bins - 1) : 0;
    config_.bins = bins;
}
bool LoRaSpectrum::start(SpectrumMode mode) {
    if (mode != SpectrumMode::LoRaSurvey || !available() || !released()) return false;
    const auto now = radio_.clock_ms().value_or(now_);
    if (now > (std::numeric_limits<std::uint64_t>::max() - 1) / 1000) return false;
    const auto start = std::max(now * 1000, latest_end_us_);
    field::spectrum::SegmentId segment;
    if (history_.begin_segment({config_.start_hz, config_.step_hz, 1}, start, segment) !=
        field::spectrum::Status::ok) return false;
    segment_ = segment;
    latest_.fill({});
    fault_ = false;
    if (!survey_.start(config_)) { fault_ = true; return false; }
    return true;
}
void LoRaSpectrum::stop() { survey_.stop(); }
void LoRaSpectrum::maintain() {
    if ((survey_.state() == lora_survey::State::Stopped ||
         survey_.state() == lora_survey::State::Error) && !released()) radio_.restore();
}
void LoRaSpectrum::tick(std::uint64_t now) {
    now_ = now;
    survey_.tick(now);
    if (survey_.state() == lora_survey::State::Error) fault_ = true;
}
void LoRaSpectrum::sample(const lora_survey::Sample& point) {
    if (!config_.step_hz || point.frequency_hz < config_.start_hz) return;
    const auto bin = (point.frequency_hz - config_.start_hz) / config_.step_hz;
    if (bin >= bins || point.captured_ms >
        (std::numeric_limits<std::uint64_t>::max() - 1) / 1000) return;
    const auto at = point.captured_ms * 1000;
    // An instantaneous RSSI reading is a point marker, not full-dwell coverage.
    // One microsecond is storage support only; never report it as measured RF airtime.
    if (history_.append(bin, {at, at + 1, std::pow(10.0, point.rssi_dbm / 10.0), true}) ==
        field::spectrum::Status::ok) {
        latest_[bin] = point;
        latest_end_us_ = std::max(latest_end_us_, at + 1);
    }
}
}
