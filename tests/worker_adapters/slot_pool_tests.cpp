// SPDX-License-Identifier: GPL-3.0-only
#include "worker_memory/slot_pool.hpp"
#include <cassert>
#include <cstdlib>
#include <thread>
#include <vector>

struct Payload { std::uint32_t a = 0; char bytes[512]{}; };
struct Alloc {
    bool fail = false;
    std::size_t allocations = 0, frees = 0;
    static void* allocate(void* c, std::size_t n) {
        auto& self = *static_cast<Alloc*>(c);
        if (self.fail) return nullptr;
        ++self.allocations; return std::malloc(n);
    }
    static void free(void* c, void* p, std::size_t) noexcept {
        ++static_cast<Alloc*>(c)->frees; std::free(p);
    }
    field::storage::ByteAllocator get() { return {allocate, free, this}; }
};
int main() {
    using Pool = field::worker_memory::SlotPool<Payload, 16>;
    Alloc allocator;
    {
        Pool pool(allocator.get());
        Pool::Token token;
        assert(!pool.acquire(token));
        allocator.fail = true; assert(!pool.begin());
        allocator.fail = false; assert(pool.begin()); assert(pool.begin());
        assert(pool.allocated_bytes() == 16 * sizeof(Payload));
        std::vector<Pool::Token> held;
        for (unsigned i = 0; i < 16; ++i) {
            assert(pool.acquire(token)); held.push_back(token); pool.owned(token)->a = i;
        }
        assert(!pool.acquire(token)); assert(pool.in_use() == 16);
        const auto stale = held[3];
        assert(pool.release(stale)); assert(!pool.release(stale));
        assert(pool.acquire(token)); assert(!pool.owned(stale)); assert(!pool.release(stale));
        assert(pool.release(token));
        for (unsigned i = 0; i < 16; ++i) if (i != 3) {
            assert(pool.owned(held[i])->a == i); assert(pool.release(held[i]));
        }
        assert(pool.in_use() == 0);
        std::vector<std::thread> threads;
        for (unsigned n = 0; n < 4; ++n) threads.emplace_back([&, n] {
            for (unsigned k = 0; k < 10000; ++k) {
                Pool::Token t;
                while (!pool.acquire(t)) std::this_thread::yield();
                auto* p = pool.owned(t); assert(p); p->a = n;
                assert(p->a == n); assert(pool.release(t));
            }
        });
        for (auto& thread : threads) thread.join();
        assert(pool.in_use() == 0);
    }
    assert(allocator.allocations == 1 && allocator.frees == 1);
}
