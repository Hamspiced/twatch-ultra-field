// SPDX-License-Identifier: GPL-3.0-only
#include "upload_flow/owned_export.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string_view>

namespace {
using field::upload_flow::OwnedExport;
std::size_t checks{0};
void check(bool value, const char* expression, int line) {
    ++checks;
    if (!value) { std::cerr << line << ": " << expression << '\n'; std::exit(1); }
}
#define CHECK(x) check((x), #x, __LINE__)
constexpr const char* first = "/sd/upload-0000000000000001-11111111.csv";
constexpr const char* second = "/sd/upload-ffffffffffffffff-ffffffff.csv";
struct Removal {
    unsigned calls{0}, retries{0};
    OwnedExport::Delete result{OwnedExport::Delete::removed};
    std::array<char, 64> last{};
    static OwnedExport::Delete remove(void* context, const char* path) {
        auto& self = *static_cast<Removal*>(context);
        ++self.calls;
        CHECK(std::strlen(path) == 40);
        CHECK(std::string_view(path).substr(0, 11) == "/sd/upload-");
        std::strcpy(self.last.data(), path);
        if (self.retries) { --self.retries; return OwnedExport::Delete::retry; }
        return self.result;
    }
};
void namespace_and_claim() {
    OwnedExport owner; Removal removal;
    for (const char* forbidden : {
        "/sd/session-0000000000000001.csv", "/sd/session-0000000000000001.jrn",
        "/sd/receipts-0000000000000001.bin", "/sd/upload-existing.csv",
        "/sd/upload-0000000000000001-11111111.csv/../original",
        "/sd/upload-0000000000000001-1111111z.csv", "/upload-0000000000000001-11111111.csv"})
        CHECK(!owner.claim(forbidden));
    // Failed/EEXIST creation never calls claim, so cleanup cannot select that file.
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::done);
    CHECK(removal.calls == 0 && !owner.owned());
    CHECK(owner.claim(first));
    CHECK(!owner.claim(second));
    CHECK(std::strcmp(owner.path(), first) == 0);
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::done);
    CHECK(std::strcmp(removal.last.data(), first) == 0 && !owner.owned());
}
void provider_lifetime_and_retry() {
    OwnedExport owner; Removal removal;
    CHECK(owner.claim(first));
    for (unsigned provider = 0; provider < 3; ++provider) {
        CHECK(owner.owned() && std::strcmp(owner.path(), first) == 0);
        CHECK(owner.cleanup(true, false, Removal::remove, &removal) == OwnedExport::Cleanup::pending);
        CHECK(removal.calls == 0); // No unlink while a transport reader is open.
    }
    removal.retries = 2;
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::pending);
    CHECK(owner.owned() && !owner.claim(second));
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::pending);
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::done);
    CHECK(!owner.owned() && !owner.blocked() && removal.calls == 3);
    CHECK(owner.claim(second)); // Next selected run can create only after cleanup.
    removal.result = OwnedExport::Delete::missing;
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::done);
    CHECK(!owner.owned());
}
void missing_card_and_persistent_error() {
    OwnedExport owner; Removal removal;
    CHECK(owner.claim(first));
    CHECK(owner.cleanup(false, true, Removal::remove, &removal) == OwnedExport::Cleanup::abandoned);
    CHECK(!owner.owned() && removal.calls == 0 && !owner.blocked());
    // A newly inserted card must never receive an unlink for the old path.
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::done);
    CHECK(removal.calls == 0);
    CHECK(owner.claim(second));
    removal.result = OwnedExport::Delete::retry;
    for (unsigned i = 1; i < OwnedExport::maximum_attempts; ++i) {
        CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::pending);
        CHECK(owner.owned() && !owner.blocked());
    }
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::abandoned);
    CHECK(!owner.owned() && owner.blocked() && removal.calls == OwnedExport::maximum_attempts);
    CHECK(!owner.claim(first)); // Persistent failure cannot create an unbounded new leak.
    CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::done);
    CHECK(removal.calls == OwnedExport::maximum_attempts);
}
void repeated_lifecycle_and_generated_names() {
    OwnedExport owner; Removal removal;
    for (unsigned i = 0; i < 10000; ++i) {
        char path[80];
        const int n = std::snprintf(path, sizeof(path), "/sd/upload-%016llx-%08x.csv",
                                   static_cast<unsigned long long>(i), i);
        CHECK(n == 40 && owner.claim(path));
        CHECK(owner.cleanup(true, true, Removal::remove, &removal) == OwnedExport::Cleanup::done);
        CHECK(!owner.owned());
    }
    CHECK(removal.calls == 10000);
    static_assert(sizeof(OwnedExport) <= 80);
}
}
int main() {
    namespace_and_claim(); provider_lifetime_and_retry(); missing_card_and_persistent_error();
    repeated_lifecycle_and_generated_names();
    std::cout << checks << " exact-owned-export checks passed\n";
}
