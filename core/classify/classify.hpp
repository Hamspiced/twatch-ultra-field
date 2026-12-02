// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/models.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace wardrive::classify {
inline constexpr char upstream_revision[] = "b30f16fb3b31807b2526678db2de12c377e09ff6";
constexpr std::size_t max_name_bytes = 64;
enum class Category {
    Unknown, Phone, Watch, Audio, Computer, Tablet, Television, SmartHome, Printer,
    Fitness, Tracker, CameraCandidate, BodycamCandidate, DroneCandidate,
    GlassesCandidate, RadioToolCandidate, SecurityToolCandidate,
    TrafficCameraCandidate, SurveillanceCandidate, Controller, Vehicle,
    HealthMonitor, GlucoseMonitor, RobotVacuum, SmartRing, Speaker, Toothbrush,
    EBike, GameConsole, Beacon, Iot
};
struct RegistryDetail {
    std::string_view maker, category;
    bool ambiguous = false;
};
// Neither level establishes hardware identity, activity, ownership or intent.
enum class Confidence { Unknown, Heuristic, Corroborated };
enum Evidence : std::uint32_t {
    None = 0, Name = 1, CompanyId = 2, PublicOui = 4, AssetCategory = 8,
    UpstreamAssociation = 16, AmbiguousRegistry = 32, Conflict = 64,
    UnsupportedName = 128, InvalidAddress = 256, AddressNotPublic = 512,
    ExcludedName = 1024, ExternalLookup = 2048, ServiceUuid = 4096,
    ManufacturerPayload = 8192, ServicePayload = 16384, TruncatedEvidence = 32768
};
enum class AddressKind { Unknown, Public, Random };
struct Input {
    SignalType type = SignalType::Ble;
    std::string_view key;
    std::string_view name;
    std::optional<unsigned> manufacturer_id;
    AddressKind ble_address_kind = AddressKind::Unknown;
    const ObservationMetadata* metadata = nullptr;
};
struct Options {
    bool name_heuristics = true;
    bool company_categories = true;
    bool notable_candidates = true;
    bool surveillance_candidates = false;
};
struct Vendor {
    std::string_view maker;
    bool ambiguous = false;
};
// Optional callback lookups must be bounded/no-I/O and return a view valid through
// identify(). Empty records fall back to the small pinned built-in index.
// At most 128 vendor bytes are inspected; output truncation is explicit.
struct Lookup {
    Vendor (*oui)(void*, std::uint32_t prefix) = nullptr;
    Vendor (*company)(void*, std::uint16_t id) = nullptr;
    void* context = nullptr;
    RegistryDetail (*service)(void*, std::uint16_t id) = nullptr;
    RegistryDetail (*company_detail)(void*, std::uint16_t id) = nullptr;
};
struct Result {
    std::array<char, 64> maker{};
    std::array<char, 32> candidate{}; // Name/vendor/service-category association, not proof.
    std::array<char, 40> rule{};
    Category category = Category::Unknown;
    Confidence confidence = Confidence::Unknown;
    std::uint32_t evidence = Evidence::None;
    bool ambiguous = false;
    bool truncated = false;
    bool vendor_only = false;
};
Result identify(const Input&, Options options = {}, const Lookup* extra = nullptr);
// BLE OUI evidence requires explicitly measured public address kind in metadata.
// Company ID is considered only for BLE observations.
Result identify(const Observation&, Options options = {}, const Lookup* extra = nullptr);
const char* category_name(Category);
std::size_t builtin_oui_count();
std::size_t builtin_company_count();
} // namespace wardrive::classify
