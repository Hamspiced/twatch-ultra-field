// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "flow.hpp"
#include <cstring>
#include <limits>
#include <type_traits>

namespace field::upload_flow {
class OperationSequence {
public:
    explicit OperationSequence(std::uint32_t used = 0) : used_(used) {}
    // Called only while actor busy admission is owned. Zero is never issued.
    bool reserve(std::uint32_t& id) {
        if (used_ == std::numeric_limits<std::uint32_t>::max()) return false;
        id = ++used_;
        return true;
    }
private:
    std::uint32_t used_;
};
class OperationPublication {
public:
    void begin(std::uint32_t id, bool accepted) {
        id_ = id;
        rejected_ = !accepted;
    }
    // This buffer is a Work member in PSRAM, not a worker-stack View copy.
    const View& update(const View& core) {
        if (rejected_) {
            static_assert(std::is_trivially_copyable<View>::value);
            std::memset(static_cast<void*>(&published_), 0, sizeof(published_));
            published_.state = core.resources_released ? State::failed : State::releasing;
            published_.error = Error::selection;
            published_.resources_released = core.resources_released;
        } else published_ = core;
        published_.operation_id = id_;
        return published_;
    }
private:
    View published_{};
    std::uint32_t id_{0};
    bool rejected_{false};
};
} // namespace field::upload_flow
