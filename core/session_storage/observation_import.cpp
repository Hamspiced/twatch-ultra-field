// SPDX-License-Identifier: GPL-3.0-only
#include "persistent.hpp"
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace field::storage {
namespace {
template<class T> bool integer(std::string_view text, T& value) {
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
bool real(std::string_view text, double& value) {
    if (text.empty() || text.size() > 64) return false;
    char bytes[65]{};
    std::memcpy(bytes, text.data(), text.size());
    char* end = nullptr;
    value = std::strtod(bytes, &end);
    return end == bytes + text.size() && std::isfinite(value);
}
bool time(std::string_view text, std::int64_t& utc) {
    if (text.size() != 19 || text[4] != '-' || text[7] != '-' || text[10] != ' ' ||
        text[13] != ':' || text[16] != ':') return false;
    int year, month, day, hour, minute, second;
    if (!integer(text.substr(0, 4), year) || !integer(text.substr(5, 2), month) ||
        !integer(text.substr(8, 2), day) || !integer(text.substr(11, 2), hour) ||
        !integer(text.substr(14, 2), minute) || !integer(text.substr(17, 2), second) ||
        year < 1970 || year > 9999 || month < 1 || month > 12 ||
        day < 1 || hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59) return false;
    constexpr int lengths[]{31,28,31,30,31,30,31,31,30,31,30,31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    if (day > lengths[month - 1] + (month == 2 && leap)) return false;
    year -= month <= 2;
    const auto era = year / 400;
    const auto yoe = year - era * 400;
    const auto doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    const auto doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = std::int64_t(era) * 146097 + doe - 719468;
    utc = days * 86400 + hour * 3600 + minute * 60 + second;
    return true;
}
template<class T> bool optional_integer(std::string_view field, std::optional<T>& out) {
    if (field.empty()) { out.reset(); return true; }
    T value{};
    if (!integer(field, value)) return false;
    out = value; return true;
}
}
CsvObservationImport::CsvObservationImport(PersistentStore& store, CsvImportOptions options,
    const wardrive::PrivacyPolicy& privacy, ReadBytes read, void* context, wardrive::MemoryResource memory)
    : store_(store), options_(options), privacy_revision_(privacy.revision()), current_(&privacy),
      read_(read), context_(context), reader_({}, row, this, memory) {
    if (!read || !options.run_id || options.source_id >= 64 ||
        static_cast<unsigned>(options.clock) > 2 || options.utc_offset_minutes < -1440 ||
        options.utc_offset_minutes > 1440) throw std::invalid_argument("invalid CSV import options");
}
bool CsvObservationImport::row(void* context, const CsvRow& row) {
    auto& self = *static_cast<CsvObservationImport*>(context);
    wardrive::Observation o;
    o.observed_ms = self.options_.ingest_monotonic_ms;
    o.source_id = self.options_.source_id; o.metadata.flags = wardrive::Imported;
    bool good = row[CsvField::mac].size() <= 64 && row[CsvField::ssid].size() <= 248 &&
        row[CsvField::auth_mode].size() <= 128;
    if (row[CsvField::type] == "WIFI") o.type = wardrive::SignalType::Wifi;
    else if (row[CsvField::type] == "BLE") o.type = wardrive::SignalType::Ble;
    else if (row[CsvField::type] == "CELL") o.type = wardrive::SignalType::Cell;
    else good = false;
    if (good) { o.key = row[CsvField::mac]; o.name = row[CsvField::ssid]; o.auth = row[CsvField::auth_mode]; }
    good = good && integer(row[CsvField::rssi], o.rssi) &&
        optional_integer(row[CsvField::channel], o.channel) &&
        optional_integer(row[CsvField::frequency], o.frequency_mhz) &&
        optional_integer(row[CsvField::manufacturer_id], o.manufacturer_id);
    if (o.channel == 0) o.channel.reset();
    if (o.frequency_mhz == 0) o.frequency_mhz.reset();
    if (self.options_.clock != CsvClock::Unknown && !row[CsvField::first_seen].empty()) {
        std::int64_t utc = 0;
        good = good && time(row[CsvField::first_seen], utc);
        if (self.options_.clock == CsvClock::ExplicitOffset) utc -= self.options_.utc_offset_minutes * 60;
        o.utc_seconds = utc;
    }
    if (!row[CsvField::latitude].empty() || !row[CsvField::longitude].empty()) {
        wardrive::Location location;
        location.captured_ms = o.observed_ms;
        good = good && real(row[CsvField::latitude], location.latitude) &&
            real(row[CsvField::longitude], location.longitude);
        if (!row[CsvField::altitude_m].empty()) {
            double value = 0; good = good && real(row[CsvField::altitude_m], value); location.altitude_m = value;
        }
        if (!row[CsvField::accuracy_m].empty()) {
            double value = 0; good = good && real(row[CsvField::accuracy_m], value); location.accuracy_m = value;
        }
        good = good && wardrive::valid_location(location, o.observed_ms);
        o.location = location;
    } else if (!row[CsvField::altitude_m].empty() || !row[CsvField::accuracy_m].empty()) good = false;
    if (!good || !wardrive::normalize(o, o.observed_ms)) { ++self.invalid_; return true; }
    const auto result = self.store_.append(self.options_.run_id, o, *self.current_);
    if (result == PersistentResult::filtered) { ++self.filtered_; return true; }
    if (result != PersistentResult::ok) { self.result_ = result; return false; }
    ++self.imported_; return true;
}
PersistentResult CsvObservationImport::tick(const wardrive::PrivacyPolicy& privacy) {
    if (cancelled_) return PersistentResult::cancelled;
    if (finished_) return result_;
    if (privacy_revision_ != privacy.revision()) return PersistentResult::stale_revision;
    current_ = &privacy;
    std::array<std::uint8_t, 256> bytes{};
    const auto read = read_(context_, bytes.data(), bytes.size());
    if (read.bytes > bytes.size() || read.state == ReadState::error ||
        (!read.bytes && read.state != ReadState::eof)) {
        finished_ = true; return result_ = PersistentResult::io_error;
    }
    if (read.bytes && reader_.feed(bytes.data(), read.bytes) != Result::ok) {
        finished_ = true;
        return result_ == PersistentResult::pending ? result_ = PersistentResult::invalid : result_;
    }
    if (read.state == ReadState::eof) {
        finished_ = true;
        const auto result = reader_.finish();
        if (result_ != PersistentResult::pending) return result_;
        return result_ = result == Result::finished ? PersistentResult::finished : PersistentResult::invalid;
    }
    return PersistentResult::pending;
}
}
