// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "session_storage/byte_buffer.hpp"
#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <new>
#include <type_traits>

namespace field::worker_memory {
// Slot data may live in external RAM. Atomics and index queues must stay internal.
// Tokens transfer sole ownership; reset/drain must return each outstanding token.
template<class T, std::size_t Capacity> class SlotPool {
    static_assert(Capacity > 0 && Capacity <= 65535);
    static_assert(std::is_trivially_copyable<T>::value);
    static_assert(alignof(T) <= alignof(std::max_align_t));
public:
    struct Token {
        std::uint32_t stamp = 0;
        std::uint16_t index = 0;
    };
    explicit SlotPool(storage::ByteAllocator allocator) : bytes_(allocator) {
        for (auto& state : states_) state.store(0);
    }
    SlotPool(const SlotPool&) = delete;
    SlotPool& operator=(const SlotPool&) = delete;
    bool begin() noexcept {
        if (data_) return true;
        try {
            bytes_.resize(sizeof(T) * Capacity);
            if (reinterpret_cast<std::uintptr_t>(bytes_.data()) % alignof(T)) return false;
            auto* next = reinterpret_cast<T*>(bytes_.data());
            for (std::size_t i = 0; i < Capacity; ++i) new (next + i) T{};
            data_ = next;
            return true;
        } catch (...) { return false; }
    }
    bool acquire(Token& token) noexcept {
        if (!data_) return false;
        for (std::size_t i = 0; i < Capacity; ++i) {
            auto stamp = states_[i].load();
            if ((stamp & 1u) || stamp >= std::numeric_limits<std::uint32_t>::max() - 1) continue;
            if (states_[i].compare_exchange_strong(stamp, stamp + 1)) {
                token = {stamp + 1, static_cast<std::uint16_t>(i)};
                return true;
            }
        }
        return false;
    }
    T* owned(Token token) noexcept {
        return token.index < Capacity && (token.stamp & 1u) &&
            states_[token.index].load() == token.stamp ? data_ + token.index : nullptr;
    }
    bool release(Token token) noexcept {
        if (!owned(token)) return false;
        auto expected = token.stamp;
        return states_[token.index].compare_exchange_strong(expected, token.stamp + 1);
    }
    std::size_t in_use() const noexcept {
        std::size_t result = 0;
        for (const auto& state : states_) result += state.load() & 1u;
        return result;
    }
    std::size_t allocated_bytes() const noexcept { return bytes_.capacity(); }
    static constexpr std::size_t capacity = Capacity;
private:
    storage::ByteBuffer bytes_;
    T* data_ = nullptr;
    std::array<std::atomic<std::uint32_t>, Capacity> states_{};
};
}
