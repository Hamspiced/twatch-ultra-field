// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstddef>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>

namespace wardrive {
struct MemoryResource {
    void* (*allocate)(void*, std::size_t) = nullptr;
    void (*deallocate)(void*, void*, std::size_t) noexcept = nullptr;
    void* context = nullptr;
};
template<class T> class Allocator {
public:
    using value_type = T;
    using propagate_on_container_copy_assignment = std::true_type;
    using propagate_on_container_move_assignment = std::true_type;
    using propagate_on_container_swap = std::true_type;
    MemoryResource resource;
    explicit Allocator(MemoryResource r = {}) : resource(r) {
        if (bool(r.allocate) != bool(r.deallocate))
            throw std::invalid_argument("incomplete memory resource");
    }
    template<class U> Allocator(const Allocator<U>& other) : resource(other.resource) {}
    T* allocate(std::size_t count) {
        if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) throw std::bad_alloc();
        const auto bytes = count * sizeof(T);
#ifdef ARDUINO
        if (!resource.allocate) throw std::bad_alloc();
#endif
        void* p = resource.allocate ? resource.allocate(resource.context, bytes) : ::operator new(bytes);
        if (!p) throw std::bad_alloc();
        return static_cast<T*>(p);
    }
    void deallocate(T* p, std::size_t count) noexcept {
        if (resource.deallocate) resource.deallocate(resource.context, p, count * sizeof(T));
        else ::operator delete(p);
    }
    template<class U> bool operator==(const Allocator<U>& b) const noexcept {
        return resource.allocate == b.resource.allocate &&
            resource.deallocate == b.resource.deallocate && resource.context == b.resource.context;
    }
    template<class U> bool operator!=(const Allocator<U>& b) const noexcept { return !(*this == b); }
};
}
