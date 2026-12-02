// SPDX-License-Identifier: GPL-3.0-only
#include "s3_snapshot.hpp"
#if defined(TWATCH_EXPERIMENTAL_ESP_SDR) && TWATCH_EXPERIMENTAL_ESP_SDR
#include <dsps_fft2r.h>
#include <esp_bt.h>
#include <esp_event.h>
#include <esp_heap_caps.h>
#include <esp_private/phy.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <heap_memory_layout.h>
#include <soc/soc.h>
#include <sys/lock.h>
#include <new>
#include <type_traits>

#if !CONFIG_IDF_TARGET_ESP32S3
#error "The capture register map and ROM ABI are ESP32-S3 only."
#endif

// Fixed modem SRAM aperture: it cannot be substituted with an ordinary malloc.
// Heap startup consumes this retained linker table before any application task.
SOC_RESERVE_MEMORY_REGION(0x3fcd0000, 0x3fce0000, field_adc_dump)
extern "C" void field_sdr_capture_bank_anchor() {}
extern "C" {
void stop_tx_tone(unsigned);
void rom_pbus_workmode();
void rom_pbus_xpd_rx_on(unsigned);
void rom_pbus_xpd_tx_off();
void rom_set_rxclk_en(unsigned);
void rom_rx_gain_force(unsigned, unsigned);
}

namespace field::sdr {
namespace {
constexpr std::uint32_t owner_reg = 0x600c101c;
constexpr std::uint32_t dump_ctrl = 0x60033d5c;
constexpr std::uint32_t dump_format = 0x60033d90;
constexpr std::uint32_t sentinel = 0xa5a0055a;
constexpr std::uint32_t done_bit = 1u << 18;
constexpr std::uint32_t trigger_bit = 1u << 19;
constexpr std::uint32_t capture_control = 0x80000000u | (1u << 16) | capture_samples;
auto* const raw_iq = reinterpret_cast<volatile std::uint32_t*>(0x3fcd0000);
portMUX_TYPE capture_mux = portMUX_INITIALIZER_UNLOCKED;
std::atomic<bool> singleton{false};
std::uint64_t now_us() { return static_cast<std::uint64_t>(esp_timer_get_time()); }
class PhyLock {
public:
    PhyLock() : lock_(phy_get_lock()), held_(lock_ != 0 && _lock_try_acquire(&lock_) == 0) {}
    ~PhyLock() { if (held_) _lock_release(&lock_); }
    explicit operator bool() const { return held_; }
private:
    _lock_t lock_;
    bool held_;
};
struct RawTiming { std::uint64_t trigger, completed; bool done; };
// No FFT, RTOS waits, heap access or bank reads while modem owns the aperture.
RawTiming IRAM_ATTR __attribute__((noinline)) acquire_raw() {
    RawTiming t{};
    portENTER_CRITICAL(&capture_mux);
    const std::uint32_t saved_owner = REG_READ(owner_reg);
    const std::uint32_t saved_format = REG_READ(dump_format);
    REG_WRITE(dump_ctrl, 0);
    REG_WRITE(dump_format, (1u << 6) | (2u << 12) | (3u << 18));
    REG_WRITE(owner_reg, (saved_owner & ~15u) | 4u);
    t.trigger = static_cast<std::uint64_t>(esp_timer_get_time());
    REG_WRITE(dump_ctrl, capture_control);
    REG_WRITE(dump_ctrl, capture_control | trigger_bit);
    REG_WRITE(dump_ctrl, capture_control);
    while (!(REG_READ(dump_ctrl) & done_bit) &&
           static_cast<std::uint64_t>(esp_timer_get_time()) - t.trigger < 2000) {}
    t.done = (REG_READ(dump_ctrl) & done_bit) != 0;
    t.completed = static_cast<std::uint64_t>(esp_timer_get_time());
    REG_WRITE(dump_ctrl, 0);
    REG_WRITE(dump_format, saved_format);
    REG_WRITE(owner_reg, saved_owner);
    portEXIT_CRITICAL(&capture_mux);
    return t;
}
}
static_assert(std::is_trivially_copyable<Frame>::value);
static_assert(std::is_trivially_copyable<Status>::value);
bool S3Snapshot::begin() {
    field_sdr_capture_bank_anchor();
    if (task_) return true;
    bool expected = false;
    if (!singleton.compare_exchange_strong(expected, true)) return false;
    config_queue_ = xQueueCreateStatic(1, sizeof(Config), config_bytes_.data(), &config_storage_);
    frames_ = xQueueCreateStatic(1, sizeof(Frame), frame_bytes_.data(), &frame_storage_);
    statuses_ = xQueueCreateStatic(1, sizeof(Status), status_bytes_.data(), &status_storage_);
    if (!config_queue_ || !frames_ || !statuses_) { singleton.store(false); return false; }
    xQueueOverwrite(statuses_, &status_);
    if (xTaskCreatePinnedToCore(entry, "s3-adc-snapshot", 8192, this, 1, &task_, 0) != pdPASS) {
        singleton.store(false); return false;
    }
    return true;
}
bool S3Snapshot::request_start(Config config) {
    Status s;
    if (!task_ || config.channel < 1 || config.channel > 13 ||
        config.period_ms < 50 || config.period_ms > 1000 || !status(s) || !s.released) return false;
    bool expected = false;
    if (!session_active_.compare_exchange_strong(expected, true)) return false;
    wanted_.store(true);
    if (xQueueSend(config_queue_, &config, 0) == pdTRUE) return true;
    wanted_.store(false); session_active_.store(false); return false;
}
bool S3Snapshot::frame(Frame& output) const {
    return frames_ && xQueueReceive(frames_, &output, 0) == pdTRUE;
}
bool S3Snapshot::status(Status& output) const {
    if (!statuses_ || xQueuePeek(statuses_, &output, 0) != pdTRUE) return false;
    output.released = released();
    return true;
}
void S3Snapshot::fail(Error error, std::int32_t sdk) {
    status_.error = error; status_.sdk_error = sdk; ++status_.failures;
    wanted_.store(false); status_.state = State::Stopping;
}
bool S3Snapshot::fft(float* data, std::size_t n, void* pointer) {
    auto& self = *static_cast<S3Snapshot*>(pointer);
    return self.workspace_ && n == fft_bins &&
        dsps_fft2r_fc32_ansi_(data, static_cast<int>(n), self.workspace_->twiddle.data()) == ESP_OK &&
        dsps_bit_rev_fc32_ansi(data, static_cast<int>(n)) == ESP_OK;
}
bool S3Snapshot::enter(Config c) {
    if (!lease_.acknowledged()) { fail(Error::LeaseLost); return false; }
    if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
        fail(Error::BluetoothEnabled); return false;
    }
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) != ESP_ERR_WIFI_NOT_INIT) {
        fail(Error::ForeignWifi); return false;
    }
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 65536 ||
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 16384) {
        fail(Error::InternalMemory); return false;
    }
    if (dsps_fft2r_initialized) { fail(Error::FftBusy); return false; }
    void* memory = heap_caps_aligned_alloc(16, sizeof(Workspace), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) { fail(Error::WorkspaceMemory); return false; }
    workspace_ = new (memory) Workspace;
    prepare_window(*workspace_);
    auto error = dsps_fft2r_init_fc32(workspace_->twiddle.data(), fft_bins);
    if (error != ESP_OK) { fail(Error::Fft, error); return false; }
    dsp_owned_ = true;
    const auto event_loop = esp_event_loop_create_default();
    if (event_loop != ESP_OK && event_loop != ESP_ERR_INVALID_STATE) {
        fail(Error::Wifi, event_loop); return false;
    }
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0; // RAM Wi-Fi config; backend contains no NVS erase/write calls.
    init.static_rx_buf_num = 4;
    init.dynamic_rx_buf_num = 4;
    error = esp_wifi_init(&init);
    if (error != ESP_OK) { fail(Error::Wifi, error); return false; }
    wifi_initialized_ = true; status_.released = false;
    if ((error = esp_wifi_set_storage(WIFI_STORAGE_RAM)) != ESP_OK ||
        (error = esp_wifi_set_mode(WIFI_MODE_NULL)) != ESP_OK ||
        (error = esp_wifi_start()) != ESP_OK) { fail(Error::Wifi, error); return false; }
    wifi_started_ = true;
    if ((error = esp_wifi_set_ps(WIFI_PS_NONE)) != ESP_OK ||
        (error = esp_wifi_set_promiscuous(true)) != ESP_OK ||
        (error = esp_wifi_set_channel(c.channel, WIFI_SECOND_CHAN_NONE)) != ESP_OK) {
        fail(Error::Wifi, error); return false;
    }
    if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 24576 ||
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) < 8192) {
        fail(Error::InternalMemory); return false;
    }
    {
        PhyLock lock;
        if (!lock) { fail(Error::PhyBusy); return false; }
        // RX-only PBUS setup; no RF-test archive, transmit mode or private data offsets.
        stop_tx_tone(1);
        rom_pbus_workmode();
        rom_pbus_xpd_tx_off();
        rom_pbus_xpd_rx_on(1);
        rom_set_rxclk_en(1);
        rom_rx_gain_force(0, 0);
        prepared_ = true;
    }
    config_ = c; previous_end_ = 0; next_capture_ = now_us() + 3000;
    status_.state = State::Receiving;
    return true;
}
bool S3Snapshot::capture(Frame& output) {
    if (!prepared_ || !workspace_) return false;
    RawTiming timing{};
    {
        PhyLock lock;
        if (!lock) { ++status_.failures; status_.error = Error::PhyBusy; return false; }
        const auto owner = REG_READ(owner_reg);
        if (REG_READ(dump_ctrl) != 0 || (owner & 15u) != 0) {
            fail(Error::DumpBusy, owner); return false;
        }
        for (std::size_t i = 0; i < capture_samples; ++i) raw_iq[i] = sentinel;
        timing = acquire_raw();
    }
    if (!timing.done) { fail(Error::CaptureTimeout); return false; }
    const auto validity = validate_capture(raw_iq, capture_samples, sentinel);
    if (validity == RawValidity::Constant) { fail(Error::ConstantAdc); return false; }
    if (validity != RawValidity::Valid) { fail(Error::IncompleteCapture); return false; }
    const auto elapsed = timing.completed - timing.trigger;
    // Integer-microsecond timestamps have quantization uncertainty.
    if (elapsed < 126 || elapsed > 512) { fail(Error::InvalidCaptureTiming); return false; }
    if (!process_iq(raw_iq, capture_samples, *workspace_, fft, this, output)) {
        fail(Error::Fft); return false;
    }
    output.sequence = ++sequence_;
    output.trigger_us = timing.trigger; output.completed_us = timing.completed;
    output.gap_lower_bound_us = previous_end_ && timing.trigger > previous_end_
        ? timing.trigger - previous_end_ : 0;
    output.center_hz = (2407u + 5u * config_.channel) * 1000000u;
    previous_end_ = timing.completed;
    ++status_.captured; status_.error = Error::None;
    return true;
}
bool S3Snapshot::leave() {
    if (prepared_) {
        if (esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) return false;
        PhyLock lock;
        if (!lock) return false;
        rom_pbus_xpd_rx_on(0);
        rom_set_rxclk_en(0);
        prepared_ = false;
    }
    if (wifi_initialized_) {
        const auto promiscuous = esp_wifi_set_promiscuous(false);
        if (promiscuous != ESP_OK && promiscuous != ESP_ERR_WIFI_NOT_STARTED &&
            promiscuous != ESP_ERR_WIFI_NOT_INIT) return false;
        const auto error = esp_wifi_stop();
        if (error != ESP_OK && error != ESP_ERR_WIFI_NOT_STARTED && error != ESP_ERR_WIFI_NOT_INIT) return false;
        wifi_started_ = false;
    }
    if (wifi_initialized_) {
        const auto error = esp_wifi_deinit();
        if (error != ESP_OK && error != ESP_ERR_WIFI_NOT_INIT) return false;
        wifi_initialized_ = false;
    }
    if (dsp_owned_) { dsps_fft2r_deinit_fc32(); dsp_owned_ = false; }
    if (workspace_) { workspace_->~Workspace(); heap_caps_free(workspace_); workspace_ = nullptr; }
    status_.released = true;
    return true;
}
void S3Snapshot::publish() {
    status_.internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    status_.internal_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    status_.stack_free_bytes = uxTaskGetStackHighWaterMark(nullptr);
    xQueueOverwrite(statuses_, &status_);
}
void S3Snapshot::entry(void* pointer) { static_cast<S3Snapshot*>(pointer)->worker(); }
void S3Snapshot::worker() {
    for (;;) {
        Config command;
        if (xQueueReceive(config_queue_, &command, 0) == pdTRUE) {
            if (wanted_.load()) {
                config_ = command; status_.error = Error::None; status_.sdk_error = 0;
                status_.state = State::WaitingLease;
                status_.released = false;
                lease_deadline_ = now_us() + 5000000;
                xQueueReset(frames_);
            } else session_active_.store(false);
        }
        if (!wanted_.load() && status_.state != State::Idle && status_.state != State::Fault) {
            status_.state = State::Stopping;
        }
        if (status_.state == State::WaitingLease) {
            if (now_us() >= lease_deadline_) fail(Error::LeaseTimeout);
            else if (lease_.acknowledged()) { status_.state = State::Starting; enter(config_); }
        }
        if (status_.state == State::Receiving) {
            if (!lease_.acknowledged() || esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED)
                fail(Error::LeaseLost);
            else if (now_us() >= next_capture_) {
                Frame output;
                if (capture(output)) xQueueOverwrite(frames_, &output);
                next_capture_ = now_us() + std::uint64_t{config_.period_ms} * 1000;
            }
        }
        if (status_.state == State::Stopping && leave()) {
            xQueueReset(frames_);
            status_.state = status_.error == Error::None ? State::Idle : State::Fault;
            session_active_.store(false);
        }
        publish();
        vTaskDelay(pdMS_TO_TICKS(2) ? pdMS_TO_TICKS(2) : 1);
    }
}
}
#endif
