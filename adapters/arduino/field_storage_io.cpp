// SPDX-License-Identifier: GPL-3.0-only
#include "field_storage_io.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <stdexcept>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

namespace field::arduino {
namespace {
constexpr std::size_t chunk_bytes = 512;
constexpr const char* streams[]{
    "field-records-v2.bin", "field-lifetime-v2.idx", "field-run-v2.idx", "field-checkpoint-v2.bin"
};
int path_stat(const char* path, struct stat* out) {
#if defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32)
    // IDF5.5.4 FAT VFS has stat, not lstat; FAT exposes no symbolic links.
    return ::stat(path, out);
#else
    return ::lstat(path, out);
#endif
}
bool regular(int fd, struct stat& stat) {
    return ::fstat(fd, &stat) == 0 && S_ISREG(stat.st_mode) && stat.st_size >= 0 && stat.st_nlink <= 1;
}
bool safe_existing(const char* path, bool missing_ok) {
    struct stat stat{};
    if (path_stat(path, &stat) != 0) return missing_ok && errno == ENOENT;
    return S_ISREG(stat.st_mode) && stat.st_nlink <= 1;
}
int open_regular(const char* path, int flags, bool create) {
    if (!safe_existing(path, create)) return -1;
    return ::open(path, flags | O_CLOEXEC | O_NOFOLLOW | (create ? O_CREAT : 0), 0600);
}
std::uint32_t crc_update(std::uint32_t crc, const std::uint8_t* bytes, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}
bool ignore_observation(void*, const wardrive::Observation&) { return true; }
}
bool FieldStorageIo::root_path(const char* input, std::array<char, 192>& out) {
    if (!input || input[0] != '/') return false;
    std::size_t length = 0;
    while (length < out.size() && input[length]) ++length;
    if (length < 2 || length == out.size() || input[length - 1] == '/') return false;
    std::size_t start = 1;
    for (std::size_t i = 1; i <= length; ++i) {
        if (i != length && input[i] != '/') continue;
        const auto n = i - start;
        if (!n || (n == 1 && input[start] == '.') ||
            (n == 2 && input[start] == '.' && input[start + 1] == '.')) return false;
        start = i + 1;
    }
    std::memcpy(out.data(), input, length); return true;
}
FieldStorageIo::FieldStorageIo(StorageIoHooks hooks, StorageIoConfig config)
    : hooks_(hooks), config_(config) {
    if (!hooks.in_worker || !hooks.try_spi || !hooks.release_spi || !hooks.card_present ||
        !hooks.mounted || !hooks.media_generation || !hooks.yield_worker ||
        !root_path(config.persistent_directory, persistent_) || !root_path(config.session_directory, sessions_) ||
        !config.spi_timeout_ms || config.spi_timeout_ms > 100 || !config.maximum_file_bytes ||
        config.maximum_file_bytes > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max()) ||
        !config.catalogue_entries_per_call || config.catalogue_entries_per_call > 256 ||
        bool(config.journal_allocator.allocate) != bool(config.journal_allocator.deallocate))
        throw std::invalid_argument("invalid storage ownership/path bounds");
#ifdef ARDUINO
    if (!config.journal_allocator.allocate) throw std::invalid_argument("journal scratch requires explicit allocator");
#endif
}
FieldStorageIo::Lease::Lease(FieldStorageIo& owner, std::uint64_t expected, bool cleanup) : owner_(owner) {
    auto& h = owner.hooks_;
    if (!h.in_worker(h.context)) { owner.error_ = StorageIoError::wrong_context; return; }
    if (!h.try_spi(h.context, owner.config_.spi_timeout_ms)) {
        owner.error_ = StorageIoError::lease_timeout; return;
    }
    held_ = true;
    const auto media = h.media_generation(h.context);
    if (!h.mounted(h.context) || (!cleanup && (!h.card_present(h.context) || !media))) {
        owner.error_ = StorageIoError::unavailable; held_ = false;
    } else if (!cleanup && expected && expected != media) {
        owner.error_ = StorageIoError::media_changed; held_ = false; owner.initialized_ = false;
    }
    if (!held_) { h.release_spi(h.context); h.yield_worker(h.context); }
}
FieldStorageIo::Lease::~Lease() {
    if (held_) {
        owner_.hooks_.release_spi(owner_.hooks_.context);
        owner_.hooks_.yield_worker(owner_.hooks_.context);
    }
}
bool FieldStorageIo::prepared() {
    error_ = StorageIoError::none;
    if (!initialized_) { error_ = StorageIoError::unavailable; return false; }
    return true;
}
bool FieldStorageIo::initialize() {
    if (resources_open()) { error_ = StorageIoError::unavailable; return false; }
    error_ = StorageIoError::none; initialized_ = false; catalogue_media_ = 0;
    Lease lease(*this, 0);
    if (!lease) return false;
    struct stat stat{};
    if (path_stat(sessions_.data(), &stat) || !S_ISDIR(stat.st_mode)) {
        error_ = StorageIoError::invalid_path; return false;
    }
    if (::mkdir(persistent_.data(), 0700) != 0 && errno != EEXIST) {
        error_ = StorageIoError::io; return false;
    }
    if (path_stat(persistent_.data(), &stat) || !S_ISDIR(stat.st_mode)) {
        error_ = StorageIoError::invalid_path; return false;
    }
    media_ = hooks_.media_generation(hooks_.context);
    initialized_ = true; return true;
}
bool FieldStorageIo::close() {
    error_ = StorageIoError::none;
    if (!directory_) return true;
    // Parent keeps the old VFS mounted until this gate closes its directory.
    // Physical removal/generation changes do not prevent releasing the handle.
    Lease lease(*this, media_, true);
    if (!lease) return false;
    const auto result = ::closedir(static_cast<DIR*>(directory_));
    directory_ = nullptr; catalogue_next_ = 0; catalogue_media_ = 0;
    if (result) error_ = StorageIoError::io;
    return result == 0;
}
bool FieldStorageIo::stream_path(storage::Stream stream, Path& out) {
    const auto index = static_cast<unsigned>(stream);
    if (index >= 4) { error_ = StorageIoError::invalid_path; return false; }
    const int n = std::snprintf(out.data(), out.size(), "%s/%s", persistent_.data(), streams[index]);
    return n > 0 && static_cast<std::size_t>(n) < out.size();
}
bool FieldStorageIo::file_path(storage::FileId id, Path& out) {
    const auto kind = static_cast<unsigned>(id.kind);
    if (kind > 2) { error_ = StorageIoError::invalid_path; return false; }
    const char* prefix = kind == 2 ? "backup" : "session";
    const char* suffix = kind == 0 ? "jrn" : kind == 1 ? "csv" : "bin";
    const int n = std::snprintf(out.data(), out.size(), "%s/%s-%016llx.%s", sessions_.data(),
        prefix, static_cast<unsigned long long>(id.run_id), suffix);
    return n > 0 && static_cast<std::size_t>(n) < out.size();
}
bool FieldStorageIo::path_size(const char* path, std::uint64_t& output, bool missing_ok) {
    Lease lease(*this, media_);
    if (!lease) return false;
    struct stat stat{};
    if (path_stat(path, &stat) != 0) {
        if (missing_ok && errno == ENOENT) { output = 0; return true; }
        error_ = StorageIoError::io; return false;
    }
    if (!S_ISREG(stat.st_mode) || stat.st_nlink > 1 || stat.st_size < 0 ||
        static_cast<std::uint64_t>(stat.st_size) > config_.maximum_file_bytes) {
        error_ = StorageIoError::invalid_path; return false;
    }
    output = static_cast<std::uint64_t>(stat.st_size); return true;
}
bool FieldStorageIo::size(storage::Stream stream, std::uint64_t& output) {
    Path path{};
    return prepared() && stream_path(stream, path) && path_size(path.data(), output, true);
}
std::size_t FieldStorageIo::path_read(const char* path, std::uint64_t at, std::uint8_t* out, std::size_t count) {
    std::size_t total = 0;
    while (total < count) {
        Lease lease(*this, media_);
        if (!lease) return total;
        const int fd = open_regular(path, O_RDONLY, false);
        if (fd < 0) { error_ = StorageIoError::io; return total; }
        struct stat stat{};
        const auto bound = std::min(chunk_bytes, count - total);
        const bool seek = regular(fd, stat) && static_cast<std::uint64_t>(stat.st_size) <= config_.maximum_file_bytes &&
            ::lseek(fd, static_cast<off_t>(at + total), SEEK_SET) >= 0;
        const auto got = seek ? ::read(fd, out + total, bound) : -1;
        const auto closed = ::close(fd);
        if (got < 0 || closed != 0) { error_ = StorageIoError::io; return total; }
        total += static_cast<std::size_t>(got);
        if (static_cast<std::size_t>(got) < bound) return total;
    }
    return total;
}
std::size_t FieldStorageIo::read_at(storage::Stream stream, std::uint64_t at, std::uint8_t* out, std::size_t count) {
    Path path{};
    if (!prepared() || !stream_path(stream, path)) return 0;
    if ((!out && count) || at > config_.maximum_file_bytes || count > config_.maximum_file_bytes - at) {
        error_ = StorageIoError::bounds; return 0;
    }
    return path_read(path.data(), at, out, count);
}
bool FieldStorageIo::zero_to(const char* path, std::uint64_t target) {
    const std::array<std::uint8_t, chunk_bytes> zeros{};
    for (;;) {
        Lease lease(*this, media_);
        if (!lease) return false;
        const int fd = open_regular(path, O_WRONLY, true);
        if (fd < 0) { error_ = StorageIoError::io; return false; }
        struct stat stat{};
        bool good = regular(fd, stat) && static_cast<std::uint64_t>(stat.st_size) <= config_.maximum_file_bytes;
        if (good && static_cast<std::uint64_t>(stat.st_size) >= target) {
            const auto closed = ::close(fd);
            if (closed) error_ = StorageIoError::io;
            return closed == 0;
        }
        const auto count = good ? static_cast<std::size_t>(std::min<std::uint64_t>(zeros.size(), target - stat.st_size)) : 0;
        if (good) good = ::lseek(fd, stat.st_size, SEEK_SET) >= 0 &&
            ::write(fd, zeros.data(), count) == static_cast<ssize_t>(count);
        if (::close(fd) != 0) good = false;
        if (!good) { error_ = StorageIoError::io; return false; }
    }
}
std::size_t FieldStorageIo::path_write(const char* path, std::uint64_t at, const std::uint8_t* data, std::size_t count) {
    if (!zero_to(path, at)) return 0;
    std::size_t total = 0;
    while (total < count) {
        Lease lease(*this, media_);
        if (!lease) return total;
        const int fd = open_regular(path, O_WRONLY, true);
        if (fd < 0) { error_ = StorageIoError::io; return total; }
        struct stat stat{};
        const auto bound = std::min(chunk_bytes, count - total);
        const bool seek = regular(fd, stat) && ::lseek(fd, static_cast<off_t>(at + total), SEEK_SET) >= 0;
        const auto written = seek ? ::write(fd, data + total, bound) : -1;
        const auto closed = ::close(fd);
        if (written < 0 || closed != 0) { error_ = StorageIoError::io; return total; }
        total += static_cast<std::size_t>(written);
        if (static_cast<std::size_t>(written) < bound) { error_ = StorageIoError::io; return total; }
    }
    return total;
}
std::size_t FieldStorageIo::write_at(storage::Stream stream, std::uint64_t at, const std::uint8_t* data, std::size_t count) {
    Path path{};
    if (!prepared() || !stream_path(stream, path)) return 0;
    if ((!data && count) || at > config_.maximum_file_bytes || count > config_.maximum_file_bytes - at) {
        error_ = StorageIoError::bounds; return 0;
    }
    return count ? path_write(path.data(), at, data, count) : 0;
}
bool FieldStorageIo::truncate(storage::Stream stream, std::uint64_t target) {
    Path path{};
    if (!prepared() || !stream_path(stream, path)) return false;
    if (target > config_.maximum_file_bytes) { error_ = StorageIoError::bounds; return false; }
    std::uint64_t current = 0;
    if (!path_size(path.data(), current, true)) return false;
    if (target > current) return zero_to(path.data(), target);
    Lease lease(*this, media_);
    if (!lease) return false;
    const int fd = open_regular(path.data(), O_WRONLY, true);
    if (fd < 0) { error_ = StorageIoError::io; return false; }
    const auto result = ::ftruncate(fd, static_cast<off_t>(target));
    const auto closed = ::close(fd);
    if (result || closed) error_ = StorageIoError::io;
    return result == 0 && closed == 0;
}
bool FieldStorageIo::sync(storage::Stream stream) {
    Path path{};
    if (!prepared() || !stream_path(stream, path)) return false;
    Lease lease(*this, media_);
    if (!lease) return false;
    const int fd = open_regular(path.data(), O_RDWR, true);
    if (fd < 0) { error_ = StorageIoError::io; return false; }
    const auto result = ::fsync(fd), closed = ::close(fd);
    if (result || closed) error_ = StorageIoError::io;
    return result == 0 && closed == 0;
}
bool FieldStorageIo::parse_name(const char* name, storage::FileId& out) {
    const auto length = std::strlen(name);
    const bool session = length == 28 && std::memcmp(name, "session-", 8) == 0;
    const bool backup = length == 27 && std::memcmp(name, "backup-", 7) == 0;
    if (!session && !backup) return false;
    const auto start = session ? 8 : 7;
    std::uint64_t id = 0;
    for (unsigned i = 0; i < 16; ++i) {
        const char c = name[start + i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        id = (id << 4) | static_cast<unsigned>(c <= '9' ? c - '0' : c - 'a' + 10);
    }
    const char* suffix = name + start + 16;
    if (session && !std::strcmp(suffix, ".jrn")) out = {id, storage::ManagedFileKind::journal};
    else if (session && !std::strcmp(suffix, ".csv")) out = {id, storage::ManagedFileKind::csv};
    else if (backup && !std::strcmp(suffix, ".bin")) out = {id, storage::ManagedFileKind::private_backup};
    else return false;
    return true;
}
bool FieldStorageIo::catalogue(std::uint64_t cursor, storage::FilePage& page) {
    page = {};
    if (!prepared()) return false;
    if (cursor && (catalogue_media_ != media_ || !directory_ || cursor != catalogue_next_)) {
        error_ = StorageIoError::media_changed; return false;
    }
    if (!cursor) {
        Lease lease(*this, media_);
        if (!lease) return false;
        if (directory_) {
            const auto result = ::closedir(static_cast<DIR*>(directory_));
            directory_ = nullptr;
            if (result) { error_ = StorageIoError::io; return false; }
        }
        directory_ = ::opendir(sessions_.data());
        catalogue_next_ = 0; catalogue_media_ = media_;
    }
    if (!directory_) { error_ = StorageIoError::io; return false; }
    for (std::size_t n = 0; n < config_.catalogue_entries_per_call; ++n) {
        storage::FileId id;
        bool known_name = false;
        {
            Lease lease(*this, media_);
            if (!lease) return false;
            auto* dir = static_cast<DIR*>(directory_);
            errno = 0;
            const auto* entry = ::readdir(dir);
            if (!entry) {
                page.finished = errno == 0;
                if (errno) error_ = StorageIoError::io;
                const auto closed = ::closedir(dir); directory_ = nullptr;
                if (closed) error_ = StorageIoError::io;
            } else {
                ++catalogue_next_;
                known_name = parse_name(entry->d_name, id);
            }
        }
        if (!directory_) break;
        if (!known_name) continue;
        Path path{}; std::uint64_t bytes = 0;
        if (!file_path(id, path)) return false;
        if (!path_size(path.data(), bytes, false)) {
            if (error_ == StorageIoError::invalid_path) { error_ = StorageIoError::none; continue; }
            return false;
        }
        auto& row = page.entries[page.count++];
        row.id = id; row.bytes = bytes; row.media_generation = media_;
        // CRC/interrupted status is only established by explicit inspect().
        if (page.count == page.entries.size()) break;
    }
    page.next = catalogue_next_;
    return error_ == StorageIoError::none;
}
bool FieldStorageIo::inspect(storage::FileId id, storage::FileEntry& out) {
    out = {};
    Path path{};
    if (!prepared() || !file_path(id, path)) return false;
    std::uint64_t bytes = 0;
    if (!path_size(path.data(), bytes, false)) return false;
    std::optional<storage::JournalReader> journal;
    try {
        if (id.kind == storage::ManagedFileKind::journal)
            journal.emplace(storage::Limits{}, ignore_observation, nullptr, config_.journal_allocator);
    } catch (const std::bad_alloc&) { error_ = StorageIoError::allocation; return false; }
    std::array<std::uint8_t, chunk_bytes> chunk{};
    std::uint32_t crc = 0xffffffffu;
    bool interrupted = false;
    for (std::uint64_t at = 0; at < bytes;) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(chunk.size(), bytes - at));
        if (path_read(path.data(), at, chunk.data(), count) != count) return false;
        crc = crc_update(crc, chunk.data(), count);
        if (journal && !interrupted && journal->feed(chunk.data(), count) != storage::Result::ok) interrupted = true;
        at += count;
    }
    if (journal && !interrupted && journal->finish() != storage::Result::finished) interrupted = true;
    std::uint64_t after = 0;
    if (!path_size(path.data(), after, false) || after != bytes) { error_ = StorageIoError::io; return false; }
    out = {id, bytes, media_, ~crc, interrupted};
    return true;
}
storage::ReadResult FieldStorageIo::read_source(storage::FileId id, std::uint64_t& at,
    std::uint8_t* out, std::size_t capacity) {
    Path path{};
    if (!prepared()) return {0, storage::ReadState::error};
    if (static_cast<unsigned>(id.kind) > 1 || !file_path(id, path)) {
        error_ = StorageIoError::invalid_path; return {0, storage::ReadState::error};
    }
    std::uint64_t bytes = 0;
    if (!out || !capacity) {
        error_ = StorageIoError::bounds; return {0, storage::ReadState::error};
    }
    if (!path_size(path.data(), bytes, false)) return {0, storage::ReadState::error};
    if (at > bytes) { error_ = StorageIoError::bounds; return {0, storage::ReadState::error}; }
    if (at == bytes) return {0, storage::ReadState::eof};
    const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(capacity, bytes - at));
    const auto got = path_read(path.data(), at, out, count);
    if (got != count) return {got, storage::ReadState::error};
    at += got;
    return {got, at == bytes ? storage::ReadState::eof : storage::ReadState::data};
}
bool FieldStorageIo::remove(storage::FileId id) {
    Path path{};
    if (!prepared() || !file_path(id, path)) return false;
    Lease lease(*this, media_);
    if (!lease) return false;
    if (!safe_existing(path.data(), false) || ::unlink(path.data()) != 0) {
        error_ = StorageIoError::io; return false;
    }
    return true;
}
}
