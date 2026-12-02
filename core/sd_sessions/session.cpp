// SPDX-License-Identifier: GPL-3.0-only
#include "session.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace field::sessions {
namespace {
constexpr char csv_header[] =
    "WigleWifi-1.6,appRelease=0.1.0\n"
    "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,"
    "CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n";
std::uint32_t update_crc(std::uint32_t crc, const std::uint8_t* p, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= p[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320U & (0U - (crc & 1U)));
    }
    return crc;
}

struct CsvBuffer {
    std::uint8_t* bytes;
    std::size_t capacity, used{0};
    bool good{true}, first{true};
    void byte(char c) {
        if (used == capacity) { good = false; return; }
        bytes[used++] = static_cast<std::uint8_t>(c);
    }
    void text(std::string_view value) {
        if (!first) byte(',');
        first = false; byte('"');
        for (char c : value) { if (c == '\0') good = false; if (c == '"') byte('"'); byte(c); }
        byte('"');
    }
    template<class T> void number(T value) {
        char out[64];
        const auto result = std::to_chars(out, out + sizeof(out), value);
        if (result.ec != std::errc{}) { good = false; return; }
        text(std::string_view(out, static_cast<std::size_t>(result.ptr - out)));
    }
};
}

void SessionService::request_abort() {
    if (snapshot_.state == State::opening || snapshot_.state == State::recording ||
        snapshot_.state == State::draining) fault();
}

SessionService::SessionService(Filesystem& fs, Config config)
    : fs_(fs), config_(config),
      encoder_({config.max_text_bytes, config.max_payload_bytes,
                static_cast<unsigned>(config.journal_version)}, encode_sink, this, config.byte_allocator) {
    if (config.queued_records == 0 || config.queued_records > 1024 ||
        config.records_per_tick == 0 || config.records_per_tick > config.queued_records ||
        config.spi_timeout_ms == 0 || config.spi_timeout_ms > 100 ||
        config.max_lock_failures == 0 || config.max_name_attempts == 0) {
        throw std::invalid_argument("invalid session bounds");
    }
    queue_.reserve(config.queued_records);
    for (std::size_t index = 0; index < config.queued_records; ++index) {
        queue_.emplace_back(config.byte_allocator);
        auto& queued = queue_.back();
        queued.journal.resize(config.max_payload_bytes + 12);
        queued.csv.resize(config.max_text_bytes * 8 + 1024);
    }
}

bool SessionService::request_open(std::uint64_t initial_id) {
    if (snapshot_.state != State::idle && snapshot_.state != State::sealed &&
        snapshot_.state != State::fault) return false;
    if (cleanup_) return false;
    snapshot_ = {};
    snapshot_.state = State::opening;
    candidate_ = initial_id;
    attempts_ = 0; lock_failures_ = 0; csv_crc_ = 0xffffffffU;
    head_ = count_ = 0;
    return true;
}

bool SessionService::encode_sink(void* context, const std::uint8_t* bytes, std::size_t size) {
    auto& self = *static_cast<SessionService*>(context);
    auto& slot = self.queue_[(self.head_ + self.count_) % self.queue_.size()];
    if (size > slot.journal.size()) return false;
    std::memcpy(slot.journal.data(), bytes, size);
    slot.journal_size = size;
    return true;
}

bool SessionService::csv_encode(const wardrive::Observation& o, Queued& slot) {
    CsvBuffer out{slot.csv.data(), slot.csv.size()};
    out.text(o.key); out.text(o.name); out.text(o.auth);
    char timestamp[32]{};
    if (o.utc_seconds) {
        if (*o.utc_seconds < -62167219200LL || *o.utc_seconds > 253402300799LL) return false;
        const auto time = static_cast<std::time_t>(*o.utc_seconds);
        if (static_cast<std::int64_t>(time) != *o.utc_seconds) return false;
        std::tm date{};
        if (!gmtime_r(&time, &date)) return false;
        if (!std::strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &date)) return false;
    }
    out.text(timestamp);
    out.number(o.channel.value_or(0)); out.number(o.frequency_mhz.value_or(0)); out.number(o.rssi);
    if (o.location) {
        out.number(o.location->latitude); out.number(o.location->longitude);
        if (o.location->altitude_m) out.number(*o.location->altitude_m); else out.text("");
        if (o.location->accuracy_m) out.number(*o.location->accuracy_m); else out.text("");
    } else { out.text(""); out.text(""); out.text(""); out.text(""); }
    out.text("");
    if (o.manufacturer_id) out.number(*o.manufacturer_id); else out.text("");
    out.text(o.type == wardrive::SignalType::Wifi ? "WIFI" :
        o.type == wardrive::SignalType::Ble ? "BLE" : o.auth.empty() ? "LTE" : std::string_view(o.auth));
    out.byte('\n');
    slot.csv_size = out.used;
    return out.good;
}

RecordResult SessionService::record(const wardrive::Observation& observation) {
    if (snapshot_.state != State::recording) return RecordResult::inactive;
    if (count_ == queue_.size()) { ++snapshot_.dropped; return RecordResult::full; }
    if (observation.key.size() > config_.max_text_bytes ||
        observation.name.size() > config_.max_text_bytes ||
        observation.auth.size() > config_.max_text_bytes) return RecordResult::invalid;
    auto& slot = queue_[(head_ + count_) % queue_.size()];
    if (!csv_encode(observation, slot) || encoder_.append(observation) != storage::Result::ok)
        return RecordResult::invalid;
    ++count_; ++snapshot_.accepted; snapshot_.queued = count_;
    return RecordResult::accepted;
}

bool SessionService::request_close() {
    if (snapshot_.state != State::recording) return false;
    snapshot_.state = State::draining;
    return true;
}

void SessionService::fault() {
    snapshot_.dropped += count_;
    count_ = 0; snapshot_.queued = 0;
    snapshot_.state = State::fault; snapshot_.sealed = false;
    cleanup_ = true;
}

bool SessionService::write_all(FileKind kind, const std::uint8_t* bytes, std::size_t count) {
    if (!fs_.present() || fs_.write(kind, bytes, count) != count || !fs_.present()) return false;
    if (kind == FileKind::csv) {
        snapshot_.csv.bytes += count;
        csv_crc_ = update_crc(csv_crc_, bytes, count);
    }
    return true;
}

void SessionService::tick() {
    if (snapshot_.state == State::idle || snapshot_.state == State::sealed ||
        (snapshot_.state == State::fault && !cleanup_)) return;
    if (!fs_.lock(config_.spi_timeout_ms)) {
        if (lock_failures_ < config_.max_lock_failures) ++lock_failures_;
        if (lock_failures_ >= config_.max_lock_failures) fault();
        return;
    }
    lock_failures_ = 0;
    if (cleanup_) {
        fs_.abort_close(); mounted_ = false; cleanup_ = false; fs_.unlock(); return;
    }
    if (snapshot_.state == State::opening) {
        if (!mounted_) mounted_ = fs_.mount();
        if (!mounted_ || !fs_.present()) fault();
        else {
            std::snprintf(snapshot_.journal_path.data(), snapshot_.journal_path.size(),
                          "/session-%016llx.jrn", static_cast<unsigned long long>(candidate_));
            std::snprintf(snapshot_.csv.path.data(), snapshot_.csv.path.size(),
                          "/session-%016llx.csv", static_cast<unsigned long long>(candidate_));
            const auto opened = fs_.open_unique(snapshot_.journal_path.data(), snapshot_.csv.path.data());
            if (opened == OpenResult::opened) {
                if (!write_all(FileKind::csv, reinterpret_cast<const std::uint8_t*>(csv_header),
                               sizeof(csv_header) - 1)) fault();
                else snapshot_.state = State::recording;
            } else if (opened == OpenResult::error || ++attempts_ >= config_.max_name_attempts ||
                       candidate_ == std::numeric_limits<std::uint64_t>::max()) fault();
            else ++candidate_;
        }
    } else if (!fs_.present()) fault();
    else {
        for (std::size_t i = 0; i < config_.records_per_tick && count_ != 0; ++i) {
            auto& slot = queue_[head_];
            if (!write_all(FileKind::journal, slot.journal.data(), slot.journal_size) ||
                !write_all(FileKind::csv, slot.csv.data(), slot.csv_size)) { fault(); break; }
            head_ = (head_ + 1) % queue_.size(); --count_;
            ++snapshot_.written; snapshot_.queued = count_;
        }
        if (snapshot_.state == State::draining && count_ == 0) {
            if (!fs_.seal()) fault();
            else {
                snapshot_.csv.crc32 = ~csv_crc_;
                snapshot_.sealed = true; snapshot_.state = State::sealed;
                mounted_ = false;
            }
        }
    }
    if (cleanup_) { fs_.abort_close(); mounted_ = false; cleanup_ = false; }
    fs_.unlock();
}

std::size_t SessionService::allocated_bytes() const noexcept {
    std::size_t bytes = sizeof(*this) + encoder_.allocated_bytes() - sizeof(encoder_) +
                        queue_.capacity() * sizeof(Queued);
    for (const auto& slot : queue_) bytes += slot.journal.capacity() + slot.csv.capacity();
    return bytes;
}
} // namespace field::sessions
