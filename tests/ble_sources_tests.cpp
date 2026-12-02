// SPDX-License-Identifier: GPL-3.0-only
#include "ble_sources.hpp"
#include <algorithm>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <string>
#include <vector>

using namespace field::arduino;
namespace {
std::size_t checks = 0;
void check(bool value, int line) {
    ++checks;
    if (!value) { std::cerr << "Check failed at line " << line << '\n'; std::exit(1); }
}
#define CHECK(...) check(static_cast<bool>((__VA_ARGS__)), __LINE__)
struct Context final : ContextProvider {
    bool trusted_utc = false;
    field::arduino::Context context_at(std::uint64_t now) const override {
        field::arduino::Context context;
        if (trusted_utc) context.utc = 1760000000 + static_cast<std::int64_t>(now / 1000);
        return context;
    }
};
struct Backend final : BleBackend {
    BleMode owner = BleMode::None;
    BleState status = BleState::Stopped;
    std::deque<BlePacket> packets;
    std::vector<iosesp::CommandFrame> commands;
    unsigned reconnects = 0, pops = 0;
    bool send_ok = true;
    bool acquire(BleMode mode) override {
        if (owner != BleMode::None) return false;
        owner = mode;
        status = BleState::Scanning;
        return true;
    }
    void release(BleMode mode) override { if (owner == mode) status = BleState::Stopping; }
    void stopped() { owner = BleMode::None; status = BleState::Stopped; packets.clear(); }
    BleState state(BleMode mode) const override { return mode == owner ? status : BleState::Stopped; }
    bool pop(BleMode mode, BlePacket& packet) override {
        ++pops;
        if (mode != owner || packets.empty()) return false;
        packet = packets.front();
        packets.pop_front();
        return true;
    }
    bool send(const iosesp::CommandFrame& frame) override {
        if (!send_ok) return false;
        commands.push_back(frame);
        return true;
    }
    void reconnect() override { ++reconnects; status = BleState::Stopping; packets.clear(); }
};
BlePacket text(std::string_view payload, std::uint64_t receipt, std::uint32_t id = 0,
               std::uint8_t type = 3, std::uint8_t status = 0) {
    BlePacket packet;
    packet.kind = BlePacket::Kind::Notification;
    packet.receipt_ms = receipt;
    packet.size = iosesp::header_size + payload.size();
    CHECK(packet.size <= packet.bytes.size());
    packet.bytes[0] = 'G'; packet.bytes[1] = 'B'; packet.bytes[2] = 1;
    packet.bytes[3] = type; packet.bytes[4] = status;
    for (unsigned i = 0; i < 4; ++i) packet.bytes[6 + i] = static_cast<std::uint8_t>(id >> (8 * i));
    packet.bytes[10] = static_cast<std::uint8_t>(payload.size());
    packet.bytes[11] = static_cast<std::uint8_t>(payload.size() >> 8);
    std::copy(payload.begin(), payload.end(), packet.bytes.begin() + iosesp::header_size);
    return packet;
}
const std::string ap = "WD:AP ts=4294967295 bssid=aa:bb:cc:dd:ee:ff ssid_hex=410042 "
                       "rssi=-60 ch=36 auth=WPA2 hidden=0\n";
void link_lifecycle() {
    BleLinkMachine machine;
    CHECK(machine.update(0, BleMode::None) == BleAction::None);
    CHECK(machine.update(1, BleMode::Piglet) == BleAction::Initialize);
    CHECK(machine.update(2, BleMode::Piglet, BleSignal::StackReady) == BleAction::ScanPiglet);
    CHECK(machine.update(3, BleMode::Piglet, BleSignal::PeerFound) == BleAction::Connect);
    CHECK(machine.update(4, BleMode::Piglet, BleSignal::Connected) == BleAction::Discover);
    CHECK(machine.update(5, BleMode::Piglet, BleSignal::ServiceReady) == BleAction::Subscribe);
    CHECK(machine.update(6, BleMode::Piglet, BleSignal::Subscribed) == BleAction::None);
    CHECK(machine.state() == BleState::Ready);
    CHECK(machine.update(10000000, BleMode::None) == BleAction::Disconnect);
    CHECK(machine.mode() == BleMode::Piglet && machine.state() == BleState::Stopping);
    CHECK(machine.update(10000001, BleMode::Passive) == BleAction::None);
    CHECK(machine.mode() == BleMode::Piglet);
    CHECK(machine.update(10000002, BleMode::Passive, BleSignal::Stopped) == BleAction::None);
    CHECK(machine.mode() == BleMode::None);
    CHECK(machine.update(10000003, BleMode::Passive) == BleAction::ScanPassive);
    CHECK(machine.update(900000000, BleMode::Passive) == BleAction::None);
    CHECK(machine.state() == BleState::Scanning);
}
void link_deadlines() {
    for (unsigned stage = 0; stage < 5; ++stage) {
        BleLinkMachine machine;
        std::uint64_t entered = 0, timeout = 10000;
        CHECK(machine.update(0, BleMode::Piglet) == BleAction::Initialize);
        if (stage >= 1) { machine.update(1, BleMode::Piglet, BleSignal::StackReady); entered = 1; timeout = 15000; }
        if (stage >= 2) { machine.update(2, BleMode::Piglet, BleSignal::PeerFound); entered = 2; timeout = 10000; }
        if (stage >= 3) { machine.update(3, BleMode::Piglet, BleSignal::Connected); entered = 3; timeout = 7000; }
        if (stage >= 4) { machine.update(4, BleMode::Piglet, BleSignal::ServiceReady); entered = 4; timeout = 5000; }
        CHECK(machine.update(entered + timeout - 1, BleMode::Piglet) == BleAction::None);
        const auto action = machine.update(entered + timeout, BleMode::Piglet);
        if (stage == 0) {
            CHECK(action == BleAction::None && machine.state() == BleState::Fault);
            CHECK(machine.update(99999999, BleMode::None, BleSignal::Stopped) == BleAction::None);
            CHECK(machine.mode() == BleMode::Piglet); // Never falsely release a stuck stack.
        } else {
            CHECK(action == BleAction::Disconnect && machine.state() == BleState::Stopping);
            CHECK(machine.update(entered + timeout + 2999, BleMode::Piglet) == BleAction::None);
            CHECK(machine.state() == BleState::Stopping);
            machine.update(entered + timeout + 3000, BleMode::Piglet);
            CHECK(machine.state() == BleState::Fault && machine.mode() == BleMode::Piglet);
        }
    }
    BleLinkMachine retry;
    retry.update(0, BleMode::Piglet);
    retry.update(1, BleMode::Piglet, BleSignal::StackReady);
    CHECK(retry.update(2, BleMode::Piglet, BleSignal::Failed) == BleAction::Disconnect);
    retry.update(3, BleMode::Piglet, BleSignal::Stopped);
    CHECK(retry.state() == BleState::Backoff);
    CHECK(retry.update(5002, BleMode::Piglet) == BleAction::None);
    CHECK(retry.update(5003, BleMode::Piglet) == BleAction::ScanPiglet);
    CHECK(retry.update(1, BleMode::Piglet) == BleAction::Disconnect);
    retry.update(2, BleMode::None, BleSignal::Stopped);
    CHECK(retry.state() == BleState::Stopped);
    BleLinkMachine fatal;
    fatal.update(0, BleMode::Passive);
    fatal.update(1, BleMode::Passive, BleSignal::Fatal);
    CHECK(fatal.state() == BleState::Fault && fatal.mode() == BleMode::Passive);
    BleDeadlines zero;
    zero.startup_ms = 0;
    BleLinkMachine bounded(zero);
    bounded.update(0, BleMode::Piglet);
    bounded.update(1, BleMode::Piglet);
    CHECK(bounded.state() == BleState::Fault);
}
void advertisements() {
    const std::vector<std::uint8_t> data = {
        2,1,6, 4,9,'A',0,'B', 4,0xff,0x4c,0,1,
        17,7,0x76,0x53,0x65,0x67,0x64,0x69,0x72,0x42,0x50,0x53,0x45,0x74,0x73,0x6f,0x68,0x47};
    Advertisement parsed;
    CHECK(decode_advertisement(data.data(), data.size(), parsed));
    CHECK(parsed.name_size == 3 && parsed.name[0] == 'A' && parsed.name[1] == 0);
    CHECK(parsed.manufacturer == 0x004c && parsed.iosesp_service);
    const std::array<std::uint8_t, 3> malformed = {3,9,'x'};
    CHECK(!decode_advertisement(malformed.data(), malformed.size(), parsed));
    CHECK(!decode_advertisement(nullptr, 1, parsed));
    CHECK(decode_advertisement(nullptr, 0, parsed));
    std::array<std::uint8_t, 63> oversize{};
    CHECK(!decode_advertisement(oversize.data(), oversize.size(), parsed));
    const std::array<std::uint8_t, 4> invalid_uuid = {3,7,1,2};
    CHECK(!decode_advertisement(invalid_uuid.data(), invalid_uuid.size(), parsed));
    const std::array<std::uint8_t, 3> invalid_manufacturer = {2,0xff,1};
    CHECK(!decode_advertisement(invalid_manufacturer.data(), invalid_manufacturer.size(), parsed));
    Backend backend;
    Context context;
    context.trusted_utc = true;
    PassiveBleSource source(2, backend, context);
    PigletSource other(3, backend, context);
    CHECK(source.start() && source.start());
    CHECK(!other.start());
    BlePacket packet;
    packet.address = {0x01,0x23,0x45,0x67,0x89,0xab};
    packet.receipt_ms = 500;
    packet.rssi = -42;
    packet.size = data.size();
    std::copy(data.begin(), data.end(), packet.bytes.begin());
    backend.packets.push_back(packet);
    const auto out = source.poll(600);
    CHECK(out && out->type == wardrive::SignalType::Ble);
    CHECK(out->key == "01:23:45:67:89:ab" && out->observed_ms == 500);
    CHECK(out->name.size() == 3 && out->name[1] == 0 && out->manufacturer_id == 0x4c);
    CHECK(out->utc_seconds == 1760000000 && out->source_id == 2);
    packet.receipt_ms = 1000;
    backend.packets.push_back(packet);
    CHECK(!source.poll(999));
    packet.receipt_ms = 0;
    for (unsigned i = 0; i < 9; ++i) backend.packets.push_back(packet);
    const auto before = backend.pops;
    CHECK(!source.poll(10001));
    CHECK(backend.pops == before + 8 && backend.packets.size() == 1);
    source.stop();
    CHECK(!source.poll(10002) && !other.start());
    backend.stopped();
    CHECK(other.start());
    CHECK(source.rejected() == 9);
}
void handshake(Backend& backend, PigletSource& source, std::uint64_t now = 0) {
    CHECK(source.start());
    backend.status = BleState::Ready;
    CHECK(!source.poll(now));
    CHECK(!backend.commands.empty());
    const auto id = backend.commands.back().id;
    backend.packets.push_back(text("", now + 1, id, 2));
    backend.packets.push_back(text("WD:BEGIN type=wifi interval=0 channel=auto\n", now + 1, id));
    CHECK(!source.poll(now + 1));
}
void piglet_observations() {
    Backend backend;
    Context context;
    PigletSource source(3, backend, context);
    handshake(backend, source);
    backend.packets.push_back(text("WD:GPS ts=4294967295 lat=40.5 lon=-73.5 alt=1.2 fix=1 sats=7\n" + ap, 100));
    auto out = source.poll(150);
    CHECK(out && out->type == wardrive::SignalType::Wifi && out->source_id == 3);
    CHECK(out->observed_ms == 100 && !out->utc_seconds);
    CHECK(out->name.size() == 3 && out->name[1] == 0 && out->key == "aa:bb:cc:dd:ee:ff");
    CHECK(out->channel == 36 && out->rssi == -60 && out->auth == "WPA2");
    CHECK(out->location && out->location->latitude == 40.5 && out->location->captured_ms == 100);
    context.trusted_utc = true;
    backend.packets.push_back(text(ap, 200));
    out = source.poll(250);
    CHECK(out && out->utc_seconds == 1760000000 && out->observed_ms == 200);
    backend.packets.push_back(text("WD:GPS ts=0 lat=0 lon=0 alt=0 fix=0 sats=0\n" + ap, 300));
    out = source.poll(350);
    CHECK(out && !out->location);
    backend.packets.push_back(text("WD:GPS ts=1 lat=1 lon=2 alt=3 fix=1 sats=4\n", 400));
    source.poll(400);
    backend.packets.push_back(text(ap, 15401));
    out = source.poll(15401);
    CHECK(out && !out->location);
    CHECK(source.command(15402, iosesp::Command::Stop));
    const auto stop_id = backend.commands.back().id;
    backend.packets.push_back(text("", 15403, stop_id, 2));
    backend.packets.push_back(text("WD:END reason=stop\n", 15403, stop_id));
    source.poll(15403);
    const auto commands = backend.commands.size();
    source.poll(50000);
    CHECK(backend.commands.size() == commands && source.failures() == 0);
    CHECK(source.command(50000, iosesp::Command::Start));
    CHECK(backend.commands.size() == commands + 1);
}
void source_timeouts() {
    for (const auto scenario : {0,1,2,3,4}) {
        Backend backend;
        Context context;
        PigletSource source(3, backend, context);
        CHECK(source.start());
        backend.status = BleState::Ready;
        source.poll(100);
        const auto id = backend.commands.back().id;
        if (scenario == 0) {
            CHECK(!source.poll(5099) && source.failures() == 0);
            CHECK(!source.poll(5100) && source.failures() == 1);
        } else if (scenario == 1) {
            backend.packets.push_back(text("", 101, id, 2));
            source.poll(101);
            CHECK(!source.poll(10099) && source.failures() == 0);
            CHECK(!source.poll(10100) && source.failures() == 1);
        } else if (scenario == 2) {
            backend.packets.push_back(text("WD:BEGIN type=wifi\n", 101, id));
            source.poll(101);
            source.poll(20100);
            CHECK(source.failures() == 0);
            source.poll(20101);
            CHECK(source.failures() == 1);
        } else if (scenario == 3) {
            source.poll(99);
            CHECK(source.failures() == 1);
        } else {
            backend.packets.push_back(text("", 101, id, 2, 1));
            source.poll(101);
            CHECK(source.failures() == 1);
        }
        CHECK(backend.reconnects == 1);
    }
    Backend backend;
    Context context;
    PigletSource source(3, backend, context);
    CHECK(source.start());
    backend.status = BleState::Ready;
    backend.send_ok = false;
    source.poll(0);
    CHECK(source.failures() == 1 && backend.reconnects == 1);
}
void bounds_and_restart() {
    Backend backend;
    Context context;
    PigletSource source(3, backend, context);
    iosesp::Channels channels;
    channels.count = 2;
    channels.values = {1,6};
    source.channels(channels);
    CHECK(source.start());
    backend.status = BleState::Ready;
    backend.packets.push_back(text("WD:BEGIN type=wifi\n", 0));
    source.poll(0);
    CHECK(backend.commands.size() == 1);
    const auto& command = backend.commands.back();
    const std::string payload(reinterpret_cast<const char*>(command.bytes.data() + 12), command.size - 12);
    CHECK(payload == "ch 1,6");
    backend.packets.push_back(text("", 1, command.id, 2));
    for (int i = 0; i < 3; ++i) backend.packets.push_back(text(ap + ap + ap + ap, 1));
    auto out = source.poll(1);
    CHECK(out && source.dropped() == 4);
    for (int i = 0; i < 7; ++i) CHECK(source.poll(2));
    CHECK(!source.poll(2));
    backend.packets.push_back(text("WD:AP ts=", 3));
    source.poll(3);
    backend.status = BleState::Backoff;
    source.poll(4);
    backend.status = BleState::Ready;
    backend.packets.push_back(text("WD:BEGIN type=wifi\n" + ap, 5));
    out = source.poll(5);
    CHECK(out && out->observed_ms == 5 && !out->location);
    backend.packets.push_back(text(ap, 100));
    CHECK(!source.poll(99) && source.failures() == 1); // Future receipt invalidates framing.
    source.stop();
    CHECK(!source.poll(200));
}
void ad_mutations() {
    std::uint32_t random = 123;
    std::array<std::uint8_t, 64> bytes{};
    for (int i = 0; i < 20000; ++i) {
        random = random * 1664525U + 1013904223U;
        const auto length = random % bytes.size();
        for (auto& byte : bytes) {
            random = random * 1664525U + 1013904223U;
            byte = static_cast<std::uint8_t>(random >> 24);
        }
        Advertisement result;
        decode_advertisement(bytes.data(), length, result);
        CHECK(result.name_size <= result.name.size());
    }
}
} // namespace
int main() {
    link_lifecycle();
    link_deadlines();
    advertisements();
    piglet_observations();
    source_timeouts();
    bounds_and_restart();
    ad_mutations();
    std::cout << checks << " checks passed\n";
}
