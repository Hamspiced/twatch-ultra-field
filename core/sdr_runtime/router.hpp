// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "core/runtime/runtime.hpp"
#include "core/spectrum_history/history.h"
#include "adapters/arduino/iq_spectrum.hpp"
#include <memory>

namespace watch {
struct SdrSettings { std::uint8_t channel = 6; std::uint16_t period_ms = 100; };
enum class SnapshotPhase { Idle, Waiting, Starting, Receiving, Stopping, Fault };
struct SnapshotStatus { SnapshotPhase phase = SnapshotPhase::Idle; int error = 0; };
class SnapshotIo {
public:
    virtual ~SnapshotIo() = default;
    virtual bool begin() = 0;
    virtual bool start(SdrSettings) = 0;
    virtual void stop() = 0;
    virtual bool released() const = 0;
    virtual bool poll(field::sdr::Frame&) = 0;
    virtual SnapshotStatus status() const = 0;
};
class RfLease {
public:
    virtual ~RfLease() = default;
    virtual void request_quiesce() = 0;
    virtual bool quiescent() const = 0;
    virtual void request_resume() = 0;
    virtual bool resumed() const = 0;
    virtual bool faulted() const = 0;
};
struct SpectrumClock {
    std::uint64_t (*now_us)(void*) = nullptr;
    void* context = nullptr;
    std::uint64_t now() const { return now_us ? now_us(context) : 0; }
};
enum class RouterPhase { Idle, LoRa, Quiescing, Starting, Receiving, Stopping, Resuming, Fault };
struct SdrMetrics {
    std::uint64_t frames = 0, skipped_frames = 0, rejected_frames = 0;
    std::uint64_t nominal_observed_us = 0, latest_bracket_us = 0;
    int backend_error = 0;
};
// Serialized owner task only; worker access is confined to SnapshotIo/RfLease ACKs.
class SpectrumRouter final : public SpectrumPort {
public:
    SpectrumRouter(SpectrumPort& lora, SnapshotIo* snapshot, RfLease* lease, SpectrumClock clock)
        : lora_(lora), snapshot_(snapshot), lease_(lease), clock_(clock) {}
    bool start(SpectrumMode) override;
    void stop() override;
    void tick(std::uint64_t now_ms) override;
    void maintain() override;
    bool released() const override { return phase_ == RouterPhase::Idle || phase_ == RouterPhase::Fault; }
    bool healthy() const override { return !fault_; }
    bool select(SpectrumMode);
    bool configure(SdrSettings);
    bool sdr_available() const { return snapshot_ && lease_ && clock_.now_us; }
    SdrSettings settings() const { return settings_; }
    RouterPhase phase() const { return phase_; }
    SpectrumMode selected() const { return selected_; }
    const field::spectrum::History* history() const { return history_.get(); }
    field::spectrum::SegmentId segment() const { return segment_; }
    const field::sdr::Frame* latest() const { return have_frame_ ? &latest_ : nullptr; }
    const SdrMetrics& metrics() const { return metrics_; }
private:
    void fail();
    bool ingest(const field::sdr::Frame&);
    SpectrumPort& lora_;
    SnapshotIo* snapshot_;
    RfLease* lease_;
    SpectrumClock clock_;
    SdrSettings settings_{};
    SpectrumMode selected_ = SpectrumMode::LoRaSurvey;
    RouterPhase phase_ = RouterPhase::Idle;
    bool fault_ = false, backend_requested_ = false, have_frame_ = false;
    std::unique_ptr<field::spectrum::History> history_;
    field::spectrum::SegmentId segment_ = 0;
    field::sdr::Frame latest_{};
    SdrMetrics metrics_{};
    std::uint64_t deadline_ = 0, segment_start_ = 0, latest_end_ = 0, config_id_ = 0;
};
}
