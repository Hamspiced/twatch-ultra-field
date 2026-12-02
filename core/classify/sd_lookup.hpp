// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "classify.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace wardrive::classify {
enum class Database : std::uint8_t { Oui = 1, Company = 2, Service = 3 };
inline constexpr std::size_t identification_cache_slots = 16;
class IndexReader {
public:
    virtual ~IndexReader() = default;
    virtual std::uint64_t size(Database) const = 0;
    virtual bool read_at(Database, std::uint64_t offset, std::uint8_t*, std::size_t) = 0;
};
struct LookupEntry {
    std::uint32_t key = 0;
    Database database = Database::Oui;
    bool occupied = false, found = false, ambiguous = false, truncated = false;
    std::array<char, 129> maker{};
    std::array<char, 57> category{};
};
// The owner allocates cache slots in PSRAM and performs prime() on its SD worker.
// cached()/callbacks() never perform I/O. Reset on card replacement or DB revision.
// Single-owner access; publish a snapshot or lock externally when sharing.
class SdLookup {
public:
    SdLookup(IndexReader&, LookupEntry* cache, std::size_t capacity);
    bool prime(Database, std::uint32_t key);
    bool prime_observation(const Observation&);
    const LookupEntry* cached(Database, std::uint32_t key) const;
    void reset();
    Lookup callbacks();
    std::uint64_t reads() const { return reads_; }
private:
    static Vendor oui(void*, std::uint32_t);
    static Vendor company(void*, std::uint16_t);
    static RegistryDetail service(void*, std::uint16_t);
    static RegistryDetail company_detail(void*, std::uint16_t);
    IndexReader& reader_;
    LookupEntry* cache_;
    std::size_t capacity_, next_ = 0;
    std::uint64_t reads_ = 0;
};
}
