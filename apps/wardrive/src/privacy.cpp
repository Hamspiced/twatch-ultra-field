// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/privacy.hpp"
#include <algorithm>
#include <cmath>
#include <string_view>

namespace wardrive {
namespace {
std::string lower(std::string value) {
    for (char& c : value) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return value;
}
bool ends_with(std::string_view value, std::string_view suffix) {
    if (value.size() < suffix.size()) return false;
    const auto tail = value.substr(value.size() - suffix.size());
    for (std::size_t i = 0; i < tail.size(); ++i) {
        const auto c = tail[i] >= 'A' && tail[i] <= 'Z' ? char(tail[i] + 'a' - 'A') : tail[i];
        if (c != suffix[i]) return false;
    }
    return true;
}
bool equal_key(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto c = a[i] >= 'A' && a[i] <= 'Z' ? char(a[i] + 'a' - 'A') : a[i];
        if (c != b[i]) return false;
    }
    return true;
}
double distance(const Location& p, const ExclusionZone& z) {
    constexpr double radians = 3.14159265358979323846 / 180;
    const double dlat = (z.latitude - p.latitude) * radians;
    const double dlon = (z.longitude - p.longitude) * radians;
    const double a = std::pow(std::sin(dlat / 2), 2) +
        std::cos(p.latitude * radians) * std::cos(z.latitude * radians) *
        std::pow(std::sin(dlon / 2), 2);
    return 6371000 * 2 * std::asin(std::sqrt(std::clamp(a, 0.0, 1.0)));
}
}
bool PrivacyPolicy::add_zone(ExclusionZone z) {
    if (zones_.size() >= 32 || revision_ == UINT64_MAX || !std::isfinite(z.latitude) ||
        !std::isfinite(z.longitude) || !std::isfinite(z.radius_m) ||
        z.latitude < -90 || z.latitude > 90 || z.longitude < -180 ||
        z.longitude > 180 || z.radius_m < 0) return false;
    zones_.push_back(z);
    ++revision_;
    return true;
}
bool PrivacyPolicy::set_zone(std::size_t index, ExclusionZone z) {
    if (index >= zones_.size() || revision_ == UINT64_MAX || !std::isfinite(z.latitude) ||
        !std::isfinite(z.longitude) || !std::isfinite(z.radius_m) ||
        z.latitude < -90 || z.latitude > 90 || z.longitude < -180 ||
        z.longitude > 180 || z.radius_m < 0) return false;
    auto& old = zones_[index];
    if (old.latitude != z.latitude || old.longitude != z.longitude || old.radius_m != z.radius_m) {
        old = z; ++revision_;
    }
    return true;
}
bool PrivacyPolicy::remove_zone(std::size_t index) {
    if (index >= zones_.size() || revision_ == UINT64_MAX) return false;
    zones_.erase(zones_.begin() + index); ++revision_; return true;
}
bool PrivacyPolicy::unblock(std::string_view key) {
    if (revision_ == UINT64_MAX || key.size() > 64) return false;
    const auto normalized = lower(std::string(key));
    for (std::size_t i = 0; i < blocked_.size(); ++i) {
        if (blocked_key(i) == normalized) {
            blocked_.erase(blocked_.begin() + i); ++revision_; return true;
        }
    }
    return false;
}
bool PrivacyPolicy::replace(const PrivacyPolicy& policy) {
    if (this == &policy) return true;
    bool same = zones_.size() == policy.zones_.size() && blocked_.size() == policy.blocked_.size();
    if (same) for (std::size_t i = 0; i < zones_.size(); ++i) {
        const auto& a = zones_[i]; const auto& b = policy.zones_[i];
        if (a.latitude != b.latitude || a.longitude != b.longitude || a.radius_m != b.radius_m) same = false;
    }
    if (same) for (std::size_t i = 0; i < blocked_.size(); ++i)
        if (blocked_key(i) != policy.blocked_key(i)) same = false;
    if (same) return true;
    if (revision_ == UINT64_MAX) return false;
    // Keep this owner's allocator rather than importing another owner's heap.
    decltype(zones_) zones(policy.zones_.begin(), policy.zones_.end(), zones_.get_allocator());
    decltype(blocked_) blocked(policy.blocked_.begin(), policy.blocked_.end(), blocked_.get_allocator());
    zones_.swap(zones); blocked_.swap(blocked);
    ++revision_; return true;
}
std::size_t PrivacyPolicy::allocated_bytes() const noexcept {
    return sizeof(*this) + zones_.capacity() * sizeof(ExclusionZone) + blocked_.capacity() * sizeof(Key);
}
bool PrivacyPolicy::block(std::string key) {
    if (key.empty() || key.size() > 64) return false;
    key = lower(std::move(key));
    for (std::size_t i = 0; i < blocked_.size(); ++i) if (blocked_key(i) == key) return true;
    if (blocked_.size() >= 256 || revision_ == UINT64_MAX) return false;
    Key stored;
    stored.size = static_cast<std::uint8_t>(key.size());
    std::copy(key.begin(), key.end(), stored.bytes.begin());
    blocked_.push_back(stored); ++revision_;
    return true;
}
bool PrivacyPolicy::allows(const Observation& o) const {
    if (ends_with(o.name, "_nomap") || ends_with(o.name, "_optout")) return false;
    for (std::size_t i = 0; i < blocked_.size(); ++i) if (equal_key(o.key, blocked_key(i))) return false;
    if (!zones_.empty()) {
        if (!o.location) return false;
        if (std::any_of(zones_.begin(), zones_.end(), [&](const auto& z) {
            return distance(*o.location, z) <= z.radius_m;
        })) return false;
    }
    return true;
}
bool PrivacyPolicy::uploadable(const Observation& o) const {
    if (!allows(o) || !o.location || !o.utc_seconds) return false;
    if (o.type == SignalType::Wifi) {
        if (o.wifi_client || o.key.size() != 17) return false;
        const auto first = o.key[1];
        const unsigned nibble = first <= '9' ? first - '0' : first - 'a' + 10;
        if ((nibble & 2u) != 0) return false;
    }
    return true;
}
}
