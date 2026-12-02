// SPDX-License-Identifier: GPL-3.0-only
#include "exporter.hpp"

namespace field::upload_flow {
Exporter::Exporter(ExportIo& io, const wardrive::PrivacyPolicy& privacy,
    wardrive::MemoryResource memory, storage::ByteAllocator bytes)
    : io_(io), privacy_(privacy), row_store_(1, memory), bytes_(bytes) {}
bool Exporter::begin(std::uint64_t id) {
    if (active_) return false;
    run_ = {}; run_.id = id; crc_ = 0xffffffffU; header_written_ = false;
    privacy_snapshot_.emplace(privacy_);
    run_.privacy_revision = privacy_snapshot_->revision();
    if (!io_.begin_export(id, run_.file)) { io_.abort_export(); return false; }
    reader_.emplace(storage::Limits{}, observation, this, bytes_);
    active_ = true;
    return true;
}
bool Exporter::write(std::string_view text) {
    if (!privacy_snapshot_ || !privacy_snapshot_->current(privacy_)) return false;
    if (!io_.csv_write(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())) return false;
    for (unsigned char c : text) {
        crc_ ^= c;
        for (unsigned i = 0; i < 8; ++i) crc_ = (crc_ >> 1) ^ (0xedb88320U & (0U - (crc_ & 1)));
    }
    run_.file.bytes += text.size();
    return true;
}
bool Exporter::observation(void* context, const wardrive::Observation& observation) {
    auto& self = *static_cast<Exporter*>(context);
    if (!self.privacy_snapshot_ || !self.privacy_snapshot_->current(self.privacy_)) return false;
    const auto& privacy = self.privacy_snapshot_->policy();
    self.row_store_.clear();
    if (self.row_store_.ingest(observation, observation.observed_ms, privacy) != wardrive::IngestResult::Inserted) {
        ++self.run_.skipped_rows; return true;
    }
    if (!privacy.uploadable(self.row_store_.contacts().front().latest)) {
        ++self.run_.skipped_rows; return true;
    }
    bool first = true;
    const auto result = wardrive::export_csv(self.row_store_, privacy, [&self, &first](std::string_view chunk) {
        if (first) {
            first = false;
            if (self.header_written_) return true;
            self.header_written_ = true;
        }
        return self.write(chunk);
    }, wardrive::ExportMode::Upload);
    if (!result.ok) return false;
    self.run_.eligible_rows += result.rows;
    return true;
}
Step Exporter::tick(Run& result) {
    if (!active_) return Step::error;
    if (!privacy_snapshot_ || !privacy_snapshot_->current(privacy_)) { cancel(); return Step::error; }
    std::array<std::uint8_t, 512> bytes{};
    const auto read = io_.journal_read(bytes.data(), bytes.size());
    if (read.bytes > bytes.size() || read.state == upload::IoState::error ||
        (read.bytes && reader_->feed(bytes.data(), read.bytes) != storage::Result::ok)) {
        cancel(); return Step::error;
    }
    if (read.state != upload::IoState::eof) return Step::pending;
    if (reader_->finish() != storage::Result::finished || run_.eligible_rows == 0 || !io_.finish_export()) {
        cancel(); return Step::error;
    }
    if (!privacy_snapshot_->current(privacy_)) { cancel(); return Step::error; }
    run_.file.crc32 = ~crc_; run_.privacy_checked = true;
    active_ = false; reader_.reset(); privacy_snapshot_.reset(); result = run_;
    return Step::ready;
}
void Exporter::cancel() {
    io_.abort_export(); reader_.reset(); privacy_snapshot_.reset();
    run_.privacy_checked = false; active_ = false;
}
} // namespace field::upload_flow
