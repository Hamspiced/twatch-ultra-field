// SPDX-License-Identifier: GPL-3.0-only
#include "sd_sessions/session.hpp"
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <utility>

namespace {
using namespace field;
std::atomic<std::size_t> ordinary_allocations{0};
std::size_t checks = 0;
void check(bool value, const char* expression, int line) {
    ++checks;
    if (!value) { std::cerr << line << ": " << expression << '\n'; std::exit(1); }
}
#define CHECK(value) check((value), #value, __LINE__)
struct Tracker {
    struct Block { void* pointer{}; std::size_t bytes{}; };
    std::array<Block, 64> blocks{};
    std::size_t calls{}, frees{}, live{}, live_bytes{}, total_bytes{}, fail_at{};
    std::size_t journals{}, csvs{};
    static void* allocate(void* context, std::size_t size) {
        auto& self = *static_cast<Tracker*>(context);
        if (++self.calls == self.fail_at) return nullptr;
        void* pointer = std::malloc(size);
        CHECK(pointer != nullptr);
        for (auto& block : self.blocks) {
            if (block.pointer) continue;
            block = {pointer, size};
            ++self.live; self.live_bytes += size; self.total_bytes += size;
            self.journals += size == 2060; self.csvs += size == 3072;
            return pointer;
        }
        std::abort();
    }
    static void deallocate(void* context, void* pointer, std::size_t size) noexcept {
        auto& self = *static_cast<Tracker*>(context);
        for (auto& block : self.blocks) {
            if (block.pointer != pointer) continue;
            CHECK(block.bytes == size);
            --self.live; self.live_bytes -= size; ++self.frees;
            block = {}; std::free(pointer); return;
        }
        std::abort();
    }
    storage::ByteAllocator hooks() { return {allocate, deallocate, this}; }
};
struct MemoryFs : sessions::Filesystem {
    std::array<std::uint8_t, 65536> journal{}, csv{};
    std::size_t journal_size{}, csv_size{}, io_calls{};
    bool inserted{true};
    bool lock(std::uint32_t) override { ++io_calls; return true; }
    void unlock() override { ++io_calls; }
    bool mount() override { ++io_calls; return inserted; }
    bool present() override { ++io_calls; return inserted; }
    sessions::OpenResult open_unique(const char*, const char*) override {
        ++io_calls; journal_size = csv_size = 0; return sessions::OpenResult::opened;
    }
    std::size_t write(sessions::FileKind kind, const std::uint8_t* data, std::size_t size) override {
        ++io_calls;
        auto& target = kind == sessions::FileKind::journal ? journal : csv;
        auto& used = kind == sessions::FileKind::journal ? journal_size : csv_size;
        CHECK(size <= target.size() - used);
        std::memcpy(target.data() + used, data, size); used += size; return size;
    }
    bool seal() override { ++io_calls; return true; }
    void abort_close() override { ++io_calls; }
};
wardrive::Observation observation() {
    wardrive::Observation value;
    value.key = "AA:BB:CC:DD:EE:FF"; value.name = "a,\"b\r\nc"; value.auth = "[WPA2]";
    value.rssi = -44; value.channel = 6; value.frequency_mhz = 2437;
    value.utc_seconds = 0;
    value.location = wardrive::Location{43.1, -76.2, -3.2, 4.1, 100};
    return value;
}
sessions::Config worker_config(Tracker* tracker = nullptr) {
    sessions::Config config;
    config.queued_records = 8;
    if (tracker) config.byte_allocator = tracker->hooks();
    return config;
}
void routing_and_hotpath() {
    Tracker tracker;
    MemoryFs custom_fs, default_fs;
    const auto value = observation();
    {
        sessions::SessionService custom(custom_fs, worker_config(&tracker));
        sessions::SessionService defaults(default_fs, worker_config());
        CHECK(tracker.calls == 17 && tracker.live == 17 && tracker.total_bytes == 43116);
        CHECK(tracker.live_bytes == 43116 && tracker.journals == 9 && tracker.csvs == 8);
        CHECK(custom.request_open(42) && defaults.request_open(42));
        custom.tick(); defaults.tick();
        const auto before = ordinary_allocations.load();
        for (unsigned pass = 0; pass < 100; ++pass) {
            custom_fs.journal_size = custom_fs.csv_size = 0;
            default_fs.journal_size = default_fs.csv_size = 0;
            for (unsigned index = 0; index < 8; ++index) {
                CHECK(custom.record(value) == sessions::RecordResult::accepted);
                CHECK(defaults.record(value) == sessions::RecordResult::accepted);
            }
            CHECK(custom.record(value) == sessions::RecordResult::full);
            CHECK(defaults.record(value) == sessions::RecordResult::full);
            for (unsigned tick = 0; tick < 4; ++tick) { custom.tick(); defaults.tick(); }
            CHECK(custom_fs.journal_size == default_fs.journal_size);
            CHECK(custom_fs.csv_size == default_fs.csv_size);
            CHECK(std::memcmp(custom_fs.journal.data(), default_fs.journal.data(), custom_fs.journal_size) == 0);
            CHECK(std::memcmp(custom_fs.csv.data(), default_fs.csv.data(), custom_fs.csv_size) == 0);
        }
        CHECK(custom.request_close() && defaults.request_close());
        custom.tick(); defaults.tick();
        CHECK(custom.snapshot().sealed && defaults.snapshot().sealed);
        CHECK(custom.snapshot().csv.crc32 == defaults.snapshot().csv.crc32);
        CHECK(ordinary_allocations.load() == before);
        CHECK(tracker.calls == 17 && tracker.frees == 0 && tracker.live_bytes == 43116);
        CHECK(custom.request_open(43)); custom.tick();
        CHECK(custom.record(value) == sessions::RecordResult::accepted);
        custom.request_abort(); custom.tick();
        CHECK(custom.snapshot().state == sessions::State::fault);
        CHECK(custom.request_open(44)); custom.tick();
        custom_fs.inserted = false; custom.tick();
        CHECK(custom.snapshot().state == sessions::State::fault && tracker.calls == 17);
    }
    CHECK(tracker.live == 0 && tracker.live_bytes == 0 && tracker.frees == 17);
}
void allocation_failures() {
    for (std::size_t fail = 1; fail <= 17; ++fail) {
        Tracker tracker; tracker.fail_at = fail;
        MemoryFs fs;
        bool failed = false;
        try { sessions::SessionService service(fs, worker_config(&tracker)); }
        catch (const std::bad_alloc&) { failed = true; }
        CHECK(failed && tracker.calls == fail && tracker.frees == fail - 1);
        CHECK(tracker.live == 0 && tracker.live_bytes == 0 && fs.io_calls == 0);
    }
}
void buffer_value_semantics_and_bounds() {
    Tracker a, b;
    {
        storage::ByteBuffer first(a.hooks());
        first.resize(32);
        for (std::size_t i = 0; i < first.size(); ++i) CHECK(first.data()[i] == 0);
        first.data()[0] = 99;
        storage::ByteBuffer copy(first);
        CHECK(copy.data() != first.data() && copy.data()[0] == 99);
        storage::ByteBuffer moved(std::move(copy));
        CHECK(copy.size() == 0 && copy.data() == nullptr && moved.data()[0] == 99);
        storage::ByteBuffer other(b.hooks()); other.resize(16);
        other = moved;
        CHECK(b.live == 0 && other.data()[0] == 99);
        storage::ByteBuffer destination(b.hooks()); destination.resize(8);
        destination = std::move(other);
        CHECK(b.live == 0 && other.data() == nullptr && destination.data()[0] == 99);
        first.resize(8); first.resize(32);
        CHECK(first.data()[0] == 99 && first.data()[31] == 0);
        const auto calls = a.calls;
        bool failed = false;
        try { first.resize(storage::ByteBuffer::maximum_size + 1); }
        catch (const std::length_error&) { failed = true; }
        CHECK(failed && a.calls == calls && first.data()[0] == 99);
        a.fail_at = a.calls + 1; failed = false;
        try { first.resize(64); } catch (const std::bad_alloc&) { failed = true; }
        CHECK(failed && first.size() == 32 && first.data()[0] == 99);
        a.fail_at = a.calls + 1; failed = false;
        try { destination = first; } catch (const std::bad_alloc&) { failed = true; }
        CHECK(failed && destination.size() == 32 && destination.data()[0] == 99);
    }
    CHECK(a.live == 0 && b.live == 0 && a.live_bytes == 0 && b.live_bytes == 0);
    for (unsigned half = 0; half < 2; ++half) {
        storage::ByteAllocator hooks = a.hooks();
        if (half) hooks.allocate = nullptr; else hooks.deallocate = nullptr;
        bool failed = false;
        try { storage::ByteBuffer invalid(hooks); }
        catch (const std::invalid_argument&) { failed = true; }
        CHECK(failed);
    }
    storage::ByteBuffer largest;
    largest.resize(storage::ByteBuffer::maximum_size);
    CHECK(largest.size() == storage::ByteBuffer::maximum_size && largest.data()[largest.size() - 1] == 0);
}
}
void* operator new(std::size_t size) {
    if (void* pointer = std::malloc(size ? size : 1)) { ++ordinary_allocations; return pointer; }
    throw std::bad_alloc();
}
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { ::operator delete(pointer); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* pointer) noexcept { ::operator delete(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { ::operator delete[](pointer); }
int main() {
    routing_and_hotpath(); allocation_failures(); buffer_value_semantics_and_bounds();
    std::cout << checks << " allocator checks passed; 17 blocks/43116 bytes, all 17 failure points clean\n";
}
