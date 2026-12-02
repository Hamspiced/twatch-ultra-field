// SPDX-License-Identifier: GPL-3.0-only
#include "board_logic.hpp"
#include "survey_radio.hpp"
#include <cassert>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>

using namespace field::arduino;
namespace {
std::string sentence(std::string body) {
    unsigned checksum = 0;
    for (const char c : body) checksum ^= static_cast<unsigned char>(c);
    char suffix[4]; std::snprintf(suffix, sizeof(suffix), "*%02X", checksum);
    return "$" + body + suffix;
}
struct Wifi final : WifiBackend {
    unsigned starts = 0, stops = 0;
    bool start_ok = true;
    ScanStatus state = ScanStatus::Busy;
    std::uint64_t receipt = 1000;
    std::size_t size = 1;
    bool start() override { ++starts; return start_ok; }
    void stop() override { ++stops; }
    ScanStatus status() override { return state; }
    std::size_t collect(Network* out, std::size_t capacity, std::uint64_t& at) override {
        for (std::size_t i = 0; i < std::min(size, capacity); ++i) {
            out[i] = {};
            out[i].bssid = {2,1,2,3,4,static_cast<std::uint8_t>(i)};
            std::strcpy(out[i].ssid.data(), "test");
            out[i].channel = 14; out[i].rssi = -40;
        }
        at = receipt;
        return std::min(size, capacity);
    }
};
struct Io final : ReceiveIo {
    RadioSnapshot state;
    bool lock_ok = true, command_ok = true;
    unsigned locks = 0, unlocks = 0, configures = 0;
    float value = -82.5;
    bool lock(std::uint32_t timeout) override { assert(timeout <= 5); ++locks; return lock_ok; }
    void unlock() override { ++unlocks; }
    RadioSnapshot snapshot() const override { return state; }
    bool power(bool on) override { state.powered = on; return true; }
    bool configure(ReceiveSettings s) override {
        ++configures; state.settings = s; state.configured = true; return command_ok;
    }
    bool standby() override { state.receiving = false; return command_ok; }
    bool tune(std::uint32_t hz) override { state.settings.frequency_hz = hz; return command_ok; }
    bool receive() override { state.receiving = true; return command_ok; }
    std::optional<float> rssi() override { return command_ok ? std::optional<float>{value} : std::nullopt; }
};
void time_and_rmc() {
    assert(utc_seconds({2000,1,1,0,0,0}) == 946684800);
    assert(!utc_seconds({2025,2,29,0,0,0}));
    assert(!utc_seconds({2024,2,29,0,0,60}));
    assert(!utc_calendar(4102444800LL));
    for (const auto epoch : {946684800LL, 1709251199LL, 4102444799LL}) {
        const auto encoded = encode_pcf85063(epoch, 0);
        assert(encoded && (*encoded)[0] == 4 && (*encoded)[5] <= 6);
        std::array<std::uint8_t, 11> raw{};
        std::copy(encoded->begin() + 1, encoded->end(), raw.begin() + 4);
        assert(decode_pcf85063(raw.data(), raw.size()) == epoch);
        raw[0] = 0x20; assert(!decode_pcf85063(raw.data(), raw.size()));
        raw[0] = 2; assert(!decode_pcf85063(raw.data(), raw.size()));
        raw[0] = 0; raw[4] |= 0x80; assert(!decode_pcf85063(raw.data(), raw.size()));
        raw[4] = 0x6a; assert(!decode_pcf85063(raw.data(), raw.size()));
        assert(!decode_pcf85063(raw.data(), 10));
    }
    assert(!encode_pcf85063(1700000000, 0x22));
    assert(!encode_pcf85063(0, 0));
    // Exhaustive day boundary round-trips over the complete supported RTC century.
    for (std::int64_t t = 946684800LL; t <= 4102444799LL; t += 86400) {
        const auto calendar = utc_calendar(t); assert(calendar);
        assert(utc_seconds(*calendar) == t);
    }
    const auto valid = sentence("GNRMC,235959.00,A,3745.000,N,12230.000,W,0,0,290224,,,A");
    auto fix = parse_rmc(valid.data(), valid.size(), 2000);
    assert(fix && fix->utc == *utc_seconds({2024,2,29,23,59,59}));
    assert(std::abs(fix->location.latitude - 37.75) < 1e-9);
    assert(fix->location.longitude == -122.5 && fix->location.captured_ms == 2000);
    auto bad = valid; bad[10] ^= 1;
    assert(!parse_rmc(bad.data(), bad.size(), 0));
    for (const auto& body : {
        "GNRMC,235959,V,3745.000,N,12230.000,W,0,0,290224,,,A",
        "GNRMC,235960,A,3745.000,N,12230.000,W,0,0,290224,,,A",
        "GNRMC,235959,A,9060.000,N,12230.000,W,0,0,290224,,,A",
        "GNRMC,235959,A,3745.000,N,12230.000,W,0,0,310224,,,A",
        "GNRMC,235959,A,3745.000,N,12230.000,W,0,0,290224,,,N"}) {
        const auto s = sentence(body);
        assert(!parse_rmc(s.data(), s.size(), 0));
    }
    RmcReceiver receiver;
    for (unsigned i = 0; i < 256; ++i) receiver.feed(i == 0 ? '$' : 'X', 0);
    for (const auto c : valid) assert(!receiver.feed(c, 3000));
    assert(receiver.feed('\r', 3000));
    assert(!receiver.feed('\n', 3000));
    // Every truncation is rejected, including absent checksum bytes.
    for (std::size_t n = 0; n < valid.size(); ++n) assert(!parse_rmc(valid.data(), n, 0));
}
void display_context_wifi() {
    DisplayPolicy display(10, 20);
    display.activity(100);
    assert(display.level(99) == DisplayLevel::Awake);
    assert(display.level(109) == DisplayLevel::Awake);
    assert(display.level(110) == DisplayLevel::Dim);
    assert(display.level(120) == DisplayLevel::Off);
    display.activity(130); assert(display.level(130) == DisplayLevel::Awake);
    AcceptedContext context;
    context.accept_utc(1700000000, 1000);
    wardrive::Location loc; loc.captured_ms = 1000; context.location(loc);
    assert(context.context_at(999).utc == std::nullopt);
    assert(context.context_at(2000).utc == 1700000001);
    assert(context.context_at(6000).location && !context.context_at(6001).location);
    assert(!context.context_at(172801001).utc);
    Wifi io;
    WifiSource source(0, io, context);
    assert(!source.poll(0));
    assert(source.start() && source.start() && io.starts == 0);
    assert(!source.poll(1000) && io.starts == 1);
    assert(!source.poll(1100));
    io.state = ScanStatus::Ready; io.receipt = 1200;
    assert(!source.poll(1300));
    auto observation = source.poll(1400);
    assert(observation && observation->observed_ms == 1200);
    assert(observation->utc_seconds == 1700000000 && observation->location);
    assert(observation->key == "02:01:02:03:04:00" && observation->frequency_mhz == 2484);
    assert(io.stops == 1);
    source.poll(6299); assert(io.starts == 1);
    source.poll(6300); assert(io.starts == 2);
    source.stop(); source.stop(); assert(io.stops == 2 && !source.poll(7000));
    io.size = 500; io.receipt = 8000;
    assert(source.start());
    source.poll(8000); source.poll(8100);
    unsigned results = 0;
    for (unsigned i = 0; i < 64; ++i) if (source.poll(8200)) ++results;
    assert(results == 64);
    source.stop();
    io.receipt = 99999;
    assert(source.start()); source.poll(9000); source.poll(9100);
    assert(!source.poll(9200) && source.failures() == 1);
    source.stop();
    io.start_ok = false;
    assert(source.start()); source.poll(10000);
    assert(source.failures() == 2);
    const auto starts = io.starts;
    source.poll(14999); assert(io.starts == starts);
    source.poll(15000); assert(io.starts == starts + 1);
    source.stop();
    io.start_ok = true; io.state = ScanStatus::Failed;
    assert(source.start()); source.poll(16000); source.poll(16001);
    assert(source.failures() == 4);
    source.stop();
    WifiSource invalid(64, io, context); assert(!invalid.start() && !invalid.info().available);
}
void radio_ownership() {
    Io io;
    SurveyRadio unconfirmed(io, FittedRadio::Unconfirmed);
    assert(!unconfirmed.begin_survey(125000) && io.locks == 0);
    SurveyRadio radio(io, FittedRadio::Sx1262_915);
    assert(!radio.begin_survey(12345));
    assert(radio.begin_survey(125000));
    assert(!radio.begin_survey(125000));
    assert(!radio.tune_receive(868000000));
    assert(radio.tune_receive(915000000));
    assert(radio.instantaneous_rssi_dbm() == -82.5);
    io.command_ok = false; assert(!radio.instantaneous_rssi_dbm());
    io.command_ok = true; io.value = NAN; assert(!radio.instantaneous_rssi_dbm());
    io.lock_ok = false; radio.restore();
    assert(radio.owned() && !radio.restoration_ok());
    io.lock_ok = true; radio.restore();
    assert(!radio.owned() && radio.restoration_ok() && !io.state.powered);
    assert(io.locks == io.unlocks + 1);
    io.state = {true, true, true, {916000000,250000,7,5}};
    assert(radio.begin_survey(125000) && radio.tune_receive(915000000));
    radio.restore();
    assert(io.state.receiving && io.state.settings.frequency_hz == 916000000 &&
           io.state.settings.bandwidth_hz == 250000 && io.state.settings.spreading_factor == 7);
    io.state = {true,false,false,{}};
    assert(!radio.begin_survey(125000));
    io.state = {};
    io.command_ok = false;
    assert(!radio.begin_survey(125000) && radio.owned());
    radio.restore();
    assert(!radio.owned() && radio.restoration_ok() && !io.state.powered);
    assert(!radio.last_standby_ok());
}
}
int main() {
    time_and_rmc(); display_context_wifi(); radio_ownership();
    std::cout << "calendar/RMC, display/context/Wi-Fi, radio ownership tests passed\n";
}
