// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/models.hpp"
#include <string_view>

namespace wardrive {
struct SourceInfo {
    std::uint8_t id;
    SourceKind kind;
    std::string_view label;
    bool available;
};
class ScanSource {
public:
    virtual ~ScanSource() = default;
    virtual SourceInfo info() const = 0;
    // Start/stop initiate state changes without blocking; stop is idempotent.
    virtual bool start() = 0;
    virtual void stop() = 0;
    // Nonblocking; timestamps are in the watch's monotonic clock domain.
    virtual std::optional<Observation> poll(std::uint64_t now_ms) = 0;
};
}
