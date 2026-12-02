// SPDX-License-Identifier: GPL-3.0-only
#include "ble_sources.hpp"
#include <algorithm>
#include <cstdio>

namespace field::arduino {
namespace {
bool recent(std::uint64_t receipt, std::uint64_t now, std::uint64_t limit = 10000) {
    return receipt <= now && now - receipt <= limit;
}
std::string address_text(const std::array<std::uint8_t, 6>& address) {
    std::array<char, 18> text{};
    std::snprintf(text.data(), text.size(), "%02x:%02x:%02x:%02x:%02x:%02x",
        address[0], address[1], address[2], address[3], address[4], address[5]);
    return text.data();
}
void attach_context(wardrive::Observation& observation, const ContextProvider& context) {
    const auto accepted = context.context_at(observation.observed_ms);
    observation.utc_seconds = accepted.utc;
    if (!observation.location) observation.location = accepted.location;
}
bool available(BleState state) { return state != BleState::Fault; }
} // namespace
BleLinkMachine::BleLinkMachine(BleDeadlines deadlines) : deadlines_(deadlines) {
    for (auto* value : {&deadlines_.startup_ms, &deadlines_.discovery_ms, &deadlines_.connect_ms,
                       &deadlines_.service_ms, &deadlines_.subscribe_ms, &deadlines_.shutdown_ms,
                       &deadlines_.retry_ms}) {
        *value = std::clamp<std::uint32_t>(*value, 1, 60000);
    }
}
BleAction BleLinkMachine::enter(BleState state, std::uint64_t now, BleAction action) {
    state_ = state;
    entered_ = now;
    return action;
}
BleAction BleLinkMachine::update(std::uint64_t now, BleMode requested, BleSignal signal) {
    const bool clock_reset = initialized_ && now < previous_;
    previous_ = now;
    initialized_ = true;
    if (state_ == BleState::Fault) return BleAction::None;
    if (signal == BleSignal::Fatal) return enter(BleState::Fault, now, BleAction::None);
    if (signal == BleSignal::StackReady) stack_ready_ = true;
    if (state_ == BleState::Stopped) {
        if (requested == BleMode::None) return BleAction::None;
        mode_ = requested;
        retry_ = false;
        return stack_ready_
            ? enter(BleState::Scanning, now, mode_ == BleMode::Passive
                ? BleAction::ScanPassive : BleAction::ScanPiglet)
            : enter(BleState::Starting, now, BleAction::Initialize);
    }
    if (state_ == BleState::Backoff) {
        if (requested != mode_) {
            mode_ = BleMode::None;
            return enter(BleState::Stopped, now, BleAction::None);
        }
        if (clock_reset) entered_ = now;
        if (now - entered_ >= deadlines_.retry_ms) {
            return enter(BleState::Scanning, now, mode_ == BleMode::Passive
                ? BleAction::ScanPassive : BleAction::ScanPiglet);
        }
        return BleAction::None;
    }
    if (state_ == BleState::Stopping) {
        if (signal == BleSignal::Stopped) {
            if (retry_ && requested == mode_) return enter(BleState::Backoff, now, BleAction::None);
            mode_ = BleMode::None;
            return enter(BleState::Stopped, now, BleAction::None);
        }
        if (clock_reset) entered_ = now;
        if (now - entered_ >= deadlines_.shutdown_ms) {
            return enter(BleState::Fault, now, BleAction::None);
        }
        return BleAction::None;
    }
    if (clock_reset || requested != mode_ || signal == BleSignal::Failed ||
        signal == BleSignal::Disconnected) {
        retry_ = requested == mode_ && requested != BleMode::None;
        return enter(BleState::Stopping, now, BleAction::Disconnect);
    }
    if (state_ == BleState::Starting && signal == BleSignal::StackReady) {
        return enter(BleState::Scanning, now, mode_ == BleMode::Passive
            ? BleAction::ScanPassive : BleAction::ScanPiglet);
    }
    if (state_ == BleState::Scanning && mode_ == BleMode::Piglet && signal == BleSignal::PeerFound) {
        return enter(BleState::Connecting, now, BleAction::Connect);
    }
    if (state_ == BleState::Connecting && signal == BleSignal::Connected) {
        return enter(BleState::Discovering, now, BleAction::Discover);
    }
    if (state_ == BleState::Discovering && signal == BleSignal::ServiceReady) {
        return enter(BleState::Subscribing, now, BleAction::Subscribe);
    }
    if (state_ == BleState::Subscribing && signal == BleSignal::Subscribed) {
        return enter(BleState::Ready, now, BleAction::None);
    }
    std::uint32_t timeout = 0;
    switch (state_) {
    case BleState::Starting: timeout = deadlines_.startup_ms; break;
    case BleState::Scanning:
        if (mode_ == BleMode::Piglet) timeout = deadlines_.discovery_ms;
        break;
    case BleState::Connecting: timeout = deadlines_.connect_ms; break;
    case BleState::Discovering: timeout = deadlines_.service_ms; break;
    case BleState::Subscribing: timeout = deadlines_.subscribe_ms; break;
    default: break;
    }
    if (timeout && now - entered_ >= timeout) {
        if (state_ == BleState::Starting) return enter(BleState::Fault, now, BleAction::None);
        retry_ = true;
        return enter(BleState::Stopping, now, BleAction::Disconnect);
    }
    return BleAction::None;
}

bool decode_advertisement(const std::uint8_t* bytes, std::size_t size, Advertisement& out) {
    if ((!bytes && size) || size > 62) return false;
    out.name_size = 0;
    out.manufacturer.reset();
    out.iosesp_service = false;
    out.metadata = {};
    constexpr wardrive::Uuid128 bridge = {
        0x47,0x68,0x6f,0x73,0x74,0x45,0x53,0x50,0x42,0x72,0x69,0x64,0x67,0x65,0x53,0x76};
    const auto uuid = [](const std::uint8_t* p, std::size_t width) {
        wardrive::Uuid128 value = {0,0,0,0,0,0,0x10,0,0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb};
        if (width == 16) std::reverse_copy(p, p + width, value.begin());
        else for (std::size_t i = 0; i < width; ++i) value[3 - i] = p[i];
        return value;
    };
    const auto add_uuid = [&](const wardrive::Uuid128& value) {
        if (value == bridge) out.iosesp_service = true;
        auto& metadata = out.metadata;
        for (std::size_t i = 0; i < metadata.service_uuid_count; ++i)
            if (metadata.service_uuids[i] == value) return;
        if (metadata.service_uuid_count == metadata.service_uuids.size()) {
            metadata.flags |= wardrive::UuidsTruncated;
            return;
        }
        metadata.service_uuids[metadata.service_uuid_count++] = value;
    };
    bool complete_name = false, manufacturer_seen = false, service_seen = false;
    for (std::size_t offset = 0; offset < size;) {
        const auto length = bytes[offset++];
        if (!length) break;
        if (length > size - offset) return false;
        const auto type = bytes[offset];
        const auto* data = bytes + offset + 1;
        const auto payload = static_cast<std::size_t>(length - 1);
        if (type == 8 || type == 9) {
            if (!complete_name && (out.name_size == 0 || type == 9)) {
                out.name_size = std::min(payload, out.name.size());
                std::copy_n(data, out.name_size, out.name.begin());
                complete_name = type == 9;
            }
        } else if (type >= 2 && type <= 7) {
            const std::size_t width = type <= 3 ? 2 : type <= 5 ? 4 : 16;
            if (payload % width) return false;
            for (std::size_t i = 0; i < payload; i += width) add_uuid(uuid(data + i, width));
        } else if (type == 0x16 || type == 0x20 || type == 0x21) {
            const std::size_t width = type == 0x16 ? 2 : type == 0x20 ? 4 : 16;
            if (payload < width) return false;
            const auto value = uuid(data, width);
            add_uuid(value);
            auto& metadata = out.metadata;
            if (service_seen) metadata.flags |= wardrive::ServiceTruncated;
            else {
                metadata.service_data_uuid = value;
                metadata.flags |= wardrive::ServiceDataUuidKnown;
                const auto count = std::min(payload - width, metadata.service_data.size());
                std::copy_n(data + width, count, metadata.service_data.begin());
                metadata.service_size = static_cast<std::uint8_t>(count);
                if (count != payload - width) metadata.flags |= wardrive::ServiceTruncated;
                service_seen = true;
            }
        } else if (type == 0xff) {
            if (payload < 2) return false;
            auto& metadata = out.metadata;
            if (manufacturer_seen) metadata.flags |= wardrive::ManufacturerTruncated;
            else {
                out.manufacturer = static_cast<std::uint16_t>(data[0] | (data[1] << 8));
                const auto count = std::min(payload - 2, metadata.manufacturer_data.size());
                std::copy_n(data + 2, count, metadata.manufacturer_data.begin());
                metadata.manufacturer_size = static_cast<std::uint8_t>(count);
                if (count != payload - 2) metadata.flags |= wardrive::ManufacturerTruncated;
                manufacturer_seen = true;
            }
        }
        offset += length;
    }
    return true;
}
wardrive::SourceInfo PassiveBleSource::info() const {
    return {id_, wardrive::SourceKind::InternalBle, "Internal BLE", available(backend_.state(BleMode::Passive))};
}
bool PassiveBleSource::start() {
    if (active_) return true;
    active_ = backend_.acquire(BleMode::Passive);
    return active_;
}
void PassiveBleSource::stop() {
    if (active_) backend_.release(BleMode::Passive);
    active_ = false;
}
std::optional<wardrive::Observation> PassiveBleSource::poll(std::uint64_t now) {
    if (!active_) return {};
    for (unsigned budget = 0; budget < 8; ++budget) {
        BlePacket packet;
        if (!backend_.pop(BleMode::Passive, packet)) break;
        Advertisement parsed;
        if (packet.kind != BlePacket::Kind::Advertisement ||
            !recent(packet.receipt_ms, now) || packet.size > packet.bytes.size() ||
            !decode_advertisement(packet.bytes.data(), packet.size, parsed)) { ++rejected_; continue; }
        wardrive::Observation out;
        out.type = wardrive::SignalType::Ble;
        out.key = address_text(packet.address);
        out.name.assign(reinterpret_cast<const char*>(parsed.name.data()), parsed.name_size);
        out.auth = "UNKNOWN";
        out.rssi = packet.rssi;
        if (parsed.manufacturer) out.manufacturer_id = *parsed.manufacturer;
        out.metadata = parsed.metadata;
        out.metadata.source_kind = wardrive::SourceKind::InternalBle;
        out.metadata.flags |= wardrive::SourceKindKnown;
        out.metadata.connectability = packet.connectable ? wardrive::Connectability::Yes : wardrive::Connectability::Unknown;
        if (packet.address_type == 0 || packet.address_type == 2) out.metadata.address_kind = wardrive::AddressKind::Public;
        else if (packet.address_type == 1 || packet.address_type == 3) {
            const auto top = packet.address[0] >> 6;
            out.metadata.address_kind = top == 3 ? wardrive::AddressKind::RandomStatic :
                top == 1 ? wardrive::AddressKind::RandomResolvable :
                top == 0 ? wardrive::AddressKind::RandomNonResolvable : wardrive::AddressKind::Unknown;
        }
        out.source_id = id_;
        out.observed_ms = packet.receipt_ms;
        attach_context(out, context_);
        return out;
    }
    return {};
}
PigletSource::PigletSource(std::uint8_t id, BleBackend& backend, const ContextProvider& context)
    : id_(id), backend_(backend), context_(context), client_(&PigletSource::receive, this) {}
wardrive::SourceInfo PigletSource::info() const {
    return {id_, wardrive::SourceKind::Piglet, "Piglet iosESP", available(backend_.state(BleMode::Piglet))};
}
void PigletSource::reset_protocol() {
    client_.disconnected();
    linked_ = false;
    configured_ = protocol_error_ = false;
    head_ = count_ = 0;
    gps_.reset();
    diagnostics_ = {};
}
bool PigletSource::start() {
    if (active_) return true;
    active_ = backend_.acquire(BleMode::Piglet);
    if (active_) { reset_protocol(); initialized_ = false; stream_wanted_ = true; }
    return active_;
}
void PigletSource::stop() {
    if (active_) backend_.release(BleMode::Piglet);
    active_ = false;
    reset_protocol();
}
void PigletSource::fail() {
    ++failures_;
    backend_.reconnect();
    reset_protocol();
}
bool PigletSource::command(std::uint64_t now, iosesp::Command command, iosesp::Channels channels) {
    if (!active_ || !linked_) return false;
    const auto frame = client_.command(command, channels);
    if (!frame) return false;
    if (!backend_.send(*frame)) { fail(); return false; }
    command_at_ = now;
    if (command == iosesp::Command::Start) {
        stream_wanted_ = configured_ = true;
        link_at_ = now;
    }
    if (command == iosesp::Command::Stop) stream_wanted_ = false;
    return true;
}
void PigletSource::receive(void* context, const iosesp::Event& event) {
    auto& self = *static_cast<PigletSource*>(context);
    if (event.kind == iosesp::Kind::Caps) self.diagnostics_.capabilities = event.caps;
    if (event.kind == iosesp::Kind::Status) {
        self.diagnostics_.node_aps = event.aps;
        self.diagnostics_.node_scans = event.scans;
        self.diagnostics_.status_known = true;
    }
    if (event.kind == iosesp::Kind::Ack && event.status != 0) self.protocol_error_ = true;
    if (event.kind != iosesp::Kind::Malformed && event.kind != iosesp::Kind::Unknown) {
        self.last_valid_ = self.packet_receipt_;
        self.diagnostics_.receipt_ms = self.packet_receipt_;
    }
    if (event.kind == iosesp::Kind::Gps) {
        self.diagnostics_.node_uptime_ms = event.gps.node_uptime_ms;
        self.diagnostics_.satellites = event.gps.satellites;
        if (!event.gps.fix) { self.gps_.reset(); return; }
        wardrive::Location fix;
        fix.latitude = event.gps.latitude;
        fix.longitude = event.gps.longitude;
        fix.altitude_m = event.gps.altitude_m;
        fix.captured_ms = self.packet_receipt_;
        self.gps_ = fix;
    } else if (event.kind == iosesp::Kind::Ap) {
        self.diagnostics_.node_uptime_ms = event.ap.node_uptime_ms;
        if (self.count_ == self.records_.size()) { ++self.dropped_; return; }
        const auto next = (self.head_ + self.count_) % self.records_.size();
        auto& record = self.records_[next];
        record.ap = event.ap;
        record.receipt_ms = self.packet_receipt_;
        record.location = self.gps_ && recent(self.gps_->captured_ms, self.packet_receipt_, 15000)
            ? self.gps_ : std::nullopt;
        ++self.count_;
    }
}
std::optional<wardrive::Observation> PigletSource::poll(std::uint64_t now) {
    if (!active_) return {};
    if (initialized_ && now < previous_) { fail(); previous_ = now; return {}; }
    initialized_ = true;
    previous_ = now;
    if (backend_.state(BleMode::Piglet) != BleState::Ready) {
        reset_protocol();
        return {};
    }
    if (!linked_) {
        client_.connected();
        linked_ = true;
        link_at_ = last_valid_ = now;
    }
    for (unsigned budget = 0; budget < 8; ++budget) {
        BlePacket packet;
        if (!backend_.pop(BleMode::Piglet, packet)) break;
        if (packet.kind != BlePacket::Kind::Notification || !recent(packet.receipt_ms, now) ||
            packet.size > packet.bytes.size()) { ++dropped_; fail(); return {}; }
        packet_receipt_ = packet.receipt_ms;
        client_.feed(packet.bytes.data(), packet.size);
    }
    if (protocol_error_) { fail(); return {}; }
    if (stream_wanted_ && client_.state() == iosesp::State::Ready && !client_.awaiting_ack()) {
        if (!command(now, iosesp::Command::Start, channels_)) { if (linked_) fail(); return {}; }
    } else if (stream_wanted_ && !configured_ && client_.state() == iosesp::State::Streaming &&
               !client_.awaiting_ack()) {
        if (channels_.count && !command(now, iosesp::Command::Channels, channels_)) {
            if (linked_) fail();
            return {};
        }
        configured_ = true;
    }
    if ((client_.awaiting_ack() && now - command_at_ >= 5000) ||
        (stream_wanted_ && client_.state() != iosesp::State::Streaming && now - link_at_ >= 10000) ||
        (client_.state() == iosesp::State::Streaming && now - last_valid_ >= 20000)) {
        fail();
        return {};
    }
    while (count_) {
        const auto record = records_[head_];
        head_ = (head_ + 1) % records_.size();
        --count_;
        if (!recent(record.receipt_ms, now)) { ++dropped_; continue; }
        wardrive::Observation out;
        out.type = wardrive::SignalType::Wifi;
        out.key = address_text(record.ap.bssid);
        out.name.assign(reinterpret_cast<const char*>(record.ap.ssid.data()), record.ap.ssid_size);
        out.auth = record.ap.auth.data();
        out.rssi = record.ap.rssi_dbm;
        out.channel = record.ap.channel;
        out.source_id = id_;
        out.observed_ms = record.receipt_ms;
        out.location = record.location;
        out.metadata.source_kind = wardrive::SourceKind::Piglet;
        out.metadata.flags = wardrive::SourceKindKnown;
        attach_context(out, context_);
        return out;
    }
    return {};
}
} // namespace field::arduino
