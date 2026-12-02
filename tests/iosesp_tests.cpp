// SPDX-License-Identifier: GPL-3.0-only
#include "iosesp.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

using namespace iosesp;
namespace {
std::size_t checks = 0;
void check(bool value, int line) {
    ++checks;
    if (!value) {
        std::cerr << "Check failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)
using Bytes = std::vector<std::uint8_t>;
using Events = std::vector<Event>;
void collect(void* context, const Event& event) {
    static_cast<Events*>(context)->push_back(event);
}
Bytes frame(std::string_view text, std::uint32_t id = 0x78563412,
            std::uint8_t type = 3, std::uint8_t status = 0) {
    Bytes bytes(header_size + text.size());
    bytes[0] = 'G';
    bytes[1] = 'B';
    bytes[2] = 1;
    bytes[3] = type;
    bytes[4] = status;
    for (unsigned i = 0; i < 4; ++i) bytes[6 + i] = static_cast<std::uint8_t>(id >> (8 * i));
    bytes[10] = static_cast<std::uint8_t>(text.size());
    bytes[11] = static_cast<std::uint8_t>(text.size() >> 8);
    std::copy(text.begin(), text.end(), bytes.begin() + header_size);
    return bytes;
}
void feed(Parser& parser, const Bytes& bytes) { parser.feed(bytes.data(), bytes.size()); }
void feed(Client& client, const Bytes& bytes) { client.feed(bytes.data(), bytes.size()); }
const std::string ap_line =
    "WD:AP ts=4294967295 bssid=AA:bb:01:23:45:67 ssid_hex=4100ff20 "
    "rssi=-128 ch=149 auth=WPA2_WPA3 hidden=0\n";
std::string changed(std::string text, std::string_view before, std::string_view after) {
    const auto pos = text.find(before);
    CHECK(pos != std::string::npos);
    text.replace(pos, before.size(), after);
    return text;
}
void fragmentation() {
    const auto bytes = frame(ap_line);
    for (std::size_t split = 0; split <= bytes.size(); ++split) {
        Events events;
        Parser parser(collect, &events);
        parser.feed(bytes.data(), split);
        parser.feed(bytes.data() + split, bytes.size() - split);
        CHECK(events.size() == 1 && events[0].kind == Kind::Ap);
        CHECK(events[0].frame_id == 0x78563412);
        const auto& ap = events[0].ap;
        CHECK(ap.node_uptime_ms == 0xffffffffU);
        CHECK(ap.bssid[0] == 0xaa && ap.bssid[5] == 0x67);
        CHECK(ap.ssid_size == 4 && ap.ssid[0] == 'A' && ap.ssid[1] == 0 &&
              ap.ssid[2] == 255 && ap.ssid[3] == ' ');
        CHECK(ap.rssi_dbm == -128 && ap.channel == 149 && !ap.hidden);
        CHECK(std::string(ap.auth.data()) == "WPA2_WPA3");
        CHECK(parser.stats().frames == 1 && parser.stats().malformed == 0);
    }
    Events events;
    Parser parser(collect, &events);
    for (auto b : bytes) parser.feed(&b, 1);
    CHECK(events.size() == 1);
    events.clear();
    Bytes coalesced;
    for (int i = 0; i < 4; ++i) coalesced.insert(coalesced.end(), bytes.begin(), bytes.end());
    feed(parser, coalesced);
    CHECK(events.size() == 4);
    events.clear();
    feed(parser, frame("WD:STA"));
    CHECK(events.empty());
    feed(parser, frame("TUS aps=3 scans=4\r\nWD:MODE mode=wifi\n"));
    CHECK(events.size() == 2 && events[0].kind == Kind::Status);
    CHECK(events[0].aps == 3 && events[0].scans == 4 && events[1].kind == Kind::Mode);
}
void telemetry() {
    Events events;
    Parser parser(collect, &events);
    feed(parser, frame("WD:GPS ts=0 lat=-90.000000 lon=180.000000 alt=-12.5 fix=1 sats=10\n"));
    CHECK(events.size() == 1 && events[0].kind == Kind::Gps);
    CHECK(events[0].gps.node_uptime_ms == 0);
    CHECK(events[0].gps.latitude == -90 && events[0].gps.longitude == 180);
    CHECK(std::abs(events[0].gps.altitude_m + 12.5) < 1e-9);
    CHECK(events[0].gps.fix && events[0].gps.satellites == 10);
    feed(parser, frame("WD:GPS ts=1 lat=0 lon=0 alt=0 fix=0 sats=0\n"));
    CHECK(events.back().kind == Kind::Gps && !events.back().gps.fix);
    feed(parser, frame("WD:CAPS fw=12.82.00 chip=esp32c5 bands=2g,5g "
                       "ota=0 bt=0 gps=1 cap=0 chans=1,6,11,36,149\n"));
    CHECK(events.back().kind == Kind::Caps);
    const auto caps = events.back().caps;
    CHECK(caps.band_2g && caps.band_5g && caps.gps && !caps.ota && !caps.bluetooth);
    CHECK(caps.channels.count == 5 && caps.channels.values[4] == 149);
    CHECK(std::string(caps.firmware.data()) == "12.82.00");
    feed(parser, frame("WD:PLAN chans=1,6,11\n"));
    CHECK(events.back().kind == Kind::Plan && events.back().plan.count == 3);
    feed(parser, frame("WD:BEGIN type=wifi interval=0 channel=auto\n"));
    CHECK(events.back().kind == Kind::Begin);
    feed(parser, frame("WD:END reason=stop\n"));
    CHECK(events.back().kind == Kind::End && std::string(events.back().detail.data()) == "stop");
    feed(parser, frame("iosESP diagnostics\nWD:FUTURE value=1\n"));
    CHECK(events.back().kind == Kind::Unknown && parser.stats().unknown_lines == 2);
    auto hidden = changed(changed(ap_line, "ssid_hex=4100ff20", "ssid_hex="), "hidden=0", "hidden=1");
    feed(parser, frame(hidden));
    CHECK(events.back().kind == Kind::Ap && events.back().ap.hidden);
    CHECK(events.back().ap.ssid_size == 0);
    auto max_ssid = changed(ap_line, "ssid_hex=4100ff20", "ssid_hex=" + std::string(64, 'a'));
    feed(parser, frame(max_ssid));
    CHECK(events.back().kind == Kind::Ap && events.back().ap.ssid_size == 32);
}
void malformed_records() {
    const std::vector<std::string> bad = {
        changed(ap_line, "ts=4294967295", "ts=4294967296"),
        changed(ap_line, "ts=4294967295", "ts=-1"),
        changed(ap_line, "bssid=AA:bb", "bssid=AA-bb"),
        changed(ap_line, "bssid=AA", "bssid=ZZ"),
        changed(ap_line, "ssid_hex=4100ff20", "ssid_hex=0"),
        changed(ap_line, "ssid_hex=4100ff20", "ssid_hex=gg"),
        changed(ap_line, "ssid_hex=4100ff20", "ssid_hex=" + std::string(66, '0')),
        changed(ap_line, "ssid_hex=4100ff20 ", ""),
        changed(ap_line, "rssi=-128", "rssi=-129"),
        changed(ap_line, "rssi=-128", "rssi=1"),
        changed(ap_line, "ch=149", "ch=256"),
        changed(ap_line, "ch=149", "ch=0"),
        changed(ap_line, "ch=149", "ch=149x"),
        changed(ap_line, "ch=149", "ch=149 ch=1"),
        changed(ap_line, "hidden=0", "hidden=2"),
        changed(ap_line, "auth=WPA2_WPA3", "auth=0123456789012345"),
        "WD:GPS ts=1 lat=nan lon=1 alt=1 fix=1 sats=1\n",
        "WD:GPS ts=1 lat=91 lon=1 alt=1 fix=1 sats=1\n",
        "WD:GPS ts=1 lat=1 lon=181 alt=1 fix=1 sats=1\n",
        "WD:GPS ts=1 lat=1 lon=1 alt=inf fix=1 sats=1\n",
        "WD:GPS ts=1 lat=1e2 lon=1 alt=1 fix=1 sats=1\n",
        "WD:GPS ts=1 lat=1. lon=1 alt=1 fix=1 sats=1\n",
        "WD:GPS ts=1 lat=1 lon=1 alt=1 fix=1 sats=65536\n",
        "WD:GPS ts=1 lat=1 lon=1 alt=1 fix=2 sats=1\n",
        "WD:PLAN chans=1,1\n", "WD:PLAN chans=0\n", "WD:PLAN chans=1,\n",
        "WD:STATUS aps=4294967296 scans=1\n", "WD:STATUS aps=1 scans=-1\n",
        "WD:BEGIN type=bluetooth\n", "WD:END\n",
        "WD:MODE mode=wi\rfi\n",
        "WD:CAPS fw=x chip=x bands=6g ota=0 bt=0 gps=0 cap=0 chans=1\n",
    };
    for (const auto& text : bad) {
        Events events;
        Parser parser(collect, &events);
        feed(parser, frame(text));
        CHECK(events.size() == 1 && events[0].kind == Kind::Malformed);
        CHECK(parser.stats().malformed == 1);
        feed(parser, frame("WD:STATUS aps=1 scans=2\n"));
        CHECK(events.back().kind == Kind::Status);
    }
}
void bounds_and_resync() {
    Events events;
    Parser parser(collect, &events);
    feed(parser, frame(std::string(max_line + 1, 'x') + "\nWD:STATUS aps=1 scans=2\n"));
    CHECK(events.size() == 2 && events[0].kind == Kind::Malformed &&
          events[1].kind == Kind::Status);
    feed(parser, frame("WD:AP ts=1"));
    feed(parser, frame("WD:STATUS aps=1 scans=2\n"));
    CHECK(events[events.size() - 2].kind == Kind::Malformed);
    CHECK(events.back().kind == Kind::Status);
    feed(parser, frame("WD:STA", 1));
    feed(parser, frame("TUS aps=1 scans=2\n", 2));
    CHECK(events[events.size() - 2].kind == Kind::Malformed);
    CHECK(events.back().kind == Kind::Unknown);
    for (unsigned mutation = 0; mutation < 4; ++mutation) {
        auto invalid = frame("", 0, 3);
        if (mutation == 0) invalid[2] = 2;
        if (mutation == 1) invalid[3] = 9;
        if (mutation == 2) { invalid[10] = 1; invalid[11] = 2; }
        if (mutation == 3) { invalid[3] = 2; invalid[10] = 1; }
        feed(parser, invalid);
        feed(parser, frame("WD:STATUS aps=9 scans=9\n"));
        CHECK(events.back().kind == Kind::Status && events.back().aps == 9);
    }
    feed(parser, Bytes{'G','G','B',0,0,0,0,0,0,0,0,0,0,'x'});
    feed(parser, frame("WD:STATUS aps=9 scans=9\n"));
    CHECK(events.back().kind == Kind::Status);
    feed(parser, frame("WD:STATUS aps=1 scans=1\n", 0, 3, 1));
    CHECK(events.back().kind == Kind::Malformed);
    auto binary = frame("WD:STATUS aps=1 scans=1\n");
    binary[header_size + 5] = 0;
    feed(parser, binary);
    CHECK(events.back().kind == Kind::Malformed);
    parser.feed(nullptr, 1);
    CHECK(events.back().kind == Kind::Malformed);
    feed(parser, frame("WD:STA"));
    parser.reset();
    feed(parser, frame("WD:STATUS aps=3 scans=4\n"));
    CHECK(events.back().kind == Kind::Status);
    CHECK(parser.stats().discarded_bytes > 0);
    events.clear();
    feed(parser, frame(std::string(max_line, 'x') + "\n"));
    CHECK(events.size() == 1 && events[0].kind == Kind::Unknown);
    auto exact = std::string(max_payload - 1, '\n') + "\n";
    feed(parser, frame(exact));
    CHECK(events.size() == 1);
    std::string channel_list = "WD:PLAN chans=";
    for (unsigned i = 1; i <= max_channels; ++i) {
        if (i != 1) channel_list += ',';
        channel_list += std::to_string(i);
    }
    feed(parser, frame(channel_list + "\n"));
    CHECK(events.back().kind == Kind::Plan && events.back().plan.count == max_channels);
    feed(parser, frame(channel_list + ",49\n"));
    CHECK(events.back().kind == Kind::Malformed);
    const auto malformed_before = parser.stats().malformed;
    auto too_many_fields = std::string("WD:STATUS aps=1 scans=2");
    for (unsigned i = 0; i < 24; ++i) too_many_fields += " x" + std::to_string(i) + "=0";
    feed(parser, frame(too_many_fields + "\n"));
    CHECK(parser.stats().malformed == malformed_before + 1);
}
std::string payload(const CommandFrame& command) {
    CHECK(command.bytes[0] == 'G' && command.bytes[1] == 'B');
    CHECK(command.bytes[2] == 1 && command.bytes[3] == 1);
    CHECK(command.bytes[4] == 0 && command.bytes[5] == 0);
    CHECK(command.bytes[10] + (static_cast<unsigned>(command.bytes[11]) << 8) ==
          command.size - header_size);
    CHECK(command.id == (static_cast<std::uint32_t>(command.bytes[6]) |
          (static_cast<std::uint32_t>(command.bytes[7]) << 8) |
          (static_cast<std::uint32_t>(command.bytes[8]) << 16) |
          (static_cast<std::uint32_t>(command.bytes[9]) << 24)));
    return {reinterpret_cast<const char*>(command.bytes.data() + header_size),
            command.size - header_size};
}
void client_commands() {
    Events events;
    Client client(collect, &events);
    CHECK(!client.command(Command::Start));
    feed(client, frame("WD:BEGIN type=wifi\n"));
    CHECK(client.state() == State::Disconnected && events.empty());
    client.connected();
    CHECK(client.state() == State::Ready);
    Channels channels;
    channels.values = {1, 6, 11, 149};
    channels.count = 4;
    auto start = client.command(Command::Start, channels);
    CHECK(start && payload(*start) == "wdstream start -wifi -ch 1,6,11,149");
    CHECK(client.state() == State::Starting && client.awaiting_ack());
    CHECK(!client.command(Command::Caps));
    feed(client, frame("", start->id + 1, 2));
    CHECK(client.awaiting_ack());
    feed(client, frame("", start->id, 2));
    CHECK(!client.awaiting_ack() && client.state() == State::Starting);
    feed(client, frame("WD:BEGIN type=wifi interval=0 channel=auto\n", start->id));
    CHECK(client.state() == State::Streaming);
    auto stop = client.command(Command::Stop);
    CHECK(stop && payload(*stop) == "wdstream stop" && stop->id != start->id);
    CHECK(client.state() == State::Stopping);
    feed(client, frame("", stop->id, 2, 1));
    CHECK(client.state() == State::Streaming && !client.awaiting_ack());
    stop = client.command(Command::Stop);
    feed(client, frame("", stop->id, 2));
    CHECK(client.state() == State::Stopping);
    feed(client, frame("WD:END reason=stop\n", stop->id));
    CHECK(client.state() == State::Ready);
    auto caps = client.command(Command::Caps);
    CHECK(caps && payload(*caps) == "caps");
    feed(client, frame("", caps->id, 2));
    auto all = client.command(Command::Channels);
    CHECK(all && payload(*all) == "ch all");
    feed(client, frame("", all->id, 2));
    auto subset = client.command(Command::Channels, channels);
    CHECK(subset && payload(*subset) == "ch 1,6,11,149");
    client.disconnected();
    CHECK(client.state() == State::Disconnected && !client.awaiting_ack());
    client.connected();
    channels.count = max_channels + 1;
    CHECK(!client.command(Command::Channels, channels));
    channels.count = 2;
    channels.values[1] = channels.values[0];
    CHECK(!client.command(Command::Start, channels));
    channels.values[1] = 0;
    CHECK(!client.command(Command::Channels, channels));
    channels.count = max_channels;
    for (std::size_t i = 0; i < max_channels; ++i) {
        channels.values[i] = static_cast<std::uint8_t>(200 + i);
    }
    const auto maximum = client.command(Command::Start, channels);
    CHECK(maximum && maximum->size <= 256);
    CHECK(payload(*maximum).size() == std::string("wdstream start -wifi -ch ").size() +
          max_channels * 4 - 1);
    client.disconnected();
    client.connected();
    start = client.command(Command::Start);
    CHECK(start && payload(*start) == "wdstream start -wifi");
    feed(client, frame("WD:BEGIN type=wifi\n", start->id));
    CHECK(client.state() == State::Streaming && !client.awaiting_ack());
}
struct Counts { std::size_t events = 0; std::size_t valid = 0; };
void invariant(void* context, const Event& event) {
    auto& counts = *static_cast<Counts*>(context);
    ++counts.events;
    CHECK(event.ap.ssid_size <= 32 && event.caps.channels.count <= max_channels);
    CHECK(event.plan.count <= max_channels);
    if (event.kind == Kind::Ap) {
        ++counts.valid;
        CHECK(event.ap.channel != 0 && event.ap.rssi_dbm >= -128 && event.ap.rssi_dbm <= 0);
    }
}
void mutation_trace() {
    Counts counts;
    Parser parser(invariant, &counts);
    std::uint32_t random = 0x12345678;
    const auto valid = frame(ap_line);
    for (int trial = 0; trial < 10000; ++trial) {
        auto mutated = valid;
        random = random * 1664525U + 1013904223U;
        const auto changes = 1 + random % 8;
        for (unsigned j = 0; j < changes; ++j) {
            random = random * 1664525U + 1013904223U;
            const auto index = random % mutated.size();
            random = random * 1664525U + 1013904223U;
            mutated[index] = static_cast<std::uint8_t>(random >> 24);
        }
        parser.reset();
        for (std::size_t offset = 0; offset < mutated.size();) {
            random = random * 1664525U + 1013904223U;
            const auto size = std::min<std::size_t>(1 + random % 31, mutated.size() - offset);
            parser.feed(mutated.data() + offset, size);
            offset += size;
        }
        // A transport gap explicitly discards any plausible truncated frame.
        parser.reset();
        const auto before = counts.valid;
        feed(parser, valid);
        CHECK(counts.valid == before + 1);
    }
    std::array<std::uint8_t, 257> garbage{};
    for (int i = 0; i < 1000; ++i) {
        for (auto& byte : garbage) {
            random = random * 1664525U + 1013904223U;
            byte = static_cast<std::uint8_t>(random >> 24);
        }
        parser.feed(garbage.data(), garbage.size());
    }
    parser.reset();
    feed(parser, valid);
    CHECK(counts.valid >= 10001 && counts.events >= counts.valid);
    CHECK(parser.stats().discarded_bytes > 100000);
}
} // namespace
int main() {
    fragmentation();
    telemetry();
    malformed_records();
    bounds_and_resync();
    client_commands();
    mutation_trace();
    std::cout << checks << " checks passed; Parser=" << sizeof(Parser)
              << " Client=" << sizeof(Client) << " Event=" << sizeof(Event) << " bytes\n";
}
