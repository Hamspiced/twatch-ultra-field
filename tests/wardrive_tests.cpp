// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/app.hpp"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << __func__ << ':' << __LINE__ << " failed: " #condition "\n"; \
    std::exit(1); } } while (false)
using namespace wardrive;

Observation observation(std::uint64_t when = 1000) {
    Observation o;
    o.key = "00:AA:22:33:44:55";
    o.name = "Example";
    o.rssi = -60;
    o.observed_ms = when;
    o.utc_seconds = 1767225600;
    o.channel = 6;
    o.frequency_mhz = 2437;
    o.location = Location{40, -74, 12.5, 4.0, when};
    return o;
}
class FakeSource final : public ScanSource {
public:
    unsigned id = 0;
    bool available = true;
    bool start_ok = true;
    bool running = false;
    unsigned polls = 0;
    unsigned stops = 0;
    bool endless = false;
    std::optional<Observation> next;
    SourceInfo info() const override {
        return {static_cast<std::uint8_t>(id), SourceKind::Replay, "Test fixture", available};
    }
    bool start() override { running = start_ok; return start_ok; }
    void stop() override { running = false; ++stops; }
    std::optional<Observation> poll(std::uint64_t now) override {
        ++polls;
        if (endless) return observation(now);
        auto out = next;
        next.reset();
        return out;
    }
};

void full_cache_still_logs() {
    FakeSource source;
    WardriveApp app(1);
    app.add_source(source);
    unsigned logged = 0;
    app.set_observation_sink([&](const Observation&) { ++logged; });
    app.enter();
    CHECK(app.start());
    source.next = observation();
    app.tick(1000);
    auto second = observation(2000);
    second.key = "00:11:22:33:44:66";
    source.next = second;
    app.tick(2000);
    CHECK(logged == 2 && app.dashboard().unique == 1);
    CHECK(app.dashboard().cache_omissions == 1);
    second.name = "private_nomap";
    second.observed_ms = 3000;
    source.next = second;
    app.tick(3000);
    CHECK(logged == 2);
}
void lifecycle() {
    FakeSource source;
    WardriveApp app;
    CHECK(app.add_source(source));
    CHECK(!app.add_source(source));
    CHECK(!app.start());
    app.enter();
    CHECK(!source.running);
    CHECK(app.start());
    source.next = observation();
    app.tick(1000);
    CHECK(app.dashboard().unique == 1);
    app.leave();
    CHECK(!source.running);
    CHECK(app.dashboard().state == AppState::Idle);
    CHECK(!app.resume());
    app.enter();
    app.set_background(true);
    CHECK(app.start());
    app.leave();
    CHECK(source.running);
    app.suspend();
    CHECK(!source.running);
    CHECK(!app.start());
    CHECK(app.resume());
    CHECK(!app.dashboard().visible);
    app.set_background(false);
    CHECK(!source.running);
    app.enter();
    CHECK(app.start());
    app.suspend();
    app.stop();
    CHECK(!app.resume());
}

void source_failure_and_budget() {
    FakeSource a, b;
    b.id = 1; b.available = false;
    WardriveApp app;
    CHECK(app.add_source(a));
    CHECK(app.add_source(b));
    app.enter();
    CHECK(!app.start());
    CHECK(!a.running);
    CHECK(app.dashboard().state == AppState::Error);
    CHECK(!app.resume());
    b.available = true;
    CHECK(app.start());
    a.endless = true;
    app.tick(1000);
    CHECK(a.polls == 16);
    app.tick(999);
    CHECK(a.polls == 16);
    CHECK(app.store().contacts()[0].sightings == 16);
}

void storage() {
    ObservationStore store(1);
    PrivacyPolicy policy;
    auto a = observation();
    CHECK(store.ingest(a, 1000, policy) == IngestResult::Inserted);
    auto b = observation(2000);
    b.source_id = 63; b.rssi = -80;
    CHECK(store.ingest(b, 2000, policy) == IngestResult::Updated);
    const auto& c = store.contacts()[0];
    CHECK(c.latest.key == "00:aa:22:33:44:55");
    CHECK(c.sources == (std::uint64_t{1} | (std::uint64_t{1} << 63)));
    CHECK(c.strongest.rssi == -60);
    CHECK(c.latest.rssi == -80);
    CHECK(c.sightings == 2);
    CHECK(store.ingest(a, 2000, policy) == IngestResult::OutOfOrder);
    b.key = "00:11:22:33:44:66";
    CHECK(store.ingest(b, 2000, policy) == IngestResult::Full);
    b.key = "bad"; CHECK(store.ingest(b, 2000, policy) == IngestResult::Invalid);
    a.source_id = 64; CHECK(!normalize(a, 2000));
    a = observation(3000); CHECK(!normalize(a, 2000));
    a = observation(); a.name.assign(33, 'x'); CHECK(!normalize(a, 2000));
    ObservationStore empty(0);
    CHECK(empty.ingest(observation(), 1000, policy) == IngestResult::Full);
}

void privacy_and_location() {
    PrivacyPolicy p;
    ObservationStore store(10);
    auto o = observation();
    CHECK(store.ingest(o, 1000, p) == IngestResult::Inserted);
    o.name = "Example_NoMaP";
    CHECK(store.ingest(o, 1000, p) == IngestResult::Filtered);
    CHECK(store.contacts().empty());
    o.name = "Example_OPTOUT"; CHECK(!p.allows(o));
    o = observation();
    CHECK(p.block("00:AA:22:33:44:55"));
    CHECK(!p.allows(o));
    p = {};
    CHECK(p.add_zone({40, -74, 100}));
    CHECK(!p.allows(o));
    o.location->latitude = 41;
    CHECK(p.allows(o));
    o.location.reset(); CHECK(!p.allows(o));
    CHECK(!p.add_zone({100, 0, 1}));
    CHECK(!p.add_zone({0, 0, -1}));
    o = observation();
    CHECK(normalize(o, 20000));
    CHECK(!o.location);
    o = observation(); o.location->captured_ms = 1001;
    CHECK(normalize(o, 2000)); CHECK(!o.location);
    o = observation(); o.location->latitude = std::numeric_limits<double>::quiet_NaN();
    CHECK(normalize(o, 1000)); CHECK(!o.location);
    FakeSource source;
    WardriveApp app;
    app.add_source(source); app.enter(); app.start();
    source.next = observation(); app.tick(1000);
    CHECK(app.dashboard().unique == 1);
    app.set_privacy(p); CHECK(app.dashboard().unique == 0);
}

void csv_export() {
    ObservationStore store(10);
    PrivacyPolicy p;
    auto o = observation();
    o.name = "a,\"b\"\rc";
    CHECK(store.ingest(o, 1000, p) == IngestResult::Inserted);
    std::string csv;
    auto sink = [&](std::string_view chunk) { csv += chunk; return true; };
    auto result = export_csv(store, p, sink, ExportMode::Upload);
    CHECK(result.ok && result.rows == 1);
    CHECK(csv.find("\"a,\"\"b\"\"\rc\"") != std::string::npos);
    CHECK(csv.find("2026-01-01 00:00:00") != std::string::npos);
    CHECK(csv.find(",6,2437,-60,40,-74,12.5,4,,,WIFI\n") != std::string::npos);
    int writes = 0;
    result = export_csv(store, p, [&](std::string_view) { return ++writes < 2; });
    CHECK(!result.ok && result.rows == 0);
    o = observation(); o.key = "02:11:22:33:44:55";
    normalize(o, 1000); CHECK(!p.uploadable(o));
    o = observation(); o.wifi_client = true;
    CHECK(!p.uploadable(o));
    o = observation(); o.location.reset();
    CHECK(!p.uploadable(o));
    o = observation(); o.utc_seconds.reset();
    CHECK(!p.uploadable(o));
    PrivacyPolicy blocked;
    blocked.block("00:aa:22:33:44:55");
    result = export_csv(store, blocked, sink);
    CHECK(result.ok && result.rows == 0);
}

void signal_mapping() {
    CHECK(signal_strength(SignalType::Wifi, -100) == 0);
    CHECK(signal_strength(SignalType::Wifi, -35) == 1);
    CHECK(signal_strength(SignalType::Ble, -50) == 1);
    CHECK(signal_strength(SignalType::Cell, -60) == 1);
    CHECK(signal_strength(SignalType::Wifi, std::numeric_limits<double>::quiet_NaN()) == 0);
}

int main() {
    lifecycle();
    source_failure_and_budget();
    storage();
    privacy_and_location();
    csv_export();
    signal_mapping();
    full_cache_still_logs();
    std::cout << "7 native regression groups passed\n";
}
