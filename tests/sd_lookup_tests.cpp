// SPDX-License-Identifier: GPL-3.0-only
#include "sd_lookup.hpp"
#include "file_index_reader.hpp"
#include <algorithm>
#include <cassert>
#include <cstring>
#include <fstream>
#include <vector>

using namespace wardrive::classify;
class MemoryReader : public IndexReader {
public:
    std::vector<std::uint8_t> bytes;
    bool fail = false;
    std::uint64_t calls = 0;
    std::uint64_t size(Database) const override { return bytes.size(); }
    bool read_at(Database, std::uint64_t offset, std::uint8_t* out, std::size_t count) override {
        ++calls;
        if (fail || offset > bytes.size() || count > bytes.size() - offset) return false;
        std::copy_n(bytes.begin() + offset, count, out);
        return true;
    }
};
int main(int argc, char** argv) {
    assert(argc == 2);
    std::string base = argv[1];
    FileIndexReader files;
    std::array<std::FILE*, 3> handles{};
    const char* names[] = {"oui.fdb", "company.fdb", "service.fdb"};
    for (unsigned i = 0; i < 3; ++i) {
        handles[i] = std::fopen((base + "/" + names[i]).c_str(), "rb");
        assert(handles[i]);
        assert(std::fseek(handles[i], 0, SEEK_END) == 0);
        const auto length = std::ftell(handles[i]);
        assert(length > 0);
        files.attach(static_cast<Database>(i + 1), handles[i], length);
    }
    std::array<LookupEntry, 4> slots{};
    SdLookup lookup(files, slots.data(), slots.size());
    assert(lookup.prime(Database::Company, 76));
    assert(std::string(lookup.cached(Database::Company, 76)->maker.data()).find("Apple") != std::string::npos);
    assert(lookup.prime(Database::Service, 0xfeed));
    assert(lookup.cached(Database::Service, 0xfeed)->found);
    assert(lookup.prime(Database::Oui, 0xf0ee7a));
    assert(lookup.reads() < 55); // Header plus logarithmic fixed-record reads.
    assert(std::string(lookup.cached(Database::Oui, 0xf0ee7a)->maker.data()).find("Apple") != std::string::npos);
    auto callbacks = lookup.callbacks();
    const auto reads = lookup.reads();
    assert(callbacks.company(callbacks.context, 76).maker.find("Apple") != std::string_view::npos);
    assert(callbacks.oui(callbacks.context, 0xf0ee7a).maker.find("Apple") != std::string_view::npos);
    assert(callbacks.oui(callbacks.context, 0xffffff).maker.empty());
    assert(lookup.reads() == reads);
    assert(lookup.prime(Database::Company, 65535));
    assert(!lookup.cached(Database::Company, 65535)->found);
    assert(!lookup.prime(Database::Company, 65536));
    assert(lookup.prime(Database::Company, 1));
    assert(!lookup.cached(Database::Company, 76)); // Bounded round-robin eviction.
    assert(lookup.prime(Database::Oui, 0xb84c87));
    const auto* ambiguous = lookup.cached(Database::Oui, 0xb84c87);
    assert(ambiguous && ambiguous->found && ambiguous->ambiguous && ambiguous->maker[0] == 0);
    assert(callbacks.oui(callbacks.context, 0xb84c87).ambiguous);
    const auto inferred = identify(Input{wardrive::SignalType::Wifi, "b8:4c:87:11:22:33",
                                   "", {}, AddressKind::Public}, {}, &callbacks);
    assert(inferred.ambiguous && inferred.category == Category::Unknown);
    assert(inferred.evidence & Evidence::AmbiguousRegistry);
    lookup.reset();
    assert(!lookup.cached(Database::Company, 1));
    SdLookup no_cache(files, nullptr, 1000);
    assert(!no_cache.prime(Database::Company, 76));
    MemoryReader memory;
    std::ifstream input(base + "/company.fdb", std::ios::binary);
    memory.bytes.assign(std::istreambuf_iterator<char>(input), {});
    SdLookup malformed(memory, slots.data(), slots.size());
    memory.bytes[6] = 191;
    assert(!malformed.prime(Database::Company, 76));
    memory.bytes[6] = 192;
    memory.fail = true;
    assert(!malformed.prime(Database::Company, 76));
    memory.fail = false;
    assert(malformed.prime(Database::Company, 76));
    memory.bytes.pop_back();
    malformed.reset();
    assert(!malformed.prime(Database::Company, 76));
    unsigned classified_services = 0;
    const auto service_count = (files.size(Database::Service) - 16) / 192;
    for (std::uint64_t i = 0; i < service_count; ++i) {
        std::array<std::uint8_t, 192> record{};
        assert(files.read_at(Database::Service, 16 + i * 192, record.data(), record.size()));
        const auto id = static_cast<std::uint16_t>(record[0] | (record[1] << 8));
        assert(lookup.prime(Database::Service, id));
        const auto* entry = lookup.cached(Database::Service, id);
        assert(entry && entry->found);
        wardrive::Observation observation;
        observation.type = wardrive::SignalType::Ble;
        observation.metadata.service_uuid_count = 1;
        observation.metadata.service_uuids[0] = {0,0,static_cast<std::uint8_t>(id >> 8),
            static_cast<std::uint8_t>(id),0,0,0x10,0,0x80,0,0,0x80,0x5f,0x9b,0x34,0xfb};
        const auto before = lookup.reads();
        const auto result = identify(observation, {}, &callbacks);
        assert(lookup.reads() == before);
        if (entry->category[0]) {
            assert(result.category != Category::Unknown);
            assert(result.evidence & Evidence::ExternalLookup);
            ++classified_services;
        }
    }
    assert(classified_services == 93);
    unsigned classified_companies = 0;
    const auto company_count = (files.size(Database::Company) - 16) / 192;
    for (std::uint64_t i = 0; i < company_count; ++i) {
        std::array<std::uint8_t, 192> record{};
        assert(files.read_at(Database::Company, 16 + i * 192, record.data(), record.size()));
        if (!record[6]) continue;
        const auto id = static_cast<std::uint16_t>(record[0] | (record[1] << 8));
        assert(lookup.prime(Database::Company, id));
        wardrive::Observation observation;
        observation.type = wardrive::SignalType::Ble;
        observation.manufacturer_id = id;
        const auto result = identify(observation, {}, &callbacks);
        assert(result.category != Category::Unknown || (result.evidence & Evidence::Conflict));
        assert(result.evidence & Evidence::ExternalLookup);
        ++classified_companies;
    }
    assert(classified_companies == 185);
    assert(lookup.prime(Database::Oui, 0x0cfa22));
    const auto pinned_oui = identify(Input{wardrive::SignalType::Wifi, "0c:fa:22:11:22:33",
                                     "", {}, AddressKind::Public}, {}, &callbacks);
    assert(pinned_oui.category == Category::SecurityToolCandidate);
    assert(pinned_oui.evidence & Evidence::ExternalLookup);
    lookup.reset();
    wardrive::Observation random_address;
    random_address.type = wardrive::SignalType::Ble;
    random_address.key = "0cfa22112233";
    random_address.metadata.address_kind = wardrive::AddressKind::RandomStatic;
    const auto before_random = lookup.reads();
    assert(lookup.prime_observation(random_address));
    assert(lookup.reads() == before_random && !lookup.cached(Database::Oui, 0x0cfa22));
    random_address.metadata.address_kind = wardrive::AddressKind::Public;
    assert(lookup.prime_observation(random_address));
    assert(lookup.cached(Database::Oui, 0x0cfa22));
    assert(identify(random_address, {}, &callbacks).category == Category::SecurityToolCandidate);
    for (auto handle : handles) std::fclose(handle);
    static_assert(sizeof(LookupEntry) <= 208);
}
