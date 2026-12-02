// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/store.hpp"
#include <algorithm>

namespace wardrive {
ObservationStore::ObservationStore(std::size_t capacity, MemoryResource memory)
    : capacity_(std::min(capacity, maximum_capacity)), contacts_(Allocator<Contact>(memory)) {
    contacts_.reserve(capacity_);
}

IngestResult ObservationStore::ingest(Observation o, std::uint64_t now,
                                     const PrivacyPolicy& privacy) {
    if (!normalize(o, now)) return IngestResult::Invalid;
    const auto found = std::find_if(contacts_.begin(), contacts_.end(), [&](const auto& c) {
        return c.latest.type == o.type && c.latest.key == o.key;
    });
    if (!privacy.allows(o)) {
        if (found != contacts_.end()) contacts_.erase(found);
        return IngestResult::Filtered;
    }
    const auto mask = std::uint64_t{1} << o.source_id;
    if (found != contacts_.end()) {
        if (o.observed_ms < found->latest.observed_ms) return IngestResult::OutOfOrder;
        found->sources |= mask;
        ++found->sightings;
        if (o.rssi > found->strongest.rssi) found->strongest = o;
        if (!found->first_seen_utc && o.utc_seconds) found->first_seen_utc = o.utc_seconds;
        found->latest = std::move(o);
        return IngestResult::Updated;
    }
    if (contacts_.size() == capacity_) return IngestResult::Full;
    contacts_.push_back({o, o, o.observed_ms, o.utc_seconds, mask, 1});
    return IngestResult::Inserted;
}
}
