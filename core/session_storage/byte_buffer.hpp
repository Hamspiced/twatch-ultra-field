// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <stdexcept>
#include <utility>

namespace field::storage {
struct ByteAllocator {
    using Allocate = void* (*)(void* context, std::size_t bytes);
    using Deallocate = void (*)(void* context, void* pointer, std::size_t bytes) noexcept;
    Allocate allocate = nullptr;
    Deallocate deallocate = nullptr;
    void* context = nullptr;
};
// Task-context bulk bytes only. Hooks/context must outlive every allocated buffer.
// A custom null result throws: there is deliberately no default-heap fallback.
class ByteBuffer {
public:
    static constexpr std::size_t maximum_size = 1024 * 1024 + 12;
    explicit ByteBuffer(ByteAllocator allocator = {}) : allocator_(allocator) {
        if ((allocator.allocate == nullptr) != (allocator.deallocate == nullptr))
            throw std::invalid_argument("incomplete byte allocator");
    }
    ~ByteBuffer() { release(); }
    ByteBuffer(const ByteBuffer& other) : ByteBuffer(other.allocator_) {
        resize(other.size_);
        if (size_) std::memcpy(data_, other.data_, size_);
    }
    ByteBuffer& operator=(const ByteBuffer& other) {
        if (this != &other) { ByteBuffer copy(other); swap(copy); }
        return *this;
    }
    ByteBuffer(ByteBuffer&& other) noexcept : allocator_(other.allocator_),
        data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)),
        capacity_(std::exchange(other.capacity_, 0)) {}
    ByteBuffer& operator=(ByteBuffer&& other) noexcept {
        if (this != &other) {
            release(); allocator_ = other.allocator_;
            data_ = std::exchange(other.data_, nullptr);
            size_ = std::exchange(other.size_, 0);
            capacity_ = std::exchange(other.capacity_, 0);
        }
        return *this;
    }
    void resize(std::size_t size) {
        if (size > maximum_size) throw std::length_error("byte buffer exceeds bound");
        if (size <= capacity_) {
            if (size > size_) std::memset(data_ + size_, 0, size - size_);
            size_ = size; return;
        }
        void* raw = allocator_.allocate ? allocator_.allocate(allocator_.context, size) : ::operator new(size);
        if (!raw) throw std::bad_alloc();
        auto* next = static_cast<std::uint8_t*>(raw);
        std::memset(next, 0, size);
        if (size_) std::memcpy(next, data_, size_);
        release();
        data_ = next; size_ = capacity_ = size;
    }
    std::uint8_t* data() noexcept { return data_; }
    const std::uint8_t* data() const noexcept { return data_; }
    std::uint8_t* begin() noexcept { return data_; }
    const std::uint8_t* begin() const noexcept { return data_; }
    std::uint8_t* end() noexcept { return data_ ? data_ + size_ : nullptr; }
    const std::uint8_t* end() const noexcept { return data_ ? data_ + size_ : nullptr; }
    std::size_t size() const noexcept { return size_; }
    std::size_t capacity() const noexcept { return capacity_; }
    void swap(ByteBuffer& other) noexcept {
        std::swap(allocator_, other.allocator_); std::swap(data_, other.data_);
        std::swap(size_, other.size_); std::swap(capacity_, other.capacity_);
    }
private:
    void release() noexcept {
        if (data_) {
            if (allocator_.deallocate) allocator_.deallocate(allocator_.context, data_, capacity_);
            else ::operator delete(data_);
        }
        data_ = nullptr; size_ = capacity_ = 0;
    }
    ByteAllocator allocator_;
    std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0, capacity_ = 0;
};
}
