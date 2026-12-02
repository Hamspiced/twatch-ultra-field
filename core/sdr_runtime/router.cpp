// SPDX-License-Identifier: GPL-3.0-only
#include "router.hpp"
#include <cmath>
#include <limits>

namespace watch {
bool SpectrumRouter::select(SpectrumMode mode) {
    if (!released() || (mode != SpectrumMode::LoRaSurvey && mode != SpectrumMode::EspSdr) ||
        (mode == SpectrumMode::EspSdr && !sdr_available())) return false;
    selected_ = mode;
    return true;
}
bool SpectrumRouter::configure(SdrSettings value) {
    if (!released() || value.channel < 1 || value.channel > 13 ||
        value.period_ms < 50 || value.period_ms > 1000) return false;
    if (settings_.channel != value.channel || settings_.period_ms != value.period_ms) {
        history_.reset(); segment_ = 0; have_frame_ = false;
    }
    settings_ = value;
    return true;
}
bool SpectrumRouter::start(SpectrumMode mode) {
    if (!released() || !lora_.released()) return false;
    if (mode == SpectrumMode::LoRaSurvey) {
        if (!lora_.start(mode)) {
            selected_ = mode; fault_ = true;
            phase_ = lora_.released() ? RouterPhase::Fault : RouterPhase::Stopping;
            return false;
        }
        selected_ = mode; fault_ = false; phase_ = RouterPhase::LoRa;
        return true;
    }
    if (mode != SpectrumMode::EspSdr || !sdr_available() || !snapshot_->released()) return false;
    if (!snapshot_->begin()) {
        selected_ = mode; fault_ = true; phase_ = RouterPhase::Fault;
        metrics_.backend_error = -1; return false;
    }
    try {
        if (!history_) history_ = std::make_unique<field::spectrum::History>(
            field::spectrum::Limits{field::sdr::fft_bins, 12, 4, 1, 100000, 64});
    } catch (...) {
        selected_ = mode; fault_ = true; phase_ = RouterPhase::Fault;
        metrics_.backend_error = -2; return false;
    }
    segment_start_ = clock_.now();
    const auto center = (2407ULL + 5ULL * settings_.channel) * 1000000;
    if (history_->begin_segment({center - field::sdr::sample_rate_hz / 2,
            field::sdr::sample_rate_hz / field::sdr::fft_bins, ++config_id_},
            segment_start_, segment_) != field::spectrum::Status::ok) {
        selected_ = mode; fault_ = true; phase_ = RouterPhase::Fault;
        metrics_.backend_error = -3; return false;
    }
    selected_ = mode; fault_ = false; metrics_ = {}; have_frame_ = false;
    latest_end_ = 0; backend_requested_ = false;
    lease_->request_quiesce();
    deadline_ = segment_start_ > std::numeric_limits<std::uint64_t>::max() - 5000000
        ? std::numeric_limits<std::uint64_t>::max() : segment_start_ + 5000000;
    phase_ = RouterPhase::Quiescing;
    return true;
}
void SpectrumRouter::stop() {
    if (released()) return;
    if (phase_ == RouterPhase::LoRa) {
        lora_.stop();
        phase_ = RouterPhase::Stopping;
    } else if (phase_ != RouterPhase::Resuming) {
        if (backend_requested_ && snapshot_) snapshot_->stop();
        phase_ = RouterPhase::Stopping;
    }
}
void SpectrumRouter::fail() { fault_ = true; stop(); }
bool SpectrumRouter::ingest(const field::sdr::Frame& f) {
    const auto expected_center = (2407ULL + 5ULL * settings_.channel) * 1000000;
    if (!history_ || f.sequence == 0 || f.center_hz != expected_center ||
        f.span_hz != field::sdr::sample_rate_hz || f.complex_samples == 0 ||
        f.complex_samples > field::sdr::capture_samples || f.complex_samples % field::sdr::fft_bins ||
        f.nominal_coverage_us != f.complex_samples * 1000000ULL / field::sdr::sample_rate_hz ||
        f.completed_us < f.trigger_us || f.completed_us > clock_.now() ||
        f.completed_us < f.nominal_coverage_us || !f.hardware_agc || !f.dc_removed) return false;
    const auto bracket = f.completed_us - f.trigger_us;
    if (bracket + 2 < f.nominal_coverage_us || bracket > 512) return false;
    // Place only nominal ADC exposure, never the acquisition bracket/revisit gap.
    // Endpoint placement has the uncertainty stated by trigger/completion metadata.
    const auto start = f.completed_us - f.nominal_coverage_us;
    if (start < segment_start_ || (have_frame_ && (f.sequence <= latest_.sequence || start < latest_end_))) return false;
    for (const auto dbfs : f.dbfs)
        if (!std::isfinite(dbfs) || dbfs < -160.01f || dbfs > 6) return false;
    for (std::size_t n = 0; n < field::sdr::fft_bins; ++n)
        if (history_->append(n, {start, f.completed_us, std::pow(10.0, f.dbfs[n] / 10.0), true}) !=
            field::spectrum::Status::ok) return false;
    if (have_frame_ && f.sequence > latest_.sequence + 1) metrics_.skipped_frames += f.sequence - latest_.sequence - 1;
    latest_ = f; latest_end_ = f.completed_us; have_frame_ = true;
    ++metrics_.frames;
    metrics_.nominal_observed_us += f.nominal_coverage_us;
    metrics_.latest_bracket_us = bracket;
    deadline_ = clock_.now() + 15000000;
    return true;
}
void SpectrumRouter::maintain() {
    lora_.maintain();
    if (phase_ == RouterPhase::Quiescing) {
        if (lease_->faulted() || clock_.now() >= deadline_) { fail(); }
        else if (lease_->quiescent()) {
            backend_requested_ = true;
            if (!snapshot_->start(settings_)) fail();
            else { phase_ = RouterPhase::Starting; deadline_ = clock_.now() + 15000000; }
        }
    }
    if (phase_ == RouterPhase::Starting || phase_ == RouterPhase::Receiving) {
        const auto state = snapshot_->status();
        metrics_.backend_error = state.error;
        if (state.phase == SnapshotPhase::Fault || lease_->faulted() || clock_.now() >= deadline_) fail();
        else {
            if (state.phase == SnapshotPhase::Receiving) phase_ = RouterPhase::Receiving;
            for (unsigned budget = 0; budget < 2 && phase_ == RouterPhase::Receiving; ++budget) {
                field::sdr::Frame frame;
                if (!snapshot_->poll(frame)) break;
                if (!ingest(frame)) { ++metrics_.rejected_frames; fail(); }
            }
        }
    }
    if (phase_ == RouterPhase::Stopping) {
        if (selected_ == SpectrumMode::LoRaSurvey) {
            if (lora_.released()) phase_ = fault_ ? RouterPhase::Fault : RouterPhase::Idle;
        } else if (!backend_requested_ || snapshot_->released()) {
            lease_->request_resume(); phase_ = RouterPhase::Resuming;
        }
    }
    if (phase_ == RouterPhase::Resuming && lease_->resumed()) {
        backend_requested_ = false; phase_ = fault_ ? RouterPhase::Fault : RouterPhase::Idle;
    }
}
void SpectrumRouter::tick(std::uint64_t now) {
    if (phase_ == RouterPhase::LoRa) {
        lora_.tick(now);
        if (!lora_.healthy()) fail();
    }
    maintain();
}
}
