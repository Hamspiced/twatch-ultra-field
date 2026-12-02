// SPDX-License-Identifier: GPL-3.0-only
#include "csv_import.hpp"

#include <stdexcept>

namespace field::storage {
namespace {
constexpr std::array<std::string_view, csv_field_count> names = {
    "MAC", "SSID", "AuthMode", "FirstSeen", "Channel", "Frequency", "RSSI",
    "CurrentLatitude", "CurrentLongitude", "AltitudeMeters", "AccuracyMeters",
    "RCOIs", "MfgrId", "Type"
};
}

CsvImporter::CsvImporter(CsvLimits limits, OnCsvRow callback, void* context, wardrive::MemoryResource memory)
    : limits_(limits), callback_(callback), context_(context), buffer_(wardrive::Allocator<char>(memory)) {
    if (!callback || limits.max_field_bytes == 0 || limits.max_row_bytes == 0 ||
        limits.max_field_bytes > limits.max_row_bytes || limits.max_row_bytes > 1024 * 1024) {
        throw std::invalid_argument("invalid CSV bounds or callback");
    }
    buffer_.resize(limits.max_row_bytes);
}

bool CsvImporter::push(char value) {
    if (used_ == buffer_.size() || used_ - field_start_ == limits_.max_field_bytes) {
        status_ = Result::too_large; return false;
    }
    buffer_[used_++] = value;
    return true;
}

bool CsvImporter::end_field() {
    if (field_ == csv_field_count) {
        status_ = Result::invalid_schema; return false;
    }
    offsets_[field_] = field_start_;
    lengths_[field_] = used_ - field_start_;
    ++field_;
    field_start_ = used_;
    state_ = State::start;
    return true;
}

bool CsvImporter::end_row() {
    if (!end_field()) return false;
    const auto field_view = [this](std::size_t index) {
        return std::string_view(buffer_.data() + offsets_[index], lengths_[index]);
    };
    const bool blank = field_ == 1 && lengths_[0] == 0;
    const bool metadata = !header_ && field_view(0).substr(0, 10) == "WigleWifi-";
    if (!blank && !metadata) {
        if (field_ != csv_field_count) {
            status_ = Result::invalid_schema; return false;
        }
        if (!header_) {
            std::array<bool, csv_field_count> seen{};
            for (std::size_t column = 0; column < csv_field_count; ++column) {
                std::size_t index = 0;
                while (index < names.size() && names[index] != field_view(column)) ++index;
                if (index == names.size() || seen[index]) {
                    status_ = Result::invalid_schema; return false;
                }
                schema_[index] = column;
                seen[index] = true;
            }
            header_ = true;
        } else {
            CsvRow row;
            for (std::size_t index = 0; index < csv_field_count; ++index) {
                row.fields[index] = field_view(schema_[index]);
            }
            if (row[CsvField::mac].empty()) { status_ = Result::invalid_csv; return false; }
            if (!callback_(context_, row)) { status_ = Result::callback_error; return false; }
            ++rows_;
        }
    }
    used_ = 0; field_ = 0; field_start_ = 0; raw_row_bytes_ = 0;
    touched_ = false;
    return true;
}

Result CsvImporter::feed(const std::uint8_t* bytes, std::size_t count) {
    if (status_ != Result::ok) return status_;
    if (!bytes && count != 0) return status_ = Result::invalid_csv;
    for (std::size_t i = 0; i < count; ++i) {
        const char value = static_cast<char>(bytes[i]);
        if (skip_lf_) {
            skip_lf_ = false;
            if (value == '\n') continue;
        }
        if (++raw_row_bytes_ > limits_.max_row_bytes) return status_ = Result::too_large;
        if (value == '\0') return status_ = Result::invalid_csv;
        touched_ = true;
        if (state_ == State::quoted) {
            if (value == '"') state_ = State::after_quote;
            else if (!push(value)) return status_;
            continue;
        }
        if (state_ == State::after_quote && value == '"') {
            if (!push('"')) return status_;
            state_ = State::quoted;
            continue;
        }
        if (value == ',' || value == '\r' || value == '\n') {
            if (value == ',') {
                if (!end_field()) return status_;
            } else {
                if (!end_row()) return status_;
                skip_lf_ = value == '\r';
            }
            continue;
        }
        if (value == '"' && state_ == State::start) {
            state_ = State::quoted; continue;
        }
        if (value == '"' || state_ == State::after_quote) return status_ = Result::invalid_csv;
        state_ = State::plain;
        if (!push(value)) return status_;
    }
    return Result::ok;
}

Result CsvImporter::finish() {
    if (status_ != Result::ok) return status_;
    if (state_ == State::quoted) return status_ = Result::invalid_csv;
    if (touched_ && !end_row()) return status_;
    if (!header_) return status_ = Result::invalid_schema;
    return status_ = Result::finished;
}

Result CsvImporter::pump(ReadBytes read, void* context) {
    if (status_ != Result::ok) return status_;
    if (!read) return status_ = Result::io_error;
    std::uint8_t chunk[256];
    while (status_ == Result::ok) {
        const auto got = read(context, chunk, sizeof(chunk));
        if (got.bytes > sizeof(chunk) || got.state == ReadState::error) {
            return status_ = Result::io_error;
        }
        if (got.bytes != 0 && feed(chunk, got.bytes) != Result::ok) return status_;
        if (got.state == ReadState::eof) return finish();
        if (got.bytes == 0) return status_ = Result::io_error;
    }
    return status_;
}

std::size_t CsvImporter::allocated_bytes() const noexcept {
    return sizeof(*this) + buffer_.capacity();
}

} // namespace field::storage
