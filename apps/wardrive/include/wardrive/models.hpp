// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/metadata.hpp"
#include <cstdint>
#include <optional>
#include <string>

namespace wardrive {
enum class SignalType { Wifi, Ble, Cell };

struct Location {
    double latitude = 0;
    double longitude = 0;
    std::optional<double> altitude_m;
    std::optional<double> accuracy_m;
    std::uint64_t captured_ms = 0;
};

struct Observation {
    SignalType type = SignalType::Wifi;
    std::string key;
    std::string name;
    std::string auth;
    int rssi = -100;
    std::optional<int> channel;
    std::optional<int> frequency_mhz;
    std::optional<unsigned> manufacturer_id;
    bool wifi_client = false;
    std::uint8_t source_id = 0;
    std::uint64_t observed_ms = 0;
    std::optional<std::int64_t> utc_seconds;
    std::optional<Location> location;
    ObservationMetadata metadata;
};

struct Contact {
    Observation latest;
    Observation strongest;
    std::uint64_t first_seen_ms = 0;
    std::optional<std::int64_t> first_seen_utc;
    std::uint64_t sources = 0;
    std::uint64_t sightings = 0;
};

bool normalize(Observation& observation, std::uint64_t now_ms);
bool valid_location(const Location& location, std::uint64_t now_ms);
double signal_strength(SignalType type, double rssi);
const char* type_name(SignalType type);
}
