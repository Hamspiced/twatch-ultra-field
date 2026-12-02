// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/privacy.hpp"
#include "wardrive/memory.hpp"
#include <vector>

namespace wardrive {
enum class IngestResult { Inserted, Updated, Filtered, Invalid, Full, OutOfOrder };
class ObservationStore {
public:
    static constexpr std::size_t maximum_capacity = 4096;
    using Contacts = std::vector<Contact, Allocator<Contact>>;
    explicit ObservationStore(std::size_t capacity, MemoryResource memory = {});
    IngestResult ingest(Observation observation, std::uint64_t now,
                        const PrivacyPolicy& privacy);
    const Contacts& contacts() const { return contacts_; }
    void clear() { contacts_.clear(); }
private:
    std::size_t capacity_;
    Contacts contacts_;
};
}
