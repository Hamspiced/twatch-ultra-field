// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include "journal.hpp"
#include "wardrive/memory.hpp"
#include <array>
#include <string_view>
#include <vector>

namespace field::storage {

enum class CsvField : std::size_t {
    mac, ssid, auth_mode, first_seen, channel, frequency, rssi,
    latitude, longitude, altitude_m, accuracy_m, rcois, manufacturer_id, type,
    count
};
constexpr std::size_t csv_field_count = static_cast<std::size_t>(CsvField::count);

struct CsvRow {
    std::array<std::string_view, csv_field_count> fields{};
    std::string_view operator[](CsvField field) const {
        return fields[static_cast<std::size_t>(field)];
    }
};
struct CsvLimits {
    std::size_t max_field_bytes{1024};
    std::size_t max_row_bytes{4096};
};
// Views remain valid only during the callback. All fields are raw text; the caller
// establishes timezone, validates numbers and routes through privacy + normalize.
using OnCsvRow = bool (*)(void*, const CsvRow&);

class CsvImporter {
public:
    CsvImporter(CsvLimits limits, OnCsvRow callback, void* context, wardrive::MemoryResource memory = {});
    Result feed(const std::uint8_t* bytes, std::size_t count);
    Result finish();
    Result pump(ReadBytes read, void* context);
    Result status() const noexcept { return status_; }
    std::uint64_t rows() const noexcept { return rows_; }
    std::size_t allocated_bytes() const noexcept;
private:
    enum class State { start, plain, quoted, after_quote };
    CsvLimits limits_;
    OnCsvRow callback_;
    void* context_;
    std::vector<char, wardrive::Allocator<char>> buffer_;
    std::array<std::size_t, csv_field_count> offsets_{};
    std::array<std::size_t, csv_field_count> lengths_{};
    std::array<std::size_t, csv_field_count> schema_{};
    std::size_t field_{0};
    std::size_t used_{0};
    std::size_t field_start_{0};
    std::size_t raw_row_bytes_{0};
    State state_{State::start};
    Result status_{Result::ok};
    std::uint64_t rows_{0};
    bool header_{false};
    bool skip_lf_{false};
    bool touched_{false};
    bool push(char value);
    bool end_field();
    bool end_row();
};

} // namespace field::storage
