// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "session_storage/journal.hpp"
#include <array>
#include <cstdint>
#include <vector>

namespace field::sessions {
enum class FileKind { journal, csv };
enum class OpenResult { opened, exists, error };
// Calls except lock/unlock run only while this service holds the finite SPI lock.
// One Filesystem instance exclusively owns its mounted SD namespace/files.
class Filesystem {
public:
    virtual ~Filesystem() = default;
    virtual bool lock(std::uint32_t timeout_ms) = 0;
    virtual void unlock() = 0;
    virtual bool mount() = 0;
    virtual bool present() = 0;
    virtual OpenResult open_unique(const char* journal, const char* csv) = 0;
    virtual std::size_t write(FileKind, const std::uint8_t*, std::size_t) = 0;
    virtual bool seal() = 0;
    virtual void abort_close() = 0;
};
enum class JournalWriteVersion : unsigned { v1 = 1, v2 = 2 };
struct Config {
    std::size_t queued_records{16};
    std::size_t records_per_tick{2};
    std::size_t max_text_bytes{256};
    std::size_t max_payload_bytes{2048};
    std::uint32_t spi_timeout_ms{5};
    std::uint32_t max_lock_failures{20};
    std::uint32_t max_name_attempts{1024};
    storage::ByteAllocator byte_allocator{};
    JournalWriteVersion journal_version{JournalWriteVersion::v1};
};
enum class State { idle, opening, recording, draining, sealed, fault };
enum class RecordResult { accepted, inactive, full, invalid };
struct FrozenFile {
    std::array<char, 48> path{};
    std::uint64_t bytes{0};
    std::uint32_t crc32{0};
};
struct Snapshot {
    State state{State::idle};
    FrozenFile csv;
    std::array<char, 48> journal_path{};
    std::uint64_t accepted{0}, written{0}, dropped{0};
    std::size_t queued{0};
    bool sealed{false};
};
class SessionService {
public:
    // Single serialized owner; record/tick/request calls must not race.
    SessionService(Filesystem&, Config = {});
    SessionService(const SessionService&) = delete;
    SessionService& operator=(const SessionService&) = delete;
    // RAM-only, safe to invoke from serialized application actions.
    bool request_open(std::uint64_t initial_id);
    RecordResult record(const wardrive::Observation& already_filtered);
    bool request_close();
    void request_abort();
    // Worker/app-loop only, never from an LVGL callback. Driver I/O itself is not
    // guaranteed to meet a hard wall-clock bound merely by limiting record count.
    void tick();
    const Snapshot& snapshot() const noexcept { return snapshot_; }
    std::size_t allocated_bytes() const noexcept;
private:
    struct Queued {
        explicit Queued(storage::ByteAllocator allocator) : journal(allocator), csv(allocator) {}
        storage::ByteBuffer journal, csv;
        std::size_t journal_size{0}, csv_size{0};
    };
    Filesystem& fs_;
    Config config_;
    std::vector<Queued> queue_;
    storage::JournalWriter encoder_;
    Snapshot snapshot_;
    std::size_t head_{0}, count_{0};
    std::uint64_t candidate_{0};
    std::uint32_t attempts_{0}, lock_failures_{0}, csv_crc_{0xffffffffU};
    bool cleanup_{false}, mounted_{false};
    static bool encode_sink(void*, const std::uint8_t*, std::size_t);
    bool csv_encode(const wardrive::Observation&, Queued&);
    bool write_all(FileKind, const std::uint8_t*, std::size_t);
    void fault();
};
} // namespace field::sessions
