// SPDX-License-Identifier: GPL-3.0-only
#include "persistent.hpp"
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace field::storage {
namespace {
constexpr std::size_t index_bytes = 128, envelope_bytes = 12;
std::uint64_t get(const std::uint8_t* p, unsigned bytes) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value |= std::uint64_t(p[i]) << (8 * i);
    return value;
}
void put(std::uint8_t* p, std::uint64_t value, unsigned bytes) {
    for (unsigned i = 0; i < bytes; ++i) p[i] = static_cast<std::uint8_t>(value >> (8 * i));
}
std::uint32_t crc(const std::uint8_t* p, std::size_t size, std::size_t skip) {
    std::uint32_t value = 0xffffffffu;
    for (std::size_t i = 0; i < size; ++i) {
        if (i >= skip && i < skip + 4) continue;
        value ^= p[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            value = (value >> 1) ^ (0xedb88320u & (0u - (value & 1)));
    }
    return ~value;
}
std::uint64_t hash(std::uint64_t run, unsigned type, std::string_view key) {
    std::uint64_t h = 14695981039346656037ull;
    const auto byte = [&](std::uint8_t b) { h = (h ^ b) * 1099511628211ull; };
    for (unsigned i = 0; i < 8; ++i) byte(static_cast<std::uint8_t>(run >> (i * 8)));
    byte(static_cast<std::uint8_t>(type));
    for (char c : key) byte(static_cast<std::uint8_t>(c));
    return h;
}
char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 'a' - 'A') : c; }
bool contains(std::string_view value, std::string_view needle) {
    return std::search(value.begin(), value.end(), needle.begin(), needle.end(),
        [](char a, char b) { return lower(a) == lower(b); }) != value.end();
}
}
PersistentStore::PersistentStore(PersistentIo& io, PersistentConfig config)
    : io_(io), config_(config), frame_(config.allocator) {
    if (config.index_slots < 8 || config.index_slots > 1048576 ||
        config.limits.max_payload_bytes > 65536) throw std::invalid_argument("invalid persistent bounds");
    config_.limits.write_version = 2;
    frame_.resize(envelope_bytes + 12 + config.limits.max_payload_bytes);
    decoded_.key.reserve(config.limits.max_text_bytes);
    decoded_.name.reserve(config.limits.max_text_bytes);
    decoded_.auth.reserve(config.limits.max_text_bytes);
    decoder_.emplace(config_.limits, decoded, this, config.allocator);
    encoder_.emplace(config_.limits, encoded, this, config.allocator);
}
bool PersistentStore::decoded(void* context, const wardrive::Observation& o) {
    auto& self = *static_cast<PersistentStore*>(context);
    self.decoded_ = o; self.decoded_valid_ = true; return true;
}
bool PersistentStore::encoded(void* context, const std::uint8_t* bytes, std::size_t size) {
    auto& self = *static_cast<PersistentStore*>(context);
    if (size > self.frame_.size() - envelope_bytes) return false;
    std::memcpy(self.frame_.data() + envelope_bytes, bytes, size);
    self.encoded_size_ = size; return true;
}
PersistentResult PersistentStore::read_record(std::uint64_t offset, std::uint64_t& run, std::size_t& bytes) {
    partial_tail_ = false;
    std::uint64_t size = 0;
    if (!io_.size(Stream::records, size)) return PersistentResult::io_error;
    if (offset == size) return PersistentResult::finished;
    if (offset > size) return PersistentResult::corrupt;
    if (size - offset < 16) { partial_tail_ = true; return PersistentResult::corrupt; }
    auto* p = frame_.data();
    if (io_.read_at(Stream::records, offset, p, 16) != 16) return PersistentResult::io_error;
    run = get(p, 8);
    if (!run) return PersistentResult::corrupt;
    decoded_valid_ = false;
    if (std::memcmp(p + 12, "DEL2", 4) == 0) {
        bytes = 16;
    } else {
        if (std::memcmp(p + 12, "WSJ1", 4) != 0) return PersistentResult::corrupt;
        if (size - offset < 24) { partial_tail_ = true; return PersistentResult::corrupt; }
        if (io_.read_at(Stream::records, offset + 16, p + 16, 8) != 8) return PersistentResult::io_error;
        const auto payload = get(p + 16, 4);
        if (payload < 84 || payload > config_.limits.max_payload_bytes) return PersistentResult::corrupt;
        if (payload + 24 > size - offset) { partial_tail_ = true; return PersistentResult::corrupt; }
        bytes = 24 + static_cast<std::size_t>(payload);
        if (io_.read_at(Stream::records, offset + 24, p + 24, payload) != payload) return PersistentResult::io_error;
        decoder_->reset();
        if (decoder_->feed(p + 12, bytes - 12) != Result::ok ||
            decoder_->finish() != Result::finished || !decoded_valid_) return PersistentResult::corrupt;
    }
    if (get(p + 8, 4) != crc(p, bytes, 8)) return PersistentResult::corrupt;
    return PersistentResult::ok;
}
PersistentResult PersistentStore::read_index(Stream stream, std::uint32_t slot, IndexRow& row, bool& occupied) {
    std::uint64_t size;
    if (!io_.size(stream, size)) return PersistentResult::io_error;
    const auto offset = std::uint64_t(slot) * index_bytes;
    if (offset >= size) { occupied = false; return PersistentResult::ok; }
    if (size - offset < index_bytes) return PersistentResult::corrupt;
    std::array<std::uint8_t, index_bytes> bytes{};
    if (io_.read_at(stream, offset, bytes.data(), bytes.size()) != bytes.size()) return PersistentResult::io_error;
    if (std::all_of(bytes.begin(), bytes.end(), [](auto b) { return b == 0; })) {
        occupied = false; return PersistentResult::ok;
    }
    if (std::memcmp(bytes.data(), "IDX2", 4) || get(bytes.data() + 4, 4) != crc(bytes.data(), bytes.size(), 4))
        return PersistentResult::corrupt;
    occupied = true; row = {};
    row.type = bytes[8]; row.key_size = bytes[9];
    if ((row.type > 2 && row.type != 255) || row.key_size > 64 ||
        (row.type == 255 && row.key_size != 0)) return PersistentResult::corrupt;
    row.run_id = get(bytes.data() + 16, 8);
    row.first = get(bytes.data() + 24, 8); row.latest = get(bytes.data() + 32, 8);
    row.sightings = get(bytes.data() + 40, 8);
    std::memcpy(row.key.data(), bytes.data() + 48, row.key_size);
    row.first_ms = get(bytes.data() + 112, 8); row.latest_ms = get(bytes.data() + 120, 8);
    return PersistentResult::ok;
}
bool PersistentStore::write_index(Stream stream, std::uint32_t slot, const IndexRow& row) {
    std::array<std::uint8_t, index_bytes> b{};
    std::memcpy(b.data(), "IDX2", 4); b[8] = row.type; b[9] = row.key_size;
    put(b.data() + 16, row.run_id, 8); put(b.data() + 24, row.first, 8);
    put(b.data() + 32, row.latest, 8); put(b.data() + 40, row.sightings, 8);
    std::memcpy(b.data() + 48, row.key.data(), row.key_size);
    put(b.data() + 112, row.first_ms, 8); put(b.data() + 120, row.latest_ms, 8);
    put(b.data() + 4, crc(b.data(), b.size(), 4), 4);
    return io_.write_at(stream, std::uint64_t(slot) * index_bytes, b.data(), b.size()) == b.size();
}
PersistentResult PersistentStore::update_index(Stream stream, std::uint64_t run, std::uint64_t offset) {
    const auto& o = decoded_;
    const auto start = hash(run, static_cast<unsigned>(o.type), o.key) % config_.index_slots;
    for (std::uint32_t n = 0; n < config_.index_slots; ++n) {
        const auto slot = static_cast<std::uint32_t>((start + n) % config_.index_slots);
        IndexRow row; bool occupied;
        const auto result = read_index(stream, slot, row, occupied);
        if (result != PersistentResult::ok) return result;
        if (occupied && !(row.run_id == run && row.type == static_cast<unsigned>(o.type) &&
            std::string_view(row.key.data(), row.key_size) == o.key)) continue;
        if (!occupied) {
            row.type = static_cast<std::uint8_t>(o.type); row.key_size = static_cast<std::uint8_t>(o.key.size());
            std::copy(o.key.begin(), o.key.end(), row.key.begin());
            row.run_id = run; row.first = row.latest = offset;
            row.first_ms = row.latest_ms = o.observed_ms;
        }
        if (o.observed_ms < row.first_ms) { row.first = offset; row.first_ms = o.observed_ms; }
        if (o.observed_ms >= row.latest_ms) { row.latest = offset; row.latest_ms = o.observed_ms; }
        ++row.sightings;
        return write_index(stream, slot, row) ? PersistentResult::ok : PersistentResult::io_error;
    }
    return PersistentResult::disk_table_full;
}
PersistentResult PersistentStore::deleted_run(std::uint64_t run, bool& deleted) {
    const auto start = hash(run, 255, {}) % config_.index_slots;
    deleted = false;
    for (std::uint32_t n = 0; n < config_.index_slots; ++n) {
        IndexRow row; bool occupied;
        const auto result = read_index(Stream::run_index,
            static_cast<std::uint32_t>((start + n) % config_.index_slots), row, occupied);
        if (result != PersistentResult::ok) return result;
        if (!occupied) return PersistentResult::ok;
        if (row.run_id == run && row.type == 255) { deleted = true; return PersistentResult::ok; }
    }
    return PersistentResult::ok;
}
PersistentResult PersistentStore::add_deleted_run(std::uint64_t run) {
    const auto start = hash(run, 255, {}) % config_.index_slots;
    for (std::uint32_t n = 0; n < config_.index_slots; ++n) {
        const auto slot = static_cast<std::uint32_t>((start + n) % config_.index_slots);
        IndexRow row; bool occupied;
        const auto result = read_index(Stream::run_index, slot, row, occupied);
        if (result != PersistentResult::ok) return result;
        if (occupied && !(row.type == 255 && row.run_id == run)) continue;
        row = {}; row.type = 255; row.run_id = run;
        return write_index(Stream::run_index, slot, row) ? PersistentResult::ok : PersistentResult::io_error;
    }
    return PersistentResult::disk_table_full;
}
PersistentResult PersistentStore::checkpoint() {
    std::array<std::uint8_t, 32> b{};
    std::memcpy(b.data(), "WPC2", 4); put(b.data() + 8, valid_bytes_, 8);
    put(b.data() + 16, revision_, 8); put(b.data() + 24, config_.index_slots, 4);
    put(b.data() + 4, crc(b.data(), b.size(), 4), 4);
    if (!io_.sync(Stream::lifetime_index) || !io_.sync(Stream::run_index) ||
        io_.write_at(Stream::checkpoint, 0, b.data(), b.size()) != b.size() ||
        !io_.truncate(Stream::checkpoint, b.size()) || !io_.sync(Stream::checkpoint)) return PersistentResult::io_error;
    return PersistentResult::ok;
}
PersistentResult PersistentStore::begin_recovery() {
    cancel(); ready_ = false; recovering_ = false; delete_ = {};
    if (!io_.size(Stream::records, recovery_size_) ||
        !io_.truncate(Stream::lifetime_index, 0) || !io_.truncate(Stream::run_index, 0)) return PersistentResult::io_error;
    std::uint64_t checkpoint_size = 0;
    if (!io_.size(Stream::checkpoint, checkpoint_size)) return PersistentResult::io_error;
    if (checkpoint_size >= 32) {
        std::array<std::uint8_t, 32> b{};
        if (io_.read_at(Stream::checkpoint, 0, b.data(), b.size()) != b.size()) return PersistentResult::io_error;
        if (!std::memcmp(b.data(), "WPC2", 4) && get(b.data() + 4, 4) == crc(b.data(), b.size(), 4))
            revision_ = std::max(revision_, get(b.data() + 16, 8));
    }
    if (revision_ == UINT64_MAX) return PersistentResult::invalid;
    ++revision_; valid_bytes_ = 0; recovery_second_pass_ = false; recovering_ = true;
    return PersistentResult::pending;
}
PersistentResult PersistentStore::recovery_tick(std::size_t budget) {
    if (!recovering_) return PersistentResult::needs_recovery;
    if (!budget) return PersistentResult::pending;
    for (std::size_t n = 0; n < budget; ++n) {
        if (valid_bytes_ == recovery_size_) {
            if (!recovery_second_pass_) {
                recovery_second_pass_ = true; valid_bytes_ = 0; continue;
            }
            if (!io_.sync(Stream::records)) return PersistentResult::io_error;
            const auto result = checkpoint();
            if (result != PersistentResult::ok) return result;
            ready_ = true; recovering_ = false; return PersistentResult::ready;
        }
        std::uint64_t run; std::size_t bytes = 0;
        auto result = read_record(valid_bytes_, run, bytes);
        if (result == PersistentResult::corrupt && partial_tail_ && !recovery_second_pass_) {
            // Retain exact CRC-valid prefix. Caller retains the original journal
            // import; only this service's damaged canonical tail is truncated.
            if (!io_.truncate(Stream::records, valid_bytes_)) return PersistentResult::io_error;
            recovery_size_ = valid_bytes_; continue;
        }
        if (result != PersistentResult::ok) return result;
        if (!recovery_second_pass_ && !decoded_valid_) result = add_deleted_run(run);
        if (recovery_second_pass_ && decoded_valid_) {
            bool deleted;
            result = deleted_run(run, deleted);
            if (result == PersistentResult::ok && !deleted) {
                result = update_index(Stream::lifetime_index, 0, valid_bytes_);
                if (result == PersistentResult::ok) result = update_index(Stream::run_index, run, valid_bytes_);
            }
        }
        if (result != PersistentResult::ok) return result;
        valid_bytes_ += bytes;
    }
    return PersistentResult::pending;
}
PersistentResult PersistentStore::append_frame(std::uint64_t run, const std::uint8_t* bytes, std::size_t size) {
    if (revision_ == UINT64_MAX) return PersistentResult::invalid;
    if (bytes != frame_.data() + 12) std::memmove(frame_.data() + 12, bytes, size);
    put(frame_.data(), run, 8); put(frame_.data() + 8, crc(frame_.data(), size + 12, 8), 4);
    ready_ = false;
    if (io_.write_at(Stream::records, valid_bytes_, frame_.data(), size + 12) != size + 12 ||
        !io_.sync(Stream::records)) return PersistentResult::io_error;
    const auto offset = valid_bytes_; valid_bytes_ += size + 12; ++revision_;
    auto result = update_index(Stream::lifetime_index, 0, offset);
    if (result == PersistentResult::ok) result = update_index(Stream::run_index, run, offset);
    if (result == PersistentResult::ok) result = checkpoint();
    if (result == PersistentResult::ok) ready_ = true;
    return result;
}
PersistentResult PersistentStore::append(std::uint64_t run, const wardrive::Observation& input,
                                         const wardrive::PrivacyPolicy& privacy) {
    if (!ready_) return PersistentResult::needs_recovery;
    if (!run) return PersistentResult::invalid;
    decoded_ = input;
    if (!wardrive::normalize(decoded_, input.observed_ms)) return PersistentResult::invalid;
    if (!privacy.allows(decoded_)) return PersistentResult::filtered;
    bool deleted;
    const auto result = deleted_run(run, deleted);
    if (result != PersistentResult::ok) return result;
    if (deleted) return PersistentResult::invalid;
    if (encoder_->append(decoded_) != Result::ok) return PersistentResult::invalid;
    return append_frame(run, frame_.data() + 12, encoded_size_);
}
PersistentResult PersistentStore::begin_query(Query query, const wardrive::PrivacyPolicy& privacy) {
    if (!ready_) return PersistentResult::needs_recovery;
    if (query.type < -1 || query.type > 2 || query.minimum_rssi < -127 ||
        query.minimum_rssi > 0 || query.channel < 0 || query.channel > 233 ||
        query.text.back() != 0 || query.cursor.slot > config_.index_slots ||
        query.cursor.record_offset > valid_bytes_) return PersistentResult::invalid;
    if ((query.cursor.store_revision && query.cursor.store_revision != revision_) ||
        (query.cursor.privacy_revision && query.cursor.privacy_revision != privacy.revision())) return PersistentResult::stale_revision;
    query.cursor.store_revision = revision_; query.cursor.privacy_revision = privacy.revision();
    query_ = query; querying_ = true; statistics_ = false; return PersistentResult::pending;
}
bool PersistentStore::matches(const IndexRow& row, const wardrive::PrivacyPolicy& privacy) const {
    const auto& o = decoded_;
    return row.type <= 2 && (query_.type < 0 || row.type == query_.type) &&
        (!query_.run_id || row.run_id == query_.run_id) &&
        (!query_.channel || o.channel == query_.channel) && o.rssi >= query_.minimum_rssi &&
        (!query_.located_only || o.location.has_value()) && privacy.allows(o) &&
        (query_.text[0] == 0 || contains(o.key, query_.text.data()) || contains(o.name, query_.text.data()));
}
PersistentResult PersistentStore::query_tick(Page& page, const wardrive::PrivacyPolicy& privacy, std::size_t budget) {
    page.count = 0; page.finished = false;
    if (!querying_) return PersistentResult::cancelled;
    if (statistics_) return PersistentResult::invalid;
    if (!ready_) return PersistentResult::needs_recovery;
    if (query_.cursor.store_revision != revision_ || query_.cursor.privacy_revision != privacy.revision()) {
        querying_ = false; return PersistentResult::stale_revision;
    }
    if (query_.history) {
        for (std::size_t n = 0; n < budget && query_.cursor.record_offset < valid_bytes_; ++n) {
            std::uint64_t run; std::size_t bytes = 0;
            auto result = read_record(query_.cursor.record_offset, run, bytes);
            if (result != PersistentResult::ok) return result;
            query_.cursor.record_offset += bytes;
            if (!decoded_valid_ || (query_.run_id && query_.run_id != run)) continue;
            bool deleted;
            result = deleted_run(run, deleted);
            if (result != PersistentResult::ok) return result;
            IndexRow identity;
            identity.run_id = run; identity.type = static_cast<std::uint8_t>(decoded_.type);
            if (deleted || !matches(identity, privacy)) continue;
            auto& out = page.rows[page.count++];
            out.latest = decoded_; out.run_id = run; out.sightings = 1;
            out.first_observed_ms = decoded_.observed_ms;
            if (page.count == Page::capacity) break;
        }
        page.next = query_.cursor;
        page.finished = query_.cursor.record_offset == valid_bytes_;
        if (page.finished) querying_ = false;
        return page.count ? PersistentResult::ready : page.finished ? PersistentResult::finished : PersistentResult::pending;
    }
    const auto stream = query_.run_id ? Stream::run_index : Stream::lifetime_index;
    for (std::size_t n = 0; n < budget && query_.cursor.slot < config_.index_slots; ++n) {
        IndexRow row; bool occupied;
        auto result = read_index(stream, query_.cursor.slot++, row, occupied);
        if (result != PersistentResult::ok) return result;
        if (!occupied || row.type == 255 || (query_.run_id && row.run_id != query_.run_id)) continue;
        std::uint64_t run; std::size_t bytes;
        result = read_record(row.latest, run, bytes);
        if (result != PersistentResult::ok) return result;
        if (!decoded_valid_ || !matches(row, privacy)) continue;
        auto& out = page.rows[page.count++];
        out.latest = decoded_; out.run_id = run; out.sightings = row.sightings;
        out.first_observed_ms = row.first_ms;
        if (page.count == Page::capacity) break;
    }
    page.next = query_.cursor;
    page.finished = query_.cursor.slot == config_.index_slots;
    if (page.finished) querying_ = false;
    return page.count ? PersistentResult::ready : page.finished ? PersistentResult::finished : PersistentResult::pending;
}
PersistentResult PersistentStore::begin_statistics(std::uint64_t run, const wardrive::PrivacyPolicy& privacy) {
    Query q; q.run_id = run;
    const auto result = begin_query(q, privacy);
    if (result != PersistentResult::pending) return result;
    statistics_ = true; stats_ = {};
    statistics_phase_ = 0; statistics_offset_ = 0;
    stats_.run_id = run; stats_.store_revision = revision_; stats_.privacy_revision = privacy.revision();
    // Scratch counters live after the durable checkpoint header, never in RAM.
    if (!io_.truncate(Stream::checkpoint, 32)) { cancel(); return PersistentResult::io_error; }
    return result;
}
PersistentResult PersistentStore::count_statistics_run(std::uint64_t run) {
    const auto start = hash(run, 254, {}) % config_.index_slots;
    for (std::uint32_t n = 0; n < config_.index_slots; ++n) {
        const auto slot = (start + n) % config_.index_slots;
        const auto offset = 32 + slot * 24;
        std::uint64_t size = 0;
        if (!io_.size(Stream::checkpoint, size)) return PersistentResult::io_error;
        std::array<std::uint8_t, 24> b{};
        bool occupied = false;
        if (offset < size) {
            if (size - offset < b.size() ||
                io_.read_at(Stream::checkpoint, offset, b.data(), b.size()) != b.size())
                return PersistentResult::io_error;
            occupied = !std::all_of(b.begin(), b.end(), [](auto c) { return c == 0; });
        }
        if (occupied && (std::memcmp(b.data(), "STA2", 4) ||
            get(b.data() + 4, 4) != crc(b.data(), b.size(), 4))) return PersistentResult::corrupt;
        if (occupied && get(b.data() + 8, 8) != run) continue;
        if (!occupied) { ++stats_.runs; std::memcpy(b.data(), "STA2", 4); put(b.data() + 8, run, 8); }
        const auto count = get(b.data() + 16, 8) + 1;
        put(b.data() + 16, count, 8); put(b.data() + 4, crc(b.data(), b.size(), 4), 4);
        if (io_.write_at(Stream::checkpoint, offset, b.data(), b.size()) != b.size()) return PersistentResult::io_error;
        stats_.best_run = std::max(stats_.best_run, count);
        return PersistentResult::ok;
    }
    return PersistentResult::disk_table_full;
}
PersistentResult PersistentStore::statistics_tick(Statistics& out, const wardrive::PrivacyPolicy& privacy, std::size_t budget) {
    if (!statistics_) return PersistentResult::cancelled;
    if (!querying_) return PersistentResult::cancelled;
    if (!ready_) return PersistentResult::needs_recovery;
    if (query_.cursor.store_revision != revision_ || query_.cursor.privacy_revision != privacy.revision()) {
        querying_ = statistics_ = false; return PersistentResult::stale_revision;
    }
    for (std::size_t n = 0; n < budget; ++n) {
        if (statistics_phase_ == 1) {
            if (statistics_offset_ == valid_bytes_) {
                statistics_phase_ = 2; query_.cursor.slot = 0; continue;
            }
            std::uint64_t run; std::size_t bytes = 0;
            auto result = read_record(statistics_offset_, run, bytes);
            if (result != PersistentResult::ok) return result;
            statistics_offset_ += bytes;
            if (!decoded_valid_ || (query_.run_id && query_.run_id != run)) continue;
            bool deleted;
            result = deleted_run(run, deleted);
            if (result != PersistentResult::ok) return result;
            if (!deleted && privacy.allows(decoded_)) {
                ++stats_.observations; ++stats_.per_type[static_cast<unsigned>(decoded_.type)].observations;
            }
            continue;
        }
        if (query_.cursor.slot == config_.index_slots) {
            if (statistics_phase_ == 0) {
                statistics_phase_ = 1; statistics_offset_ = 0; continue;
            }
            out = stats_; querying_ = statistics_ = false;
            return PersistentResult::ready;
        }
        const auto stream = statistics_phase_ == 2 || query_.run_id ? Stream::run_index : Stream::lifetime_index;
        IndexRow row; bool occupied;
        auto result = read_index(stream, query_.cursor.slot++, row, occupied);
        if (result != PersistentResult::ok) return result;
        if (!occupied || row.type > 2 || (query_.run_id && row.run_id != query_.run_id)) continue;
        std::uint64_t run; std::size_t bytes;
        result = read_record(row.latest, run, bytes);
        if (result != PersistentResult::ok) return result;
        if (!decoded_valid_ || !matches(row, privacy)) continue;
        if (statistics_phase_ == 0) {
            ++stats_.unique; ++stats_.per_type[row.type].unique;
        } else {
            result = count_statistics_run(row.run_id);
            if (result != PersistentResult::ok) return result;
        }
    }
    out = stats_;
    return PersistentResult::pending;
}
void PersistentStore::cancel() noexcept {
    querying_ = statistics_ = recovering_ = false;
}
DeleteToken PersistentStore::prepare_delete(std::uint64_t run) {
    if (!ready_ || !run || nonce_ == UINT64_MAX) return {};
    delete_ = {run, revision_, ++nonce_}; return delete_;
}
PersistentResult PersistentStore::confirm_delete(DeleteToken token, bool confirmed) {
    if (!confirmed) return PersistentResult::confirmation_required;
    if (!ready_ || !token.run_id || !token.nonce || token.run_id != delete_.run_id ||
        token.nonce != delete_.nonce || token.store_revision != revision_ ||
        token.store_revision != delete_.store_revision) return PersistentResult::stale_revision;
    delete_ = {}; ready_ = false;
    auto* p = frame_.data(); put(p, token.run_id, 8); std::memcpy(p + 12, "DEL2", 4);
    put(p + 8, crc(p, 16, 8), 4);
    if (io_.write_at(Stream::records, valid_bytes_, p, 16) != 16 || !io_.sync(Stream::records))
        return PersistentResult::io_error;
    return begin_recovery();
}
std::size_t PersistentStore::allocated_bytes() const noexcept {
    return sizeof(*this) + frame_.capacity() +
        (decoder_ ? decoder_->allocated_bytes() - sizeof(JournalReader) : 0) +
        (encoder_ ? encoder_->allocated_bytes() - sizeof(JournalWriter) : 0) +
        decoded_.key.capacity() + decoded_.name.capacity() + decoded_.auth.capacity() + 3;
}
RunJournalReader::RunJournalReader(PersistentStore& store, std::uint64_t run)
    : store_(store), run_id_(run), revision_(store.revision()) {}
ReadResult RunJournalReader::read(std::uint8_t* out, std::size_t capacity, std::size_t budget) {
    if (cancelled_ || !out || !capacity || !run_id_ || !store_.ready() ||
        store_.revision() != revision_) return {0, ReadState::error};
    for (std::size_t n = 0; n < budget; ++n) {
        if (offset_ == store_.valid_bytes()) return {0, ReadState::eof};
        std::uint64_t run; std::size_t bytes = 0;
        auto result = store_.read_record(offset_, run, bytes);
        if (result != PersistentResult::ok) return {0, ReadState::error};
        if (!store_.decoded_valid_ || run != run_id_) { offset_ += bytes; frame_offset_ = 0; continue; }
        bool deleted;
        result = store_.deleted_run(run, deleted);
        if (result != PersistentResult::ok) return {0, ReadState::error};
        if (deleted) { offset_ += bytes; frame_offset_ = 0; continue; }
        const auto frame_bytes = bytes - envelope_bytes;
        if (frame_offset_ > frame_bytes) return {0, ReadState::error};
        const auto count = std::min(capacity, frame_bytes - frame_offset_);
        std::memcpy(out, store_.frame_.data() + envelope_bytes + frame_offset_, count);
        frame_offset_ += count;
        if (frame_offset_ == frame_bytes) { offset_ += bytes; frame_offset_ = 0; }
        return {count, ReadState::data};
    }
    return {0, ReadState::data};
}
JournalImport::JournalImport(PersistentStore& store, std::uint64_t run,
    const wardrive::PrivacyPolicy& privacy, ReadBytes read, void* context, ByteAllocator allocator)
    : store_(store), run_id_(run), privacy_revision_(privacy.revision()), current_(&privacy),
      read_(read), context_(context), reader_({}, observation, this, allocator) {
    if (!run || !read) throw std::invalid_argument("invalid journal import");
}
bool JournalImport::observation(void* context, const wardrive::Observation& input) {
    auto& self = *static_cast<JournalImport*>(context);
    auto o = input; o.metadata.flags |= wardrive::Imported;
    const auto result = self.store_.append(self.run_id_, o, *self.current_);
    if (result == PersistentResult::filtered) { ++self.filtered_; return true; }
    if (result != PersistentResult::ok) { self.result_ = result; return false; }
    ++self.imported_; return true;
}
PersistentResult JournalImport::tick(const wardrive::PrivacyPolicy& privacy) {
    if (cancelled_) return PersistentResult::cancelled;
    if (finished_) return result_;
    if (privacy_revision_ != privacy.revision()) return PersistentResult::stale_revision;
    current_ = &privacy;
    std::array<std::uint8_t, 256> bytes{};
    const auto read = read_(context_, bytes.data(), bytes.size());
    if (read.bytes > bytes.size() || read.state == ReadState::error ||
        (read.state != ReadState::eof && read.bytes == 0)) {
        finished_ = true; return result_ = PersistentResult::io_error;
    }
    if (read.bytes && reader_.feed(bytes.data(), read.bytes) != Result::ok) {
        finished_ = true;
        return result_ == PersistentResult::pending ? result_ = PersistentResult::corrupt : result_;
    }
    if (read.state == ReadState::eof) {
        finished_ = true;
        result_ = reader_.finish() == Result::finished ? PersistentResult::finished : PersistentResult::corrupt;
        return result_;
    }
    return PersistentResult::pending;
}
}
