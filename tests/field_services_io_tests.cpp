// SPDX-License-Identifier: GPL-3.0-only
#include "field_services_io.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <memory>
#include <string>
using namespace field;
using namespace field::arduino;
namespace {
struct Network final : FieldNetworkIo, upload::TlsChannel {
    bool utc = true, station = false, allow_start = true, connected = false;
    unsigned sta_starts = 0, dns_starts = 0, stops = 0, failed_stops = 0, tls_opens = 0, tls_closes = 0;
    FieldDnsState dns = FieldDnsState::Idle;
    std::string sent;
    std::string body = R"({"success":true,"statistics":{"discoveredWiFiGPS":0},"user":"fixture"})";
    std::string reply = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n" + body;
    std::size_t at = 0;
    bool valid_utc() const override { return utc; }
    bool begin_sta(const FieldNetworkCredentials&) override {
        ++sta_starts;
        station = allow_start;
        return allow_start;
    }
    FieldIoStep sta_status() const override {
        return !station ? FieldIoStep::Error : connected ? FieldIoStep::Ready : FieldIoStep::Pending;
    }
    bool begin_dns(const char* host) override {
        assert(std::string(host) == "api.wigle.net");
        ++dns_starts;
        dns = FieldDnsState::Pending;
        return true;
    }
    FieldDnsState dns_state() const override { return dns; }
    bool stop_sta() override {
        assert(dns != FieldDnsState::Pending);
        ++stops;
        if (failed_stops) { --failed_stops; return false; }
        station = connected = false;
        dns = FieldDnsState::Idle;
        return true;
    }
    upload::TlsChannel& tls() override { return *this; }
    bool connect(const char* host, const char* ca, std::uint32_t timeout) override {
        assert(std::string(host) == "api.wigle.net" && !ca && timeout > 0);
        assert(dns == FieldDnsState::Ready && station && connected);
        ++tls_opens; at = 0; sent.clear();
        return true;
    }
    std::size_t write(const std::uint8_t* bytes, std::size_t size) override {
        assert(size <= 512);
        sent.append(reinterpret_cast<const char*>(bytes), size);
        return size;
    }
    upload::Read read(std::uint8_t* bytes, std::size_t capacity) override {
        const auto count = std::min(capacity, reply.size() - at);
        std::copy_n(reply.data() + at, count, reinterpret_cast<char*>(bytes));
        at += count;
        return {count, count ? upload::IoState::data : upload::IoState::eof};
    }
    void close() override { ++tls_closes; }
};
std::uint64_t clock_ms(void* context) { return *static_cast<std::uint64_t*>(context); }
std::uint64_t current_generation = 7;
FieldIoLease granted(std::uint64_t generation = 0) {
    return {generation ? generation : current_generation,true,true,true};
}
void to_dns(FieldServicesIo& io, Network& network) {
    io.poll(granted()); // Start STA.
    network.connected = true;
    io.poll(granted()); // Observe STA ready.
    io.poll(granted()); // Queue asynchronous DNS.
    assert(io.view().state == FieldIoState::ResolveDns && io.view().dns_callback_pending);
}
void lifecycle() {
    auto config = std::make_unique<upload::Config>();
    std::strcpy(config->api_name.data(), "fixture");
    std::strcpy(config->api_token.data(), "fixture-invalid");
    config->sdk_trust_bundle = true;
    auto workspace = std::make_unique<services::Workspace>();
    FieldNetworkCredentials credentials;
    std::strcpy(credentials.ssid.data(), "fixture-network-not-real");
    std::strcpy(credentials.password.data(), "fixture-password-not-real");
    std::uint64_t clock = 0;
    Network network;
    FieldServicesIo io(*config, *workspace, network, clock_ms, &clock);
    services::Query query; query.generation = 7;
    io.cancel(7);
    assert(!io.begin(query, credentials, granted()) && io.result().status == services::Status::Cancelled);
    query.generation = current_generation = 8;
    assert(io.quiescent());
    auto denied = granted(); denied.owner_acknowledged = false;
    assert(!io.begin(query, credentials, denied) && !network.sta_starts);
    network.utc = false;
    assert(!io.begin(query, credentials, granted()) && !network.sta_starts);
    network.utc = true;
    assert(io.begin(query, credentials, granted()));
    io.cancel(6);
    to_dns(io, network);
    io.cancel(query.generation);
    auto view = io.poll(granted());
    assert(view.state == FieldIoState::Cleanup && !view.resources_released && view.dns_callback_pending);
    assert(!io.begin(query, credentials, granted()));
    for (unsigned i = 0; i < 100; ++i) io.poll({});
    assert(network.station && !network.stops && !io.quiescent()); // Never retire DNS context early.
    network.dns = FieldDnsState::Error; // Simulated late resolver callback.
    network.failed_stops = 1;
    io.poll({});
    assert(!io.quiescent() && network.station);
    view = io.poll({});
    assert(view.resources_released && io.quiescent() && view.status == services::Status::Cancelled);
    assert(!network.station && io.result().count == 0);
    query.generation = ++current_generation;
    assert(io.begin(query, credentials, granted()));
    to_dns(io, network);
    clock += 15000;
    view = io.poll(granted());
    assert(view.state == FieldIoState::Cleanup && view.status == services::Status::Timeout);
    assert(!io.quiescent());
    network.dns = FieldDnsState::Ready;
    io.poll({});
    assert(io.quiescent() && io.result().status == services::Status::Timeout);
    assert(io.begin(query, credentials, granted()));
    to_dns(io, network);
    network.dns = FieldDnsState::Ready;
    unsigned budget = 100;
    while (io.view().state != FieldIoState::Cleanup && budget--) io.poll(granted());
    assert(budget && io.view().status == services::Status::Success && !io.quiescent());
    assert(network.station); // Do not declare done before STA release.
    auto stale = granted(current_generation + 1);
    view = io.poll(stale); // Cancellation/generation race at final publication.
    assert(view.resources_released && view.status == services::Status::Cancelled && io.result().count == 0);
    assert(io.begin(query, credentials, granted()));
    to_dns(io, network);
    network.dns = FieldDnsState::Ready;
    budget = 100;
    while (!io.quiescent() && budget--) io.poll(granted());
    assert(budget && io.result().status == services::Status::Success && io.result().count == 1);
    assert(io.result().rows[0].number(services::Metric::WifiGps) == 0);
    assert(!network.station && network.tls_opens == 2);
    assert(io.begin(query, credentials, granted()));
    io.poll(granted());
    clock += 30000;
    io.poll(granted());
    assert(io.view().status == services::Status::Timeout);
    io.poll({});
    assert(io.quiescent());
    query.page_size = 21;
    const auto starts = network.sta_starts;
    assert(!io.begin(query, credentials, granted()) && network.sta_starts == starts);
    assert(std::all_of(workspace->request.begin(), workspace->request.end(), [](char c) { return !c; }));
}
struct SdGuard {
    bool mount = true, card = true, busy = false, held = false;
    unsigned locks = 0, unlocks = 0;
    static bool mounted(void* p) { return static_cast<SdGuard*>(p)->mount; }
    static bool present(void* p) {
        auto& self = *static_cast<SdGuard*>(p);
        assert(self.held);
        return self.card;
    }
    static bool lock(void* p, std::uint32_t timeout) {
        auto& self = *static_cast<SdGuard*>(p);
        assert(timeout == 5 && !self.held);
        ++self.locks;
        if (self.busy) return false;
        self.held = true; return true;
    }
    static void unlock(void* p) {
        auto& self = *static_cast<SdGuard*>(p);
        assert(self.held); self.held = false; ++self.unlocks;
    }
    SdIndexCallbacks callbacks() { return {this,mounted,present,lock,unlock}; }
};
void posix_lookup(const char* assets) {
    using namespace wardrive::classify;
    SdGuard guard;
    SDFileIndexIo io(guard.callbacks(), assets);
    guard.mount = false; assert(!io.open() && !guard.locks);
    guard.mount = true; guard.busy = true; assert(!io.open() && guard.locks == 1);
    guard.busy = false; assert(io.open() && io.is_open());
    std::array<LookupEntry, identification_cache_slots> cache{};
    SdLookup lookup(io, cache.data(), cache.size());
    wardrive::Observation observation;
    observation.type = wardrive::SignalType::Ble; observation.manufacturer_id = 76;
    assert(lookup.prime_observation(observation));
    auto callbacks = lookup.callbacks();
    assert(std::string(identify(observation, {}, &callbacks).maker.data()).find("Apple") != std::string::npos);
    const auto calls = guard.locks;
    identify(observation, {}, &callbacks);
    assert(guard.locks == calls);
    guard.card = false;
    std::array<std::uint8_t, 192> bytes{};
    assert(!io.open() && !io.read_at(Database::Oui, 16, bytes.data(), bytes.size()));
    guard.busy = true; assert(!io.close() && io.is_open());
    guard.busy = false; guard.mount = false;
    assert(io.close() && !io.is_open()); // Card/unmount removal still permits guarded descriptor cleanup.
    assert(io.close());
    guard.mount = guard.card = true; assert(io.open());
    assert(!io.read_at(Database::Oui, io.size(Database::Oui), bytes.data(), 1));
    assert(!io.read_at(Database::Oui, 0, bytes.data(), 193));
    assert(io.close());
    assert(!guard.held);
    SDFileIndexIo invalid(guard.callbacks(), "../untrusted");
    assert(!invalid.open());
    SDFileIndexIo absent(guard.callbacks(), "/definitely-absent-sd-index-path");
    assert(!absent.open() && !absent.is_open() && absent.close());
}
}
int main(int argc, char** argv) { assert(argc == 2); lifecycle(); posix_lookup(argv[1]); }
