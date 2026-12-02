// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "flow.hpp"
#include "session_storage/journal.hpp"
#include "wardrive/csv.hpp"
#include <optional>

namespace field::upload_flow {
class ExportIo {
public:
    virtual ~ExportIo() = default;
    virtual bool begin_export(std::uint64_t run_id, sessions::FrozenFile& created) = 0;
    virtual upload::Read journal_read(std::uint8_t*, std::size_t) = 0;
    virtual bool csv_write(const std::uint8_t*, std::size_t) = 0;
    virtual bool finish_export() = 0;
    virtual void abort_export() = 0;
};
class Exporter {
public:
    Exporter(ExportIo&, const wardrive::PrivacyPolicy&, wardrive::MemoryResource memory = {},
             storage::ByteAllocator bytes = {});
    bool begin(std::uint64_t run_id);
    Step tick(Run& result);
    void cancel();
    const Run& progress() const { return run_; }
private:
    ExportIo& io_;
    const wardrive::PrivacyPolicy& privacy_;
    wardrive::ObservationStore row_store_;
    std::optional<wardrive::PrivacySnapshot> privacy_snapshot_;
    storage::ByteAllocator bytes_;
    std::optional<storage::JournalReader> reader_;
    Run run_{};
    std::uint32_t crc_{0xffffffffU};
    bool active_{false}, header_written_{false};
    static bool observation(void*, const wardrive::Observation&);
    bool write(std::string_view);
};
} // namespace field::upload_flow
