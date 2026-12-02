// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/models.hpp"
#include "wardrive/memory.hpp"
#include <array>
#include <string_view>
#include <vector>

namespace wardrive {
struct ExclusionZone { double latitude; double longitude; double radius_m; };
class PrivacyPolicy {
public:
    PrivacyPolicy(MemoryResource memory = {}) : zones_(Allocator<ExclusionZone>(memory)),
        blocked_(Allocator<Key>(memory)) {}
    PrivacyPolicy(const PrivacyPolicy&) = default;
    PrivacyPolicy(PrivacyPolicy&&) noexcept = default;
    PrivacyPolicy& operator=(const PrivacyPolicy& policy) {
        if (!replace(policy)) throw std::overflow_error("privacy revision exhausted");
        return *this;
    }
    PrivacyPolicy& operator=(PrivacyPolicy&& policy) { return operator=(policy); }
    bool add_zone(ExclusionZone zone);
    bool set_zone(std::size_t index, ExclusionZone zone);
    bool remove_zone(std::size_t index);
    bool block(std::string key);
    bool unblock(std::string_view key);
    bool replace(const PrivacyPolicy&);
    std::uint64_t revision() const noexcept { return revision_; }
    std::size_t zone_count() const noexcept { return zones_.size(); }
    std::size_t blocked_count() const noexcept { return blocked_.size(); }
    const ExclusionZone* zone(std::size_t index) const noexcept {
        return index < zones_.size() ? &zones_[index] : nullptr;
    }
    std::string_view blocked_key(std::size_t index) const noexcept {
        return index < blocked_.size() ? std::string_view(blocked_[index].bytes.data(), blocked_[index].size) : std::string_view{};
    }
    std::size_t allocated_bytes() const noexcept;
    bool allows(const Observation& observation) const;
    bool uploadable(const Observation& observation) const;
private:
    struct Key { std::array<char, 64> bytes{}; std::uint8_t size = 0; };
    std::vector<ExclusionZone, Allocator<ExclusionZone>> zones_;
    std::vector<Key, Allocator<Key>> blocked_;
    std::uint64_t revision_ = 1;
};
class PrivacySnapshot {
public:
    explicit PrivacySnapshot(const PrivacyPolicy& policy) : policy_(policy) {}
    const PrivacyPolicy& policy() const noexcept { return policy_; }
    std::uint64_t revision() const noexcept { return policy_.revision(); }
    bool current(const PrivacyPolicy& policy) const noexcept { return revision() == policy.revision(); }
private:
    PrivacyPolicy policy_;
};
struct PreparedExportGuard {
    std::uint64_t privacy_revision = 0;
    bool current(const PrivacyPolicy& policy) const noexcept {
        return privacy_revision != 0 && privacy_revision == policy.revision();
    }
};
}
