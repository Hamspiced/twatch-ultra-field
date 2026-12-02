// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "persistent.hpp"

namespace field::storage {
enum class ManagedFileKind : std::uint8_t { journal, csv, private_backup };
struct FileId {
    std::uint64_t run_id = 0;
    ManagedFileKind kind = ManagedFileKind::journal;
};
struct FileEntry {
    FileId id;
    std::uint64_t bytes = 0, media_generation = 0;
    std::uint32_t crc32 = 0;
    bool interrupted = false;
};
struct FilePage {
    std::array<FileEntry, 8> entries{};
    std::size_t count = 0;
    std::uint64_t next = 0;
    bool finished = false;
};
// Worker adapter resolves IDs to its fixed namespace. No caller-controlled path
// is ever accepted. media_generation changes on card removal/replacement.
class FileIo {
public:
    virtual ~FileIo() = default;
    virtual bool catalogue(std::uint64_t cursor, FilePage&) = 0;
    virtual bool inspect(FileId, FileEntry&) = 0;
    virtual bool remove(FileId) = 0;
};
struct FileDeleteConfirmation {
    FileEntry file;
    std::uint64_t store_revision = 0, nonce = 0;
};
class FileActions {
public:
    FileActions(FileIo& io, PersistentStore& store) : io_(io), store_(store) {}
    PersistentResult list(std::uint64_t cursor, FilePage&);
    PersistentResult prepare_delete(FileId, FileDeleteConfirmation&);
    PersistentResult confirm_delete(const FileDeleteConfirmation&, bool explicitly_confirmed);
    PersistentResult tick(std::size_t recovery_record_budget);
    void cancel() noexcept;
private:
    enum class State { idle, rebuilding, removing };
    FileIo& io_;
    PersistentStore& store_;
    FileDeleteConfirmation prepared_{};
    std::uint64_t nonce_ = 0;
    State state_ = State::idle;
    bool cancelled_ = false;
    bool same_file(const FileEntry&, const FileEntry&) const noexcept;
};
}
