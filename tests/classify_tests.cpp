// SPDX-License-Identifier: GPL-3.0-only
#include "classify.hpp"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>

using namespace wardrive;
using namespace wardrive::classify;
namespace {
std::size_t checks = 0;
void check(bool value, int line) {
    ++checks;
    if (!value) { std::cerr << "Check failed at line " << line << '\n'; std::exit(1); }
}
#define CHECK(...) check((__VA_ARGS__), __LINE__)
Input ble(std::string_view name = {}, std::optional<unsigned> company = {}) {
    return {SignalType::Ble, {}, name, company, wardrive::classify::AddressKind::Unknown};
}
Input wifi(std::string_view key, std::string_view name = {}) {
    return {SignalType::Wifi, key, name, {}, wardrive::classify::AddressKind::Unknown};
}
bool evidence(const Result& result, Evidence value) { return (result.evidence & value) != 0; }
void company_namespaces() {
    auto out = identify(ble({}, 0x004c));
    CHECK(std::string_view(out.maker.data()) == "Apple, Inc.");
    CHECK(out.category == Category::Unknown && out.vendor_only);
    CHECK(evidence(out, CompanyId) && !evidence(out, Name));
    out = identify(ble({}, 0x01ab));
    CHECK(std::string_view(out.maker.data()) == "Meta Platforms, Inc.");
    CHECK(out.category == Category::Unknown);
    out = identify(ble({}, 0x09c8));
    CHECK(std::string_view(out.maker.data()) == "XUNTONG" && out.category == Category::Unknown);
    Options surveillance;
    surveillance.surveillance_candidates = true;
    out = identify(ble({}, 0x09c8), surveillance);
    CHECK(out.category == Category::Unknown); // Not Flock from company ID.
    for (const auto service_id : {0xFD5F,0xFEB7,0xFEB8,0xFEED,0xFEEC,0xFD5A,0xFE33,0x3081,0x3082,0x3083}) {
        out = identify(ble({}, service_id), surveillance);
        CHECK(out.category == Category::Unknown && out.maker[0] == '\0');
        CHECK(!evidence(out, CompanyId));
    }
    out = identify(ble({}, 0x1004c));
    CHECK(out.maker[0] == '\0');
    out = identify(ble({}, 0x067c));
    CHECK(std::string_view(out.maker.data()) == "Tile, Inc." && out.category == Category::Tracker);
    CHECK(evidence(out, AssetCategory) && out.confidence == Confidence::Heuristic);
    out = identify(ble({}, 0x08aa));
    CHECK(out.category == Category::DroneCandidate && evidence(out, CompanyId));
    out = identify(Input{SignalType::Wifi, {}, {}, 0x004c});
    CHECK(out.maker[0] == '\0'); // Company namespace belongs to BLE only.
}
void names() {
    struct Fixture { const char* name; Category category; const char* maker; };
    const Fixture fixtures[] = {
        {"GOVEE light", Category::SmartHome, "Govee"}, {"Tile-abc", Category::Tracker, "Tile"},
        {"Galaxy phone", Category::Phone, "Samsung"}, {"Samsung", Category::Phone, "Samsung"},
        {"Pixel 8", Category::Phone, "Google"}, {"Bose speaker", Category::Audio, "Bose"},
        {"JBL speaker", Category::Audio, "JBL"}, {"Mi phone", Category::Phone, "Xiaomi"},
        {"Redmi device", Category::Phone, "Xiaomi"}, {"Fitbit", Category::Watch, "Fitbit"},
        {"Garmin device", Category::Watch, "Garmin"}, {"Living TV", Category::Television, ""},
        {"Nest device", Category::SmartHome, "Google Nest"}, {"printer", Category::Printer, ""},
        {"iPhone15", Category::Phone, "Apple"}, {"iPad 2", Category::Tablet, "Apple"},
        {"MacBook Pro", Category::Computer, "Apple"}, {"iMac", Category::Computer, "Apple"},
        {"AirPods Pro", Category::Audio, "Apple"}, {"Apple Watch", Category::Watch, "Apple"},
        {"PandwaRF", Category::RadioToolCandidate, "PandwaRF"},
        {"rogue pro", Category::RadioToolCandidate, "PandwaRF"},
        {"USB Killer", Category::SecurityToolCandidate, "USBKill"},
        {"pwnagotchi", Category::SecurityToolCandidate, "Pwnagotchi"},
    };
    for (const auto& fixture : fixtures) {
        const auto out = identify(ble(fixture.name));
        CHECK(out.category == fixture.category);
        CHECK(std::string_view(out.maker.data()) == fixture.maker);
        CHECK(out.confidence == Confidence::Heuristic && evidence(out, Name));
        CHECK(out.rule[0] != '\0');
    }
    auto out = identify(ble("Watch", 0x004c));
    CHECK(out.category == Category::Watch && out.confidence == Confidence::Corroborated);
    out = identify(ble("Garmin watch", 0x0087));
    CHECK(out.category == Category::Watch && out.confidence == Confidence::Corroborated);
    for (const auto name : {"hostile", "activity", "printery", "flockling", "flocking", "penguins",
                            "goveering", "metanest", "xpixely", "JBLish", "ami device"}) {
        out = identify(ble(name));
        CHECK(out.category == Category::Unknown);
    }
    Options options;
    options.surveillance_candidates = true;
    out = identify(ble("Flock-123"));
    CHECK(out.category == Category::Unknown);
    out = identify(ble("Flock-123"), options);
    CHECK(out.category == Category::SurveillanceCandidate && out.confidence == Confidence::Heuristic);
    out = identify(ble("Penguin2"), options);
    CHECK(out.category == Category::SurveillanceCandidate);
    out = identify(ble("flockling"), options);
    CHECK(out.category == Category::Unknown);
    out = identify(ble("Quest 3", 0x01ab), options);
    CHECK(out.category == Category::Unknown && evidence(out, ExcludedName));
    out = identify(ble("Meta Quest", 0x058e), options);
    CHECK(out.category == Category::Unknown);
    options.name_heuristics = false;
    CHECK(identify(ble("Apple Watch"), options).category == Category::Unknown);
    options = {};
    options.notable_candidates = false;
    CHECK(identify(ble("PandwaRF"), options).category == Category::Unknown);
}
void oui_and_ambiguity() {
    auto out = identify(wifi("B4:1E:52:12:34:56"));
    CHECK(std::string_view(out.maker.data()) == "Flock Safety");
    CHECK(out.category == Category::Unknown && out.vendor_only);
    Options options;
    options.surveillance_candidates = true;
    out = identify(wifi("b41e52123456"), options);
    CHECK(out.category == Category::SurveillanceCandidate);
    CHECK(evidence(out, PublicOui) && evidence(out, UpstreamAssociation));
    CHECK(std::string_view(out.candidate.data()) == "Flock");
    CHECK(out.confidence == Confidence::Heuristic);
    out = identify(wifi("00:25:df:00:00:01"), options);
    CHECK(out.category == Category::BodycamCandidate && out.maker[0] != '\0');
    out = identify(wifi("0c-fa-22-00-00-01"));
    CHECK(out.category == Category::SecurityToolCandidate);
    out = identify(wifi("18:d7:93:00:00:01"), options);
    CHECK(out.category == Category::Unknown && out.ambiguous && evidence(out, AmbiguousRegistry));
    CHECK(out.maker[0] == '\0'); // 26 distinct asset vendor names, not proof of Autel.
    out = identify(wifi("80:e1:26:00:00:01"), options);
    CHECK(out.category == Category::Unknown && out.maker[0] == '\0');
    out = identify(wifi("04:57:47:00:00:01"));
    CHECK(out.category == Category::CameraCandidate);
    for (const auto key : {"b4:1e:52", "b4:1e:52:00:00:xx", "b4-1e:52:00:00:01",
                           "b4:1e:52:00:00:01junk", "00:00:00:00:00:00"}) {
        out = identify(wifi(key), options);
        CHECK(out.category == Category::Unknown && evidence(out, InvalidAddress));
    }
    for (const auto key : {"b6:1e:52:00:00:01", "b5:1e:52:00:00:01", "ff:ff:ff:ff:ff:ff"}) {
        out = identify(wifi(key), options);
        CHECK(out.category == Category::Unknown && evidence(out, AddressNotPublic));
    }
    Input ble_oui{SignalType::Ble, "0c:fa:22:00:00:01", {}, {}, wardrive::classify::AddressKind::Unknown};
    CHECK(identify(ble_oui).category == Category::Unknown);
    ble_oui.ble_address_kind = wardrive::classify::AddressKind::Random;
    CHECK(identify(ble_oui).category == Category::Unknown);
    ble_oui.ble_address_kind = wardrive::classify::AddressKind::Public;
    CHECK(identify(ble_oui).category == Category::SecurityToolCandidate);
    Observation observation;
    observation.type = SignalType::Ble;
    observation.key = "0c:fa:22:00:00:01";
    CHECK(identify(observation).category == Category::Unknown);
    observation.type = SignalType::Wifi;
    CHECK(identify(observation).category == Category::SecurityToolCandidate);
    for (const auto name : {"tile pixel", "iPhone TV", "Garmin Bose"}) {
        out = identify(ble(name));
        CHECK(out.category == Category::Unknown && out.ambiguous && evidence(out, Conflict));
    }
    out = identify(ble("Samsung", 0x004c));
    CHECK(out.category == Category::Unknown && evidence(out, Conflict));
    out = identify(ble("Flock-123", 0x09c8), options);
    CHECK(out.category == Category::Unknown && evidence(out, Conflict));
}
struct Injected { std::string_view text = "Injected Vendor"; unsigned calls = 0; };
Vendor external(void* context, std::uint32_t prefix) {
    auto& state = *static_cast<Injected*>(context);
    ++state.calls;
    CHECK(prefix == 0x001122);
    return {state.text, false};
}
void bounds_and_injection() {
    std::string huge(1000000, 'a');
    auto out = identify(ble(huge));
    CHECK(out.category == Category::Unknown && evidence(out, UnsupportedName));
    out = identify(ble(std::string_view("Tile\0hidden", 11)));
    CHECK(out.category == Category::Unknown && evidence(out, UnsupportedName));
    out = identify(ble("caf\xc3\xa9 Tile"));
    CHECK(out.category == Category::Unknown && evidence(out, UnsupportedName));
    Injected injected;
    Lookup lookup;
    lookup.oui = external;
    lookup.context = &injected;
    out = identify(wifi("00:11:22:33:44:55"), {}, &lookup);
    CHECK(out.vendor_only && out.category == Category::Unknown && evidence(out, ExternalLookup));
    CHECK(std::string_view(out.maker.data()) == "Injected Vendor" && injected.calls == 1);
    injected.text = huge;
    out = identify(wifi("00:11:22:33:44:55"), {}, &lookup);
    CHECK(out.truncated && std::strlen(out.maker.data()) == 63);
    injected.text = std::string_view("Bad\0Vendor", 10);
    out = identify(wifi("00:11:22:33:44:55"), {}, &lookup);
    CHECK(out.ambiguous && out.maker[0] == '\0');
    CHECK(evidence(out, AmbiguousRegistry));
    CHECK(builtin_company_count() == 20 && builtin_oui_count() == 41);
    CHECK(sizeof(Result) <= 160);
}
void random_bounds() {
    std::uint32_t random = 73;
    std::array<char, 256> name{};
    std::array<char, 32> key{};
    for (int iteration = 0; iteration < 50000; ++iteration) {
        random = random * 1664525U + 1013904223U;
        const auto length = random % name.size();
        for (auto& c : name) {
            random = random * 1664525U + 1013904223U;
            c = static_cast<char>(random >> 24);
        }
        for (auto& c : key) {
            random = random * 1664525U + 1013904223U;
            c = static_cast<char>(random >> 24);
        }
        const auto out = identify(Input{SignalType::Ble,
            std::string_view(key.data(), random % key.size()), std::string_view(name.data(), length),
            random % 100000, static_cast<wardrive::classify::AddressKind>(random % 3)});
        CHECK(out.maker.back() == '\0' && out.candidate.back() == '\0' && out.rule.back() == '\0');
        CHECK(out.category >= Category::Unknown && out.category <= Category::SurveillanceCandidate);
        CHECK(out.confidence >= Confidence::Unknown && out.confidence <= Confidence::Corroborated);
        CHECK(!out.vendor_only || out.category == Category::Unknown);
    }
}
} // namespace
int main() {
    company_namespaces();
    names();
    oui_and_ambiguity();
    bounds_and_injection();
    random_bounds();
    std::cout << checks << " checks passed; Result=" << sizeof(Result) << " bytes\n";
}
