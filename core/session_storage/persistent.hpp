// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "journal.hpp"
#include "csv_import.hpp"
#include "wardrive/privacy.hpp"
#include <array>
#include <optional>

namespace field::storage {
enum class Stream : std::uint8_t { records, lifetime_index, run_index, checkpoint };
// All calls are worker-only under the adapter's SD/SPI ownership. Reads/writes
// must report exact byte counts; holes below size() must read as zeros.
class PersistentIo {
public:
    virtual ~PersistentIo() = default;
    virtual bool size(Stream, std::uint64_t&) = 0;
    virtual std::size_t read_at(Stream, std::uint64_t, std::uint8_t*, std::size_t) = 0;
    virtual std::size_t write_at(Stream, std::uint64_t, const std::uint8_t*, std::size_t) = 0;
    virtual bool truncate(Stream, std::uint64_t) = 0;
    virtual bool sync(Stream) = 0;
};
enum class PersistentResult {
    ok, pending, ready, finished, cancelled, stale_revision, io_error,
    corrupt, invalid, filtered, disk_table_full, needs_recovery, confirmation_required
};
struct PersistentConfig {
    std::uint32_t index_slots = 65536;
    Limits limits{};
    ByteAllocator allocator{};
};
struct Cursor {
    std::uint64_t store_revision = 0, privacy_revision = 0;
    std::uint32_t slot = 0;
    std::uint64_t record_offset = 0;
};
struct Query {
    std::uint64_t run_id = 0; // Zero selects lifetime; real run IDs are nonzero.
    int type = -1, channel = 0, minimum_rssi = -127;
    bool located_only = false;
    bool history = false; // Actual chronological journal rows, not latest contacts.
    std::array<char, 65> text{}; // ASCII case-insensitive key/name substring.
    Cursor cursor{};
};
struct PersistentRow {
    wardrive::Observation latest;
    std::uint64_t run_id = 0, sightings = 0, first_observed_ms = 0;
};
struct Page {
    static constexpr std::size_t capacity = 8;
    std::array<PersistentRow, capacity> rows;
    std::size_t count = 0;
    Cursor next{};
    bool finished = false;
};
struct TypeStatistics { std::uint64_t observations = 0, unique = 0; };
struct Statistics {
    std::uint64_t observations = 0, unique = 0;
    std::uint64_t runs = 0, best_run = 0;
    std::array<TypeStatistics, 3> per_type{};
    std::uint64_t store_revision = 0, privacy_revision = 0, run_id = 0;
};
struct DeleteToken {
    std::uint64_t run_id = 0, store_revision = 0, nonce = 0;
};
// Single serialized worker owner. No app/UI callback may call disk methods.
// Journal is authoritative; both indexes/checkpoint are disposable derived data.
// Parent allocates this object/Page in PSRAM, supplies PSRAM ByteAllocator,
// and copies bounded responses to a generation-tagged UI command channel.
class PersistentStore {
public:
    PersistentStore(PersistentIo&, PersistentConfig = {});
    PersistentResult begin_recovery();
    PersistentResult recovery_tick(std::size_t record_budget);
    PersistentResult append(std::uint64_t run_id, const wardrive::Observation&,
                            const wardrive::PrivacyPolicy&);
    PersistentResult begin_query(Query, const wardrive::PrivacyPolicy&);
    PersistentResult query_tick(Page&, const wardrive::PrivacyPolicy&, std::size_t slot_budget);
    PersistentResult begin_statistics(std::uint64_t run_id, const wardrive::PrivacyPolicy&);
    PersistentResult statistics_tick(Statistics&, const wardrive::PrivacyPolicy&, std::size_t slot_budget);
    void cancel() noexcept;
    DeleteToken prepare_delete(std::uint64_t run_id);
    PersistentResult confirm_delete(DeleteToken, bool explicitly_confirmed);
    std::uint64_t revision() const noexcept { return revision_; }
    bool ready() const noexcept { return ready_; }
    std::uint64_t valid_bytes() const noexcept { return valid_bytes_; }
    std::size_t allocated_bytes() const noexcept;
private:
    friend class RunJournalReader;
    struct IndexRow {
        std::array<char, 64> key{};
        std::uint8_t key_size = 0, type = 0;
        std::uint64_t run_id = 0, first = 0, latest = 0, sightings = 0;
        std::uint64_t first_ms = 0, latest_ms = 0;
    };
    PersistentIo& io_;
    PersistentConfig config_;
    ByteBuffer frame_;
    std::optional<JournalReader> decoder_;
    std::optional<JournalWriter> encoder_;
    wardrive::Observation decoded_;
    Query query_{};
    Statistics stats_{};
    std::uint64_t revision_ = 1, valid_bytes_ = 0, recovery_size_ = 0, nonce_ = 0;
    DeleteToken delete_{};
    bool ready_ = false, recovering_ = false, querying_ = false, statistics_ = false;
    bool decoded_valid_ = false;
    bool recovery_second_pass_ = false;
    bool partial_tail_ = false;
    std::size_t encoded_size_ = 0;
    unsigned statistics_phase_ = 0;
    std::uint64_t statistics_offset_ = 0;
    static bool decoded(void*, const wardrive::Observation&);
    static bool encoded(void*, const std::uint8_t*, std::size_t);
    PersistentResult read_record(std::uint64_t offset, std::uint64_t& run_id, std::size_t& bytes);
    PersistentResult update_index(Stream, std::uint64_t run_id, std::uint64_t offset);
    PersistentResult read_index(Stream, std::uint32_t slot, IndexRow&, bool& occupied);
    bool write_index(Stream, std::uint32_t slot, const IndexRow&);
    PersistentResult checkpoint();
    PersistentResult append_frame(std::uint64_t run_id, const std::uint8_t*, std::size_t);
    bool matches(const IndexRow&, const wardrive::PrivacyPolicy&) const;
    PersistentResult deleted_run(std::uint64_t run_id, bool&);
    PersistentResult add_deleted_run(std::uint64_t run_id);
    PersistentResult count_statistics_run(std::uint64_t run_id);
};
// Connect this reader to ExportIo::journal_read for imported/persistent runs.
// A zero-byte data result means scan budget exhausted, not EOF; use with the
// incremental Exporter, not JournalReader::pump. Append/delete invalidates it.
class RunJournalReader {
public:
    RunJournalReader(PersistentStore&, std::uint64_t run_id);
    ReadResult read(std::uint8_t*, std::size_t capacity, std::size_t record_budget = 8);
    void cancel() noexcept { cancelled_ = true; }
private:
    PersistentStore& store_;
    std::uint64_t run_id_, revision_, offset_ = 0;
    std::size_t frame_offset_ = 0;
    bool cancelled_ = false;
};
// Streaming journal import. Source read callback must remain immutable. Each
// tick reads <=256 bytes; valid-prefix recovery and privacy are explicit.
class JournalImport {
public:
    JournalImport(PersistentStore&, std::uint64_t run_id, const wardrive::PrivacyPolicy&,
                  ReadBytes, void*, ByteAllocator = {});
    PersistentResult tick(const wardrive::PrivacyPolicy&);
    void cancel() noexcept { cancelled_ = true; }
    std::uint64_t imported() const noexcept { return imported_; }
    std::uint64_t filtered() const noexcept { return filtered_; }
    std::uint64_t valid_source_bytes() const noexcept { return reader_.valid_bytes(); }
private:
    PersistentStore& store_;
    std::uint64_t run_id_, privacy_revision_, imported_ = 0, filtered_ = 0;
    const wardrive::PrivacyPolicy* current_;
    ReadBytes read_;
    void* context_;
    JournalReader reader_;
    bool cancelled_ = false, finished_ = false;
    PersistentResult result_ = PersistentResult::pending;
    static bool observation(void*, const wardrive::Observation&);
};
enum class CsvClock : std::uint8_t { Unknown, Utc, ExplicitOffset };
struct CsvImportOptions {
    std::uint64_t run_id = 0, ingest_monotonic_ms = 0;
    std::uint8_t source_id = 0;
    CsvClock clock = CsvClock::Unknown;
    int utc_offset_minutes = 0;
};
// Original CSV stays immutable. Timestamp interpretation is explicit.
class CsvObservationImport {
public:
    CsvObservationImport(PersistentStore&, CsvImportOptions, const wardrive::PrivacyPolicy&,
                         ReadBytes, void*, wardrive::MemoryResource = {});
    PersistentResult tick(const wardrive::PrivacyPolicy&);
    void cancel() noexcept { cancelled_ = true; }
    std::uint64_t imported() const noexcept { return imported_; }
    std::uint64_t filtered() const noexcept { return filtered_; }
    std::uint64_t invalid() const noexcept { return invalid_; }
private:
    PersistentStore& store_;
    CsvImportOptions options_;
    std::uint64_t privacy_revision_, imported_ = 0, filtered_ = 0, invalid_ = 0;
    const wardrive::PrivacyPolicy* current_;
    ReadBytes read_;
    void* context_;
    CsvImporter reader_;
    bool cancelled_ = false, finished_ = false;
    PersistentResult result_ = PersistentResult::pending;
    static bool row(void*, const CsvRow&);
};
}
