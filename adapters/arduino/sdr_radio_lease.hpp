// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "core/sdr_runtime/router.hpp"
#include "s3_snapshot.hpp"
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
#include "esp_ble_backend.hpp"

namespace field::arduino {
// Owner task updates external_idle before upload/provisioning/RF entropy jobs.
// It must remain false until those owners have released their hardware leases.
// Clearing it is cancellation intent only: wait for SpectrumRouter::released()
// before another owner initializes Wi-Fi or shared RF entropy hardware.
class ArduinoSdrLease final : public watch::RfLease, public field::sdr::ExclusiveLease {
public:
    ArduinoSdrLease(EspBleBackend& ble, const std::atomic<bool>& external_idle)
        : ble_(ble), external_idle_(external_idle) {}
    void request_quiesce() override;
    bool quiescent() const override;
    void request_resume() override;
    bool resumed() const override;
    bool faulted() const override;
    bool acknowledged() const override { return ack_.load() && external_idle_.load(); }
private:
    EspBleBackend& ble_;
    const std::atomic<bool>& external_idle_;
    mutable std::atomic<bool> ack_{false};
    bool held_ = false;
};
class ArduinoSnapshotIo final : public watch::SnapshotIo {
public:
    explicit ArduinoSnapshotIo(field::sdr::S3Snapshot& receiver) : receiver_(receiver) {}
    bool begin() override { return receiver_.begin(); }
    bool start(watch::SdrSettings c) override { return receiver_.request_start({c.channel, c.period_ms}); }
    void stop() override { receiver_.request_stop(); }
    bool released() const override { return receiver_.released(); }
    bool poll(field::sdr::Frame& f) override { return receiver_.frame(f); }
    watch::SnapshotStatus status() const override;
private:
    field::sdr::S3Snapshot& receiver_;
};
std::uint64_t sdr_clock_us(void*);
}
#endif
