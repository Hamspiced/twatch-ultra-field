// SPDX-License-Identifier: GPL-3.0-only
#include "field_storage_io.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>
#include <sys/stat.h>
#include <unistd.h>

using namespace field;
namespace {
struct TempDir {
    std::string root, persistent;
    TempDir() {
        char pattern[256]{};
        std::snprintf(pattern, sizeof(pattern), "%s/vfs-test-XXXXXX", STORAGE_TEST_ROOT);
        const auto* path = ::mkdtemp(pattern);
        assert(path);
        root = path; persistent = root + "/field";
    }
    ~TempDir() {
        assert(root.find(std::string(STORAGE_TEST_ROOT) + "/vfs-test-") == 0);
        std::filesystem::remove_all(root);
    }
};
struct Hooks {
    bool worker = true, card = true, mounted = true, locked = false, deny = false;
    std::uint64_t generation = 1;
    std::size_t enters = 0, acquired = 0, releases = 0, yields = 0;
    std::size_t deny_at = SIZE_MAX, replace_at_yield = SIZE_MAX;
    static bool in_worker(void* c) { return static_cast<Hooks*>(c)->worker; }
    static bool take(void* c, std::uint32_t timeout) {
        auto& h = *static_cast<Hooks*>(c); assert(timeout == 5 && !h.locked);
        if (++h.enters == h.deny_at || h.deny) return false;
        ++h.acquired; h.locked = true; return true;
    }
    static void release(void* c) { auto& h = *static_cast<Hooks*>(c); assert(h.locked); h.locked = false; ++h.releases; }
    static bool present(void* c) { return static_cast<Hooks*>(c)->card; }
    static bool mount(void* c) { return static_cast<Hooks*>(c)->mounted; }
    static std::uint64_t media(void* c) { return static_cast<Hooks*>(c)->generation; }
    static void yield(void* c) {
        auto& h = *static_cast<Hooks*>(c); assert(!h.locked); ++h.yields;
        if (h.yields == h.replace_at_yield) ++h.generation;
    }
    arduino::StorageIoHooks hooks() {
        return {this, in_worker, take, release, present, mount, media, yield};
    }
    void balanced() const { assert(!locked && acquired == releases && releases == yields); }
};
arduino::StorageIoConfig config(TempDir& dir) {
    arduino::StorageIoConfig c;
    c.persistent_directory = dir.persistent.c_str(); c.session_directory = dir.root.c_str();
    c.maximum_file_bytes = 1024 * 1024; c.catalogue_entries_per_call = 4;
    return c;
}
std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary); assert(in);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void write_file(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary); assert(out);
    out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size()); assert(out);
}
wardrive::Observation observation(unsigned id) {
    wardrive::Observation o;
    char mac[18]{};
    std::snprintf(mac, sizeof(mac), "00:11:22:33:%02x:%02x", (id >> 8) & 255, id & 255);
    o.key = mac; o.name = "vfs"; o.observed_ms = id + 1000; o.rssi = -40;
    return o;
}
void recover(storage::PersistentStore& store) {
    assert(store.begin_recovery() == storage::PersistentResult::pending);
    storage::PersistentResult result;
    do { result = store.recovery_tick(2); } while (result == storage::PersistentResult::pending);
    assert(result == storage::PersistentResult::ready);
}
void exact_io_and_failures() {
    TempDir dir; Hooks h; arduino::FieldStorageIo io(h.hooks(), config(dir));
    std::uint64_t size = 99;
    assert(!io.size(storage::Stream::records, size));
    assert(io.initialize());
    assert(io.size(storage::Stream::records, size) && size == 0);
    std::array<std::uint8_t, 3> value{1,2,3};
    assert(io.write_at(storage::Stream::records, 8192, value.data(), value.size()) == value.size());
    assert(io.sync(storage::Stream::records));
    assert(io.size(storage::Stream::records, size) && size == 8195);
    std::vector<std::uint8_t> actual(8195, 255);
    assert(io.read_at(storage::Stream::records, 0, actual.data(), actual.size()) == actual.size());
    assert(std::all_of(actual.begin(), actual.begin() + 8192, [](auto c) { return !c; }));
    assert(std::equal(value.begin(), value.end(), actual.begin() + 8192));
    const auto inode_before = [&] { struct stat st{}; assert(!::stat((dir.persistent + "/field-records-v2.bin").c_str(), &st)); return st.st_ino; }();
    const auto before = h.yields;
    assert(io.truncate(storage::Stream::records, 2));
    assert(h.yields - before == 2); // Metadata+ftruncate only, never an O(file) rewrite.
    struct stat stat{}; assert(!::stat((dir.persistent + "/field-records-v2.bin").c_str(), &stat));
    assert(stat.st_ino == inode_before && stat.st_size == 2);
    assert(io.truncate(storage::Stream::records, 513));
    actual.assign(513, 255);
    assert(io.read_at(storage::Stream::records, 0, actual.data(), actual.size()) == actual.size());
    assert(std::all_of(actual.begin(), actual.end(), [](auto c) { return !c; }));
    assert(io.write_at(storage::Stream::records, 9999, nullptr, 0) == 0);
    assert(io.size(storage::Stream::records, size) && size == 513);
    h.worker = false;
    assert(!io.size(storage::Stream::records, size) && io.error() == arduino::StorageIoError::wrong_context);
    h.worker = true; h.deny = true;
    assert(!io.sync(storage::Stream::records) && io.error() == arduino::StorageIoError::lease_timeout);
    h.deny = false; h.card = false;
    assert(!io.size(storage::Stream::records, size));
    h.card = true; h.mounted = false;
    assert(!io.size(storage::Stream::records, size));
    h.mounted = true;
    std::vector<std::uint8_t> bytes(2048, 17);
    // zero_to opens once, then first512 write succeeds, next lease fails.
    h.deny_at = h.enters + 3;
    assert(io.write_at(storage::Stream::records, 0, bytes.data(), bytes.size()) == 512);
    h.deny_at = SIZE_MAX;
    h.replace_at_yield = h.yields + 2;
    assert(io.write_at(storage::Stream::records, 0, bytes.data(), bytes.size()) == 512);
    assert(io.error() == arduino::StorageIoError::media_changed);
    assert(!io.size(storage::Stream::records, size));
    assert(io.initialize() && io.media_generation() == 2);
    assert(io.write_at(storage::Stream::records, 1024 * 1024, value.data(), value.size()) == 0);
    assert(io.error() == arduino::StorageIoError::bounds);
    h.balanced();
}
void durable_index_and_files() {
    TempDir dir; Hooks h; arduino::FieldStorageIo io(h.hooks(), config(dir));
    assert(io.initialize());
    wardrive::PrivacyPolicy privacy;
    {
        storage::PersistentStore store(io, {64, {}, {}});
        recover(store);
        for (unsigned n = 0; n < 40; ++n)
            assert(store.append(n < 20 ? 1 : 2, observation(n), privacy) == storage::PersistentResult::ok);
    }
    // Fresh adapter/service, real on-disk canonical and indexes (not FakeFs).
    arduino::FieldStorageIo reopened(h.hooks(), config(dir)); assert(reopened.initialize());
    storage::PersistentStore store(reopened, {64, {}, {}}); recover(store);
    storage::Query q; q.history = true; storage::Page page;
    assert(store.begin_query(q, privacy) == storage::PersistentResult::pending);
    unsigned rows = 0;
    do {
        const auto result = store.query_tick(page, privacy, 2);
        assert(result == storage::PersistentResult::ready || result == storage::PersistentResult::finished ||
               result == storage::PersistentResult::pending);
        rows += page.count;
    } while (!page.finished);
    assert(rows == 40);
    std::vector<std::uint8_t> journal;
    storage::JournalWriter writer({}, [](void* c, const std::uint8_t* p, std::size_t n) {
        auto& out = *static_cast<std::vector<std::uint8_t>*>(c); out.insert(out.end(), p, p + n); return true;
    }, &journal);
    assert(writer.append(observation(1)) == storage::Result::ok);
    const auto original = dir.root + "/session-0000000000000001.jrn";
    write_file(original, journal);
    auto broken = journal; broken.pop_back();
    write_file(dir.root + "/session-0000000000000003.jrn", broken);
    write_file(dir.root + "/session-0000000000000001.csv", {1,2,3});
    write_file(dir.root + "/backup-0000000000000004.bin", {4,5,6});
    storage::FileEntry entry;
    assert(reopened.inspect({1, storage::ManagedFileKind::journal}, entry) && !entry.interrupted);
    assert(reopened.inspect({3, storage::ManagedFileKind::journal}, entry) && entry.interrupted);
    struct Source {
        arduino::FieldStorageIo& io; std::uint64_t position = 0;
        static storage::ReadResult read(void* context, std::uint8_t* out, std::size_t capacity) {
            auto& s = *static_cast<Source*>(context);
            return s.io.read_source({1, storage::ManagedFileKind::journal}, s.position, out, capacity);
        }
    } source{reopened};
    storage::JournalImport imported(store, 10, privacy, Source::read, &source);
    storage::PersistentResult result;
    do { result = imported.tick(privacy); } while (result == storage::PersistentResult::pending);
    assert(result == storage::PersistentResult::finished && imported.imported() == 1);
    std::uint64_t position = 0;
    std::array<std::uint8_t, 8> forbidden{};
    assert(reopened.read_source({4, storage::ManagedFileKind::private_backup}, position,
        forbidden.data(), forbidden.size()).state == storage::ReadState::error);
    assert(read_file(original) == journal);
    h.balanced();
}
void safe_catalogue_and_deletion() {
    TempDir dir; Hooks h; arduino::FieldStorageIo io(h.hooks(), config(dir));
    auto invalid = config(dir); invalid.persistent_directory = "/sd/../outside";
    bool rejected = false;
    try { arduino::FieldStorageIo forbidden(h.hooks(), invalid); }
    catch (const std::invalid_argument&) { rejected = true; }
    assert(rejected);
    assert(io.initialize());
    write_file(dir.root + "/session-0000000000000001.jrn", {1,2,3});
    write_file(dir.root + "/session-0000000000000001.csv", {4,5,6});
    write_file(dir.root + "/backup-0000000000000004.bin", {7,8,9});
    write_file(dir.root + "/unrelated-private-file", {10,11});
    assert(::symlink((dir.root + "/unrelated-private-file").c_str(),
                     (dir.root + "/session-0000000000000005.csv").c_str()) == 0);
    storage::FilePage page; std::uint64_t cursor = 0;
    unsigned count = 0, calls = 0;
    assert(io.catalogue(0, page) && io.resources_open());
    const auto abandoned_cursor = page.next;
    h.deny = true;
    assert(!io.close() && io.resources_open());
    h.deny = false;
    assert(io.close() && !io.resources_open());
    assert(!io.catalogue(abandoned_cursor, page));
    do {
        assert(io.catalogue(cursor, page)); count += page.count; cursor = page.next;
        assert(++calls < 20 && page.count <= 4);
    } while (!page.finished);
    assert(count == 3);
    assert(!io.resources_open());
    assert(io.catalogue(0, page) && io.resources_open());
    h.card = false; ++h.generation;
    assert(!io.catalogue(page.next, page) && io.resources_open());
    assert(!io.initialize()); // Parent must close old mount handles first.
    assert(io.close() && !io.resources_open());
    h.card = true;
    assert(io.initialize());
    storage::FileEntry entry;
    assert(io.inspect({1, storage::ManagedFileKind::journal}, entry));
    assert(entry.interrupted && entry.bytes == 3 && entry.crc32 != 0);
    assert(!io.inspect({5, storage::ManagedFileKind::csv}, entry));
    assert(!io.remove({5, storage::ManagedFileKind::csv}));
    assert(read_file(dir.root + "/unrelated-private-file") == std::vector<std::uint8_t>({10,11}));
    storage::PersistentStore store(io, {64, {}, {}}); recover(store);
    assert(store.append(1, observation(1), wardrive::PrivacyPolicy{}) == storage::PersistentResult::ok);
    storage::FileActions actions(io, store);
    storage::FileDeleteConfirmation token;
    assert(actions.prepare_delete({1, storage::ManagedFileKind::journal}, token) == storage::PersistentResult::ready);
    assert(actions.confirm_delete(token, false) == storage::PersistentResult::confirmation_required);
    // CRC binds same-sized content edits, not only bytes/path.
    write_file(dir.root + "/session-0000000000000001.jrn", {3,2,1});
    assert(actions.confirm_delete(token, true) == storage::PersistentResult::stale_revision);
    assert(actions.prepare_delete({1, storage::ManagedFileKind::journal}, token) == storage::PersistentResult::ready);
    assert(actions.confirm_delete(token, true) == storage::PersistentResult::pending);
    storage::PersistentResult result;
    do { result = actions.tick(2); } while (result == storage::PersistentResult::pending);
    assert(result == storage::PersistentResult::finished);
    assert(!std::filesystem::exists(dir.root + "/session-0000000000000001.jrn"));
    assert(std::filesystem::exists(dir.root + "/session-0000000000000001.csv"));
    assert(!io.remove({1, static_cast<storage::ManagedFileKind>(255)}));
    h.balanced();
}
}
int main() {
    exact_io_and_failures(); durable_index_and_files(); safe_catalogue_and_deletion();
    std::cout << "real VFS persistence/zero-fill/truncate/media/SPI/file-action suites passed\n";
}
