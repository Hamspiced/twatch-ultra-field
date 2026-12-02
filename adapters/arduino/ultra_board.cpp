// SPDX-License-Identifier: GPL-3.0-only
#include "ultra_board.hpp"
#include <WiFi.h>
#include <esp_timer.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace field::arduino {
// Lock order is SPI -> PMU, never PMU -> SPI. UART/display work stays outside.
class UltraBoard::PmuGuard {
public:
    explicit PmuGuard(UltraBoard& board)
        : mutex_(board.pmu_mutex_), held_(mutex_ && xSemaphoreTake(mutex_, pdMS_TO_TICKS(5)) == pdTRUE) {}
    ~PmuGuard() { if (held_) xSemaphoreGive(mutex_); }
    explicit operator bool() const { return held_; }
    PmuGuard(const PmuGuard&) = delete;
    PmuGuard& operator=(const PmuGuard&) = delete;
private:
    SemaphoreHandle_t mutex_;
    bool held_;
};
namespace {
std::uint64_t monotonic_ms() { return static_cast<std::uint64_t>(esp_timer_get_time()) / 1000; }
bool read_pmu(void*,std::uint8_t reg,std::uint8_t* out,std::size_t count){
    Wire.beginTransmission(AXP2101_SLAVE_ADDRESS);
    if(Wire.write(reg)!=1){Wire.endTransmission();return false;}
    if(Wire.endTransmission(false)!=0||
       Wire.requestFrom(static_cast<std::uint8_t>(AXP2101_SLAVE_ADDRESS),count)!=count)return false;
    for(std::size_t i=0;i<count;++i){
        const int byte=Wire.read();if(byte<0)return false;
        out[i]=static_cast<std::uint8_t>(byte);
    }
    return true;
}
bool rtc_read(std::uint8_t reg, std::uint8_t* out, std::size_t count) {
    Wire.beginTransmission(0x51); Wire.write(reg);
    if (Wire.endTransmission(false) != 0 ||
        Wire.requestFrom(std::uint8_t{0x51}, count) != count) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const int byte = Wire.read();
        if (byte < 0) return false;
        out[i] = static_cast<std::uint8_t>(byte);
    }
    return true;
}
}
void UltraBoard::display_settings(unsigned brightness, unsigned timeout, std::uint64_t now) {
    awake_brightness_ = static_cast<std::uint8_t>(std::clamp(brightness, 5u, 100u) * 255 / 100);
    const auto seconds = std::clamp(timeout, 5u, 300u);
    display_ = DisplayPolicy(seconds * 500, seconds * 1000);
    activity(now);
    if (ready_) instance.setBrightness(awake_brightness_);
}
bool UltraBoard::set_sd_power(bool on) {
    if (!ready()) return false;
    PmuGuard guard(*this);
    if (!guard) return false;
    auto* power = instance.pmic.getChannel();
    return power && (!on || power->setVoltage(AXP2101Channel::CH_ALDO1, 3300)) &&
        power->enable(AXP2101Channel::CH_ALDO1, on);
}
bool UltraBoard::configure_power() {
    PmuGuard guard(*this);
    if (!guard) return false;
    auto& pmu = instance.pmic;
    if (!pmu.begin(Wire, AXP2101_SLAVE_ADDRESS)) return false;
    auto* charger = pmu.getCharger();
    // Configure with the cell charger off; enable it only after verified limits below.
    if (!charger || !charger->enableCharging(false) ||
        !pmu.enableModule(AXP2101Core::Module::BTN_CHARGE, false))
        return false;
    auto* power = pmu.getChannel();
    if (!power) return false;
    for (const auto channel : {AXP2101Channel::CH_ALDO1, AXP2101Channel::CH_ALDO3,
            AXP2101Channel::CH_ALDO4, AXP2101Channel::CH_BLDO1,
            AXP2101Channel::CH_BLDO2, AXP2101Channel::CH_DLDO1}) {
        if (!power->enable(channel, false)) return false;
    }
    if (!power->setVoltage(AXP2101Channel::CH_ALDO2, 3300) ||
        !power->enable(AXP2101Channel::CH_ALDO2, true) ||
        !power->setVoltage(AXP2101Channel::CH_ALDO3, 3300) ||
        !power->setVoltage(AXP2101Channel::CH_BLDO1, 3300)) return false;
    pmu.getIrq()->disable(AXP2101Irq::IRQ_ALL_MASK);
    pmu.getIrq()->enable(AXP2101Irq::IRQ_PEKEY_SHORT_PRESS | AXP2101Irq::IRQ_PEKEY_LONG_PRESS);
    pmu.getIrq()->clearStatus();
    if(!pmu.adc().enableChannels(PmicAdcBase::Channel::BAT_VOLTAGE |
            PmicAdcBase::Channel::BAT_TEMPERATURE | PmicAdcBase::Channel::VBUS_VOLTAGE |
            PmicAdcBase::Channel::DIE_TEMPERATURE))return false;
    charging_configuration_=field::power::configure_cell_charger({
        &pmu.core(),
        [](void* context,std::uint8_t reg){return static_cast<AXP2101Core*>(context)->readReg(reg);},
        [](void* context,std::uint8_t reg,std::uint8_t value){
            return static_cast<AXP2101Core*>(context)->writeReg(reg,value)>=0;
        }});
    return true;
}
bool UltraBoard::begin() {
    if (ready_) return true;
    if (!psramFound()) return false; // Avoid the vendor's unbounded PSRAM failure loop.
    if (!pmu_mutex_) pmu_mutex_ = xSemaphoreCreateMutexStatic(&pmu_mutex_storage_);
    if (!pmu_mutex_) return false;
    Wire.begin(SDA, SCL);
    Wire.setTimeOut(10);
    if (!configure_power()) return false;
    auto options = instance.getDefaultInitOptions();
    options.scanI2c = false;
    options.initFatfs = false; // Vendor fallback formats existing flash on mount failure.
    options.initRtc = false;   // Vendor init reads untrusted RTC using local-time mktime().
    options.initPmu = false;   // Configured above without vendor gauge/NVS calibration.
    options.initGps = options.initRadio = options.initNfc = false;
    options.initSd = options.initAudio = options.initSensor = false;
    options.initTouch = options.initHaptic = true;
    instance.setDisplayParams(false, false);
    const auto probe = instance.begin(options);
    Wire.setTimeOut(10);
    if (!(probe & HW_EXPAND_ONLINE) || !(probe & HW_TOUCH_ONLINE)) return false;
    if (!instance.onEvent(BUTTON_EVENT, event, this)) return false;
    beginLvglHelper(instance);
    instance.setBrightness(160);
    pinMode(PMU_INT, INPUT_PULLUP);
    ready_ = true;
    activity(monotonic_ms());
    return true;
}
void UltraBoard::event(const DeviceEvent& e, void* user) {
    auto& board = *static_cast<UltraBoard*>(user);
    const auto kind = instance.getButtonEventType(e);
    if (kind == BUTTON_EVENT_CLICK) board.buttons_ |= BootClick;
    if (kind == BUTTON_EVENT_LONG_PRESSED) board.buttons_ |= BootLong;
    board.activity(monotonic_ms());
}
void UltraBoard::activity(std::uint64_t now) {
    if (display_level_ == DisplayLevel::Off) buttons_ |= DisplayWake;
    display_.activity(now);
    if (ready_) update_display(now);
}
void UltraBoard::update_display(std::uint64_t now) {
    const auto next = display_.level(now);
    if (next == display_level_) return;
    if (next == DisplayLevel::Off) {
        if (before_sleep_) before_sleep_(before_sleep_context_);
        instance.sleepDisplay();
    }
    else {
        if (display_level_ == DisplayLevel::Off) instance.wakeupDisplay();
        instance.setBrightness(next == DisplayLevel::Dim ?
            std::min<std::uint8_t>(24, awake_brightness_) : awake_brightness_);
    }
    display_level_ = next;
}
void UltraBoard::set_gnss_owner(unsigned owner, bool requested) {
    if (owner >= 32) return;
    const unsigned bit = unsigned{1} << owner;
    if (requested) gnss_owners_ |= bit; else gnss_owners_ &= ~bit;
}
void UltraBoard::bind_gnss_diagnostics(gnss::Parser* parser, std::uint64_t now) {
    diagnostics_ = parser;
    if (diagnostics_) diagnostics_->reset(now, gnss_powered_);
}
bool UltraBoard::gnss_diagnostics_at(std::uint64_t now, gnss::Snapshot& output) const {
    if (!diagnostics_) return false;
    diagnostics_->snapshot(now, output);
    return true;
}
void UltraBoard::tick(std::uint64_t now) {
    if (!ready_) return;
    instance.loop();
    if (instance.getTouched()) activity(now);
    if (now >= next_pmu_) {
        next_pmu_ = now + 100;
        unsigned pressed = 0;
        {
            PmuGuard guard(*this);
            if (guard) {
                auto& irq = instance.pmic.irq();
                const auto status = irq.readStatus();
                if (irq.isPekeyShortPress(status)) pressed |= PowerClick;
                if (irq.isPekeyLongPress(status)) pressed |= PowerLong;
                irq.clearStatus();
            }
        }
        buttons_ |= pressed;
        if (pressed) activity(now);
    }
    const bool wanted = gnss_owners_ != 0;
    if (wanted != gnss_powered_) {
        bool ok = false;
        {
            PmuGuard guard(*this);
            if (guard) ok = instance.pmic.getChannel()->enable(AXP2101Channel::CH_BLDO1, wanted);
        }
        if (ok) {
            receiver_.clear(); fix_.reset(); context_.location({});
            if (wanted) Serial1.begin(38400, SERIAL_8N1, GPS_RX, GPS_TX);
            else Serial1.end();
            gnss_powered_ = wanted;
            if (diagnostics_) diagnostics_->reset(now, wanted);
        }
    }
    // No receiver probing/configuration task or unbounded UART-drain loop.
    for (unsigned n = 0; gnss_powered_ && n < 128 && Serial1.available(); ++n) {
        const auto byte = static_cast<char>(Serial1.read());
        if (diagnostics_) diagnostics_->feed(byte, now);
        instance.gps.encode(byte);
        if (const auto fix = receiver_.feed(byte, now)) {
            fix_ = fix; context_.location(fix->location);
        }
    }
    update_display(now);
}
std::optional<float> UltraBoard::battery_percent() {
    if (!ready_) return {};
    PmuGuard guard(*this);
    if (!guard) return {};
    float value;
    if (!instance.pmic.adc().read(PmicAdcBase::Channel::BAT_PERCENTAGE, value) ||
        !std::isfinite(value) || value < 0 || value > 100) return {};
    return value;
}
void UltraBoard::power_diagnostics(std::uint64_t now,field::power::Snapshot& output){
    output={};output.captured_ms=now;
    if(!ready_)return;
    PmuGuard guard(*this);
    if(!guard)return;
    output=field::power::sample({nullptr,read_pmu},now);
}
void UltraBoard::haptic() { if (ready_) instance.vibrator(); }
bool UltraBoard::radio_power(bool on) {
    if (!ready_) return false;
    PmuGuard guard(*this);
    if (!guard) return false;
    if (!instance.pmic.getChannel()->enable(AXP2101Channel::CH_ALDO3, on)) return false;
    radio_powered_ = on;
    return true;
}
std::optional<std::int64_t> UltraBoard::read_rtc_utc() {
    if (!ready_) return {};
    std::uint8_t raw[11];
    if (!rtc_read(0, raw, sizeof(raw))) return {};
    return decode_pcf85063(raw, sizeof(raw));
}
bool UltraBoard::write_rtc_utc(std::int64_t utc) {
    std::uint8_t control;
    if (!ready_ || !rtc_read(0, &control, 1)) return false;
    const auto data = encode_pcf85063(utc, control);
    if (!data) return false;
    Wire.beginTransmission(0x51);
    if (Wire.write(data->data(), data->size()) != data->size()) { Wire.endTransmission(); return false; }
    if (Wire.endTransmission() != 0) return false;
    const auto check = read_rtc_utc();
    return check && (*check == utc || *check == utc + 1);
}
void EspWifiBackend::event(void* arg, esp_event_base_t, std::int32_t, void* data) {
    auto& self = *static_cast<EspWifiBackend*>(arg);
    if (!self.accepting_.load()) return;
    const auto* scan = static_cast<wifi_event_sta_scan_done_t*>(data);
    self.successful_.store(scan && scan->status == 0);
    self.receipt_.store(static_cast<std::uint32_t>(monotonic_ms()));
    self.done_.store(true);
}
bool EspWifiBackend::start() {
    if (owned_ || WiFi.getMode() != WIFI_MODE_NULL) return false;
    WiFi.persistent(false);
    if (!WiFi.mode(WIFI_STA)) return false;
    owned_ = true;
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK ||
        esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, event, this, &handler_) != ESP_OK) {
        stop(); return false;
    }
    done_.store(false); accepting_.store(true); successful_.store(false);
    wifi_scan_config_t config{};
    config.show_hidden = true;
    config.scan_type = WIFI_SCAN_TYPE_PASSIVE; // No probes or association requests.
    config.scan_time.passive = 100;
    started_ms_ = monotonic_ms();
    if (esp_wifi_scan_start(&config, false) != ESP_OK) { stop(); return false; }
    return true;
}
ScanStatus EspWifiBackend::status() {
    if (!owned_) return ScanStatus::Failed;
    if (done_.load()) return successful_.load() ? ScanStatus::Ready : ScanStatus::Failed;
    return monotonic_ms() - started_ms_ < 15000 ? ScanStatus::Busy : ScanStatus::Failed;
}
std::size_t EspWifiBackend::collect(Network* out, std::size_t capacity, std::uint64_t& receipt) {
    if (!out || status() != ScanStatus::Ready) return 0;
    std::uint16_t count = static_cast<std::uint16_t>(std::min(capacity, records_.size()));
    if (esp_wifi_scan_get_ap_records(&count, records_.data()) != ESP_OK) return 0;
    const auto now = monotonic_ms();
    receipt = now - static_cast<std::uint32_t>(static_cast<std::uint32_t>(now) - receipt_.load());
    for (std::size_t i = 0; i < count; ++i) {
        const auto& record = records_[i];
        std::copy_n(record.bssid, 6, out[i].bssid.begin());
        std::copy_n(reinterpret_cast<const char*>(record.ssid), 32, out[i].ssid.begin());
        out[i].ssid[32] = 0;
        out[i].rssi = record.rssi; out[i].channel = record.primary;
        out[i].auth = static_cast<std::uint8_t>(record.authmode);
        const auto flag = [](bool reported, WifiAdvertisedPhy value) {
            return reported ? static_cast<unsigned>(value) : 0U;
        };
        const auto phy = static_cast<std::uint8_t>(
            flag(record.phy_11b, WifiPhyB) | flag(record.phy_11g, WifiPhyG) |
            flag(record.phy_11n, WifiPhyN) | flag(record.phy_lr, WifiPhyLr) |
            flag(record.phy_11a, WifiPhyA) | flag(record.phy_11ac, WifiPhyAc) |
            flag(record.phy_11ax, WifiPhyAx));
        unsigned width = 0;
        if (record.bandwidth == WIFI_BW_HT20) width = 20;
        else if (record.bandwidth == WIFI_BW_HT40) width = 40;
        WifiSecondary secondary = WifiSecondary::Unknown;
        if (record.second == WIFI_SECOND_CHAN_NONE) secondary = WifiSecondary::None;
        else if (record.second == WIFI_SECOND_CHAN_ABOVE) secondary = WifiSecondary::Above;
        else if (record.second == WIFI_SECOND_CHAN_BELOW) secondary = WifiSecondary::Below;
        out[i].metadata = wifi_advertised_metadata(phy, record.primary, width, secondary);
    }
    return count;
}
void EspWifiBackend::stop() {
    accepting_.store(false);
    if (!owned_) return;
    if (handler_) {
        esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, handler_);
        handler_ = nullptr;
    }
    esp_wifi_scan_stop();
    esp_wifi_clear_ap_list();
    WiFi.mode(WIFI_OFF);
    done_.store(false); owned_ = false;
}
#if defined(ARDUINO_LILYGO_LORA_SX1262)
bool Sx1262Io::lock(std::uint32_t ms) {
    return board_.ready() && instance.lockSPI(pdMS_TO_TICKS(ms));
}
bool Sx1262Io::checked(std::int16_t result) {
    return result == RADIOLIB_ERR_NONE && module_.SPIcheckStream() == RADIOLIB_ERR_NONE;
}
bool Sx1262Io::power(bool on) {
    if (!board_.radio_power(on)) return false;
    state_.powered = on;
    if (!on) { state_.configured = false; state_.receiving = false; }
    return true;
}
bool Sx1262Io::configure(ReceiveSettings s) {
    if (!state_.powered) return false;
    module_.spiConfig.timeout = 10;
    state_.configured = false; state_.receiving = false;
    // begin configures registers; it never transmits a frame.
    const auto code = receiver_radio_.begin(s.frequency_hz / 1e6f,
        s.bandwidth_hz / 1000.0f, s.spreading_factor, s.coding_rate,
        RADIOLIB_SX126X_SYNC_WORD_PRIVATE, 0, 8, 1.6f, false);
    module_.spiConfig.timeout = 10;
    if (!checked(code)) return false;
    instance.setRFSwitch(false);
    state_.settings = s; state_.configured = true;
    return true;
}
bool Sx1262Io::standby() {
    if (!state_.configured) return false;
    if (!checked(receiver_radio_.standby())) return false;
    state_.receiving = false;
    return true;
}
bool Sx1262Io::tune(std::uint32_t hz) {
    if (!state_.configured || !checked(receiver_radio_.setFrequency(hz / 1e6f))) return false;
    state_.settings.frequency_hz = hz;
    return true;
}
bool Sx1262Io::receive() {
    if (!state_.configured || !checked(receiver_radio_.startReceive())) return false;
    state_.receiving = true;
    return true;
}
std::optional<float> Sx1262Io::rssi() {
    if (!state_.receiving) return {};
    std::uint8_t raw = 0;
    // getRSSI(false) discards SPI errors in the pinned driver; issue the same command checked.
    if (module_.SPIreadStream(RADIOLIB_SX126X_CMD_GET_RSSI_INST, &raw, 1, true, true) != RADIOLIB_ERR_NONE)
        return {};
    return -static_cast<float>(raw) / 2;
}
#endif
}
