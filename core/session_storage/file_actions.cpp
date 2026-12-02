// SPDX-License-Identifier: GPL-3.0-only
#include "file_actions.hpp"

namespace field::storage {
bool FileActions::same_file(const FileEntry& a, const FileEntry& b) const noexcept {
    return a.id.run_id == b.id.run_id && a.id.kind == b.id.kind && a.bytes == b.bytes &&
        a.crc32 == b.crc32 && a.media_generation == b.media_generation;
}
PersistentResult FileActions::list(std::uint64_t cursor, FilePage& page) {
    page = {};
    if (state_ != State::idle) return PersistentResult::pending;
    if (!io_.catalogue(cursor, page)) return PersistentResult::io_error;
    if (page.count > page.entries.size() || (!page.finished && page.next == cursor))
        return PersistentResult::corrupt;
    return PersistentResult::ready;
}
PersistentResult FileActions::prepare_delete(FileId id, FileDeleteConfirmation& token) {
    if (state_ != State::idle || !store_.ready()) return PersistentResult::pending;
    if (!id.run_id || static_cast<unsigned>(id.kind) > 2 || nonce_ == UINT64_MAX)
        return PersistentResult::invalid;
    FileEntry entry;
    if (!io_.inspect(id, entry)) return PersistentResult::io_error;
    if (entry.id.run_id != id.run_id || entry.id.kind != id.kind || !entry.media_generation)
        return PersistentResult::corrupt;
    prepared_ = {entry, store_.revision(), ++nonce_};
    token = prepared_; return PersistentResult::ready;
}
PersistentResult FileActions::confirm_delete(const FileDeleteConfirmation& token, bool confirmed) {
    if (!confirmed) return PersistentResult::confirmation_required;
    if (state_ != State::idle || !token.nonce || token.nonce != prepared_.nonce ||
        token.store_revision != store_.revision() || token.store_revision != prepared_.store_revision ||
        !same_file(token.file, prepared_.file)) return PersistentResult::stale_revision;
    FileEntry current;
    if (!io_.inspect(token.file.id, current)) return PersistentResult::io_error;
    if (!same_file(current, token.file)) { prepared_ = {}; return PersistentResult::stale_revision; }
    cancelled_ = false;
    // CSV/backup deletion must not erase an independent journal's retained data.
    if (token.file.id.kind != ManagedFileKind::journal) {
        state_ = State::removing; return PersistentResult::pending;
    }
    const auto run_token = store_.prepare_delete(token.file.id.run_id);
    const auto result = store_.confirm_delete(run_token, true);
    if (result != PersistentResult::pending) return result;
    state_ = State::rebuilding;
    return PersistentResult::pending;
}
PersistentResult FileActions::tick(std::size_t budget) {
    if (state_ == State::idle) return PersistentResult::cancelled;
    if (state_ == State::rebuilding) {
        const auto result = store_.recovery_tick(budget);
        if (result != PersistentResult::ready) return result;
        state_ = State::removing;
    }
    if (cancelled_) { state_ = State::idle; prepared_ = {}; return PersistentResult::cancelled; }
    FileEntry current;
    if (!io_.inspect(prepared_.file.id, current)) return PersistentResult::io_error;
    if (!same_file(current, prepared_.file)) {
        state_ = State::idle; prepared_ = {}; return PersistentResult::stale_revision;
    }
    const auto removed = io_.remove(current.id);
    state_ = State::idle; prepared_ = {};
    return removed ? PersistentResult::finished : PersistentResult::io_error;
}
void FileActions::cancel() noexcept {
    cancelled_ = true;
    // A committed tombstone/rebuild cannot be rolled back by cancellation.
    // Finish rebuilding, but never remove a source after a late cancellation.
    if (state_ == State::removing) { state_ = State::idle; prepared_ = {}; }
}
}
