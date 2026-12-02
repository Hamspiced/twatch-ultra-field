// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "session_storage/file_actions.hpp"
#include <array>

namespace field::arduino {
struct StorageIoHooks {
    void* context = nullptr;
    bool (*in_worker)(void*) = nullptr;
    bool (*try_spi)(void*, std::uint32_t timeout_ms) = nullptr;
    void (*release_spi)(void*) = nullptr;
    bool (*card_present)(void*) = nullptr;
    bool (*mounted)(void*) = nullptr;
    std::uint64_t (*media_generation)(void*) = nullptr;
    void (*yield_worker)(void*) = nullptr;
};
struct StorageIoConfig {
    const char* persistent_directory = "/sd/field";
    const char* session_directory = "/sd";
    std::uint32_t spi_timeout_ms = 5;
    std::uint64_t maximum_file_bytes = 1024ull * 1024 * 1024;
    std::size_t catalogue_entries_per_call = 32;
    storage::ByteAllocator journal_allocator{};
};
enum class StorageIoError {
    none, wrong_context, unavailable, lease_timeout, media_changed,
    invalid_path, bounds, io, allocation
};
// Uses POSIX operations provided by ESP-IDF's mounted VFS, not Arduino File
// virtual-hole tricks. This object never mounts/unmounts or creates any task.
// The logger worker must own the mounted namespace throughout an operation.
// Each <=512-byte file operation takes/releases its own finite SPI lease and
// yields after release. ftruncate shrinks in place; gaps are zero-filled in
// bounded chunks without copying a whole file or trusting FAT hole contents.
// Catalogue keeps one DIR cursor across pages. Before destroying this object,
// retiring its worker, or unmounting, close() must acknowledge handle release.
// Closing invalidates catalogue cursors; start a new catalogue with cursor0.
class FieldStorageIo final : public storage::PersistentIo, public storage::FileIo {
public:
    FieldStorageIo(StorageIoHooks, StorageIoConfig = {});
    FieldStorageIo(const FieldStorageIo&) = delete;
    FieldStorageIo& operator=(const FieldStorageIo&) = delete;
    bool initialize(); // Worker-only, after parent has mounted/powered the SD.
    bool close(); // Worker retirement gate; retry finite lease failure.
    bool resources_open() const noexcept { return directory_ != nullptr; }
    bool size(storage::Stream, std::uint64_t&) override;
    std::size_t read_at(storage::Stream, std::uint64_t, std::uint8_t*, std::size_t) override;
    std::size_t write_at(storage::Stream, std::uint64_t, const std::uint8_t*, std::size_t) override;
    bool truncate(storage::Stream, std::uint64_t) override;
    bool sync(storage::Stream) override;
    bool catalogue(std::uint64_t cursor, storage::FilePage&) override;
    bool inspect(storage::FileId, storage::FileEntry&) override;
    bool remove(storage::FileId) override;
    // Caller freezes/quiesces the selected source for the import transaction.
    // Private backup bytes are deliberately excluded from public import streams.
    storage::ReadResult read_source(storage::FileId, std::uint64_t& position,
                                   std::uint8_t*, std::size_t capacity);
    StorageIoError error() const noexcept { return error_; }
    std::uint64_t media_generation() const noexcept { return media_; }
private:
    friend class FieldWorkerFiles;
    class Lease {
    public:
        Lease(FieldStorageIo&, std::uint64_t expected_media, bool cleanup = false);
        ~Lease();
        explicit operator bool() const noexcept { return held_; }
    private:
        FieldStorageIo& owner_;
        bool held_ = false;
    };
    StorageIoHooks hooks_;
    StorageIoConfig config_;
    std::array<char, 192> persistent_{}, sessions_{};
    StorageIoError error_ = StorageIoError::none;
    std::uint64_t media_ = 0, catalogue_media_ = 0;
    void* directory_ = nullptr;
    std::uint64_t catalogue_next_ = 0;
    bool initialized_ = false;
    using Path = std::array<char, 256>;
    bool stream_path(storage::Stream, Path&);
    bool file_path(storage::FileId, Path&);
    bool path_size(const char*, std::uint64_t&, bool missing_ok);
    std::size_t path_read(const char*, std::uint64_t, std::uint8_t*, std::size_t);
    std::size_t path_write(const char*, std::uint64_t, const std::uint8_t*, std::size_t);
    bool zero_to(const char*, std::uint64_t target_size);
    bool prepared();
    static bool root_path(const char*, std::array<char, 192>&);
    static bool parse_name(const char*, storage::FileId&);
};
}
