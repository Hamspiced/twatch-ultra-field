// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace field::services::json {
struct Value {
    std::string_view raw;
    Value member(std::string_view key) const;
    Value element(std::size_t index) const;
    std::size_t count() const;
    std::optional<std::uint64_t> unsigned_integer() const;
    std::optional<double> number() const;
    std::optional<bool> boolean() const;
    bool string(char* output, std::size_t capacity) const;
    bool object() const { return !raw.empty() && raw.front() == '{'; }
    bool array() const { return !raw.empty() && raw.front() == '['; }
    explicit operator bool() const { return !raw.empty(); }
};
// Rejects duplicate/escaped object keys, depth > 8, >4096 values and >32KiB.
// Values borrow the input buffer. No dynamic allocation or NUL assumptions.
Value parse(std::string_view);
}
