// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "ble_sources.hpp"
#include "psram_payload_queue.hpp"
#include "allocation_telemetry.hpp"
#include <Arduino.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <host/ble_gap.h>
#include <host/ble_gatt.h>

#if !defined(CONFIG_BT_NIMBLE_ENABLED)
#error "This backend requires the installed Arduino ESP32 NimBLE configuration."
#endif

namespace field::arduino {
// Firmware-lifetime singleton. Call begin once from setup before exposing sources.
// Do not destroy while the worker or host callbacks exist. No other BLE owner may
// initialize the stack or issue scans/connections outside this backend.
class EspBleBackend final : public BleBackend {
public:
    bool begin();
    EspBleBackend() = default;
    EspBleBackend(const EspBleBackend&) = delete;
    EspBleBackend& operator=(const EspBleBackend&) = delete;
    bool acquire(BleMode mode) override;
    void release(BleMode mode) override;
    BleState state(BleMode mode) const override;
    bool pop(BleMode mode, BlePacket& packet) override;
    bool send(const iosesp::CommandFrame& frame) override;
    void reconnect() override { reconnect_.store(true); }
    std::uint32_t dropped() const { return dropped_.load(); }
    bool allocation_snapshot(AllocationSnapshot& output) const {
        return allocations_ && xQueuePeek(allocations_, &output, 0) == pdTRUE;
    }
    bool pop_allocation_snapshot(AllocationSnapshot& output) {
        return allocations_ && xQueueReceive(allocations_, &output, 0) == pdTRUE;
    }
    void request_rf_quiesce();
    void release_rf_quiesce() { rf_requested_.store(false); }
    bool rf_quiescent() const;
    bool rf_released() const;
    bool rf_faulted() const;
    // Optional canonical MSB-first address allowlist. Set only before begin.
    bool peer(std::optional<std::array<std::uint8_t, 6>> address) {
        if (task_) return false;
        peer_filter_ = address;
        return true;
    }
private:
    enum class Kind : std::uint8_t {
        Connected, Disconnected, ScanStopped, Mtu, Service, ServiceDone,
        Characteristic, CharacteristicsDone, Descriptor, DescriptorsDone, Written
    };
    struct Event {
        Kind kind = Kind::Disconnected;
        int status = 0;
        std::uint16_t connection = BLE_HS_CONN_HANDLE_NONE, a = 0, b = 0;
        std::uint8_t match = 0, properties = 0;
    };
    static void worker_entry(void*);
    void worker();
    void signal(BleSignal value);
    void action(BleAction value);
    void handle(const Event& event);
    void packet(const BlePacket& packet);
    void post(const Event& event);
    void post(const BlePacket& packet);
    bool callback_task_context() {
        return !xPortInIsrContext();
    }
    void stop_radio();
    void connect_peer();
    void maintain_rf_quiesce();
    void allocation_checkpoint(AllocationCheckpoint point) {
        const auto sample = sample_allocation(point);
        if (allocations_ && xQueueSend(allocations_, &sample, 0) != pdTRUE) {
            AllocationSnapshot discarded;
            xQueueReceive(allocations_, &discarded, 0);
            xQueueSend(allocations_, &sample, 0);
        }
    }
    static int gap(ble_gap_event*, void*);
    static int mtu(std::uint16_t, const ble_gatt_error*, std::uint16_t, void*);
    static int service(std::uint16_t, const ble_gatt_error*, const ble_gatt_svc*, void*);
    static int characteristic(std::uint16_t, const ble_gatt_error*, const ble_gatt_chr*, void*);
    static int descriptor(std::uint16_t, const ble_gatt_error*, std::uint16_t, const ble_gatt_dsc*, void*);
    static int written(std::uint16_t, const ble_gatt_error*, ble_gatt_attr*, void*);
    BleMode requested() const;
    static constexpr std::size_t data_capacity = 16, control_capacity = 16, tx_capacity = 4;
    StaticQueue_t raw_control_storage_{};
    StaticQueue_t allocation_storage_{};
    alignas(4) std::array<std::uint8_t, sizeof(AllocationSnapshot) * 8> allocation_bytes_{};
    alignas(4) std::array<std::uint8_t, sizeof(Event) * control_capacity> control_bytes_{};
    PsramPayloadQueue<BlePacket, data_capacity> raw_, output_;
    PsramPayloadQueue<iosesp::CommandFrame, tx_capacity> tx_;
    QueueHandle_t controls_ = nullptr;
    QueueHandle_t allocations_ = nullptr;
    TaskHandle_t task_ = nullptr;
    std::atomic<std::uint32_t> control_{0}, heartbeat_{0}, dropped_{0};
    std::atomic<BleState> state_{BleState::Stopped};
    std::atomic<bool> reconnect_{false}, control_overflow_{false};
    std::atomic<bool> rf_requested_{false}, rf_paused_{false}, rf_busy_{false}, rf_fault_{false};
    BleLinkMachine machine_;
    std::optional<std::array<std::uint8_t, 6>> peer_filter_;
    ble_uuid_any_t service_uuid_{}, rx_uuid_{}, tx_uuid_{};
    ble_addr_t peer_{};
    std::uint64_t now_ = 0;
    std::uint16_t connection_ = BLE_HS_CONN_HANDLE_NONE, service_start_ = 0, service_end_ = 0;
    std::uint16_t rx_ = 0, tx_handle_ = 0, tx_end_ = 0, cccd_ = 0, mtu_ = 23;
    std::uint8_t own_address_type_ = 0, rx_properties_ = 0;
    bool opening_ = false, scanning_ = false, stack_started_ = false;
    static std::atomic<bool> singleton_claimed_;
};
} // namespace field::arduino
