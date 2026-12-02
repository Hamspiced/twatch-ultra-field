// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstdint>
#include <type_traits>

namespace wardrive {
enum class SourceKind { InternalWifi, InternalBle, Piglet, Biscuit, UsbWifi, Companion, Replay };
using Uuid128 = std::array<std::uint8_t, 16>;
enum class Connectability : std::uint8_t { Unknown, No, Yes };
enum class AddressKind : std::uint8_t {
    Unknown, Public, RandomStatic, RandomResolvable, RandomNonResolvable
};
enum MetadataFlag : std::uint16_t {
    SourceKindKnown = 1u << 0, ViaMonitor = 1u << 1, Imported = 1u << 2,
    Replayed = 1u << 3, UuidsTruncated = 1u << 4,
    ManufacturerTruncated = 1u << 5, ServiceTruncated = 1u << 6,
    WifiStandardKnown = 1u << 7, ChannelWidthKnown = 1u << 8,
    CenterFrequencyKnown = 1u << 9, DistanceKnown = 1u << 10,
    ServiceDataUuidKnown = 1u << 11
};
// UUIDs are canonical big-endian bytes. Byte arrays retain captured prefixes,
// not a promise of complete advertisements. Zero/unknown never means absent.
struct ObservationMetadata {
    std::array<Uuid128, 4> service_uuids{};
    std::array<std::uint8_t, 64> manufacturer_data{};
    std::array<std::uint8_t, 64> service_data{};
    Uuid128 service_data_uuid{};
    std::uint32_t distance_mm = 0;
    SourceKind source_kind = SourceKind::InternalWifi;
    std::uint16_t flags = 0;
    std::uint16_t channel_width_mhz = 0, center_frequency_mhz = 0;
    std::uint8_t service_uuid_count = 0, manufacturer_size = 0, service_size = 0;
    std::uint8_t wifi_standard = 0;
    Connectability connectability = Connectability::Unknown;
    AddressKind address_kind = AddressKind::Unknown;
};
static_assert(std::is_trivially_copyable<ObservationMetadata>::value);
static_assert(sizeof(ObservationMetadata) <= 256);
bool valid_metadata(const ObservationMetadata&) noexcept;
bool has_metadata(const ObservationMetadata&) noexcept;
}
