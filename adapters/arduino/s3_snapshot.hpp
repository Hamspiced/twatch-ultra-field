// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "iq_spectrum.hpp"
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
#include <Arduino.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace field::sdr {
enum class State : std::uint8_t { Idle, WaitingLease, Starting, Receiving, Stopping, Fault };
enum class Error : std::uint8_t {
    None, LeaseTimeout, ForeignWifi, BluetoothEnabled, InternalMemory,
    WorkspaceMemory, FftBusy, Fft, Wifi, PhyBusy, DumpBusy, CaptureTimeout,
    IncompleteCapture, InvalidCaptureTiming, LeaseLost, ConstantAdc
};
struct Config {
    std::uint8_t channel = 6; // 2412..2472 MHz via normal Wi-Fi channel calibration.
    std::uint16_t period_ms = 100;
};
struct Status {
    State state = State::Idle;
    Error error = Error::None;
    std::int32_t sdk_error = 0;
    std::uint32_t captured = 0, failures = 0;
    std::uint32_t internal_free = 0, internal_largest = 0, stack_free_bytes = 0;
    bool released = true;
};
class ExclusiveLease {
public:
    virtual ~ExclusiveLease() = default;
    // Task-safe ACK from the owner after scanner, BLE and upload quiescence.
    virtual bool acknowledged() const = 0;
};
// Firmware lifetime. No constructor/begin call initializes hardware.
// begin only creates a worker; request_start requires explicit owner lease ACK.
// One serialized owner issues commands and drains frames; status copies are task-safe.
class S3Snapshot {
public:
    explicit S3Snapshot(ExclusiveLease& lease) : lease_(lease) {}
    S3Snapshot(const S3Snapshot&) = delete;
    S3Snapshot& operator=(const S3Snapshot&) = delete;
    bool begin();
    bool request_start(Config config = {});
    void request_stop() { wanted_.store(false); }
    bool released() const { return !session_active_.load(); }
    bool frame(Frame& output) const;
    bool status(Status& output) const;
private:
    static void entry(void*);
    static bool fft(float*, std::size_t, void*);
    void worker();
    bool enter(Config);
    bool leave();
    bool capture(Frame&);
    void fail(Error, std::int32_t sdk_error = 0);
    void publish();
    ExclusiveLease& lease_;
    StaticQueue_t config_storage_{}, frame_storage_{}, status_storage_{};
    alignas(4) std::array<std::uint8_t, sizeof(Config)> config_bytes_{};
    alignas(4) std::array<std::uint8_t, sizeof(Frame)> frame_bytes_{};
    alignas(4) std::array<std::uint8_t, sizeof(Status)> status_bytes_{};
    QueueHandle_t config_queue_ = nullptr, frames_ = nullptr, statuses_ = nullptr;
    TaskHandle_t task_ = nullptr;
    std::atomic<bool> wanted_{false};
    std::atomic<bool> session_active_{false};
    Workspace* workspace_ = nullptr;
    Status status_{};
    Config config_{};
    bool wifi_initialized_ = false, wifi_started_ = false, prepared_ = false, dsp_owned_ = false;
    std::uint64_t next_capture_ = 0, lease_deadline_ = 0, previous_end_ = 0, sequence_ = 0;
};
}
#endif
