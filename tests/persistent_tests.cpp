// SPDX-License-Identifier: GPL-3.0-only
#include "session_storage/persistent.hpp"
#include "session_storage/file_actions.hpp"
#include "wardrive/store.hpp"
#include "upload_flow/exporter.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>

using namespace field::storage;
namespace {
struct FakeFs : PersistentIo {
    std::array<std::vector<std::uint8_t>, 4> files;
    std::size_t remaining = SIZE_MAX;
    bool fail_sync = false, fail_read = false, fail_truncate = false;
    std::vector<std::uint8_t>& file(Stream s) { return files[static_cast<unsigned>(s)]; }
    bool size(Stream s, std::uint64_t& out) override { out = file(s).size(); return true; }
    std::size_t read_at(Stream s, std::uint64_t at, std::uint8_t* out, std::size_t count) override {
        auto& f = file(s);
        if (fail_read || at > f.size()) return 0;
        count = std::min(count, f.size() - static_cast<std::size_t>(at));
        if (count) std::memcpy(out, f.data() + at, count);
        return count;
    }
    std::size_t write_at(Stream s, std::uint64_t at, const std::uint8_t* bytes, std::size_t count) override {
        count = std::min(count, remaining); remaining -= count;
        auto& f = file(s);
        if (at + count > f.size()) f.resize(at + count);
        if (count) std::memcpy(f.data() + at, bytes, count);
        return count;
    }
    bool truncate(Stream s, std::uint64_t n) override {
        if (fail_truncate) return false;
        file(s).resize(n); return true;
    }
    bool sync(Stream) override { return !fail_sync; }
};
wardrive::Observation observation(unsigned n, wardrive::SignalType type = wardrive::SignalType::Wifi) {
    wardrive::Observation o; o.type = type;
    char key[18];
    std::snprintf(key, sizeof(key), "00:ab:%02x:%02x:%02x:%02x", (n >> 24) & 255,
        (n >> 16) & 255, (n >> 8) & 255, n & 255);
    o.key = key; o.name = "network"; o.observed_ms = 1000 + n; o.rssi = -50;
    o.channel = 6; o.utc_seconds = 1700000000;
    o.location = wardrive::Location{43.0, -76.0, {}, 3.0, o.observed_ms};
    return o;
}
void recover(PersistentStore& store) {
    assert(store.begin_recovery() == PersistentResult::pending);
    PersistentResult result;
    unsigned ticks = 0;
    do { result = store.recovery_tick(31); assert(++ticks < 100000); }
    while (result == PersistentResult::pending);
    assert(result == PersistentResult::ready && store.ready());
}
Statistics stats(PersistentStore& store, const wardrive::PrivacyPolicy& privacy, std::uint64_t run = 0) {
    assert(store.begin_statistics(run, privacy) == PersistentResult::pending);
    Statistics s;
    PersistentResult result;
    do { result = store.statistics_tick(s, privacy, 127); } while (result == PersistentResult::pending);
    assert(result == PersistentResult::ready); return s;
}
void metadata_and_privacy() {
    static_assert(sizeof(wardrive::ObservationMetadata) <= 256);
    wardrive::PrivacyPolicy policy;
    const auto initial = policy.revision();
    assert(!policy.block("") && policy.revision() == initial);
    assert(policy.block("AA:BB") && policy.revision() == initial + 1);
    assert(policy.block("aa:bb") && policy.revision() == initial + 1);
    wardrive::PrivacySnapshot snapshot(policy);
    assert(policy.unblock("AA:BB") && !snapshot.current(policy));
    const auto revision = policy.revision();
    assert(policy.add_zone({1, 2, 3}) && policy.revision() == revision + 1);
    assert(policy.set_zone(0, {1, 2, 3}) && policy.revision() == revision + 1);
    assert(policy.set_zone(0, {2, 2, 3}) && policy.revision() == revision + 2);
    assert(policy.remove_zone(0) && policy.revision() == revision + 3);
    policy = {};
    assert(policy.revision() == revision + 3); // Already empty.
    auto o = observation(1, wardrive::SignalType::Ble);
    auto& m = o.metadata;
    m.service_uuid_count = 4; m.manufacturer_size = 64; m.service_size = 64;
    m.flags = wardrive::SourceKindKnown | wardrive::UuidsTruncated |
        wardrive::ManufacturerTruncated | wardrive::ServiceTruncated | wardrive::ServiceDataUuidKnown;
    m.source_kind = wardrive::SourceKind::InternalBle;
    m.connectability = wardrive::Connectability::Yes;
    m.address_kind = wardrive::AddressKind::RandomResolvable;
    for (unsigned i = 0; i < 64; ++i) { m.manufacturer_data[i] = i; m.service_data[i] = 63 - i; }
    for (unsigned i = 0; i < 16; ++i) m.service_uuids[3][i] = m.service_data_uuid[i] = i;
    std::vector<std::uint8_t> bytes;
    const auto sink = [](void* c, const std::uint8_t* p, std::size_t n) {
        auto& b = *static_cast<std::vector<std::uint8_t>*>(c); b.insert(b.end(), p, p + n); return true;
    };
    JournalWriter v1({256, 2048, 1}, sink, &bytes);
    assert(v1.append(o) == Result::invalid_schema && bytes.empty());
    JournalWriter v2({}, sink, &bytes);
    assert(v2.append(o) == Result::ok);
    wardrive::Observation decoded;
    const auto collect = [](void* c, const wardrive::Observation& input) {
        *static_cast<wardrive::Observation*>(c) = input; return true;
    };
    JournalReader reader({}, collect, &decoded);
    assert(reader.feed(bytes.data(), bytes.size()) == Result::ok && reader.finish() == Result::finished);
    assert(decoded.metadata.service_uuids == m.service_uuids);
    assert(decoded.metadata.manufacturer_data == m.manufacturer_data);
    assert(decoded.metadata.service_data == m.service_data && decoded.metadata.service_data_uuid == m.service_data_uuid);
    assert(decoded.metadata.connectability == m.connectability && decoded.metadata.flags == m.flags);
    // Unknown legacy frame following a rich frame must not inherit evidence.
    o.metadata = {}; bytes.clear();
    assert(v1.append(o) == Result::ok);
    reader.reset();
    assert(reader.feed(bytes.data(), bytes.size()) == Result::ok && reader.finish() == Result::finished);
    assert(!wardrive::has_metadata(decoded.metadata));
    for (std::size_t cut = 1; cut < bytes.size(); ++cut) {
        reader.reset();
        assert(reader.feed(bytes.data(), cut) == Result::ok && reader.finish() == Result::truncated_tail);
    }
}
void large_sessions() {
    FakeFs fs; wardrive::PrivacyPolicy privacy;
    PersistentStore store(fs, {32768, {}, {}});
    recover(store);
    const auto memory = store.allocated_bytes();
    constexpr unsigned total = 10000;
    for (unsigned n = 0; n < total; ++n) {
        auto o = observation(n, n % 2 ? wardrive::SignalType::Ble : wardrive::SignalType::Wifi);
        assert(store.append(n < total / 2 ? 1 : 2, o, privacy) == PersistentResult::ok);
    }
    assert(store.allocated_bytes() == memory);
    for (unsigned n = 0; n < 100; ++n) {
        auto o = observation(n, n % 2 ? wardrive::SignalType::Ble : wardrive::SignalType::Wifi);
        o.observed_ms += total; o.location->captured_ms = o.observed_ms;
        o.rssi = -40 - static_cast<int>(n % 20);
        assert(store.append(2, o, privacy) == PersistentResult::ok);
    }
    const auto all = stats(store, privacy);
    assert(all.unique == total && all.observations == total + 100);
    assert(all.runs == 2 && all.best_run == total / 2 + 100);
    assert(all.per_type[0].unique == total / 2 && all.per_type[1].observations == total / 2 + 50);
    assert(stats(store, privacy, 1).unique == total / 2);
    assert(stats(store, privacy, 2).unique == total / 2 + 100);
    Query q; Page page;
    assert(store.begin_query(q, privacy) == PersistentResult::pending);
    unsigned seen = 0;
    for (;;) {
        auto result = store.query_tick(page, privacy, 17);
        assert(page.count <= 8);
        for (std::size_t i = 0; i < page.count; ++i) assert(page.rows[i].latest.channel == 6);
        seen += page.count;
        if (page.finished) break;
        assert(result == PersistentResult::pending || result == PersistentResult::ready);
    }
    assert(seen == total);
    q = {}; q.history = true;
    assert(store.begin_query(q, privacy) == PersistentResult::pending);
    seen = 0;
    for (;;) {
        const auto result = store.query_tick(page, privacy, 3);
        assert(page.count <= 3); // A history record budget is real, not page-sized.
        for (std::size_t i = 0; i < page.count; ++i) {
            const auto expected = seen < total ? seen : seen - total;
            assert(page.rows[i].latest.key == observation(expected).key);
            assert(page.rows[i].latest.observed_ms == 1000 + expected + (seen >= total ? total : 0));
            assert(page.rows[i].latest.rssi == (seen < total ? -50 : -40 - static_cast<int>(expected % 20)));
            assert(page.rows[i].sightings == 1);
            ++seen;
        }
        if (page.finished) break;
        assert(result == PersistentResult::ready || result == PersistentResult::pending);
        if (seen > 100 && seen < 104) {
            q.cursor = page.next;
            assert(store.begin_query(q, privacy) == PersistentResult::pending);
        }
    }
    assert(seen == total + 100);
    q = {}; q.history = true; q.run_id = 2;
    assert(store.begin_query(q, privacy) == PersistentResult::pending);
    seen = 0;
    while (true) {
        store.query_tick(page, privacy, 31);
        for (std::size_t i = 0; i < page.count; ++i) assert(page.rows[i].run_id == 2);
        seen += page.count;
        if (page.finished) break;
    }
    assert(seen == total / 2 + 100);
    q = {}; std::strcpy(q.text.data(), "NETWORK"); q.type = 1;
    assert(store.begin_query(q, privacy) == PersistentResult::pending);
    assert(store.query_tick(page, privacy, 32768) == PersistentResult::ready && page.count == 8);
    const auto cursor = page.next;
    assert(privacy.block(page.rows[0].latest.key));
    assert(store.query_tick(page, privacy, 1) == PersistentResult::stale_revision);
    q.cursor = cursor;
    assert(store.begin_query(q, privacy) == PersistentResult::stale_revision);
    Query history; history.history = true;
    assert(store.begin_query(history, privacy) == PersistentResult::pending);
    assert(store.query_tick(page, privacy, 1) == PersistentResult::ready && page.count == 1);
    assert(privacy.block("00:00:00:00:00:fe"));
    assert(store.query_tick(page, privacy, 1) == PersistentResult::stale_revision);
    recover(store);
    assert(stats(store, privacy).unique == total - 1);
    std::cout << "persistent fixed memory=" << memory << " metadata=" << sizeof(wardrive::ObservationMetadata)
        << " observation=" << sizeof(wardrive::Observation) << " contact=" << sizeof(wardrive::Contact)
        << " page=" << sizeof(Page) << " records=" << total + 100 << '\n';
}
struct Input {
    std::vector<std::uint8_t> bytes;
    std::size_t at = 0;
    static ReadResult read(void* context, std::uint8_t* out, std::size_t bound) {
        auto& self = *static_cast<Input*>(context);
        const auto count = std::min({bound, self.bytes.size() - self.at, std::size_t{7}});
        if (count) std::memcpy(out, self.bytes.data() + self.at, count);
        self.at += count;
        return {count, self.at == self.bytes.size() ? ReadState::eof : ReadState::data};
    }
};
void imports_and_files() {
    FakeFs fs; wardrive::PrivacyPolicy privacy; PersistentStore store(fs, {64, {}, {}});
    recover(store);
    Input source;
    const auto sink = [](void* c, const std::uint8_t* p, std::size_t n) {
        auto& b = static_cast<Input*>(c)->bytes; b.insert(b.end(), p, p + n); return true;
    };
    JournalWriter old({256, 2048, 1}, sink, &source), current({}, sink, &source);
    assert(old.append(observation(1)) == Result::ok);
    auto o = observation(2, wardrive::SignalType::Ble);
    o.metadata.service_uuid_count = 1; o.metadata.service_uuids[0][15] = 42;
    assert(current.append(o) == Result::ok);
    auto opted = observation(3); opted.name = "private_nomap";
    assert(current.append(opted) == Result::ok);
    const auto original = source.bytes;
    JournalImport importer(store, 1, privacy, Input::read, &source);
    PersistentResult result;
    do { result = importer.tick(privacy); } while (result == PersistentResult::pending);
    assert(result == PersistentResult::finished && importer.imported() == 2 && importer.filtered() == 1);
    assert(source.bytes == original && importer.valid_source_bytes() == original.size());
    struct PersistentExport : field::upload_flow::ExportIo {
        PersistentStore& store;
        std::optional<RunJournalReader> reader;
        std::string csv;
        explicit PersistentExport(PersistentStore& s) : store(s) {}
        bool begin_export(std::uint64_t run, field::sessions::FrozenFile& file) override {
            reader.emplace(store, run); csv.clear();
            std::strcpy(file.path.data(), "/upload-0000000000000001.csv"); return true;
        }
        field::upload::Read journal_read(std::uint8_t* out, std::size_t bound) override {
            const auto r = reader->read(out, bound, 1);
            return {r.bytes, r.state == ReadState::error ? field::upload::IoState::error :
                r.state == ReadState::eof ? field::upload::IoState::eof : field::upload::IoState::data};
        }
        bool csv_write(const std::uint8_t* p, std::size_t n) override {
            csv.append(reinterpret_cast<const char*>(p), n); return true;
        }
        bool finish_export() override { return true; }
        void abort_export() override { csv.clear(); reader.reset(); }
    } export_io(store);
    field::upload_flow::Exporter exporter(export_io, privacy);
    field::upload_flow::Run exported;
    assert(exporter.begin(1));
    field::upload_flow::Step step;
    do { step = exporter.tick(exported); } while (step == field::upload_flow::Step::pending);
    assert(step == field::upload_flow::Step::ready && exported.eligible_rows == 2);
    assert(exported.privacy_checked && exported.privacy_revision == privacy.revision());
    assert(export_io.csv.find(",WIFI\n") != std::string::npos && export_io.csv.find(",BLE\n") != std::string::npos);
    assert(export_io.csv.find("private_nomap") == std::string::npos);
    Query query; query.type = 1;
    assert(store.begin_query(query, privacy) == PersistentResult::pending);
    Page page;
    assert(store.query_tick(page, privacy, 64) == PersistentResult::ready && page.count == 1);
    assert(page.rows[0].latest.metadata.service_uuids[0][15] == 42);
    assert(page.rows[0].latest.metadata.flags & wardrive::Imported);
    Input truncated{source.bytes};
    truncated.bytes.pop_back();
    JournalImport partial(store, 2, privacy, Input::read, &truncated);
    do { result = partial.tick(privacy); } while (result == PersistentResult::pending);
    assert(result == PersistentResult::corrupt && partial.imported() == 2);
    Input interrupted{source.bytes};
    JournalImport stale(store, 3, privacy, Input::read, &interrupted);
    assert(stale.tick(privacy) == PersistentResult::pending);
    assert(privacy.block("00:00:00:00:00:99"));
    assert(stale.tick(privacy) == PersistentResult::stale_revision);
    assert(interrupted.at == 7);
    const std::string csv =
        "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\r\n"
        "00:11:22:33:44:01,one,[WPA2],2026-11-21 06:07:08,6,2437,-42,43.1,-76.2,5,3,,,WIFI\r\n"
        "00:11:22:33:44:02,no_nomap,,2026-11-21 06:07:08,,, -42,,,,,,,BLE\r\n"
        "00:11:22:33:44:03,invalid,,2026-02-30 06:07:08,6,2437,-42,,,,,,,WIFI\r\n";
    Input csv_source{{csv.begin(), csv.end()}};
    CsvObservationImport csv_import(store, {4, 9000, 9, CsvClock::Utc, 0}, privacy, Input::read, &csv_source);
    do { result = csv_import.tick(privacy); } while (result == PersistentResult::pending);
    assert(result == PersistentResult::finished && csv_import.imported() == 1 && csv_import.invalid() == 2);
    query = {}; query.run_id = 4;
    assert(store.begin_query(query, privacy) == PersistentResult::pending);
    assert(store.query_tick(page, privacy, 64) == PersistentResult::ready && page.count == 1);
    assert(page.rows[0].latest.source_id == 9 && page.rows[0].latest.utc_seconds == 1795241228);
    assert(page.rows[0].latest.observed_ms == 9000 && page.rows[0].latest.metadata.service_uuid_count == 0);
    csv_source.at = 0;
    CsvObservationImport unknown(store, {5, 9100, 9, CsvClock::Unknown, 0}, privacy, Input::read, &csv_source);
    do { result = unknown.tick(privacy); } while (result == PersistentResult::pending);
    assert(result == PersistentResult::finished && unknown.imported() == 2);
    query = {}; query.run_id = 5;
    assert(store.begin_query(query, privacy) == PersistentResult::pending);
    assert(store.query_tick(page, privacy, 64) == PersistentResult::ready && page.count == 2);
    for (std::size_t n = 0; n < page.count; ++n) assert(!page.rows[n].latest.utc_seconds);
    struct Files : FileIo {
        FileEntry entry{{1, ManagedFileKind::journal}, 123, 1, 456, true};
        bool removed = false;
        bool catalogue(std::uint64_t, FilePage& page) override {
            page.entries[0] = entry; page.count = removed ? 0 : 1; page.finished = true; return true;
        }
        bool inspect(FileId id, FileEntry& out) override {
            if (removed || id.run_id != entry.id.run_id || id.kind != entry.id.kind) return false;
            out = entry; return true;
        }
        bool remove(FileId id) override { assert(id.run_id == entry.id.run_id); removed = true; return true; }
    } files;
    FileActions actions(files, store);
    FilePage listing; assert(actions.list(0, listing) == PersistentResult::ready && listing.count == 1);
    FileDeleteConfirmation token;
    assert(actions.prepare_delete(files.entry.id, token) == PersistentResult::ready);
    assert(actions.confirm_delete(token, false) == PersistentResult::confirmation_required && !files.removed);
    ++files.entry.media_generation;
    assert(actions.confirm_delete(token, true) == PersistentResult::stale_revision && !files.removed);
    assert(actions.prepare_delete(files.entry.id, token) == PersistentResult::ready);
    assert(actions.confirm_delete(token, true) == PersistentResult::pending);
    do { result = actions.tick(7); } while (result == PersistentResult::pending);
    assert(result == PersistentResult::finished && files.removed && stats(store, privacy, 1).unique == 0);
    assert(source.bytes == original); // Immutable source fixture remains untouched.
}
void failures_and_delete() {
    wardrive::PrivacyPolicy privacy;
    FakeFs baseline; PersistentStore original(baseline, {64, {}, {}});
    recover(original);
    assert(original.append(1, observation(1), privacy) == PersistentResult::ok);
    const auto first_bytes = original.valid_bytes();
    // Every partial write point in canonical frame plus either index update and
    // checkpoint is recoverable from durable valid-prefix canonical records.
    for (unsigned cut = 0; cut < 500; ++cut) {
        FakeFs fs = baseline; PersistentStore store(fs, {64, {}, {}});
        recover(store); fs.remaining = cut;
        const auto result = store.append(2, observation(2), privacy);
        assert(result == PersistentResult::ok || result == PersistentResult::io_error);
        fs.remaining = SIZE_MAX;
        recover(store);
        const auto s = stats(store, privacy);
        assert(s.unique == (cut >= first_bytes ? 2u : 1u));
    }
    FakeFs fs = baseline; PersistentStore store(fs, {64, {}, {}}); recover(store);
    auto token = store.prepare_delete(1);
    assert(store.confirm_delete(token, false) == PersistentResult::confirmation_required);
    assert(store.append(2, observation(2), privacy) == PersistentResult::ok);
    assert(store.confirm_delete(token, true) == PersistentResult::stale_revision);
    token = store.prepare_delete(1);
    assert(store.confirm_delete(token, true) == PersistentResult::pending);
    PersistentResult result;
    do { result = store.recovery_tick(1); } while (result == PersistentResult::pending);
    assert(result == PersistentResult::ready && stats(store, privacy).unique == 1);
    assert(store.append(1, observation(3), privacy) == PersistentResult::invalid);
    recover(store); assert(stats(store, privacy, 1).unique == 0);
    Query history; history.history = true; history.run_id = 1;
    assert(store.begin_query(history, privacy) == PersistentResult::pending);
    Page deleted_page;
    assert(store.query_tick(deleted_page, privacy, 64) == PersistentResult::finished && deleted_page.count == 0);
    fs.fail_sync = true;
    assert(store.append(2, observation(4), privacy) == PersistentResult::io_error && !store.ready());
    fs.fail_sync = false; recover(store); assert(stats(store, privacy).unique == 2);
    fs.fail_read = true;
    assert(store.begin_query({}, privacy) == PersistentResult::pending);
    Page page; assert(store.query_tick(page, privacy, 64) == PersistentResult::io_error);
    fs.fail_read = false;
    // Derived index corruption is disposable, original records remain intact.
    auto& index = fs.file(Stream::lifetime_index);
    std::fill(index.begin(), index.end(), 0xff);
    recover(store); assert(stats(store, privacy).unique == 2);
    FakeFs tiny; PersistentStore small(tiny, {8, {}, {}}); recover(small);
    for (unsigned n = 0; n < 8; ++n) assert(small.append(1, observation(n), privacy) == PersistentResult::ok);
    assert(small.append(1, observation(8), privacy) == PersistentResult::disk_table_full);
    assert(!small.ready());
    PersistentStore larger(tiny, {32, {}, {}}); recover(larger);
    assert(stats(larger, privacy).unique == 9); // No eviction/data loss.
}
}
int main() {
    metadata_and_privacy(); large_sessions(); failures_and_delete(); imports_and_files();
    std::cout << "persistent metadata/privacy/large/failure suites passed\n";
}
