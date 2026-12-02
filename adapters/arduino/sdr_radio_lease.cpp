// SPDX-License-Identifier: GPL-3.0-only
#include "sdr_radio_lease.hpp"
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
#include <esp_wifi.h>
#include <esp_bt.h>
#include <esp_timer.h>

namespace field::arduino {
void ArduinoSdrLease::request_quiesce() {
    held_ = true; ack_.store(false); ble_.request_rf_quiesce();
}
bool ArduinoSdrLease::quiescent() const {
    if (!held_ || !external_idle_.load() || !ble_.rf_quiescent()) return false;
    wifi_mode_t mode;
    const bool wifi_idle = esp_wifi_get_mode(&mode) == ESP_ERR_WIFI_NOT_INIT;
    const bool bt_idle = esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED;
    const bool ready = wifi_idle && bt_idle;
    ack_.store(ready);
    return ready;
}
void ArduinoSdrLease::request_resume() {
    ack_.store(false); held_ = false; ble_.release_rf_quiesce();
}
bool ArduinoSdrLease::resumed() const { return !held_ && ble_.rf_released(); }
bool ArduinoSdrLease::faulted() const {
    const bool failed = ble_.rf_faulted() || (held_ && !external_idle_.load());
    if (failed) ack_.store(false);
    return failed;
}
watch::SnapshotStatus ArduinoSnapshotIo::status() const {
    field::sdr::Status s;
    if (!receiver_.status(s)) return {watch::SnapshotPhase::Waiting, 0};
    watch::SnapshotPhase phase = watch::SnapshotPhase::Waiting;
    switch (s.state) {
    case field::sdr::State::Idle: phase = watch::SnapshotPhase::Idle; break;
    case field::sdr::State::WaitingLease: phase = watch::SnapshotPhase::Waiting; break;
    case field::sdr::State::Starting: phase = watch::SnapshotPhase::Starting; break;
    case field::sdr::State::Receiving: phase = watch::SnapshotPhase::Receiving; break;
    case field::sdr::State::Stopping: phase = watch::SnapshotPhase::Stopping; break;
    case field::sdr::State::Fault: phase = watch::SnapshotPhase::Fault; break;
    }
    return {phase, static_cast<int>(s.error)};
}
std::uint64_t sdr_clock_us(void*) { return static_cast<std::uint64_t>(esp_timer_get_time()); }
}
#endif
