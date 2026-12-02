// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/models.hpp"
#include <algorithm>
#include <cmath>

namespace wardrive {
bool valid_metadata(const ObservationMetadata& m) noexcept {
    return m.service_uuid_count <= m.service_uuids.size() &&
        m.manufacturer_size <= m.manufacturer_data.size() && m.service_size <= m.service_data.size() &&
        static_cast<unsigned>(m.connectability) <= static_cast<unsigned>(Connectability::Yes) &&
        static_cast<unsigned>(m.address_kind) <= static_cast<unsigned>(AddressKind::RandomNonResolvable) &&
        static_cast<unsigned>(m.source_kind) <= static_cast<unsigned>(SourceKind::Replay) &&
        (m.flags & ~std::uint16_t{4095}) == 0;
}
bool has_metadata(const ObservationMetadata& m) noexcept {
    if (m.flags != 0 || m.service_uuid_count != 0 || m.manufacturer_size != 0 ||
        m.service_size != 0 || m.connectability != Connectability::Unknown ||
        m.address_kind != AddressKind::Unknown || m.source_kind != SourceKind::InternalWifi ||
        m.wifi_standard || m.channel_width_mhz || m.center_frequency_mhz || m.distance_mm) return true;
    const auto nonzero = [](const auto& bytes) {
        return std::any_of(bytes.begin(), bytes.end(), [](auto byte) { return byte != 0; });
    };
    for (const auto& uuid : m.service_uuids) if (nonzero(uuid)) return true;
    return nonzero(m.manufacturer_data) || nonzero(m.service_data) || nonzero(m.service_data_uuid);
}
bool valid_location(const Location& p, std::uint64_t now) {
    return std::isfinite(p.latitude) && std::isfinite(p.longitude) &&
        p.latitude >= -90 && p.latitude <= 90 && p.longitude >= -180 &&
        p.longitude <= 180 && p.captured_ms <= now && now - p.captured_ms <= 15000 &&
        (!p.altitude_m || std::isfinite(*p.altitude_m)) &&
        (!p.accuracy_m || (std::isfinite(*p.accuracy_m) && *p.accuracy_m >= 0));
}

bool normalize(Observation& o, std::uint64_t now) {
    if (!valid_metadata(o.metadata) || static_cast<unsigned>(o.type) > 2 ||
        o.source_id >= 64 || o.key.empty() || o.key.size() > 64 ||
        o.name.size() > 248 || o.auth.size() > 128 || o.rssi < -127 || o.rssi > 0 ||
        o.observed_ms > now || (o.utc_seconds && *o.utc_seconds < 0) ||
        (o.channel && (*o.channel < 1 || *o.channel > 233)) ||
        (o.frequency_mhz && (*o.frequency_mhz < 1 || *o.frequency_mhz > 100000)) ||
        (o.manufacturer_id && *o.manufacturer_id > 65535)) return false;
    if (o.type != SignalType::Cell) {
        if (o.key.size() != 17) return false;
        for (std::size_t i = 0; i < o.key.size(); ++i) {
            char& c = o.key[i];
            if (i % 3 == 2) { if (c != ':') return false; }
            else {
                if (c >= 'A' && c <= 'F') c += 'a' - 'A';
                if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
            }
        }
        if (o.type == SignalType::Wifi && o.name.size() > 32) return false;
    }
    if (o.location && (!valid_location(*o.location, now) ||
                       o.location->captured_ms > o.observed_ms)) o.location.reset();
    return true;
}

double signal_strength(SignalType type, double rssi) {
    if (!std::isfinite(rssi)) return 0;
    double low = -90, high = -35;
    if (type == SignalType::Ble) { low = -95; high = -50; }
    if (type == SignalType::Cell) { low = -120; high = -60; }
    return (std::clamp(rssi, low, high) - low) / (high - low);
}

const char* type_name(SignalType type) {
    switch (type) {
        case SignalType::Wifi: return "WIFI";
        case SignalType::Ble: return "BLE";
        case SignalType::Cell: return "CELL";
    }
    return "UNKNOWN";
}
}
