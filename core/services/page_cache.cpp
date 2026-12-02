// SPDX-License-Identifier: GPL-3.0-only
#include "services.hpp"
#include <algorithm>
#include <limits>

namespace field::services {
void ServerPageCache::invalidate() noexcept {
    volatile char* bytes = body_.data();
    for (std::size_t i = 0; i < body_.size(); ++i) bytes[i] = 0;
    static_assert(std::is_trivially_destructible<Query>::value);
    origin_.~Query();
    volatile unsigned char* scope = reinterpret_cast<volatile unsigned char*>(&origin_);
    for (std::size_t i = 0; i < sizeof(origin_); ++i) scope[i] = 0;
    ::new (static_cast<void*>(&origin_)) Query{};
    access_ = {};
    size_ = 0;
    token_ = 0;
    next_row_ = 0;
    valid_ = false;
    // sequence_ intentionally survives invalidation: stale tokens never revive.
}
bool ServerPageCache::capture(const Query& query, std::string_view body,
                              PageAccess access, std::uint32_t next_row) {
    invalidate();
    if (!access.credential_epoch || !access.privacy_revision || body.size() > body_.size() ||
        sequence_ == std::numeric_limits<std::uint64_t>::max()) return false;
    std::copy(body.begin(), body.end(), body_.begin());
    size_ = body.size();
    origin_ = query;
    origin_.generation = 0;
    origin_.local_page = {};
    access_ = access;
    token_ = ++sequence_;
    next_row_ = next_row;
    valid_ = true;
    return true;
}
bool ServerPageCache::valid_for(const Query& query, PageAccess access) const {
    if (!valid_ || !query.local_page.snapshot_token || query.local_page.snapshot_token != token_ ||
        query.local_page.row_offset != next_row_ || !access.credential_epoch || !access.privacy_revision ||
        access.credential_epoch != access_.credential_epoch || access.privacy_revision != access_.privacy_revision ||
        query.operation != origin_.operation || query.board != origin_.board || query.cursor != origin_.cursor ||
        query.group != origin_.group || query.offset != origin_.offset || query.page_size != origin_.page_size ||
        query.bounds.has_value() != origin_.bounds.has_value()) return false;
    if (query.bounds) {
        const auto& a = *query.bounds;
        const auto& b = *origin_.bounds;
        if (a.south != b.south || a.north != b.north || a.west != b.west || a.east != b.east) return false;
    }
    return true;
}
}
