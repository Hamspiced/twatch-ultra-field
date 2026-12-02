// SPDX-License-Identifier: GPL-3.0-only
#include "survey_radio.hpp"
#include <cmath>

namespace field::arduino {
namespace {
class Lock {
public:
    explicit Lock(ReceiveIo& io) : io_(io), held_(io.lock(5)) {}
    ~Lock() { if (held_) io_.unlock(); }
    explicit operator bool() const { return held_; }
private:
    ReceiveIo& io_;
    bool held_;
};
bool bandwidth_supported(std::uint32_t hz) {
    switch (hz) {
    case 7800: case 10400: case 15600: case 20800: case 31250:
    case 41700: case 62500: case 125000: case 250000: case 500000: return true;
    default: return false;
    }
}
}
lora_survey::BandProfile SurveyRadio::band() const {
    switch (fitted_) {
    case FittedRadio::Sx1262_868: return {863000000, 870000000, true};
    case FittedRadio::Sx1262_915: return {902000000, 928000000, true};
    default: return {};
    }
}
bool SurveyRadio::begin_survey(std::uint32_t bw) {
    if (owned_ || !band().hardware_verified || !bandwidth_supported(bw)) return false;
    Lock lock(io_);
    if (!lock) return false;
    previous_ = io_.snapshot();
    // A powered radio with unknown settings may belong to somebody else.
    if (previous_.powered && !previous_.configured) return false;
    owned_ = true;
    restore_ok_ = true;
    ReceiveSettings settings;
    settings.frequency_hz = band().minimum_hz;
    settings.bandwidth_hz = bw;
    return io_.power(true) && io_.configure(settings) && io_.standby();
}
bool SurveyRadio::tune_receive(std::uint32_t hz) {
    const auto allowed = band();
    if (!owned_ || hz < allowed.minimum_hz || hz > allowed.maximum_hz) return false;
    Lock lock(io_);
    return lock && io_.standby() && io_.tune(hz) && io_.receive();
}
std::optional<float> SurveyRadio::instantaneous_rssi_dbm() {
    if (!owned_) return {};
    Lock lock(io_);
    if (!lock) return {};
    const auto value = io_.rssi();
    if (!value || !std::isfinite(*value) || *value < -127.5f || *value > 0) return {};
    return value;
}
void SurveyRadio::restore() {
    if (!owned_) return;
    Lock lock(io_);
    if (!lock) {
        // Keep ownership latched: a failed stop must not silently free hardware.
        restore_ok_ = false;
        return;
    }
    bool ok = true;
    if (previous_.powered) {
        ok = io_.power(true) && io_.configure(previous_.settings);
        if (ok) ok = previous_.receiving ? io_.receive() : io_.standby();
    } else {
        // Power-off is the fail-safe even when a radio command fails.
        // A failed standby does not prevent restoring an originally unpowered rail.
        standby_ok_ = io_.standby();
        ok = io_.power(false);
    }
    restore_ok_ = ok;
    if (ok) owned_ = false;
}
}
