// SPDX-License-Identifier: GPL-3.0-only
#include "survey.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
struct FakeRadio final : lora_survey::Radio {
    unsigned restores = 0, readings = 0;
    bool tune_ok = true;
    std::uint32_t tuned = 0;
    std::optional<float> rssi = -80;
    std::optional<std::uint64_t> after_io;
    bool begin_survey(std::uint32_t) override { return true; }
    bool tune_receive(std::uint32_t f) override { tuned = f; return tune_ok; }
    std::optional<float> instantaneous_rssi_dbm() override { ++readings; return rssi; }
    void restore() override { ++restores; }
    std::optional<std::uint64_t> clock_ms() const override { return after_io; }
};
int main() {
    using namespace lora_survey;
    FakeRadio radio;
    Config config;
    config.start_hz = 902000000; config.step_hz = 125000; config.bins = 2;
    Survey unsupported(radio, {902000000, 928000000, false});
    CHECK(!unsupported.start(config));
    unsigned delivered = 0;
    Survey survey(radio, {902000000, 928000000, true},
        [&](const Sample& sample) { CHECK(sample.rssi_dbm == -80); ++delivered; });
    CHECK(survey.start(config));
    survey.tick(0); CHECK(radio.readings == 0);
    survey.tick(4); CHECK(radio.readings == 0);
    survey.tick(5); CHECK(radio.readings == 0);
    survey.tick(6); CHECK(delivered == 1);
    survey.tick(7); CHECK(delivered == 1);
    survey.tick(11); CHECK(delivered == 2);
    survey.tick(30);
    survey.tick(31); CHECK(radio.tuned == 902125000);
    CHECK(survey.points()[0].threshold_hits == 2);
    CHECK(survey.points()[0].first_sample_ms == 6);
    CHECK(survey.points()[0].last_sample_ms == 11);
    survey.tick(36);
    radio.rssi = std::numeric_limits<float>::quiet_NaN();
    survey.tick(37); CHECK(survey.invalid_samples() == 1);
    survey.tick(61); CHECK(survey.sweeps() == 1);
    CHECK(survey.last_sweep_ms() == 61);
    survey.stop(); CHECK(radio.restores == 1);
    survey.stop(); CHECK(radio.restores == 1);
    config.start_hz = 901000000; CHECK(!survey.start(config));
    config.start_hz = 927999999; CHECK(!survey.start(config));
    config.start_hz = 902000000;
    CHECK(survey.start(config));
    radio.tune_ok = false;
    survey.tick(0); CHECK(survey.state() == State::Error);
    CHECK(radio.restores == 2);
    FakeRadio slow;
    slow.after_io = 10;
    Survey settling(slow, {902000000, 928000000, true});
    CHECK(settling.start(config));
    settling.tick(0);
    settling.tick(5);
    CHECK(slow.readings == 0);
    settling.tick(14);
    CHECK(slow.readings == 0);
    settling.tick(15);
    slow.after_io = 20;
    settling.tick(16);
    CHECK(slow.readings == 1);
    CHECK(settling.points()[0].first_sample_ms == 20);
    std::cout << "Receive-only RSSI sweep timing, bounds and restoration passed\n";
}
