// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/app.hpp"
#include <cstdlib>
#include <iostream>

namespace {
void check(bool value, int line) {
    if (!value) {
        std::cerr << "App privacy allocator invariant failed at line " << line << '\n';
        std::exit(1);
    }
}
#define CHECK(value) check((value), __LINE__)
struct Memory {
    std::size_t live = 0, allocations = 0;
    static void* allocate(void* context, std::size_t bytes) {
        auto& memory = *static_cast<Memory*>(context);
        void* result = std::malloc(bytes ? bytes : 1);
        if (result) { ++memory.live; ++memory.allocations; }
        return result;
    }
    static void deallocate(void* context, void* pointer, std::size_t) noexcept {
        auto& memory = *static_cast<Memory*>(context);
        if (pointer) { --memory.live; std::free(pointer); }
    }
    wardrive::MemoryResource resource() { return {allocate, deallocate, this}; }
};
}
int main() {
    Memory application, source;
    {
        wardrive::WardriveApp app(8, application.resource());
        wardrive::PrivacyPolicy policy(source.resource());
        CHECK(policy.add_zone({43, -76, 100}));
        CHECK(policy.block("00:11:22:33:44:55"));
        const auto initial = application.allocations;
        app.set_privacy(policy);
        CHECK(application.allocations >= initial + 2);
        CHECK(application.live >= 3);
        CHECK(policy.remove_zone(0));
        CHECK(policy.unblock("00:11:22:33:44:55"));
        app.set_privacy(policy);
    }
    CHECK(application.live == 0 && source.live == 0);
    std::cout << "Editable app privacy uses its supplied owner allocator and releases all storage\n";
}
