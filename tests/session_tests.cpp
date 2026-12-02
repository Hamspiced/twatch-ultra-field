// SPDX-License-Identifier: GPL-3.0-only
#include "sd_sessions/session.hpp"
#include "sd_sessions/upload_queue.hpp"
#include "session_storage/csv_import.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <new>
#include <string>

namespace {
using namespace field;
using namespace sessions;
std::atomic<std::size_t> allocations{0};
std::size_t checks{0};
void check(bool value, const char* text, int line) {
    ++checks;
    if (!value) { std::cerr << line << ": " << text << '\n'; std::exit(1); }
}
#define CHECK(value) check((value), #value, __LINE__)
struct MemoryFs : Filesystem {
    std::array<std::uint8_t, 65536> journal{}, csv{};
    std::size_t journal_size{0}, csv_size{0}, writes{0}, opens{0}, io_calls{0};
    std::size_t partial_call{0}, collisions{0}, mounts{0};
    bool locked{false}, allow_lock{true}, inserted{true}, mounted{false};
    bool sync_ok{true}, open_error{false};
    unsigned aborts{0};
    bool lock(std::uint32_t ms) override {
        CHECK(ms > 0 && ms <= 100 && !locked);
        locked = allow_lock;
        return locked;
    }
    void unlock() override { CHECK(locked); locked = false; }
    void io() { CHECK(locked); ++io_calls; }
    bool mount() override { io(); ++mounts; mounted = inserted; return mounted; }
    bool present() override { io(); return mounted && inserted; }
    OpenResult open_unique(const char* j, const char* c) override {
        io(); ++opens;
        CHECK(std::strncmp(j, "/session-", 9) == 0);
        CHECK(std::strncmp(c, "/session-", 9) == 0);
        if (open_error) return OpenResult::error;
        if (collisions) { --collisions; return OpenResult::exists; }
        journal_size = csv_size = 0;
        return OpenResult::opened;
    }
    std::size_t write(FileKind kind, const std::uint8_t* data, std::size_t count) override {
        io(); ++writes;
        auto& buffer = kind == FileKind::journal ? journal : csv;
        auto& used = kind == FileKind::journal ? journal_size : csv_size;
        if (partial_call == writes) count /= 2;
        CHECK(count <= buffer.size() - used);
        std::memcpy(buffer.data() + used, data, count);
        used += count;
        return count;
    }
    bool seal() override { io(); mounted = false; return sync_ok && inserted; }
    void abort_close() override { io(); ++aborts; mounted = false; }
};
wardrive::Observation sample() {
    wardrive::Observation value;
    value.key = "AA:BB:CC:DD:EE:FF"; value.name = "a,\"b\r\nc"; value.auth = "[WPA2]";
    value.rssi = -44; value.channel = 6; value.frequency_mhz = 2437;
    value.utc_seconds = 0;
    value.location = wardrive::Location{43.1, -76.2, -3.2, 4.1, 100};
    return value;
}
bool count_observation(void* context, const wardrive::Observation& value) {
    CHECK(value.name == sample().name);
    ++*static_cast<std::size_t*>(context); return true;
}
bool verify_csv(void* context, const storage::CsvRow& row) {
    CHECK(row[storage::CsvField::ssid] == "a,\"b\r\nc");
    CHECK(row[storage::CsvField::first_seen] == "1970-01-01 00:00:00");
    CHECK(row[storage::CsvField::latitude] == "43.1");
    ++*static_cast<std::size_t*>(context); return true;
}
Snapshot complete_session() {
    MemoryFs fs;
    SessionService service(fs, {3, 1, 256, 2048, 5, 2, 5});
    CHECK(service.record(sample()) == RecordResult::inactive);
    CHECK(service.request_open(42));
    CHECK(fs.io_calls == 0);
    service.tick();
    CHECK(service.snapshot().state == State::recording);
    const auto calls = fs.io_calls;
    for (unsigned i = 0; i < 3; ++i) CHECK(service.record(sample()) == RecordResult::accepted);
    CHECK(service.record(sample()) == RecordResult::full);
    CHECK(fs.io_calls == calls && service.snapshot().queued == 3);
    CHECK(service.request_close());
    CHECK(fs.io_calls == calls && service.record(sample()) == RecordResult::inactive);
    service.tick();
    CHECK(service.snapshot().written == 1 && service.snapshot().queued == 2);
    service.tick(); service.tick();
    CHECK(service.snapshot().sealed && service.snapshot().state == State::sealed);
    CHECK(service.snapshot().dropped == 1 && service.snapshot().written == 3);
    CHECK(service.snapshot().csv.bytes == fs.csv_size);
    std::uint32_t crc = 0xffffffffU;
    for (std::size_t i = 0; i < fs.csv_size; ++i) {
        crc ^= fs.csv[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc & 1U) ? (crc >> 1) ^ 0xedb88320U : crc >> 1;
    }
    CHECK(service.snapshot().csv.crc32 == ~crc);
    std::size_t recovered = 0, imported = 0;
    storage::JournalReader reader({}, count_observation, &recovered);
    CHECK(reader.feed(fs.journal.data(), fs.journal_size) == storage::Result::ok);
    CHECK(reader.finish() == storage::Result::finished && recovered == 3);
    storage::CsvImporter csv({}, verify_csv, &imported);
    CHECK(csv.feed(fs.csv.data(), fs.csv_size) == storage::Result::ok);
    CHECK(csv.finish() == storage::Result::finished && imported == 3);
    const auto sealed = service.snapshot();
    CHECK(service.request_open(43));
    CHECK(sealed.csv.path != service.snapshot().csv.path);
    service.request_abort(); service.tick();
    return sealed;
}
void collisions_and_faults() {
    MemoryFs fs;
    fs.collisions = 2;
    SessionService service(fs, {3, 2, 256, 2048, 5, 2, 4});
    CHECK(service.request_open(10));
    service.tick(); CHECK(service.snapshot().state == State::opening && fs.opens == 1);
    service.tick(); CHECK(service.snapshot().state == State::opening && fs.opens == 2);
    service.tick(); CHECK(service.snapshot().state == State::recording && fs.mounts == 1);
    CHECK(std::strcmp(service.snapshot().csv.path.data(), "/session-000000000000000c.csv") == 0);
    CHECK(service.record(sample()) == RecordResult::accepted);
    CHECK(service.record(sample()) == RecordResult::accepted);
    fs.partial_call = fs.writes + 2; // Complete journal, partial CSV.
    service.tick();
    CHECK(service.snapshot().state == State::fault && !service.snapshot().sealed);
    CHECK(service.snapshot().dropped == 2 && service.snapshot().written == 0 && fs.aborts == 1);
    CHECK(service.record(sample()) == RecordResult::inactive);
    CHECK(service.request_open(20));
    fs.partial_call = 0; service.tick();
    CHECK(service.record(sample()) == RecordResult::accepted);
    fs.inserted = false; service.tick();
    CHECK(service.snapshot().state == State::fault && service.snapshot().dropped == 1);
    fs.inserted = true;
    CHECK(service.request_open(30)); service.tick();
    fs.sync_ok = false;
    CHECK(service.request_close()); service.tick();
    CHECK(service.snapshot().state == State::fault && !service.snapshot().sealed);
    CHECK(service.request_open(40)); service.tick();
    fs.allow_lock = false;
    CHECK(service.record(sample()) == RecordResult::accepted);
    service.tick(); CHECK(service.snapshot().state == State::recording);
    service.tick(); CHECK(service.snapshot().state == State::fault);
    CHECK(!service.request_open(50));
    fs.allow_lock = true; service.tick();
    CHECK(service.request_open(50));
    service.request_abort(); service.tick();
}
void edge_conditions() {
    MemoryFs fs;
    SessionService service(fs, {2, 1, 32, 128, 5, 2, 2});
    CHECK(service.request_open(0)); service.tick();
    auto invalid = sample(); invalid.name.assign(33, 'x');
    CHECK(service.record(invalid) == RecordResult::invalid);
    invalid = sample(); invalid.name = std::string("a\0b", 3);
    CHECK(service.record(invalid) == RecordResult::invalid);
    invalid = sample(); invalid.utc_seconds = std::numeric_limits<std::int64_t>::max();
    CHECK(service.record(invalid) == RecordResult::invalid);
    invalid = sample(); invalid.location->latitude = 91;
    CHECK(service.record(invalid) == RecordResult::invalid);
    CHECK(service.record(sample()) == RecordResult::accepted);
    CHECK(service.request_close()); service.tick();
    CHECK(service.snapshot().sealed);
    MemoryFs exhausted; exhausted.collisions = 100;
    SessionService names(exhausted, {2, 1, 32, 128, 5, 2, 2});
    CHECK(names.request_open(0)); names.tick(); names.tick();
    CHECK(names.snapshot().state == State::fault && exhausted.opens == 2);
    MemoryFs maxed; maxed.collisions = 1;
    SessionService overflow(maxed);
    CHECK(overflow.request_open(std::numeric_limits<std::uint64_t>::max()));
    overflow.tick(); CHECK(overflow.snapshot().state == State::fault);
}
struct FakeHttp : UploadTransport {
    unsigned begins{0}, polls{0}, cancels{0};
    UploadPoll response{UploadPoll::pending};
    bool start_ok{true};
    FrozenFile file;
    bool begin(const FrozenFile& value) override { ++begins; file = value; return start_ok; }
    UploadPoll poll() override { ++polls; return response; }
    void cancel() override { ++cancels; }
};
void upload_state_machine(Snapshot sealed) {
    FakeHttp http;
    UploadQueue queue(http, {2, 2, 10, 100});
    std::uint64_t first = 0, second = 0;
    Snapshot live = sealed; live.sealed = false;
    CHECK(!queue.enqueue(live, true, first));
    CHECK(!queue.enqueue(sealed, false, first));
    CHECK(queue.enqueue(sealed, true, first));
    CHECK(!queue.enqueue(sealed, true, second));
    queue.tick(0); CHECK(http.begins == 0 && !queue.enabled());
    queue.set_enabled(true); queue.tick(1);
    CHECK(http.begins == 1 && queue.job(first)->state == UploadState::active);
    const auto frozen = http.file;
    sealed.csv.bytes += 99; sealed.csv.path[10] = 'z';
    CHECK(queue.enqueue(sealed, true, second));
    CHECK(queue.job(first)->file.bytes == frozen.bytes);
    CHECK(!queue.enqueue(live, true, second));
    http.response = UploadPoll::retryable_error; queue.tick(2);
    CHECK(queue.job(first)->state == UploadState::retry_wait);
    queue.tick(3); CHECK(queue.job(second)->state == UploadState::active);
    http.response = UploadPoll::success; queue.tick(4);
    CHECK(queue.job(second)->state == UploadState::succeeded);
    CHECK(queue.job(first)->state == UploadState::retry_wait);
    queue.tick(11); CHECK(http.begins == 2);
    queue.tick(12); CHECK(queue.job(first)->attempts == 2);
    http.response = UploadPoll::retryable_error; queue.tick(13);
    CHECK(queue.job(first)->state == UploadState::failed);
    CHECK(queue.forget(first) && queue.job(first) == nullptr);
    CHECK(queue.forget(second));
    CHECK(queue.enqueue(sealed, true, first)); queue.tick(14);
    CHECK(queue.cancel(first) && http.cancels == 1);
    CHECK(queue.job(first)->state == UploadState::cancelled);
    CHECK(queue.forget(first));
    CHECK(queue.enqueue(sealed, true, first)); queue.tick(15);
    queue.tick(115); CHECK(http.cancels == 2 && queue.job(first)->state == UploadState::retry_wait);
    queue.tick(114); CHECK(queue.job(first)->state == UploadState::retry_wait);
    queue.tick(125); CHECK(queue.job(first)->state == UploadState::active);
    queue.set_enabled(false); CHECK(queue.job(first)->state == UploadState::cancelled);
    CHECK(queue.forget(first));
    http.start_ok = false;
    CHECK(queue.enqueue(sealed, true, first)); queue.set_enabled(true); queue.tick(126);
    CHECK(queue.job(first)->state == UploadState::retry_wait);
    queue.tick(136); CHECK(queue.job(first)->state == UploadState::failed);
}
void explicit_journal_versions() {
    MemoryFs legacy_fs;
    Config compatibility;
    compatibility.max_text_bytes = 32; compatibility.max_payload_bytes = 128;
    SessionService legacy(legacy_fs, compatibility);
    CHECK(legacy.request_open(1)); legacy.tick();
    auto rich = sample();
    rich.metadata.connectability = wardrive::Connectability::Yes;
    CHECK(legacy.record(rich) == RecordResult::invalid);
    CHECK(legacy.record(sample()) == RecordResult::accepted);
    CHECK(legacy.request_close()); legacy.tick();
    CHECK(legacy.snapshot().sealed && legacy_fs.journal[12] == 1);
    MemoryFs modern_fs;
    Config modern;
    modern.journal_version = JournalWriteVersion::v2;
    SessionService service(modern_fs, modern);
    CHECK(service.request_open(2)); service.tick();
    CHECK(service.record(rich) == RecordResult::accepted);
    CHECK(service.request_close()); service.tick();
    CHECK(service.snapshot().sealed && modern_fs.journal[12] == 2);
    bool retained = false;
    storage::JournalReader reader({}, [](void* c, const wardrive::Observation& o) {
        *static_cast<bool*>(c) = o.metadata.connectability == wardrive::Connectability::Yes;
        return true;
    }, &retained);
    CHECK(reader.feed(modern_fs.journal.data(), modern_fs.journal_size) == storage::Result::ok);
    CHECK(reader.finish() == storage::Result::finished && retained);
}
void memory_bound() {
    MemoryFs fs;
    SessionService service(fs, {2, 1, 256, 2048, 5, 2, 4});
    CHECK(service.request_open(0)); service.tick();
    auto value = sample();
    const auto bytes = service.allocated_bytes();
    const auto before = allocations.load();
    for (unsigned i = 0; i < 1000; ++i) {
        // Fake FS discards previous flushed bytes without allocating.
        fs.journal_size = 0;
        fs.csv_size = 0;
        CHECK(service.record(value) == RecordResult::accepted);
        service.tick();
    }
    CHECK(service.request_close()); service.tick();
    CHECK(service.snapshot().sealed && service.allocated_bytes() == bytes);
    CHECK(allocations.load() == before);
    std::cout << "configured session bytes=" << bytes << '\n';
}
}
void* operator new(std::size_t size) {
    if (void* p = std::malloc(size == 0 ? 1 : size)) { ++allocations; return p; }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete[](p); }
int main() {
    const auto sealed = complete_session();
    collisions_and_faults(); edge_conditions(); explicit_journal_versions(); upload_state_machine(sealed); memory_bound();
    std::cout << checks << " deterministic checks passed\n";
}
