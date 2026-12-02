// SPDX-License-Identifier: GPL-3.0-only
#include "esp_ble_backend.hpp"
#include <BLEDevice.h>
#include <esp_timer.h>
#include <esp_bt.h>
#include <nimble/nimble_port.h>
#include <host/ble_hs.h>
#include <os/os_mbuf.h>
#include <algorithm>
#include <cstring>

namespace field::arduino {
namespace {
std::uint64_t receipt_ms() { return static_cast<std::uint64_t>(esp_timer_get_time()) / 1000; }
std::uint32_t packed(BleMode owner, BleMode wanted) {
    return static_cast<std::uint32_t>(owner) | (static_cast<std::uint32_t>(wanted) << 8);
}
} // namespace
void EspBleBackend::request_rf_quiesce() {
    rf_requested_.store(true);
    control_.fetch_and(0xff);
}
bool EspBleBackend::rf_faulted() const {
    return rf_fault_.load() || (task_ && (rf_busy_.load() || rf_requested_.load()) &&
        static_cast<std::uint32_t>(receipt_ms()) - heartbeat_.load() > 15000);
}
bool EspBleBackend::rf_quiescent() const {
    if (!rf_requested_.load() || rf_faulted()) return false;
    if (!task_) return !BLEDevice::getInitialized() &&
        esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_ENABLED;
    return rf_paused_.load() && !rf_busy_.load();
}
bool EspBleBackend::rf_released() const {
    return !rf_requested_.load() && !rf_paused_.load() && !rf_busy_.load() && !rf_faulted() &&
        (!task_ || (control_.load() == 0 && state_.load() == BleState::Stopped));
}
void EspBleBackend::maintain_rf_quiesce() {
    if (!rf_requested_.load()) {
        if (!rf_fault_.load()) {
            rf_paused_.store(false);
            rf_busy_.store(false);
        }
        return;
    }
    if (rf_paused_.load() || rf_fault_.load()) return;
    rf_busy_.store(true);
    if (machine_.state() == BleState::Fault) {
        rf_fault_.store(true); return;
    }
    if (machine_.state() != BleState::Stopped || control_.load() != 0 ||
        scanning_ || opening_ || connection_ != BLE_HS_CONN_HANDLE_NONE) return;
    if (stack_started_) {
        if (ble_gap_disc_active() || ble_gap_conn_active()) return;
        allocation_checkpoint(AllocationCheckpoint::BeforeBleDeinit);
        // Verify the host OFF state while its dynamic context still exists.
        const auto stopped = nimble_port_stop();
        if ((stopped != 0 && stopped != BLE_HS_EALREADY) || ble_hs_is_enabled()) {
            rf_fault_.store(true); state_.store(BleState::Fault); return;
        }
        // The second host stop in this SDK returns EALREADY without waiting.
        // false retains reinitialization support; never call deinit(true).
        BLEDevice::deinit(false);
        allocation_checkpoint(AllocationCheckpoint::AfterBleDeinit);
        if (BLEDevice::getInitialized() ||
            esp_bt_controller_get_status() != ESP_BT_CONTROLLER_STATUS_IDLE) {
            rf_fault_.store(true); state_.store(BleState::Fault); return;
        }
        stack_started_ = false;
    } else if (BLEDevice::getInitialized() ||
               esp_bt_controller_get_status() == ESP_BT_CONTROLLER_STATUS_ENABLED) {
        // A foreign stack must never be adopted or destroyed.
        rf_fault_.store(true); state_.store(BleState::Fault); return;
    }
    machine_ = BleLinkMachine{};
    state_.store(BleState::Stopped);
    xQueueReset(controls_); raw_.reset(); output_.reset(); tx_.reset();
    reconnect_.store(false); control_overflow_.store(false);
    rf_paused_.store(true); rf_busy_.store(false);
}
std::atomic<bool> EspBleBackend::singleton_claimed_{false};
bool EspBleBackend::begin() {
    if (xPortInIsrContext() || !esp_ptr_internal(this)) return false;
    if (task_) return true;
    bool expected = false;
    if (!singleton_claimed_.compare_exchange_strong(expected, true)) return false;
    controls_ = xQueueCreateStatic(control_capacity, sizeof(Event), control_bytes_.data(), &raw_control_storage_);
    allocations_ = xQueueCreateStatic(8, sizeof(AllocationSnapshot), allocation_bytes_.data(), &allocation_storage_);
    const bool payloads_ready = raw_.begin() && output_.begin() && tx_.begin();
    heartbeat_.store(static_cast<std::uint32_t>(receipt_ms()));
    if (!controls_ || !allocations_ || !payloads_ready ||
        xTaskCreatePinnedToCore(worker_entry, "ble-source", 8192, this, 1, &task_, 0) != pdPASS) {
        if (controls_) vQueueDelete(controls_);
        if (allocations_) vQueueDelete(allocations_);
        controls_ = nullptr; allocations_ = nullptr;
        raw_.reset(); output_.reset(); tx_.reset();
        singleton_claimed_.store(false);
        state_.store(BleState::Fault);
        return false;
    }
    state_.store(BleState::Stopped);
    return true;
}
BleMode EspBleBackend::requested() const {
    return static_cast<BleMode>((control_.load() >> 8) & 0xff);
}
bool EspBleBackend::acquire(BleMode mode) {
    if (!task_ || (mode != BleMode::Passive && mode != BleMode::Piglet) ||
        state_.load() == BleState::Fault || rf_requested_.load() ||
        rf_paused_.load() || rf_busy_.load() || rf_fault_.load()) return false;
    std::uint32_t expected = 0;
    if (!control_.compare_exchange_strong(expected, packed(mode, mode))) return false;
    if (rf_requested_.load()) { release(mode); return false; }
    return true;
}
void EspBleBackend::release(BleMode mode) {
    auto expected = packed(mode, mode);
    control_.compare_exchange_strong(expected, packed(mode, BleMode::None));
}
BleState EspBleBackend::state(BleMode mode) const {
    if (!task_) return BleState::Fault;
    const auto current = state_.load();
    if (current == BleState::Fault) return current;
    const auto owner = static_cast<BleMode>(control_.load() & 0xff);
    if (owner != mode) return BleState::Stopped;
    const auto elapsed = static_cast<std::uint32_t>(receipt_ms()) - heartbeat_.load();
    return elapsed > 15000 ? BleState::Fault : current;
}
bool EspBleBackend::pop(BleMode mode, BlePacket& packet) {
    return requested() == mode && output_.receive(packet);
}
bool EspBleBackend::send(const iosesp::CommandFrame& frame) {
    return requested() == BleMode::Piglet && state_.load() == BleState::Ready &&
        frame.size >= iosesp::header_size && frame.size <= frame.bytes.size() &&
        tx_.send(frame);
}
void EspBleBackend::post(const Event& event) {
    if (xPortInIsrContext()) return;
    if (xQueueSend(controls_, &event, 0) != pdTRUE) {
        ++dropped_;
        control_overflow_.store(true);
    }
}
void EspBleBackend::post(const BlePacket& packet) {
    if (xPortInIsrContext()) return;
    if (requested() == BleMode::None || rf_requested_.load() || rf_paused_.load()) return;
    if (!raw_.send(packet)) {
        ++dropped_;
        if (packet.kind == BlePacket::Kind::Notification) reconnect_.store(true);
    }
}
void EspBleBackend::worker_entry(void* self) { static_cast<EspBleBackend*>(self)->worker(); }
void EspBleBackend::signal(BleSignal value) {
    action(machine_.update(now_, requested(), value));
    state_.store(machine_.state());
}
void EspBleBackend::worker() {
    for (;;) {
        now_ = receipt_ms();
        heartbeat_.store(static_cast<std::uint32_t>(now_));
        if (rf_paused_.load() || rf_fault_.load()) {
            maintain_rf_quiesce();
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        signal(BleSignal::None);
        if (reconnect_.exchange(false) || control_overflow_.exchange(false)) signal(BleSignal::Failed);
        Event event;
        for (unsigned i = 0; i < 16 && xQueueReceive(controls_, &event, 0) == pdTRUE; ++i) handle(event);
        BlePacket data;
        for (unsigned i = 0; i < 8 && raw_.receive(data); ++i) packet(data);
        if (machine_.state() == BleState::Connecting && !opening_ && !scanning_ && !ble_gap_disc_active()) connect_peer();
        if (machine_.state() == BleState::Stopping && !scanning_ && !opening_ && !ble_gap_disc_active() &&
            !ble_gap_conn_active() && connection_ == BLE_HS_CONN_HANDLE_NONE) signal(BleSignal::Stopped);
        if (machine_.state() == BleState::Stopped) {
            auto value = control_.load();
            if (((value >> 8) & 0xff) == 0) {
                output_.reset();
                tx_.reset();
                control_.compare_exchange_strong(value, 0);
            }
        }
        maintain_rf_quiesce();
        if (rf_paused_.load() || rf_fault_.load()) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        iosesp::CommandFrame command;
        if (machine_.state() == BleState::Ready && tx_.receive(command)) {
            int result = BLE_HS_EINVAL;
            if (command.size <= static_cast<std::size_t>(mtu_ - 3)) {
                if (rx_properties_ & BLE_GATT_CHR_PROP_WRITE_NO_RSP) {
                    result = ble_gattc_write_no_rsp_flat(connection_, rx_, command.bytes.data(), command.size);
                } else {
                    result = ble_gattc_write_flat(connection_, rx_, command.bytes.data(), command.size, written, this);
                }
            }
            if (result != 0) signal(BleSignal::Failed);
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
void EspBleBackend::action(BleAction value) {
    int result = 0;
    switch (value) {
    case BleAction::None: return;
    case BleAction::Initialize:
        allocation_checkpoint(AllocationCheckpoint::BeforeBleInit);
        // Never adopt or tear down a stack initialized by another subsystem.
        if (BLEDevice::getInitialized() || !BLEDevice::init("") ||
            ble_hs_id_infer_auto(0, &own_address_type_) != 0 ||
            ble_att_set_preferred_mtu(247) != 0 ||
            ble_uuid_from_str(&service_uuid_, iosesp::service_uuid) != 0 ||
            ble_uuid_from_str(&rx_uuid_, iosesp::rx_uuid) != 0 ||
            ble_uuid_from_str(&tx_uuid_, iosesp::tx_uuid) != 0) {
            // No ownership release is safe after partially initialized stack.
            signal(BleSignal::Fatal);
            return;
        }
        stack_started_ = true;
        allocation_checkpoint(AllocationCheckpoint::AfterBleInit);
        signal(BleSignal::StackReady);
        return;
    case BleAction::ScanPassive:
    case BleAction::ScanPiglet: {
        raw_.reset();
        output_.reset();
        tx_.reset();
        service_start_ = service_end_ = rx_ = tx_handle_ = tx_end_ = cccd_ = 0;
        opening_ = false;
        ble_gap_disc_params params{};
        params.passive = 1;
        params.itvl = 160;
        params.window = 80;
        params.filter_duplicates = 0;
        result = ble_gap_disc(own_address_type_, BLE_HS_FOREVER, &params, gap, this);
        if (result == 0) scanning_ = true;
        break;
    }
    case BleAction::Connect:
        if (ble_gap_disc_active()) result = ble_gap_disc_cancel();
        // NimBLE documents successful cancel as fully aborted; no DISC_COMPLETE
        // callback is promised for an explicit cancel.
        if ((result == 0 || result == BLE_HS_EALREADY) && !ble_gap_disc_active()) {
            scanning_ = false;
            result = 0;
        }
        break;
    case BleAction::Discover:
        result = ble_gattc_exchange_mtu(connection_, mtu, this);
        if (result == BLE_HS_EALREADY) {
            Event event;
            event.kind = Kind::Mtu;
            event.connection = connection_;
            event.a = ble_att_mtu(connection_);
            post(event);
            result = 0;
        }
        break;
    case BleAction::Subscribe:
        result = ble_gattc_disc_all_dscs(connection_, tx_handle_, tx_end_, descriptor, this);
        break;
    case BleAction::Disconnect:
        stop_radio();
        return;
    }
    if (result != 0) signal(BleSignal::Failed);
}
void EspBleBackend::connect_peer() {
    opening_ = true;
    const auto result = ble_gap_connect(own_address_type_, &peer_, 10000, nullptr, gap, this);
    if (result != 0) { opening_ = false; signal(BleSignal::Failed); }
}
void EspBleBackend::stop_radio() {
    output_.reset();
    tx_.reset();
    if (!stack_started_) return;
    if (ble_gap_disc_active()) {
        const auto result = ble_gap_disc_cancel();
        if ((result == 0 || result == BLE_HS_EALREADY) && !ble_gap_disc_active()) scanning_ = false;
    } else {
        scanning_ = false;
    }
    if (ble_gap_conn_active()) ble_gap_conn_cancel();
    if (connection_ != BLE_HS_CONN_HANDLE_NONE &&
        ble_gap_terminate(connection_, BLE_ERR_REM_USER_CONN_TERM) == BLE_HS_ENOTCONN) {
        connection_ = BLE_HS_CONN_HANDLE_NONE;
    }
}
void EspBleBackend::handle(const Event& event) {
    if (event.kind == Kind::Connected) {
        opening_ = false;
        if (event.status == 0) {
            connection_ = event.connection;
            if (machine_.state() == BleState::Connecting) signal(BleSignal::Connected);
            else stop_radio();
        } else if (machine_.state() != BleState::Stopping) signal(BleSignal::Failed);
        return;
    }
    if (event.kind == Kind::Disconnected) {
        if (event.connection == connection_) {
            connection_ = BLE_HS_CONN_HANDLE_NONE;
            opening_ = false;
            signal(BleSignal::Disconnected);
        }
        return;
    }
    if (event.kind == Kind::ScanStopped) {
        scanning_ = false;
        if (machine_.state() == BleState::Scanning) signal(BleSignal::Failed);
        return;
    }
    if (event.connection != connection_ || machine_.state() == BleState::Stopping ||
        machine_.state() == BleState::Fault) return;
    switch (event.kind) {
    case Kind::Mtu:
        mtu_ = event.a;
        if (event.status || mtu_ < 203 ||
            ble_gattc_disc_svc_by_uuid(connection_, &service_uuid_.u, service, this) != 0) signal(BleSignal::Failed);
        break;
    case Kind::Service:
        if (service_start_) { signal(BleSignal::Failed); break; }
        service_start_ = event.a;
        service_end_ = event.b;
        tx_end_ = service_end_;
        break;
    case Kind::ServiceDone:
        if (event.status != BLE_HS_EDONE || !service_start_ ||
            ble_gattc_disc_all_chrs(connection_, service_start_, service_end_, characteristic, this) != 0) signal(BleSignal::Failed);
        break;
    case Kind::Characteristic:
        if (tx_handle_ && event.a > tx_handle_ && event.a <= tx_end_) tx_end_ = event.a - 1;
        if (event.match == 1) { rx_ = event.b; rx_properties_ = event.properties; }
        if (event.match == 2 && (event.properties & BLE_GATT_CHR_PROP_NOTIFY)) tx_handle_ = event.b;
        break;
    case Kind::CharacteristicsDone:
        if (event.status == BLE_HS_EDONE && rx_ && tx_handle_ &&
            (rx_properties_ & (BLE_GATT_CHR_PROP_WRITE | BLE_GATT_CHR_PROP_WRITE_NO_RSP))) signal(BleSignal::ServiceReady);
        else signal(BleSignal::Failed);
        break;
    case Kind::Descriptor: cccd_ = event.a; break;
    case Kind::DescriptorsDone: {
        const std::uint8_t enable[2] = {1, 0};
        if (event.status != BLE_HS_EDONE || !cccd_ ||
            ble_gattc_write_flat(connection_, cccd_, enable, sizeof(enable), written, this) != 0) signal(BleSignal::Failed);
        break;
    }
    case Kind::Written:
        if (event.status != 0) signal(BleSignal::Failed);
        else if (event.a == cccd_ && machine_.state() == BleState::Subscribing) signal(BleSignal::Subscribed);
        break;
    default: break;
    }
}
void EspBleBackend::packet(const BlePacket& packet) {
    if (requested() == BleMode::None) return;
    if (packet.kind == BlePacket::Kind::Advertisement && machine_.state() == BleState::Scanning) {
        if (machine_.mode() == BleMode::Piglet) {
            Advertisement adv;
            if (!packet.connectable || !decode_advertisement(packet.bytes.data(), packet.size, adv) || !adv.iosesp_service ||
                (peer_filter_ && *peer_filter_ != packet.address)) return;
            peer_.type = packet.address_type;
            std::reverse_copy(packet.address.begin(), packet.address.end(), peer_.val);
            signal(BleSignal::PeerFound);
            return;
        }
    } else if (packet.kind != BlePacket::Kind::Notification || packet.connection != connection_ ||
               packet.attribute_handle != tx_handle_ ||
               (machine_.state() != BleState::Ready && machine_.state() != BleState::Subscribing)) return;
    if (!output_.send(packet)) {
        ++dropped_;
        if (packet.kind == BlePacket::Kind::Notification) signal(BleSignal::Failed);
    }
}
int EspBleBackend::gap(ble_gap_event* event, void* context) {
    auto& self = *static_cast<EspBleBackend*>(context);
    if (!self.callback_task_context()) return 0;
    Event control;
    switch (event->type) {
    case BLE_GAP_EVENT_DISC: {
        if (event->disc.length_data > 62) return 0;
        BlePacket packet;
        packet.receipt_ms = receipt_ms();
        packet.address_type = event->disc.addr.type;
        packet.connectable = event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND ||
                             event->disc.event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND;
        std::reverse_copy(event->disc.addr.val, event->disc.addr.val + 6, packet.address.begin());
        packet.rssi = event->disc.rssi;
        packet.size = event->disc.length_data;
        std::copy_n(event->disc.data, packet.size, packet.bytes.begin());
        self.post(packet);
        return 0;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE: control.kind = Kind::ScanStopped; break;
    case BLE_GAP_EVENT_CONNECT:
        control.kind = Kind::Connected;
        control.status = event->connect.status;
        control.connection = event->connect.conn_handle;
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        control.kind = Kind::Disconnected;
        control.connection = event->disconnect.conn.conn_handle;
        break;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        BlePacket packet;
        packet.kind = BlePacket::Kind::Notification;
        packet.connection = event->notify_rx.conn_handle;
        packet.attribute_handle = event->notify_rx.attr_handle;
        packet.receipt_ms = receipt_ms();
        const auto length = OS_MBUF_PKTLEN(event->notify_rx.om);
        if (length > packet.bytes.size() || os_mbuf_copydata(event->notify_rx.om, 0, length, packet.bytes.data()) != 0) {
            self.reconnect_.store(true);
            ++self.dropped_;
            return 0;
        }
        packet.size = length;
        self.post(packet);
        return 0;
    }
    default: return 0;
    }
    self.post(control);
    return 0;
}
int EspBleBackend::mtu(std::uint16_t connection, const ble_gatt_error* error, std::uint16_t value, void* context) {
    if (!static_cast<EspBleBackend*>(context)->callback_task_context()) return 0;
    Event event;
    event.kind = Kind::Mtu;
    event.connection = connection;
    event.status = error->status;
    event.a = value;
    static_cast<EspBleBackend*>(context)->post(event);
    return 0;
}
int EspBleBackend::service(std::uint16_t connection, const ble_gatt_error* error, const ble_gatt_svc* service, void* context) {
    if (!static_cast<EspBleBackend*>(context)->callback_task_context()) return 0;
    Event event;
    event.kind = error->status == 0 && service ? Kind::Service : Kind::ServiceDone;
    event.connection = connection;
    event.status = error->status;
    if (service && !error->status) { event.a = service->start_handle; event.b = service->end_handle; }
    static_cast<EspBleBackend*>(context)->post(event);
    return 0;
}
int EspBleBackend::characteristic(std::uint16_t connection, const ble_gatt_error* error, const ble_gatt_chr* chr, void* context) {
    if (!static_cast<EspBleBackend*>(context)->callback_task_context()) return 0;
    auto& self = *static_cast<EspBleBackend*>(context);
    Event event;
    event.kind = error->status == 0 && chr ? Kind::Characteristic : Kind::CharacteristicsDone;
    event.connection = connection;
    event.status = error->status;
    if (chr && !error->status) {
        event.a = chr->def_handle;
        event.b = chr->val_handle;
        event.properties = chr->properties;
        if (ble_uuid_cmp(&chr->uuid.u, &self.rx_uuid_.u) == 0) event.match = 1;
        if (ble_uuid_cmp(&chr->uuid.u, &self.tx_uuid_.u) == 0) event.match = 2;
    }
    self.post(event);
    return 0;
}
int EspBleBackend::descriptor(std::uint16_t connection, const ble_gatt_error* error, std::uint16_t,
                              const ble_gatt_dsc* descriptor, void* context) {
    if (!static_cast<EspBleBackend*>(context)->callback_task_context()) return 0;
    Event event;
    event.connection = connection;
    event.status = error->status;
    event.kind = Kind::DescriptorsDone;
    if (descriptor && !error->status) {
        if (descriptor->uuid.u.type != BLE_UUID_TYPE_16 || descriptor->uuid.u16.value != 0x2902) return 0;
        event.kind = Kind::Descriptor;
        event.a = descriptor->handle;
    }
    static_cast<EspBleBackend*>(context)->post(event);
    return 0;
}
int EspBleBackend::written(std::uint16_t connection, const ble_gatt_error* error, ble_gatt_attr* attr, void* context) {
    if (!static_cast<EspBleBackend*>(context)->callback_task_context()) return 0;
    Event event;
    event.kind = Kind::Written;
    event.connection = connection;
    event.status = error->status;
    if (attr) event.a = attr->handle;
    static_cast<EspBleBackend*>(context)->post(event);
    return 0;
}
} // namespace field::arduino
