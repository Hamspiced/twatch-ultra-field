// SPDX-License-Identifier: GPL-3.0-only
#include "runtime.hpp"
#include <cstdlib>
#include <iostream>
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
struct Source final : wardrive::ScanSource {
    bool running = false;
    wardrive::SourceInfo info() const override {
        return {0, wardrive::SourceKind::Replay, "Fixture", true};
    }
    bool start() override { running = true; return true; }
    void stop() override { running = false; }
    std::optional<wardrive::Observation> poll(std::uint64_t) override { return {}; }
};
struct Spectrum final : watch::SpectrumPort {
    bool running = false;
    bool available = true;
    bool release_ack = true;
    bool start(watch::SpectrumMode) override { running = available; return running; }
    void stop() override { if (release_ack) running = false; }
    bool released() const override { return !running; }
    void tick(std::uint64_t) override {}
};
int main() {
    using namespace watch;
    Source source;
    Spectrum spectrum;
    wardrive::WardriveApp app;
    app.add_source(source);
    Runtime runtime(app, &spectrum);
    auto send = [&](CommandType c) { CHECK(runtime.post({c})); runtime.tick(1000); };
    CHECK(runtime.snapshot().page == Page::Home);
    send(CommandType::OpenWardrive);
    CHECK(!source.running);
    send(CommandType::StartWardrive);
    CHECK(source.running);
    send(CommandType::BackgroundOn);
    send(CommandType::Home);
    CHECK(source.running);
    runtime.set_alarm(true); runtime.tick(1000);
    CHECK(!source.running);
    runtime.set_alarm(false); runtime.tick(1000);
    CHECK(source.running);
    send(CommandType::OpenSpectrum);
    send(CommandType::StartLoRaSurvey);
    CHECK(spectrum.running && source.running);
    send(CommandType::StartEspSdr);
    CHECK(spectrum.running && !source.running);
    runtime.set_critical_battery(true); runtime.tick(1000);
    CHECK(!spectrum.running && !source.running);
    send(CommandType::StopWardrive);
    send(CommandType::StopSpectrum);
    runtime.set_critical_battery(false); runtime.tick(1000);
    CHECK(!source.running && !spectrum.running);
    send(CommandType::StartLoRaSurvey);
    CHECK(spectrum.running);
    spectrum.release_ack = false;
    runtime.set_alarm(true); runtime.tick(1000);
    CHECK(runtime.snapshot().spectrum_stopping);
    CHECK(runtime.snapshot().spectrum == SpectrumMode::LoRaSurvey);
    send(CommandType::StopSpectrum);
    spectrum.release_ack = true;
    runtime.tick(1000);
    CHECK(!spectrum.running && runtime.snapshot().spectrum == SpectrumMode::Off);
    runtime.set_alarm(false);
    runtime.request_gnss(GnssOwner::TimeSync, true);
    runtime.request_gnss(GnssOwner::Wardrive, true);
    runtime.request_gnss(GnssOwner::TimeSync, false);
    CHECK(runtime.snapshot().gnss_requested);
    runtime.request_gnss(GnssOwner::Wardrive, false);
    CHECK(!runtime.snapshot().gnss_requested);
    for (unsigned i = 0; i < 32; ++i) CHECK(runtime.post({CommandType::Home}));
    CHECK(!runtime.post({CommandType::StartWardrive}));
    runtime.set_alarm(true); runtime.tick(1000);
    CHECK(runtime.snapshot().alarm && runtime.snapshot().rejected_commands == 1);
    std::cout << "Runtime queue, ownership and watch-first preemption passed\n";
}
