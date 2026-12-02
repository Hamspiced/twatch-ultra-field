// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace lora_survey {
struct BandProfile {
    std::uint32_t minimum_hz = 0;
    std::uint32_t maximum_hz = 0;
    bool hardware_verified = false;
};
struct Config {
    std::uint32_t start_hz = 0, step_hz = 0;
    std::uint16_t bins = 0;
    std::uint32_t receive_bandwidth_hz = 125000;
    std::uint32_t settle_ms = 5, dwell_ms = 25, sample_period_ms = 5;
    float threshold_dbm = -90;
};
struct Sample {
    std::uint32_t frequency_hz;
    std::uint64_t captured_ms;
    float rssi_dbm;
};
struct Point {
    std::uint32_t frequency_hz = 0;
    std::uint64_t first_sample_ms = 0, last_sample_ms = 0;
    std::uint64_t sample_count = 0, threshold_hits = 0;
    double mean_milliwatts = 0;
    float peak_dbm = -200;
};
enum class State { Stopped, Tune, Settle, Sample, Error };
class Radio {
public:
    virtual ~Radio() = default;
    // Save prior communication settings before applying survey receive settings.
    virtual bool begin_survey(std::uint32_t receive_bandwidth_hz) = 0;
    virtual bool tune_receive(std::uint32_t frequency_hz) = 0;
    virtual std::optional<float> instantaneous_rssi_dbm() = 0;
    virtual void restore() = 0;
    // Hardware adapters return the extended clock after blocking SPI operations.
    virtual std::optional<std::uint64_t> clock_ms() const { return {}; }
    virtual bool released() const { return true; }
};
class Survey {
public:
    using OnSample = std::function<void(const Sample&)>;
    Survey(Radio& radio, BandProfile profile, OnSample sink = {})
        : radio_(radio), profile_(profile), sink_(std::move(sink)) {}
    ~Survey() { stop(); }
    Survey(const Survey&) = delete;
    Survey& operator=(const Survey&) = delete;
    bool start(Config config);
    void stop();
    void tick(std::uint64_t now_ms);
    State state() const { return state_; }
    const std::vector<Point>& points() const { return points_; }
    std::uint64_t sweeps() const { return sweeps_; }
    std::uint64_t invalid_samples() const { return invalid_; }
    std::uint64_t last_sweep_ms() const { return last_sweep_ms_; }
    // Occupancy is threshold_hits/sample_count, not continuous RF airtime.
private:
    void fail();
    Radio& radio_;
    BandProfile profile_;
    OnSample sink_;
    Config config_;
    std::vector<Point> points_;
    State state_ = State::Stopped;
    bool owns_radio_ = false, clock_started_ = false;
    std::size_t bin_ = 0;
    std::uint64_t phase_start_ = 0, next_sample_ = 0, last_tick_ = 0;
    std::uint64_t sweep_start_ = 0, sweeps_ = 0, invalid_ = 0, last_sweep_ms_ = 0;
};
}
