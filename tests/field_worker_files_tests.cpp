// SPDX-License-Identifier: GPL-3.0-only
#include "field_worker_files.hpp"
#include <cassert>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <string>
#include <type_traits>
#include <vector>
#include <unistd.h>

using namespace field;
namespace {
struct Fixture {
    std::string root, private_root;
    bool locked = false, worker = true, card = true, mounted = true, deny = false;
    std::uint64_t generation = 1;
    std::size_t enters = 0, acquired = 0, releases = 0, yields = 0, deny_at = SIZE_MAX;
    Fixture() {
        char path[256]{};
        std::snprintf(path, sizeof(path), "%s/export-test-XXXXXX", STORAGE_TEST_ROOT);
        assert(::mkdtemp(path)); root = path; private_root = root + "/field";
    }
    ~Fixture() {
        assert(!locked && acquired == releases && releases == yields);
        assert(root.find(std::string(STORAGE_TEST_ROOT) + "/export-test-") == 0);
        std::filesystem::remove_all(root);
    }
    arduino::StorageIoHooks hooks() {
        return {this,
            [](void* p) { return static_cast<Fixture*>(p)->worker; },
            [](void* p, std::uint32_t timeout) {
                auto& f = *static_cast<Fixture*>(p); assert(!f.locked && timeout == 5);
                if (++f.enters == f.deny_at || f.deny) return false;
                f.locked = true; ++f.acquired; return true;
            },
            [](void* p) { auto& f = *static_cast<Fixture*>(p); assert(f.locked); f.locked = false; ++f.releases; },
            [](void* p) { return static_cast<Fixture*>(p)->card; },
            [](void* p) { return static_cast<Fixture*>(p)->mounted; },
            [](void* p) { return static_cast<Fixture*>(p)->generation; },
            [](void* p) { auto& f = *static_cast<Fixture*>(p); assert(!f.locked); ++f.yields; }};
    }
    arduino::StorageIoConfig config() {
        arduino::StorageIoConfig c;
        c.persistent_directory = private_root.c_str(); c.session_directory = root.c_str();
        c.maximum_file_bytes = 65536; c.catalogue_entries_per_call = 1; return c;
    }
    std::string target(const sessions::FrozenFile& file) { return root + file.path.data(); }
    std::string temporary(const sessions::FrozenFile& file) {
        auto name = std::string(file.path.data()); name.replace(name.size() - 4, 4, ".part");
        return private_root + name;
    }
};
void write_file(const std::string& path, std::string_view bytes) {
    std::ofstream out(path, std::ios::binary); assert(out);
    out.write(bytes.data(), bytes.size()); assert(out);
}
std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary); assert(in);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
std::uint32_t checksum(std::string_view text) {
    std::uint32_t crc = 0xffffffffu;
    for (unsigned char c : text) {
        crc ^= c;
        for (unsigned n = 0; n < 8; ++n) crc = (crc & 1) ? (crc >> 1) ^ 0xedb88320u : crc >> 1;
    }
    return ~crc;
}
constexpr std::string_view csv =
    "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n"
    "00:11:22:33:44:55,fixture,[WPA2],2026-11-21 06:07:08,6,2437,-42,43,-76,,,,,WIFI\n";
upload_flow::Run prepare(field_ui::WorkerFiles& files, const wardrive::PrivacyPolicy& policy,
                         std::uint64_t id, std::string_view text = csv) {
    upload_flow::Run run; run.id = id;
    assert(files.begin_export(id, run.file));
    assert(files.write_export(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
    assert(files.seal_export());
    run.file.bytes = text.size(); run.file.crc32 = checksum(text);
    run.privacy_checked = true; run.privacy_revision = policy.revision(); run.eligible_rows = 1;
    return run;
}
void commit_and_dormancy() {
    static_assert(std::is_base_of<field_ui::WorkerFiles, arduino::FieldWorkerFiles>::value);
    Fixture f; arduino::FieldStorageIo io(f.hooks(), f.config()); wardrive::PrivacyPolicy policy;
    arduino::FieldWorkerFiles owner(io, policy); field_ui::WorkerFiles& files = owner;
    assert(files.initialize());
    write_file(f.root + "/session-0000000000000007.csv", "original CSV");
    write_file(f.root + "/session-0000000000000007.jrn", "original journal");
    auto run = prepare(files, policy, 7);
    assert(!std::filesystem::exists(f.target(run.file)) && std::filesystem::exists(f.temporary(run.file)));
    assert(files.close(false) && !io.resources_open()); // Sealed preview survives worker dormancy.
    assert(files.initialize());
    auto bad = run; ++bad.id; assert(!files.commit_export(bad));
    bad = run; ++bad.file.bytes; assert(!files.commit_export(bad));
    bad = run; bad.file.crc32 ^= 1; assert(!files.commit_export(bad));
    bad = run; bad.file.path[33] ^= 1; assert(!files.commit_export(bad)); // Nonce/path token.
    bad = run; bad.privacy_checked = false; assert(!files.commit_export(bad));
    bad = run; bad.privacy_revision = 0; assert(!files.commit_export(bad));
    assert(files.commit_export(run));
    assert(read_file(f.target(run.file)) == csv && !std::filesystem::exists(f.temporary(run.file)));
    files.abort_export(); assert(files.close(true));
    assert(read_file(f.target(run.file)) == csv); // Committed file is never cleanup ownership.
    assert(read_file(f.root + "/session-0000000000000007.csv") == "original CSV");
    assert(read_file(f.root + "/session-0000000000000007.jrn") == "original journal");
    assert(!files.commit_export(run)); // A consumed confirmation cannot replay.
}
void collisions_tamper_and_policy() {
    Fixture f; arduino::FieldStorageIo io(f.hooks(), f.config()); wardrive::PrivacyPolicy policy;
    arduino::FieldWorkerFiles files(io, policy); assert(files.initialize());
    write_file(f.private_root + "/export-0000000000000001-00000001.part", "preexisting private");
    write_file(f.root + "/export-0000000000000001-00000002.csv", "preexisting public");
    auto run = prepare(files, policy, 1);
    assert(std::string(run.file.path.data()).find("00000003.csv") != std::string::npos);
    write_file(f.target(run.file), "raced public target");
    assert(!files.commit_export(run));
    files.abort_export(); assert(files.close(true));
    assert(read_file(f.target(run.file)) == "raced public target");
    assert(read_file(f.private_root + "/export-0000000000000001-00000001.part") == "preexisting private");
    assert(read_file(f.root + "/export-0000000000000001-00000002.csv") == "preexisting public");
    assert(!std::filesystem::exists(f.temporary(run.file)));
    assert(files.initialize());
    run = prepare(files, policy, 2);
    auto tampered = std::string(csv); tampered.back() = 'x';
    write_file(f.temporary(run.file), tampered);
    assert(!files.commit_export(run) && !std::filesystem::exists(f.target(run.file)));
    files.abort_export(); assert(!std::filesystem::exists(f.temporary(run.file)));
    run = prepare(files, policy, 3);
    assert(policy.block("00:00:00:00:00:99"));
    assert(!files.commit_export(run) && !std::filesystem::exists(f.target(run.file)));
    files.abort_export(); assert(files.close(true));
}
void failures_and_retirement() {
    Fixture f; arduino::FieldStorageIo io(f.hooks(), f.config()); wardrive::PrivacyPolicy policy;
    arduino::FieldWorkerFiles files(io, policy); assert(files.initialize());
    sessions::FrozenFile output;
    assert(files.begin_export(4, output));
    std::vector<std::uint8_t> bytes(2048, 'x');
    f.deny_at = f.enters + 3; // zero_to, first512, next acquisition fails.
    assert(!files.write_export(bytes.data(), bytes.size()));
    f.deny_at = SIZE_MAX; f.deny = true;
    files.abort_export(); assert(!files.close(true));
    assert(std::filesystem::exists(f.temporary(output)));
    f.deny = false;
    assert(files.close(true) && !std::filesystem::exists(f.temporary(output)));
    assert(files.initialize());
    auto run = prepare(files, policy, 5);
    storage::FilePage page;
    assert(io.catalogue(0, page) && io.resources_open());
    f.deny = true;
    assert(!files.close(false) && io.resources_open());
    f.deny = false; assert(files.close(false) && !io.resources_open());
    assert(files.initialize() && files.commit_export(run));
    assert(read_file(f.target(run.file)) == csv);
    run = prepare(files, policy, 6);
    write_file(f.target(run.file), "new card user file");
    ++f.generation;
    assert(!files.commit_export(run));
    assert(files.close(true) && files.cleanup_abandoned());
    assert(read_file(f.target(run.file)) == "new card user file");
}
void csv_source_integrity() {
    Fixture f; arduino::FieldStorageIo io(f.hooks(), f.config()); wardrive::PrivacyPolicy policy;
    arduino::FieldWorkerFiles files(io, policy); assert(files.initialize());
    const auto source = f.root + "/session-0000000000000008.csv";
    write_file(source, csv);
    assert(!files.open_csv({8, storage::ManagedFileKind::journal}));
    assert(!files.open_csv({8, storage::ManagedFileKind::private_backup}));
    assert(files.open_csv({8, storage::ManagedFileKind::csv}));
    std::string collected; std::array<std::uint8_t, 19> bytes{};
    for (;;) {
        const auto r = files.read_csv(bytes.data(), bytes.size());
        assert(r.state != storage::ReadState::error);
        collected.append(reinterpret_cast<const char*>(bytes.data()), r.bytes);
        if (r.state == storage::ReadState::eof) break;
    }
    assert(collected == csv && files.close_csv());
    assert(files.open_csv({8, storage::ManagedFileKind::csv}));
    assert(files.read_csv(bytes.data(), bytes.size()).state == storage::ReadState::data);
    auto changed = std::string(csv); changed.back() = 'x'; write_file(source, changed);
    bool error = false;
    for (unsigned n = 0; n < 100; ++n) {
        const auto r = files.read_csv(bytes.data(), bytes.size());
        if (r.state == storage::ReadState::error) { error = true; break; }
    }
    assert(error && files.close_csv());
    f.worker = false; assert(!files.close(true)); f.worker = true;
    assert(files.close(true));
}
void real_exporter_flow() {
    Fixture f; arduino::FieldStorageIo storage_io(f.hooks(), f.config()); wardrive::PrivacyPolicy policy;
    arduino::FieldWorkerFiles files(storage_io, policy); assert(files.initialize());
    storage::PersistentStore store(storage_io, {16, {}, {}});
    assert(store.begin_recovery() == storage::PersistentResult::pending);
    storage::PersistentResult state;
    do { state = store.recovery_tick(2); } while (state == storage::PersistentResult::pending);
    assert(state == storage::PersistentResult::ready);
    wardrive::Observation o; o.key = "00:11:22:33:44:55"; o.name = "retained";
    o.utc_seconds = 1700000000; o.observed_ms = 1000; o.rssi = -40;
    o.location = wardrive::Location{43, -76, {}, 3, 1000};
    assert(store.append(99, o, policy) == storage::PersistentResult::ok);
    o.key = "00:11:22:33:44:56"; o.utc_seconds.reset();
    assert(store.append(99, o, policy) == storage::PersistentResult::ok);
    struct ExportIo final : upload_flow::ExportIo {
        field_ui::WorkerFiles& files; storage::PersistentStore& store;
        std::optional<storage::RunJournalReader> reader;
        ExportIo(field_ui::WorkerFiles& f, storage::PersistentStore& s) : files(f), store(s) {}
        bool begin_export(std::uint64_t id, sessions::FrozenFile& file) override {
            reader.emplace(store, id); return files.begin_export(id, file);
        }
        upload::Read journal_read(std::uint8_t* out, std::size_t n) override {
            const auto r = reader->read(out, n, 1);
            return {r.bytes, r.state == storage::ReadState::error ? upload::IoState::error :
                r.state == storage::ReadState::eof ? upload::IoState::eof : upload::IoState::data};
        }
        bool csv_write(const std::uint8_t* p, std::size_t n) override { return files.write_export(p, n); }
        bool finish_export() override { reader.reset(); return files.seal_export(); }
        void abort_export() override { reader.reset(); files.abort_export(); }
    } io(files, store);
    upload_flow::Exporter exporter(io, policy); upload_flow::Run run;
    assert(exporter.begin(99)); upload_flow::Step result;
    do { result = exporter.tick(run); } while (result == upload_flow::Step::pending);
    assert(result == upload_flow::Step::ready && run.eligible_rows == 1 && run.skipped_rows == 1);
    assert(!std::filesystem::exists(f.target(run.file)));
    assert(files.commit_export(run));
    const auto body = read_file(f.target(run.file));
    assert(body.size() == run.file.bytes && checksum(body) == run.file.crc32);
    unsigned rows = 0;
    storage::CsvImporter csv_parser({}, [](void* p, const storage::CsvRow& row) {
        ++*static_cast<unsigned*>(p);
        assert(row[storage::CsvField::mac] == "00:11:22:33:44:55");
        assert(row[storage::CsvField::type] == "WIFI"); return true;
    }, &rows);
    assert(csv_parser.feed(reinterpret_cast<const std::uint8_t*>(body.data()), body.size()) == storage::Result::ok);
    assert(csv_parser.finish() == storage::Result::finished && rows == 1);
    assert(files.close(true) && read_file(f.target(run.file)) == body);
}
}
int main() {
    static_assert(sizeof(arduino::FieldWorkerFiles) <= 1024);
    commit_and_dormancy(); collisions_tamper_and_policy(); failures_and_retirement(); csv_source_integrity();
    real_exporter_flow();
    std::cout << "FieldWorkerFiles native object=" << sizeof(arduino::FieldWorkerFiles)
        << " bytes; export/import transaction suites passed\n";
}
