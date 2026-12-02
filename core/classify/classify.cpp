// SPDX-License-Identifier: GPL-3.0-only
#include "classify.hpp"
#include <algorithm>

namespace wardrive::classify {
namespace {
using View = std::string_view;
struct OuiRow { std::uint32_t id; View maker; bool ambiguous; View candidate; Category category; };
struct CompanyRow { std::uint16_t id; View maker; Category category; };
#include "registry.inc"
template<class Row, std::size_t N> constexpr bool sorted(const Row (&rows)[N]) {
    for (std::size_t i = 1; i < N; ++i) if (rows[i - 1].id >= rows[i].id) return false;
    return true;
}
static_assert(sorted(oui_rows) && sorted(company_rows), "Registry keys must be sorted and unique");
static_assert(sizeof(oui_rows) + sizeof(company_rows) < 8192, "Registry subset must stay small");
struct NameRule { View token; View maker; Category category; View rule; };
constexpr NameRule names[] = {
    {"govee", "Govee", Category::SmartHome, "ble.name.govee"},
    {"tile", "Tile", Category::Tracker, "ble.name.tile"},
    {"galaxy", "Samsung", Category::Phone, "ble.name.samsung"},
    {"samsung", "Samsung", Category::Phone, "ble.name.samsung"},
    {"pixel", "Google", Category::Phone, "ble.name.pixel"},
    {"bose", "Bose", Category::Audio, "ble.name.bose"},
    {"jbl", "JBL", Category::Audio, "ble.name.jbl"},
    {"mi", "Xiaomi", Category::Phone, "ble.name.xiaomi"},
    {"xiaomi", "Xiaomi", Category::Phone, "ble.name.xiaomi"},
    {"redmi", "Xiaomi", Category::Phone, "ble.name.xiaomi"},
    {"fitbit", "Fitbit", Category::Watch, "ble.name.fitbit"},
    {"garmin", "Garmin", Category::Watch, "ble.name.garmin"},
    {"tv", "", Category::Television, "ble.name.tv"},
    {"nest", "Google Nest", Category::SmartHome, "ble.name.nest"},
    {"printer", "", Category::Printer, "ble.name.printer"},
};
constexpr NameRule notable_names[] = {
    {"pandwarf", "PandwaRF", Category::RadioToolCandidate, "notable.name.pandwarf"},
    {"rogue pro", "PandwaRF", Category::RadioToolCandidate, "notable.name.pandwarf"},
    {"usbkill", "USBKill", Category::SecurityToolCandidate, "notable.name.usbkill"},
    {"usb killer", "USBKill", Category::SecurityToolCandidate, "notable.name.usbkill"},
    {"pwnagotchi", "Pwnagotchi", Category::SecurityToolCandidate, "notable.name.pwnagotchi"},
};
template<class Row, std::size_t N, class Id>
const Row* find(const Row (&rows)[N], Id id) {
    std::size_t low = 0, high = N;
    while (low < high) {
        const auto middle = low + (high - low) / 2;
        if (rows[middle].id < id) low = middle + 1;
        else high = middle;
    }
    return low < N && rows[low].id == id ? &rows[low] : nullptr;
}
bool alnum(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}
char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c; }
bool token(View name, View needle) {
    for (std::size_t pos = 0; pos + needle.size() <= name.size(); ++pos) {
        if (name.substr(pos, needle.size()) == needle &&
            (pos == 0 || !alnum(name[pos - 1])) &&
            (pos + needle.size() == name.size() || !alnum(name[pos + needle.size()]))) return true;
    }
    return false;
}
bool family(View name, View prefix) {
    if (name.substr(0, prefix.size()) != prefix) return false;
    return name.size() == prefix.size() || name[prefix.size()] < 'a' || name[prefix.size()] > 'z';
}
View first_word(View value) {
    const auto end = value.find_first_of(" ,.-(");
    return value.substr(0, end);
}
bool same_vendor(View a, View b) {
    a = first_word(a);
    b = first_word(b);
    if (a.empty() || a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) if (lower(a[i]) != lower(b[i])) return false;
    return true;
}
void bound_vendor(Vendor& vendor, Result& result) {
    if (vendor.maker.size() > 128) {
        vendor.maker = vendor.maker.substr(0, 128);
        result.truncated = true;
    }
    for (const auto c : vendor.maker) {
        if (static_cast<unsigned char>(c) < 32 || c == 127) {
            vendor.maker = {};
            vendor.ambiguous = true;
            return;
        }
    }
}
template<std::size_t N> void copy(View value, std::array<char, N>& target, Result& result) {
    const auto length = std::min(value.size(), N - 1);
    std::copy_n(value.begin(), length, target.begin());
    target[length] = '\0';
    if (value.size() >= N) result.truncated = true;
}
int hex(char c) {
    c = lower(c);
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
std::optional<std::array<std::uint8_t, 6>> mac(View key) {
    if (key.size() != 17 && key.size() != 12) return {};
    const bool delimited = key.size() == 17;
    if (delimited && key[2] != ':' && key[2] != '-') return {};
    std::array<std::uint8_t, 6> bytes{};
    for (std::size_t i = 0; i < 6; ++i) {
        const auto index = i * (delimited ? 3 : 2);
        const auto a = hex(key[index]), b = hex(key[index + 1]);
        if (a < 0 || b < 0 || (delimited && i < 5 && key[index + 2] != key[2])) return {};
        bytes[i] = static_cast<std::uint8_t>(a * 16 + b);
    }
    if (std::all_of(bytes.begin(), bytes.end(), [](auto b) { return b == 0; })) return {};
    return bytes;
}
bool surveillance(Category category) {
    return category == Category::SurveillanceCandidate || category == Category::BodycamCandidate ||
        category == Category::TrafficCameraCandidate || category == Category::GlassesCandidate;
}
bool candidate(Category category) {
    return category >= Category::CameraCandidate && category <= Category::SurveillanceCandidate;
}
bool allowed(Category category, Options options) {
    return (!candidate(category) || options.notable_candidates) &&
        (!surveillance(category) || options.surveillance_candidates);
}
struct Hint {
    View maker;
    Category category = Category::Unknown;
    View rule;
    bool ambiguous = false;
    void add(View vendor, Category type, View id) {
        if (category == Category::Unknown) { maker = vendor; category = type; rule = id; return; }
        if (type != category || (!vendor.empty() && !maker.empty() && !same_vendor(vendor, maker))) {
            ambiguous = true;
        } else if (maker.empty()) {
            maker = vendor;
        }
    }
};
std::optional<std::uint16_t> short_uuid(const Uuid128& uuid) {
    constexpr Uuid128 base = {0,0,0,0,0,0,0x10,0,0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb};
    if (uuid[0] || uuid[1] || !std::equal(uuid.begin() + 4, uuid.end(), base.begin() + 4)) return {};
    return static_cast<std::uint16_t>((uuid[2] << 8) | uuid[3]);
}
Category asset_category(View label) {
    struct Mapping { View label; Category category; };
    constexpr Mapping labels[] = {
        {"Camera",Category::CameraCandidate}, {"Computer",Category::Computer},
        {"Controller",Category::Controller}, {"Drone",Category::DroneCandidate},
        {"E-bike / scooter",Category::EBike}, {"Fitness",Category::Fitness},
        {"Game console",Category::GameConsole}, {"Glucose monitor",Category::GlucoseMonitor},
        {"Headphones",Category::Audio}, {"Health monitor",Category::HealthMonitor},
        {"Printer",Category::Printer}, {"Robot vacuum",Category::RobotVacuum},
        {"Smart home",Category::SmartHome}, {"Smart ring",Category::SmartRing},
        {"Speaker",Category::Speaker}, {"TV",Category::Television},
        {"Toothbrush",Category::Toothbrush}, {"Tracker",Category::Tracker},
        {"Vehicle",Category::Vehicle}, {"Beacon",Category::Beacon}, {"IoT / DIY",Category::Iot}
    };
    for (const auto& item : labels) if (item.label == label) return item.category;
    return Category::Unknown;
}
void enrich(const Input& input, Options options, const Lookup* lookup, Result& out) {
    if (input.type != SignalType::Ble) return;
    Hint service_hint;
    const auto add_detail = [&](RegistryDetail detail, View rule, std::uint32_t evidence) {
        if (detail.maker.size() > 128 || detail.category.size() > 56) {
            out.evidence |= TruncatedEvidence; return;
        }
        if (detail.ambiguous) { out.ambiguous = true; out.evidence |= AmbiguousRegistry; return; }
        for (auto text : {detail.maker, detail.category})
            for (const unsigned char c : text) if (c < 32 || c == 127) return;
        if (!detail.maker.empty() || !detail.category.empty()) out.evidence |= evidence;
        const auto category = asset_category(detail.category);
        if (category != Category::Unknown && allowed(category, options)) {
            if (!out.candidate[0]) copy(detail.category, out.candidate, out);
            service_hint.add(detail.maker, category, rule);
        }
    };
    if (lookup && lookup->company_detail && input.manufacturer_id &&
        *input.manufacturer_id <= 0xffff && options.company_categories) {
        // Broad Apple/Meta company assignments do not identify product classes.
        const auto id = *input.manufacturer_id;
        if (id != 0x004c && id != 0x01ab && id != 0x058e)
            add_detail(lookup->company_detail(lookup->context, static_cast<std::uint16_t>(id)),
                       "ble.sd.company-category", CompanyId | AssetCategory | ExternalLookup);
    }
    const auto* metadata = input.metadata;
    if (metadata) {
        if (metadata->service_uuid_count > metadata->service_uuids.size() ||
            metadata->manufacturer_size > metadata->manufacturer_data.size() ||
            metadata->service_size > metadata->service_data.size()) {
            out.evidence |= TruncatedEvidence; return;
        }
        if (metadata->flags & (UuidsTruncated | ManufacturerTruncated | ServiceTruncated))
            out.evidence |= TruncatedEvidence;
        for (std::size_t i = 0; i < metadata->service_uuid_count; ++i) {
            const auto id = short_uuid(metadata->service_uuids[i]);
            if (!id) continue;
            out.evidence |= ServiceUuid;
            if (lookup && lookup->service)
                add_detail(lookup->service(lookup->context, *id), "ble.sd.service-category",
                           ServiceUuid | ExternalLookup | AssetCategory);
            if (*id == 0x1826) service_hint.add("", Category::Fitness, "ble.service.fitness-machine");
            if (*id == 0x1812) service_hint.add("", Category::Controller, "ble.service.hid");
            if (*id == 0xfeed || *id == 0xfeec || *id == 0xfd5a || *id == 0xfe33)
                service_hint.add("", Category::Tracker, "ble.service.tracker-candidate");
            if ((*id == 0xfea5 || *id == 0xfea6 || *id == 0xfc30) && options.notable_candidates)
                service_hint.add("", Category::CameraCandidate, "ble.service.camera-candidate");
            if ((*id == 0x3081 || *id == 0x3082 || *id == 0x3083) && options.notable_candidates)
                service_hint.add("", Category::SecurityToolCandidate, "ble.service.tool-candidate");
            if ((*id == 0xfd5f || *id == 0xfeb7 || *id == 0xfeb8) &&
                options.notable_candidates && options.surveillance_candidates)
                service_hint.add("", Category::GlassesCandidate, "ble.service.glasses-candidate");
        }
        if (input.manufacturer_id == 0x004c && metadata->manufacturer_size >= 27 &&
            !(metadata->flags & ManufacturerTruncated) && metadata->manufacturer_data[0] == 0x12 &&
            metadata->manufacturer_data[1] == 0x19) {
            service_hint.add("Apple", Category::Tracker, "ble.apple.findmy-frame-candidate");
            out.evidence |= ManufacturerPayload | UpstreamAssociation;
        }
        if ((metadata->flags & ServiceDataUuidKnown) && !(metadata->flags & ServiceTruncated) &&
            short_uuid(metadata->service_data_uuid) == 0xfeaa && metadata->service_size >= 2 &&
            (metadata->service_data[0] == 0x40 || metadata->service_data[0] == 0x41)) {
            service_hint.add("", Category::Tracker, "ble.feaa.findmy-frame-candidate");
            out.evidence |= ServicePayload | UpstreamAssociation;
        }
    }
    if (service_hint.category == Category::Unknown) return;
    const View existing_maker(out.maker.data());
    if (service_hint.ambiguous || (out.evidence & Conflict) ||
        (out.category != Category::Unknown && out.category != service_hint.category) ||
        (!existing_maker.empty() && !service_hint.maker.empty() && !same_vendor(existing_maker, service_hint.maker))) {
        out.ambiguous = true;
        out.evidence |= Conflict;
        out.category = Category::Unknown;
        copy("conflicting-metadata", out.rule, out);
    } else {
        out.category = service_hint.category;
        copy(service_hint.rule, out.rule, out);
        if (out.maker[0] == 0) copy(service_hint.maker, out.maker, out);
        out.confidence = Confidence::Heuristic;
    }
    out.vendor_only = out.category == Category::Unknown && out.maker[0] != 0;
}
} // namespace

Result identify(const Input& input, Options options, const Lookup* extra) {
    Result out;
    if (input.type != SignalType::Ble && input.type != SignalType::Wifi) return out;
    const CompanyRow* company = nullptr;
    const OuiRow* oui = nullptr;
    Vendor company_vendor, oui_vendor;
    if (input.type == SignalType::Ble && input.manufacturer_id && *input.manufacturer_id <= 0xffff) {
        const auto id = static_cast<std::uint16_t>(*input.manufacturer_id);
        company = find(company_rows, id);
        if (extra && extra->company) {
            company_vendor = extra->company(extra->context, id);
            if (!company_vendor.maker.empty() || company_vendor.ambiguous) out.evidence |= ExternalLookup;
            bound_vendor(company_vendor, out);
        }
        if (company_vendor.maker.empty() && !company_vendor.ambiguous && company) company_vendor.maker = company->maker;
        if (!company_vendor.maker.empty() || company_vendor.ambiguous) out.evidence |= CompanyId;
    }
    if (!input.key.empty()) {
        const auto address = mac(input.key);
        if (!address) out.evidence |= InvalidAddress;
        else if (((*address)[0] & 3) != 0 ||
                 (input.type == SignalType::Ble && input.ble_address_kind != AddressKind::Public)) {
            out.evidence |= AddressNotPublic;
        } else {
            const std::uint32_t prefix = (static_cast<std::uint32_t>((*address)[0]) << 16) |
                (static_cast<std::uint32_t>((*address)[1]) << 8) | (*address)[2];
            oui = find(oui_rows, prefix);
            if (extra && extra->oui) {
                oui_vendor = extra->oui(extra->context, prefix);
                if (!oui_vendor.maker.empty() || oui_vendor.ambiguous) out.evidence |= ExternalLookup;
                bound_vendor(oui_vendor, out);
            }
            if (oui_vendor.maker.empty() && !oui_vendor.ambiguous && oui) {
                oui_vendor = {oui->maker, oui->ambiguous};
            }
            if (!oui_vendor.maker.empty() || oui_vendor.ambiguous) out.evidence |= PublicOui;
        }
    }
    if (company_vendor.ambiguous || oui_vendor.ambiguous) {
        out.ambiguous = true;
        out.evidence |= AmbiguousRegistry;
    }
    View vendor = !company_vendor.ambiguous ? company_vendor.maker : View{};
    if (!oui_vendor.ambiguous && !oui_vendor.maker.empty()) {
        if (!vendor.empty() && !same_vendor(vendor, oui_vendor.maker)) {
            out.evidence |= Conflict;
            out.ambiguous = true;
        } else if (vendor.empty()) vendor = oui_vendor.maker;
    }
    if (!vendor.empty()) copy(vendor, out.maker, out);
    Hint hint;
    std::array<char, max_name_bytes> name_bytes{};
    View name;
    bool excluded = false;
    if (options.name_heuristics && !input.name.empty()) {
        bool supported = input.name.size() <= name_bytes.size();
        if (supported) {
            for (std::size_t i = 0; i < input.name.size(); ++i) {
                const auto c = input.name[i];
                if (c < 32 || c > 126) { supported = false; break; }
                name_bytes[i] = lower(c);
            }
        }
        if (!supported) out.evidence |= UnsupportedName;
        else {
            name = View(name_bytes.data(), input.name.size());
            while (!name.empty() && name.front() == ' ') name.remove_prefix(1);
            while (!name.empty() && name.back() == ' ') name.remove_suffix(1);
            excluded = family(name, "quest") || token(name, "meta quest");
            if (excluded) out.evidence |= ExcludedName;
        }
    }
    if (!excluded && !name.empty()) {
        if (options.notable_candidates) {
            for (const auto& rule : notable_names) {
                if (token(name, rule.token)) hint.add(rule.maker, rule.category, rule.rule);
            }
            if (options.surveillance_candidates &&
                (family(name, "flock") || family(name, "penguin") ||
                 token(name, "pigvision") || token(name, "fs ext battery"))) {
                hint.add("Flock", Category::SurveillanceCandidate, "notable.name.flock");
            }
        }
        if (input.type == SignalType::Ble) {
            for (const auto& rule : names) {
                if (token(name, rule.token)) hint.add(rule.maker, rule.category, rule.rule);
            }
            const bool apple = (company && company->id == 76) || family(name, "iphone") ||
                family(name, "ipad") || family(name, "macbook") || family(name, "imac") ||
                token(name, "airpods") || token(name, "airpod") || token(name, "apple watch");
            if (apple) {
                if (token(name, "watch")) hint.add("Apple", Category::Watch, "ble.apple.name");
                if (token(name, "airpods") || token(name, "airpod") || token(name, "buds")) hint.add("Apple", Category::Audio, "ble.apple.name");
                if (family(name, "macbook") || family(name, "imac")) hint.add("Apple", Category::Computer, "ble.apple.name");
                if (family(name, "ipad")) hint.add("Apple", Category::Tablet, "ble.apple.name");
                if (token(name, "tv")) hint.add("Apple", Category::Television, "ble.apple.name");
                if (family(name, "iphone")) hint.add("Apple", Category::Phone, "ble.apple.name");
            }
        }
    }
    if (hint.category != Category::Unknown) {
        out.evidence |= Name;
        if (hint.ambiguous || (!hint.maker.empty() && !vendor.empty() && !same_vendor(hint.maker, vendor))) {
            out.ambiguous = true;
            out.evidence |= Conflict;
        } else if (!(out.evidence & Conflict)) {
            out.category = hint.category;
            copy(hint.rule, out.rule, out);
            copy(hint.maker, out.candidate, out);
            if (vendor.empty()) copy(hint.maker, out.maker, out);
            out.confidence = !hint.maker.empty() && !vendor.empty() && !out.ambiguous
                ? Confidence::Corroborated : Confidence::Heuristic;
        }
    } else if (!excluded && !(out.evidence & Conflict)) {
        if (oui && !oui_vendor.ambiguous && !oui_vendor.maker.empty() &&
            allowed(oui->category, options) &&
            (!(out.evidence & ExternalLookup) || oui_vendor.maker == oui->maker)) {
            out.category = oui->category;
            copy(oui->candidate, out.candidate, out);
            copy("notable.oui.vendor-association", out.rule, out);
            out.evidence |= UpstreamAssociation;
            out.confidence = Confidence::Heuristic;
        } else if (company && !company_vendor.ambiguous && options.company_categories &&
                   company->category != Category::Unknown && allowed(company->category, options) &&
                   !(out.evidence & ExternalLookup)) {
            out.category = company->category;
            copy("ble.asset.maker-category", out.rule, out);
            out.evidence |= AssetCategory;
            out.confidence = Confidence::Heuristic;
        }
    }
    if (out.evidence & Conflict) {
        out.category = Category::Unknown;
        copy("conflicting-metadata", out.rule, out);
    }
    out.vendor_only = out.category == Category::Unknown && out.maker[0] != '\0';
    if (out.vendor_only) out.confidence = Confidence::Heuristic;
    enrich(input, options, extra, out);
    return out;
}
Result identify(const Observation& observation, Options options, const Lookup* extra) {
    const auto address_kind = observation.metadata.address_kind == wardrive::AddressKind::Public
        ? AddressKind::Public : observation.metadata.address_kind == wardrive::AddressKind::Unknown
        ? AddressKind::Unknown : AddressKind::Random;
    return identify(Input{observation.type, observation.key, observation.name,
                          observation.manufacturer_id, address_kind, &observation.metadata}, options, extra);
}
std::size_t builtin_oui_count() { return sizeof(oui_rows) / sizeof(oui_rows[0]); }
std::size_t builtin_company_count() { return sizeof(company_rows) / sizeof(company_rows[0]); }
const char* category_name(Category category) {
    switch (category) {
    case Category::Unknown: return "Unknown";
    case Category::Phone: return "Phone hint";
    case Category::Watch: return "Watch hint";
    case Category::Audio: return "Audio hint";
    case Category::Computer: return "Computer hint";
    case Category::Tablet: return "Tablet hint";
    case Category::Television: return "TV hint";
    case Category::SmartHome: return "Smart home hint";
    case Category::Printer: return "Printer hint";
    case Category::Fitness: return "Fitness hint";
    case Category::Tracker: return "Tracker hint";
    case Category::CameraCandidate: return "Camera vendor candidate";
    case Category::BodycamCandidate: return "Bodycam vendor candidate";
    case Category::DroneCandidate: return "Drone vendor candidate";
    case Category::GlassesCandidate: return "Glasses vendor candidate";
    case Category::RadioToolCandidate: return "RF tool name candidate";
    case Category::SecurityToolCandidate: return "Tool vendor/name candidate";
    case Category::TrafficCameraCandidate: return "Traffic camera vendor candidate";
    case Category::SurveillanceCandidate: return "Surveillance vendor candidate";
    case Category::Controller: return "Controller/HID service hint";
    case Category::Vehicle: return "Vehicle hint";
    case Category::HealthMonitor: return "Health monitor hint";
    case Category::GlucoseMonitor: return "Glucose monitor hint";
    case Category::RobotVacuum: return "Robot vacuum hint";
    case Category::SmartRing: return "Smart ring hint";
    case Category::Speaker: return "Speaker hint";
    case Category::Toothbrush: return "Toothbrush hint";
    case Category::EBike: return "E-bike/scooter hint";
    case Category::GameConsole: return "Game console hint";
    case Category::Beacon: return "Beacon hint";
    case Category::Iot: return "IoT/DIY hint";
    }
    return "Unknown";
}
} // namespace wardrive::classify
