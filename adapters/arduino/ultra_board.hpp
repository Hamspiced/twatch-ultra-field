// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "board_logic.hpp"
#include "survey_radio.hpp"
#include "gnss_diagnostics/diagnostics.hpp"
#include "pmu_diagnostics.hpp"
#include "charging.hpp"
#include <Arduino.h>
#include <LilyGoLib.h>
#include <LV_Helper.h>
#include <esp_event.h>
#include <esp_wifi.h>
#include <esp_timer.h>
#include <freertos/semphr.h>
#include <atomic>

namespace field::arduino {
enum ButtonBits : unsigned {
    BootClick = 1, BootLong = 2, PowerClick = 4, PowerLong = 8, DisplayWake = 16
};
class UltraBoard final : public ContextProvider {
public:
    UltraBoard() = default;
    UltraBoard(const UltraBoard&) = delete;
    UltraBoard& operator=(const UltraBoard&) = delete;
    bool begin();
    void tick(std::uint64_t now_ms);
    void activity(std::uint64_t now_ms);
    void before_display_sleep(void (*callback)(void*), void* context) {
        before_sleep_ = callback;
        before_sleep_context_ = context;
    }
    bool display_is_off() const { return display_level_ == DisplayLevel::Off; }
    void display_settings(unsigned brightness_percent, unsigned timeout_seconds,
                          std::uint64_t now_ms);
    void set_gnss_owner(unsigned owner, bool requested);
    void bind_gnss_diagnostics(gnss::Parser* parser, std::uint64_t now_ms);
    bool gnss_diagnostics_at(std::uint64_t now_ms, gnss::Snapshot& output) const;
    void accept_utc(std::int64_t utc, std::uint64_t at_ms) { context_.accept_utc(utc, at_ms); }
    void invalidate_utc() { context_.invalidate_utc(); }
    Context context_at(std::uint64_t now) const override { return context_.context_at(now); }
    const std::optional<Fix>& latest_fix() const { return fix_; }
    std::optional<std::int64_t> read_rtc_utc();
    bool write_rtc_utc(std::int64_t utc);
    std::optional<float> battery_percent();
    void power_diagnostics(std::uint64_t now_ms,field::power::Snapshot&);
    field::power::ChargerResult charging_configuration()const{return charging_configuration_;}
    unsigned take_buttons() { const auto result = buttons_; buttons_ = 0; return result; }
    void haptic();
    bool ready() const { return ready_.load(std::memory_order_acquire); }
    bool radio_power(bool on);
    bool radio_powered() const { return radio_powered_; }
    // Task-context rail API. Never acquires SPI; caller may already own SPI.
    // All tasks must use these board rail/telemetry APIs, not direct instance.pmic.
    bool set_sd_power(bool on);
private:
    class PmuGuard;
    static void event(const DeviceEvent&, void* self);
    bool configure_power();
    void update_display(std::uint64_t now);
    AcceptedContext context_;
    RmcReceiver receiver_;
    gnss::Parser* diagnostics_ = nullptr;
    DisplayPolicy display_;
    std::optional<Fix> fix_;
    std::uint64_t next_pmu_ = 0;
    unsigned gnss_owners_ = 0, buttons_ = 0;
    DisplayLevel display_level_ = DisplayLevel::Awake;
    void (*before_sleep_)(void*) = nullptr;
    void* before_sleep_context_ = nullptr;
    std::uint8_t awake_brightness_ = 128;
    StaticSemaphore_t pmu_mutex_storage_{};
    SemaphoreHandle_t pmu_mutex_ = nullptr;
    std::atomic<bool> ready_{false};
    bool gnss_powered_ = false, radio_powered_ = false;
    field::power::ChargerResult charging_configuration_;
};
class EspWifiBackend final : public WifiBackend {
public:
    bool start() override;
    void stop() override;
    ScanStatus status() override;
    std::size_t collect(Network*, std::size_t, std::uint64_t&) override;
private:
    static void event(void*, esp_event_base_t, std::int32_t, void*);
    esp_event_handler_instance_t handler_ = nullptr;
    std::atomic<bool> done_{false}, accepting_{false};
    std::atomic<std::uint32_t> receipt_{0};
    std::array<wifi_ap_record_t, capacity> records_{};
    std::uint64_t started_ms_ = 0;
    std::atomic<bool> successful_{false};
    bool owned_ = false;
};
#if defined(ARDUINO_LILYGO_LORA_SX1262)
class Sx1262Io final : public ReceiveIo {
public:
    explicit Sx1262Io(UltraBoard& board)
        : board_(board), module_(LORA_CS, LORA_IRQ, LORA_RST, LORA_BUSY, SPI),
          receiver_radio_(&module_) {}
    Sx1262Io(const Sx1262Io&) = delete;
    Sx1262Io& operator=(const Sx1262Io&) = delete;
    bool lock(std::uint32_t ms) override;
    void unlock() override { instance.unlockSPI(); }
    RadioSnapshot snapshot() const override {
        auto value = state_;
        if (value.powered != board_.radio_powered()) value.configured = false;
        value.powered = board_.radio_powered();
        return value;
    }
    bool power(bool on) override;
    bool configure(ReceiveSettings settings) override;
    bool standby() override;
    bool tune(std::uint32_t hz) override;
    bool receive() override;
    std::optional<float> rssi() override;
    std::optional<std::uint64_t> clock_ms() const override {
        return static_cast<std::uint64_t>(esp_timer_get_time()) / 1000;
    }
private:
    bool checked(std::int16_t result);
    UltraBoard& board_;
    Module module_;
    SX1262 receiver_radio_;
    RadioSnapshot state_{};
};
#endif
}
