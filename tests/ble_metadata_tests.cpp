// SPDX-License-Identifier: GPL-3.0-only
#include "ble_sources.hpp"
#include "classify.hpp"
#include <algorithm>
#include <cassert>
#include <deque>
#include <random>
#include <vector>
using namespace field::arduino;
namespace c = wardrive::classify;
namespace {
wardrive::Uuid128 uuid16(std::uint16_t id) {
    return {0,0,static_cast<std::uint8_t>(id >> 8),static_cast<std::uint8_t>(id),
        0,0,0x10,0,0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb};
}
struct Context : ContextProvider {
    field::arduino::Context context_at(std::uint64_t) const override { return {}; }
};
struct Backend : BleBackend {
    std::deque<BlePacket> packets;
    BleState status = BleState::Ready;
    bool acquire(BleMode) override { return true; }
    void release(BleMode) override {}
    BleState state(BleMode) const override { return status; }
    bool pop(BleMode, BlePacket& packet) override {
        if (packets.empty()) return false;
        packet = packets.front(); packets.pop_front(); return true;
    }
    bool send(const iosesp::CommandFrame&) override { return true; }
    void reconnect() override { status = BleState::Backoff; }
};
BlePacket notification(std::string_view text) {
    BlePacket packet;
    packet.kind = BlePacket::Kind::Notification;
    packet.receipt_ms = 100;
    packet.size = iosesp::header_size + text.size();
    assert(packet.size <= packet.bytes.size());
    packet.bytes[0] = 'G'; packet.bytes[1] = 'B'; packet.bytes[2] = 1; packet.bytes[3] = 3;
    packet.bytes[10] = text.size() & 255; packet.bytes[11] = text.size() >> 8;
    std::copy(text.begin(), text.end(), packet.bytes.begin() + iosesp::header_size);
    return packet;
}
void decoding() {
    Advertisement output;
    std::vector<std::uint8_t> bytes = {11,3,0x26,0x18,0x12,0x18,0xed,0xfe,0xec,0xfe,0x5a,0xfd};
    assert(decode_advertisement(bytes.data(), bytes.size(), output));
    assert(output.metadata.service_uuid_count == 4 && (output.metadata.flags & wardrive::UuidsTruncated));
    assert(output.metadata.service_uuids[0] == uuid16(0x1826));
    bytes = {7,5,0xed,0xfe,0x34,0x12,0,0}; // Misaligned 32-bit list.
    assert(!decode_advertisement(bytes.data(), bytes.size(), output));
    bytes = {5,5,0xed,0xfe,0x34,0x12};
    assert(decode_advertisement(bytes.data(), bytes.size(), output));
    assert(output.metadata.service_uuids[0][0] == 0x12 && output.metadata.service_uuids[0][3] == 0xed);
    bytes = {6,0x16,0xaa,0xfe,0x40,0x11,0x22};
    assert(decode_advertisement(bytes.data(), bytes.size(), output));
    assert(output.metadata.service_data_uuid == uuid16(0xfeaa));
    assert(output.metadata.service_size == 3 && output.metadata.service_data[0] == 0x40);
    bytes = {3,0x16,0xaa,0xfe,3,0x16,0xec,0xfe};
    assert(decode_advertisement(bytes.data(), bytes.size(), output));
    assert(output.metadata.flags & wardrive::ServiceTruncated);
    assert(output.metadata.service_data_uuid == uuid16(0xfeaa));
    bytes = {4,0xff,0x4c,0,0x12,4,0xff,1,0,0xff};
    assert(decode_advertisement(bytes.data(), bytes.size(), output));
    assert(output.manufacturer == 0x4c && output.metadata.manufacturer_size == 1);
    assert(output.metadata.flags & wardrive::ManufacturerTruncated);
    bytes = {3,0x21,0,0};
    assert(!decode_advertisement(bytes.data(), bytes.size(), output));
    std::mt19937 random(31);
    for (unsigned iteration = 0; iteration < 20000; ++iteration) {
        bytes.resize(random() % 64);
        for (auto& b : bytes) b = random() & 255;
        if (decode_advertisement(bytes.data(), bytes.size(), output)) {
            assert(output.metadata.service_uuid_count <= 4);
            assert(output.metadata.manufacturer_size <= 64 && output.metadata.service_size <= 64);
        }
    }
}
void classification() {
    wardrive::Observation observation;
    observation.type = wardrive::SignalType::Ble;
    observation.manufacturer_id = 0x004c;
    assert(c::identify(observation).category == c::Category::Unknown);
    observation.metadata.manufacturer_data[0] = 0x12;
    observation.metadata.manufacturer_data[1] = 0x19;
    observation.metadata.manufacturer_size = 2;
    assert(c::identify(observation).category == c::Category::Unknown);
    observation.metadata.manufacturer_size = 27;
    auto result = c::identify(observation);
    assert(result.category == c::Category::Tracker && (result.evidence & c::ManufacturerPayload));
    observation.metadata.flags = wardrive::ManufacturerTruncated;
    assert(c::identify(observation).category == c::Category::Unknown);
    observation.metadata = {};
    observation.manufacturer_id.reset();
    observation.metadata.service_uuids[0] = uuid16(0xfeed);
    observation.metadata.service_uuid_count = 1;
    assert(c::identify(observation).category == c::Category::Tracker);
    observation.metadata.service_uuids[0][15] ^= 1;
    assert(c::identify(observation).category == c::Category::Unknown); // Custom UUID spoof.
    observation.metadata.service_uuids[0] = uuid16(0x1812);
    assert(c::identify(observation).category == c::Category::Controller); // Not necessarily keyboard.
    observation.metadata.service_uuids[0] = uuid16(0xfd6f);
    assert(c::identify(observation).category == c::Category::Unknown); // Not phone proof.
    observation.metadata.service_uuid_count = 0;
    observation.metadata.flags = wardrive::ServiceDataUuidKnown;
    observation.metadata.service_data_uuid = uuid16(0xfeaa);
    observation.metadata.service_size = 1;
    observation.metadata.service_data[0] = 0x40;
    assert(c::identify(observation).category == c::Category::Unknown);
    observation.metadata.service_size = 2;
    result = c::identify(observation);
    assert(result.category == c::Category::Tracker && (result.evidence & c::ServicePayload));
    observation.metadata.service_data_uuid[14] ^= 1;
    assert(c::identify(observation).category == c::Category::Unknown);
    observation.metadata = {};
    observation.name = "Pixel";
    observation.metadata.service_uuids[0] = uuid16(0xfeed);
    observation.metadata.service_uuid_count = 1;
    result = c::identify(observation);
    assert(result.ambiguous && result.category == c::Category::Unknown);
    observation.metadata.service_uuid_count = 255;
    result = c::identify(observation);
    assert(result.evidence & c::TruncatedEvidence);
}
void source_mapping() {
    Backend backend;
    Context context;
    PassiveBleSource source(2, backend, context);
    assert(source.start());
    BlePacket packet;
    packet.address = {0xc0,1,2,3,4,5};
    packet.address_type = 1;
    packet.receipt_ms = 100;
    packet.bytes = {};
    const std::uint8_t bytes[] = {3,3,0xed,0xfe};
    packet.size = sizeof(bytes);
    std::copy(std::begin(bytes), std::end(bytes), packet.bytes.begin());
    backend.packets.push_back(packet);
    auto observation = source.poll(100);
    assert(observation && observation->metadata.address_kind == wardrive::AddressKind::RandomStatic);
    assert(observation->metadata.connectability == wardrive::Connectability::Unknown);
    assert(observation->metadata.source_kind == wardrive::SourceKind::InternalBle);
    assert(c::identify(*observation).category == c::Category::Tracker);
    packet.address_type = 2; packet.connectable = true; backend.packets.push_back(packet);
    observation = source.poll(100);
    assert(observation->metadata.address_kind == wardrive::AddressKind::Public);
    assert(observation->metadata.connectability == wardrive::Connectability::Yes);
    PigletSource piglet(3, backend, context);
    assert(piglet.start());
    backend.packets.push_back(notification("WD:CAPS fw=fixture chip=ESP32-C5 bands=2g,5g ota=0 bt=0 gps=1 cap=0 chans=1,36\n"));
    backend.packets.push_back(notification("WD:STATUS aps=12 scans=7\n"));
    backend.packets.push_back(notification("WD:GPS ts=4294967295 lat=1 lon=2 alt=3 fix=1 sats=9\n"));
    backend.packets.push_back(notification("WD:AP ts=4294967295 bssid=00:11:22:33:44:55 ssid_hex=41 rssi=-60 ch=36 auth=WPA2 hidden=0\n"));
    observation = piglet.poll(100);
    assert(observation && observation->metadata.source_kind == wardrive::SourceKind::Piglet);
    assert(!observation->utc_seconds && observation->observed_ms == 100);
    assert(piglet.diagnostics().node_uptime_ms == 4294967295U);
    assert(piglet.diagnostics().satellites == 9);
    assert(piglet.diagnostics().status_known && piglet.diagnostics().node_aps == 12);
    assert(piglet.diagnostics().capabilities && piglet.diagnostics().capabilities->band_5g);
    piglet.stop();
    assert(!piglet.diagnostics().capabilities);
}
}
int main() { decoding(); classification(); source_mapping(); }
