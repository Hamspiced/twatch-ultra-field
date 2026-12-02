// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/models.hpp"
#include "wardrive/memory.hpp"
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {
struct Pool {
    std::size_t bytes = 0, peak = 0, allocations = 0, frees = 0;
    bool exhausted = false;
    static void* allocate(void* c, std::size_t n) {
        auto& self = *static_cast<Pool*>(c);
        if (self.exhausted) return nullptr;
        auto* p = std::malloc(n);
        if (p) { self.bytes += n; self.peak = std::max(self.peak, self.bytes); ++self.allocations; }
        return p;
    }
    static void free(void* c, void* p, std::size_t n) noexcept {
        auto& self = *static_cast<Pool*>(c);
        self.bytes -= n; ++self.frees; std::free(p);
    }
};
}
int main() {
    bool threw = false;
    try { wardrive::Allocator<wardrive::Contact> allocator; (void)allocator.allocate(64); }
    catch (const std::bad_alloc&) { threw = true; }
    assert(threw);
    Pool pool;
    wardrive::MemoryResource memory{Pool::allocate, Pool::free, &pool};
    {
        std::vector<wardrive::Contact, wardrive::Allocator<wardrive::Contact>> contacts{
            wardrive::Allocator<wardrive::Contact>(memory)};
        contacts.reserve(64); contacts.resize(64);
        assert(pool.allocations == 1 && pool.bytes == 64 * sizeof(wardrive::Contact));
        assert(pool.peak == pool.bytes);
    }
    assert(!pool.bytes && pool.frees == 1);
    pool.exhausted = true; threw = false;
    try { wardrive::Allocator<wardrive::Contact> allocator(memory); (void)allocator.allocate(64); }
    catch (const std::bad_alloc&) { threw = true; }
    assert(threw && pool.allocations == 1);
    std::cout << "Arduino contact allocation guards passed; 64-slot native bulk=" << pool.peak << '\n';
}
