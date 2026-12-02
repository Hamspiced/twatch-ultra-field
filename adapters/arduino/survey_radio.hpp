// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "core/lora_survey/survey.hpp"
#include <cstdint>
#include <optional>

namespace field::arduino {
enum class FittedRadio { Unconfirmed, Sx1262_868, Sx1262_915 };
struct ReceiveSettings {
    std::uint32_t frequency_hz = 0;
    std::uint32_t bandwidth_hz = 125000;
    std::uint8_t spreading_factor = 9, coding_rate = 7;
};
struct RadioSnapshot {
    bool powered = false, configured = false, receiving = false;
    ReceiveSettings settings{};
};
class ReceiveIo {
public:
    virtual ~ReceiveIo() = default;
    virtual bool lock(std::uint32_t timeout_ms) = 0;
    virtual void unlock() = 0;
    virtual RadioSnapshot snapshot() const = 0;
    virtual bool power(bool on) = 0;
    virtual bool configure(ReceiveSettings settings) = 0;
    virtual bool standby() = 0;
    virtual bool tune(std::uint32_t frequency_hz) = 0;
    virtual bool receive() = 0;
    virtual std::optional<float> rssi() = 0;
    virtual std::optional<std::uint64_t> clock_ms() const { return {}; }
};
// This adapter must be the sole radio owner. It cannot snapshot other drivers.
class SurveyRadio final : public lora_survey::Radio {
public:
    SurveyRadio(ReceiveIo& io, FittedRadio fitted) : io_(io), fitted_(fitted) {}
    ~SurveyRadio() override { restore(); }
    SurveyRadio(const SurveyRadio&) = delete;
    SurveyRadio& operator=(const SurveyRadio&) = delete;
    bool begin_survey(std::uint32_t bandwidth_hz) override;
    bool tune_receive(std::uint32_t frequency_hz) override;
    std::optional<float> instantaneous_rssi_dbm() override;
    void restore() override;
    bool restoration_ok() const { return restore_ok_; }
    bool last_standby_ok() const { return standby_ok_; }
    bool owned() const { return owned_; }
    bool released() const override { return !owned_; }
    std::optional<std::uint64_t> clock_ms() const override { return io_.clock_ms(); }
    lora_survey::BandProfile band() const;
private:
    ReceiveIo& io_;
    FittedRadio fitted_;
    RadioSnapshot previous_{};
    bool owned_ = false, restore_ok_ = true, standby_ok_ = true;
};
}
