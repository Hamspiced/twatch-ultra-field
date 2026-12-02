// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_storage_io.hpp"
#include "field_ui/worker_owner.hpp"

namespace field::arduino {
// Same resident SD worker owner as FieldStorageIo. A sealed private preview may
// survive task dormancy, but never an open file descriptor. Only the UI owner's
// explicit confirmation path invokes commit_export(); nonce/CRC/length/policy
// and media are independently revalidated here. No user-supplied paths.
class FieldWorkerFiles final : public field_ui::WorkerFiles {
public:
    FieldWorkerFiles(FieldStorageIo& io, const wardrive::PrivacyPolicy& policy,
                     std::uint32_t nonce_seed = 0) : io_(io), policy_(policy), nonce_(nonce_seed) {}
    bool initialize() override;
    std::uint64_t media_generation() const override { return io_.media_generation(); }
    bool open_csv(storage::FileId) override;
    storage::ReadResult read_csv(std::uint8_t*, std::size_t) override;
    bool close_csv() override;
    bool begin_export(std::uint64_t, sessions::FrozenFile&) override;
    bool write_export(const std::uint8_t*, std::size_t) override;
    bool seal_export() override;
    bool commit_export(const upload_flow::Run&) override;
    void abort_export() override;
    bool close(bool cancelled) override;
    bool cleanup_abandoned() const noexcept { return abandoned_; }
private:
    enum class ExportState { idle, writing, sealed, fault };
    FieldStorageIo& io_;
    const wardrive::PrivacyPolicy& policy_;
    FieldStorageIo::Path temporary_{}, public_{};
    sessions::FrozenFile expected_{};
    storage::FileEntry source_{};
    std::uint64_t source_position_ = 0, run_id_ = 0, media_ = 0, privacy_revision_ = 0;
    std::uint64_t bytes_ = 0;
    std::uint32_t source_crc_ = 0xffffffffu, crc_ = 0xffffffffu, nonce_ = 0;
    ExportState state_ = ExportState::idle;
    bool csv_open_ = false, temporary_owned_ = false, public_owned_ = false, abandoned_ = false;
    bool worker() const;
    bool current() const;
    bool verify(const char*, std::uint64_t, std::uint32_t);
    bool sync_path(const char*);
    bool sync_directory(const char*);
    bool cleanup();
    bool remove_owned(FieldStorageIo::Path&, bool&);
    void forget_export() noexcept;
};
}
