// SPDX-License-Identifier: GPL-3.0-only
#include "sd_lookup.hpp"
#include <algorithm>

namespace wardrive::classify {
namespace {
constexpr std::size_t header_size = 16, record_size = 192;
std::uint32_t u32(const std::uint8_t* p) {
    return std::uint32_t(p[0]) | std::uint32_t(p[1]) << 8 |
        std::uint32_t(p[2]) << 16 | std::uint32_t(p[3]) << 24;
}
bool text(const std::uint8_t* p, std::size_t length) {
    for (std::size_t i = 0; i < length; ++i) if (p[i] < 32 || p[i] == 127) return false;
    return true;
}
}
SdLookup::SdLookup(IndexReader& reader, LookupEntry* cache, std::size_t capacity)
    : reader_(reader), cache_(cache), capacity_(cache ? std::min<std::size_t>(capacity, 64) : 0) {
    reset();
}
void SdLookup::reset() {
    for (std::size_t i = 0; i < capacity_; ++i) cache_[i] = {};
    next_ = 0;
}
const LookupEntry* SdLookup::cached(Database database, std::uint32_t key) const {
    for (std::size_t i = 0; i < capacity_; ++i) {
        if (cache_[i].occupied && cache_[i].database == database && cache_[i].key == key)
            return &cache_[i];
    }
    return nullptr;
}
bool SdLookup::prime(Database database, std::uint32_t key) {
    if (!capacity_ || (database != Database::Oui && database != Database::Company &&
        database != Database::Service) || key > (database == Database::Oui ? 0xffffffU : 0xffffU))
        return false;
    if (cached(database, key)) return true;
    std::array<std::uint8_t, record_size> bytes{};
    ++reads_;
    if (!reader_.read_at(database, 0, bytes.data(), header_size) ||
        !std::equal(bytes.begin(), bytes.begin() + 4, "FDB1") ||
        bytes[4] != static_cast<std::uint8_t>(database) || bytes[5] != 0 ||
        bytes[6] != record_size || bytes[7] != 0 || u32(bytes.data() + 12) != 0)
        return false;
    const std::uint32_t count = u32(bytes.data() + 8);
    if (count > 200000 || reader_.size(database) != header_size + std::uint64_t(count) * record_size)
        return false;
    std::uint32_t low = 0, high = count;
    LookupEntry result;
    result.key = key;
    result.database = database;
    result.occupied = true;
    while (low < high) {
        const auto mid = low + (high - low) / 2;
        ++reads_;
        if (!reader_.read_at(database, header_size + std::uint64_t(mid) * record_size,
                             bytes.data(), bytes.size())) return false;
        const auto candidate = u32(bytes.data());
        if (candidate < key) low = mid + 1;
        else if (candidate > key) high = mid;
        else {
            if ((bytes[4] & ~3U) || bytes[5] > 128 || bytes[6] > 56 || bytes[7] ||
                !text(bytes.data() + 8, bytes[5]) || !text(bytes.data() + 136, bytes[6]))
                return false;
            result.found = true;
            result.ambiguous = bytes[4] & 1;
            result.truncated = bytes[4] & 2;
            std::copy_n(bytes.begin() + 8, bytes[5], result.maker.begin());
            std::copy_n(bytes.begin() + 136, bytes[6], result.category.begin());
            break;
        }
    }
    cache_[next_] = result;
    next_ = (next_ + 1) % capacity_;
    return true;
}
Vendor SdLookup::oui(void* context, std::uint32_t key) {
    const auto* item = static_cast<SdLookup*>(context)->cached(Database::Oui, key);
    return item && item->found ? Vendor{item->maker.data(), item->ambiguous || item->truncated} : Vendor{};
}
Vendor SdLookup::company(void* context, std::uint16_t key) {
    const auto* item = static_cast<SdLookup*>(context)->cached(Database::Company, key);
    return item && item->found ? Vendor{item->maker.data(), item->ambiguous || item->truncated} : Vendor{};
}
RegistryDetail SdLookup::service(void* context, std::uint16_t key) {
    const auto* item = static_cast<SdLookup*>(context)->cached(Database::Service, key);
    return item && item->found ? RegistryDetail{item->maker.data(), item->category.data(), item->ambiguous || item->truncated}
                              : RegistryDetail{};
}
RegistryDetail SdLookup::company_detail(void* context, std::uint16_t key) {
    const auto* item = static_cast<SdLookup*>(context)->cached(Database::Company, key);
    return item && item->found ? RegistryDetail{item->maker.data(), item->category.data(), item->ambiguous || item->truncated}
                              : RegistryDetail{};
}
Lookup SdLookup::callbacks() { return {oui, company, this, service, company_detail}; }
bool SdLookup::prime_observation(const Observation& observation) {
    bool ok = true;
    if (observation.type == SignalType::Ble && observation.manufacturer_id &&
        *observation.manufacturer_id <= 0xffff)
        ok = prime(Database::Company, *observation.manufacturer_id) && ok;
    if ((observation.type == SignalType::Wifi ||
         (observation.type == SignalType::Ble && observation.metadata.address_kind == wardrive::AddressKind::Public)) &&
        (observation.key.size() == 17 || observation.key.size() == 12)) {
        std::array<std::uint8_t, 6> address{};
        bool valid = true;
        const auto digit = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return -1;
        };
        const bool delimited = observation.key.size() == 17;
        for (unsigned i = 0; i < 6; ++i) {
            const auto offset = i * (delimited ? 3 : 2);
            const auto high = digit(observation.key[offset]), low = digit(observation.key[offset + 1]);
            if (high < 0 || low < 0 || (delimited &&
                ((observation.key[2] != ':' && observation.key[2] != '-') ||
                 (i < 5 && observation.key[offset + 2] != observation.key[2])))) { valid = false; break; }
            address[i] = static_cast<std::uint8_t>(high * 16 + low);
        }
        if (valid && !(address[0] & 3) &&
            !std::all_of(address.begin(), address.end(), [](auto byte) { return byte == 0; }))
            ok = prime(Database::Oui, (std::uint32_t(address[0]) << 16) |
                       (std::uint32_t(address[1]) << 8) | address[2]) && ok;
    }
    if (observation.type != SignalType::Ble) return ok;
    const auto& metadata = observation.metadata;
    if (metadata.service_uuid_count > metadata.service_uuids.size()) return false;
    const auto service = [&](const Uuid128& uuid) {
        constexpr Uuid128 base = {0,0,0,0,0,0,0x10,0,0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb};
        if (uuid[0] || uuid[1] || !std::equal(uuid.begin() + 4, uuid.end(), base.begin() + 4)) return true;
        return prime(Database::Service, (std::uint32_t(uuid[2]) << 8) | uuid[3]);
    };
    for (std::size_t i = 0; i < metadata.service_uuid_count; ++i) ok = service(metadata.service_uuids[i]) && ok;
    if (metadata.flags & ServiceDataUuidKnown) ok = service(metadata.service_data_uuid) && ok;
    return ok;
}
}
