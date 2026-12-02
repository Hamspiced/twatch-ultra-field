// SPDX-License-Identifier: GPL-3.0-only
#include "field_worker_files.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

namespace field::arduino {
namespace {
int inspect_path(const char* path, struct stat* stat) {
#if defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32)
    return ::stat(path, stat);
#else
    return ::lstat(path, stat);
#endif
}
std::uint32_t update_crc(std::uint32_t crc, const std::uint8_t* bytes, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= bytes[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return crc;
}
}
bool FieldWorkerFiles::worker() const { return io_.hooks_.in_worker(io_.hooks_.context); }
bool FieldWorkerFiles::current() const {
    return worker() && media_ != 0 && io_.media_generation() == media_ &&
        io_.hooks_.media_generation(io_.hooks_.context) == media_ &&
        privacy_revision_ == policy_.revision();
}
bool FieldWorkerFiles::initialize() {
    if (!worker() || !io_.initialize()) return false;
    if ((temporary_owned_ || public_owned_) && media_ != io_.media_generation()) {
        // Never unlink a path on a newly inserted card for an old-card owner.
        abandoned_ = true; forget_export();
    }
    csv_open_ = false; source_ = {}; source_position_ = 0; source_crc_ = 0xffffffffu;
    return true;
}
bool FieldWorkerFiles::open_csv(storage::FileId id) {
    if (!worker() || csv_open_ || id.kind != storage::ManagedFileKind::csv) return false;
    storage::FileEntry frozen;
    if (!io_.inspect(id, frozen)) return false;
    source_ = frozen; source_position_ = 0; source_crc_ = 0xffffffffu; csv_open_ = true;
    return true;
}
storage::ReadResult FieldWorkerFiles::read_csv(std::uint8_t* out, std::size_t capacity) {
    if (!worker() || !csv_open_ || source_.media_generation != io_.media_generation())
        return {0, storage::ReadState::error};
    const auto result = io_.read_source(source_.id, source_position_, out, capacity);
    if (result.state == storage::ReadState::error) return result;
    source_crc_ = update_crc(source_crc_, out, result.bytes);
    if (source_position_ > source_.bytes ||
        (result.state == storage::ReadState::eof &&
         (source_position_ != source_.bytes || ~source_crc_ != source_.crc32)))
        return {0, storage::ReadState::error};
    return result;
}
bool FieldWorkerFiles::close_csv() {
    if (!worker()) return false;
    csv_open_ = false; source_ = {}; source_position_ = 0; source_crc_ = 0xffffffffu;
    return true;
}
void FieldWorkerFiles::forget_export() noexcept {
    state_ = ExportState::idle; expected_ = {};
    temporary_.fill(0); public_.fill(0);
    temporary_owned_ = public_owned_ = false;
    bytes_ = run_id_ = media_ = privacy_revision_ = 0; crc_ = 0xffffffffu;
}
bool FieldWorkerFiles::remove_owned(FieldStorageIo::Path& path, bool& owned) {
    if (!owned) return true;
    FieldStorageIo::Lease lease(io_, media_, true);
    if (!lease) return false;
    struct stat stat{};
    if (inspect_path(path.data(), &stat) != 0) {
        if (errno == ENOENT) { owned = false; return true; }
        return false;
    }
    if (!S_ISREG(stat.st_mode)) {
        // A foreign replacement is not ours to remove.
        abandoned_ = true; owned = false; return true;
    }
    if (::unlink(path.data()) != 0) return false;
    owned = false; return true;
}
bool FieldWorkerFiles::cleanup() {
    if (!worker()) return false;
    if (!temporary_owned_ && !public_owned_) { forget_export(); return true; }
    if (io_.hooks_.media_generation(io_.hooks_.context) != media_ ||
        !io_.hooks_.card_present(io_.hooks_.context)) {
        abandoned_ = true; forget_export(); return true;
    }
    if (!remove_owned(public_, public_owned_) || !remove_owned(temporary_, temporary_owned_)) return false;
    forget_export(); return true;
}
void FieldWorkerFiles::abort_export() {
    if (!worker()) return;
    state_ = ExportState::fault;
    cleanup();
}
bool FieldWorkerFiles::begin_export(std::uint64_t id, sessions::FrozenFile& output) {
    if (!worker() || !id || csv_open_ || !io_.prepared()) return false;
    if ((temporary_owned_ || public_owned_) && !cleanup()) return false;
    abandoned_ = false;
    for (unsigned attempt = 0; attempt < 64; ++attempt) {
        if (nonce_ == UINT32_MAX) return false;
        const auto nonce = ++nonce_;
        sessions::FrozenFile file;
        const int leaf = std::snprintf(file.path.data(), file.path.size(), "/export-%016llx-%08x.csv",
            static_cast<unsigned long long>(id), nonce);
        const int destination = std::snprintf(public_.data(), public_.size(), "%s%s",
            io_.sessions_.data(), file.path.data());
        const int temporary = std::snprintf(temporary_.data(), temporary_.size(), "%s/export-%016llx-%08x.part",
            io_.persistent_.data(), static_cast<unsigned long long>(id), nonce);
        if (leaf <= 0 || destination <= 0 || temporary <= 0 ||
            static_cast<std::size_t>(leaf) >= file.path.size() ||
            static_cast<std::size_t>(destination) >= public_.size() ||
            static_cast<std::size_t>(temporary) >= temporary_.size()) return false;
        FieldStorageIo::Lease lease(io_, io_.media_generation());
        if (!lease) return false;
        struct stat existing{};
        if (inspect_path(public_.data(), &existing) == 0) continue;
        if (errno != ENOENT) return false;
        const int fd = ::open(temporary_.data(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (fd < 0) { if (errno == EEXIST) continue; return false; }
        temporary_owned_ = true; public_owned_ = false; expected_ = file;
        run_id_ = id; media_ = io_.media_generation(); privacy_revision_ = policy_.revision();
        bytes_ = 0; crc_ = 0xffffffffu; state_ = ExportState::writing;
        if (::close(fd) != 0) { state_ = ExportState::fault; return false; }
        output = file; return true;
    }
    return false;
}
bool FieldWorkerFiles::write_export(const std::uint8_t* bytes, std::size_t size) {
    if (state_ != ExportState::writing || !current() || (!bytes && size) ||
        size > io_.config_.maximum_file_bytes - bytes_) return false;
    if (!size) return true;
    const auto written = io_.path_write(temporary_.data(), bytes_, bytes, size);
    crc_ = update_crc(crc_, bytes, written); bytes_ += written;
    if (written != size || !current()) { state_ = ExportState::fault; return false; }
    return true;
}
bool FieldWorkerFiles::sync_path(const char* path) {
    FieldStorageIo::Lease lease(io_, media_);
    if (!lease) return false;
    struct stat stat{};
    if (inspect_path(path, &stat) != 0 || !S_ISREG(stat.st_mode) || stat.st_nlink > 1) return false;
    const int fd = ::open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    const auto synced = ::fsync(fd), closed = ::close(fd);
    return synced == 0 && closed == 0;
}
bool FieldWorkerFiles::sync_directory(const char* path) {
#if defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32)
    // Pinned FAT f_rename/f_unlink sync_fs their namespace updates. Opening a
    // directory as a regular file to fsync is not supported by that VFS.
    (void)path; return true;
#else
    FieldStorageIo::Lease lease(io_, media_);
    if (!lease) return false;
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return false;
    const auto synced = ::fsync(fd), closed = ::close(fd);
    return synced == 0 && closed == 0;
#endif
}
bool FieldWorkerFiles::seal_export() {
    if (state_ != ExportState::writing || !current() || !temporary_owned_ || !sync_path(temporary_.data()))
        return false;
    if (!current()) return false;
    expected_.bytes = bytes_; expected_.crc32 = ~crc_; state_ = ExportState::sealed;
    return true;
}
bool FieldWorkerFiles::verify(const char* path, std::uint64_t size, std::uint32_t crc) {
    std::uint64_t actual = 0;
    if (!io_.path_size(path, actual, false) || actual != size) return false;
    std::uint32_t checksum = 0xffffffffu;
    std::array<std::uint8_t, 512> bytes{};
    for (std::uint64_t at = 0; at < size;) {
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(bytes.size(), size - at));
        if (!current() || io_.path_read(path, at, bytes.data(), count) != count) return false;
        checksum = update_crc(checksum, bytes.data(), count); at += count;
    }
    return current() && ~checksum == crc;
}
bool FieldWorkerFiles::commit_export(const upload_flow::Run& run) {
    if (state_ != ExportState::sealed || !temporary_owned_ || !current() ||
        !run.privacy_checked || !run.eligible_rows || run.id != run_id_ ||
        run.privacy_revision != privacy_revision_ || run.file.path != expected_.path ||
        run.file.bytes != expected_.bytes || run.file.crc32 != expected_.crc32 ||
        !verify(temporary_.data(), run.file.bytes, run.file.crc32)) return false;
    {
        FieldStorageIo::Lease lease(io_, media_);
        if (!lease || !current()) return false;
#if defined(ESP_PLATFORM) || defined(ARDUINO_ARCH_ESP32)
        // Pinned IDF FAT VFS delegates directly to f_rename, which fails with
        // FR_EXIST instead of replacing a destination. Never use FAT link(),
        // whose implementation copies the whole file under one VFS call.
        if (::rename(temporary_.data(), public_.data()) != 0) return false;
        public_owned_ = true; temporary_owned_ = false;
#else
        // link is atomic no-replace on the host. rename() would overwrite.
        if (::link(temporary_.data(), public_.data()) != 0) return false;
        public_owned_ = true;
        if (::unlink(temporary_.data()) != 0) { state_ = ExportState::fault; return false; }
        temporary_owned_ = false;
#endif
    }
    if (!current() || !sync_path(public_.data()) || !sync_directory(io_.sessions_.data()) ||
        !sync_directory(io_.persistent_.data()) || !current()) {
        state_ = ExportState::fault; return false;
    }
    // The confirmed, durable public file is now the user's file, not cleanup
    // ownership. A later abort/cancel must never remove it.
    public_owned_ = false; forget_export(); return true;
}
bool FieldWorkerFiles::close(bool cancelled) {
    if (!worker() || !close_csv()) return false;
    if (cancelled) { state_ = ExportState::fault; if (!cleanup()) return false; }
    else if (state_ == ExportState::fault) { if (!cleanup()) return false; }
    else if (state_ == ExportState::writing) return false;
    return io_.close();
}
}
