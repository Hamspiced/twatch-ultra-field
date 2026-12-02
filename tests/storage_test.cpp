// SPDX-License-Identifier: GPL-3.0-only
#include "session_storage/csv_import.hpp"
#include "session_storage/journal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace field::storage;
std::atomic<std::size_t> allocations{0};
std::size_t checks = 0;
void check(bool good, const char* expression, int line) {
    ++checks;
    if (!good) {
        std::cerr << "line " << line << ": " << expression << '\n';
        std::exit(1);
    }
}
#define CHECK(x) check((x), #x, __LINE__)
using Bytes = std::vector<std::uint8_t>;
bool write_vector(void* context, const std::uint8_t* data, std::size_t count) {
    auto& out = *static_cast<Bytes*>(context);
    out.insert(out.end(), data, data + count);
    return true;
}
bool collect(void* context, const wardrive::Observation& o) {
    static_cast<std::vector<wardrive::Observation>*>(context)->push_back(o);
    return true;
}
bool count_observation(void* context, const wardrive::Observation&) {
    ++*static_cast<std::size_t*>(context);
    return true;
}
bool reject_observation(void*, const wardrive::Observation&) { return false; }
bool reject_csv(void*, const CsvRow&) { return false; }
bool count_csv(void* context, const CsvRow&) {
    ++*static_cast<std::size_t*>(context);
    return true;
}
wardrive::Observation sample() {
    wardrive::Observation o;
    o.type = wardrive::SignalType::Ble;
    o.key = "AA:BB:CC:DD:EE:FF";
    o.name = "a,\"b\r\nc";
    o.auth = std::string("binary\0auth", 11);
    o.rssi = -76; o.channel = 6; o.frequency_mhz = 2437;
    o.manufacturer_id = 0xffffU; o.wifi_client = true;
    o.source_id = 255; o.observed_ms = std::numeric_limits<std::uint64_t>::max();
    o.utc_seconds = -1;
    o.location = wardrive::Location{43.1, -76.2, -4.0, 3.0, 88};
    return o;
}
void equal(const wardrive::Observation& a, const wardrive::Observation& b) {
    CHECK(a.type == b.type && a.key == b.key && a.name == b.name && a.auth == b.auth);
    CHECK(a.rssi == b.rssi && a.channel == b.channel && a.frequency_mhz == b.frequency_mhz);
    CHECK(a.manufacturer_id == b.manufacturer_id && a.wifi_client == b.wifi_client);
    CHECK(a.source_id == b.source_id && a.observed_ms == b.observed_ms && a.utc_seconds == b.utc_seconds);
    CHECK(a.location.has_value() == b.location.has_value());
    if (a.location) {
        CHECK(a.location->latitude == b.location->latitude);
        CHECK(a.location->longitude == b.location->longitude);
        CHECK(a.location->altitude_m == b.location->altitude_m);
        CHECK(a.location->accuracy_m == b.location->accuracy_m);
        CHECK(a.location->captured_ms == b.location->captured_ms);
    }
}

void journal_roundtrip_and_tail() {
    Bytes bytes;
    JournalWriter writer({256, 2048, 1}, write_vector, &bytes);
    auto a = sample();
    CHECK(writer.append(a) == Result::ok);
    const auto first_size = bytes.size();
    wardrive::Observation b;
    b.type = wardrive::SignalType::Cell;
    b.key = "cell-key"; b.utc_seconds = std::numeric_limits<std::int64_t>::min();
    CHECK(writer.append(b) == Result::ok);
    CHECK(writer.records() == 2);
    for (std::size_t chunk = 1; chunk < 40; ++chunk) {
        std::vector<wardrive::Observation> out;
        JournalReader reader({}, collect, &out);
        for (std::size_t offset = 0; offset < bytes.size(); offset += chunk) {
            CHECK(reader.feed(bytes.data() + offset, std::min(chunk, bytes.size() - offset)) == Result::ok);
        }
        CHECK(reader.finish() == Result::finished && reader.finish() == Result::finished);
        CHECK(reader.records() == 2 && reader.valid_bytes() == bytes.size());
        CHECK(out.size() == 2);
        equal(a, out[0]); equal(b, out[1]);
        CHECK(reader.feed(bytes.data(), 1) == Result::finished);
    }
    for (std::size_t cut = 0; cut <= bytes.size(); ++cut) {
        std::size_t recovered = 0;
        JournalReader reader({}, count_observation, &recovered);
        CHECK(reader.feed(bytes.data(), cut) == Result::ok);
        const auto result = reader.finish();
        const bool boundary = cut == 0 || cut == first_size || cut == bytes.size();
        CHECK(result == (boundary ? Result::finished : Result::truncated_tail));
        CHECK(recovered == (cut == bytes.size() ? 2U : cut >= first_size ? 1U : 0U));
        CHECK(reader.valid_bytes() == (cut == bytes.size() ? bytes.size() : cut >= first_size ? first_size : 0));
    }
    // Every single-byte corruption in the first frame must prevent its delivery.
    for (std::size_t i = 0; i < first_size; ++i) {
        Bytes damaged = bytes;
        damaged[i] ^= 0x01;
        std::size_t recovered = 0;
        JournalReader reader({}, count_observation, &recovered);
        const auto result = reader.feed(damaged.data(), damaged.size());
        CHECK(result == Result::corrupt || result == Result::ok);
        CHECK(recovered == 0 && reader.valid_bytes() == 0);
        CHECK(reader.finish() == Result::corrupt || reader.status() == Result::truncated_tail);
    }
    // A corrupt second frame leaves the complete first frame recoverable.
    bytes[first_size + 15] ^= 0x20;
    std::size_t recovered = 0;
    JournalReader reader({}, count_observation, &recovered);
    CHECK(reader.feed(bytes.data(), bytes.size()) == Result::corrupt);
    CHECK(recovered == 1 && reader.valid_bytes() == first_size);
}

struct ReadBuffer {
    const std::uint8_t* bytes;
    std::size_t size;
    std::size_t offset{0};
    bool error{false};
};
ReadResult read_buffer(void* context, std::uint8_t* buffer, std::size_t bound) {
    auto& r = *static_cast<ReadBuffer*>(context);
    if (r.error) return {0, ReadState::error};
    const auto count = std::min({bound, r.size - r.offset, std::size_t{7}});
    if (count) std::memcpy(buffer, r.bytes + r.offset, count);
    r.offset += count;
    return {count, r.offset == r.size ? ReadState::eof : ReadState::data};
}
ReadResult stalled(void*, std::uint8_t*, std::size_t) { return {0, ReadState::data}; }
ReadResult oversized(void*, std::uint8_t*, std::size_t size) { return {size + 1, ReadState::data}; }
struct PartialSink {
    Bytes bytes;
    std::size_t remaining;
    unsigned calls{0};
};
bool partial_write(void* context, const std::uint8_t* data, std::size_t size) {
    auto& sink = *static_cast<PartialSink*>(context);
    ++sink.calls;
    const auto count = std::min(size, sink.remaining);
    sink.bytes.insert(sink.bytes.end(), data, data + count);
    sink.remaining -= count;
    return count == size;
}

void journal_faults_and_bounds() {
    auto a = sample();
    Bytes bytes;
    JournalWriter writer({32, 128, 1}, write_vector, &bytes);
    a.name.assign(33, 'a');
    CHECK(writer.append(a) == Result::too_large && bytes.empty());
    a = sample(); a.location->latitude = std::nan("");
    CHECK(writer.append(a) == Result::invalid_observation && bytes.empty());
    a = sample(); a.location->accuracy_m = -1;
    CHECK(writer.append(a) == Result::invalid_observation);
    a = sample(); a.type = static_cast<wardrive::SignalType>(99);
    CHECK(writer.append(a) == Result::invalid_observation);
    a = sample();
    CHECK(writer.append(a) == Result::ok);
    const auto first_size = bytes.size();
    a.name.assign(32, 'a'); a.key.assign(32, 'a'); a.auth.assign(32, 'a');
    CHECK(writer.append(a) == Result::too_large && bytes.size() == first_size);
    PartialSink sink{{}, first_size + 7};
    JournalWriter faulted({32, 128, 1}, partial_write, &sink);
    CHECK(faulted.append(sample()) == Result::ok);
    CHECK(faulted.append(sample()) == Result::io_error);
    CHECK(faulted.append(sample()) == Result::io_error && sink.calls == 2);
    std::size_t count = 0;
    JournalReader recover({32, 128}, count_observation, &count);
    CHECK(recover.feed(sink.bytes.data(), sink.bytes.size()) == Result::ok);
    CHECK(recover.finish() == Result::truncated_tail && count == 1);
    JournalReader rejected({}, reject_observation, nullptr);
    CHECK(rejected.feed(bytes.data(), bytes.size()) == Result::callback_error);
    CHECK(rejected.records() == 0 && rejected.valid_bytes() == 0);
    JournalReader reader({}, count_observation, &count);
    ReadBuffer input{bytes.data(), bytes.size()};
    CHECK(reader.pump(read_buffer, &input) == Result::finished);
    JournalReader io({}, count_observation, &count);
    input = {bytes.data(), bytes.size(), 0, true};
    CHECK(io.pump(read_buffer, &input) == Result::io_error);
    JournalReader stall({}, count_observation, &count);
    CHECK(stall.pump(stalled, nullptr) == Result::io_error);
    JournalReader large({}, count_observation, &count);
    CHECK(large.pump(oversized, nullptr) == Result::io_error);
    JournalReader null({}, count_observation, &count);
    CHECK(null.feed(nullptr, 1) == Result::corrupt);
}

void rewrite_crc(Bytes& frame) {
    std::uint32_t crc = 0xffffffffU;
    for (std::size_t i = 0; i < frame.size(); ++i) {
        if (i >= 8 && i < 12) continue;
        crc ^= frame[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc & 1) ? (crc >> 1) ^ 0xedb88320U : crc >> 1;
        }
    }
    crc = ~crc;
    for (unsigned i = 0; i < 4; ++i) frame[8 + i] = static_cast<std::uint8_t>(crc >> (8 * i));
}

void semantic_frame_validation() {
    Bytes frame;
    JournalWriter writer({256, 2048, 1}, write_vector, &frame);
    CHECK(writer.append(wardrive::Observation{}) == Result::ok);
    CHECK(frame.size() == 96 && frame[4] == 84 && frame[12] == 1);
    const auto corrupt_case = [&](std::size_t offset, std::uint8_t value) {
        auto damaged = frame;
        damaged[offset] = value;
        rewrite_crc(damaged);
        std::size_t count = 0;
        JournalReader reader({}, count_observation, &count);
        CHECK(reader.feed(damaged.data(), damaged.size()) == Result::corrupt && count == 0);
    };
    corrupt_case(12, 2);
    corrupt_case(13, 9);
    corrupt_case(15, 2);
    corrupt_case(16, 32);
    corrupt_case(17, 255);
    corrupt_case(frame.size() - 1, 1);
    auto nan_location = frame;
    nan_location[16] = 16;
    nan_location[55 + 6] = 0xf8;
    nan_location[55 + 7] = 0x7f;
    rewrite_crc(nan_location);
    std::size_t count = 0;
    JournalReader reader({}, count_observation, &count);
    CHECK(reader.feed(nan_location.data(), nan_location.size()) == Result::corrupt && count == 0);
    auto trailing = frame;
    trailing.push_back(0);
    trailing[4] = 85;
    rewrite_crc(trailing);
    JournalReader extra({}, count_observation, &count);
    CHECK(extra.feed(trailing.data(), trailing.size()) == Result::corrupt && count == 0);
}

constexpr std::array<const char*, csv_field_count> header = {
    "MAC", "SSID", "AuthMode", "FirstSeen", "Channel", "Frequency", "RSSI",
    "CurrentLatitude", "CurrentLongitude", "AltitudeMeters", "AccuracyMeters", "RCOIs", "MfgrId", "Type"
};
using CsvValues = std::array<std::string, csv_field_count>;
std::string encode_csv(const CsvValues& values, std::string_view ending = "\r\n") {
    std::string out;
    for (const auto& field : values) {
        if (!out.empty()) out += ',';
        out += '"';
        for (char c : field) { if (c == '"') out += '"'; out += c; }
        out += '"';
    }
    out += ending;
    return out;
}
std::string csv_header() {
    CsvValues values;
    for (std::size_t i = 0; i < header.size(); ++i) values[i] = header[i];
    return encode_csv(values);
}
bool collect_csv(void* context, const CsvRow& row) {
    CsvValues values;
    for (std::size_t i = 0; i < values.size(); ++i) values[i] = row.fields[i];
    static_cast<std::vector<CsvValues>*>(context)->push_back(values);
    return true;
}
Result csv_feed(CsvImporter& parser, std::string_view text) {
    return parser.feed(reinterpret_cast<const std::uint8_t*>(text.data()), text.size());
}
CsvValues row_values() {
    return {"AA:BB:CC:DD:EE:FF", "comma,\"quote\"\r\nnext\nbare\rcarriage", "[WPA2]",
        "2026-11-21 06:07:08", "6", "2437", "-42", "43.1", "-76.2", "12.5", "3", "", "76", "WIFI"};
}
void csv_roundtrip() {
    const auto values = row_values();
    const std::string text = "WigleWifi-1.6,appRelease=1,model=watch\r\n\r\n" +
        csv_header() + encode_csv(values) + encode_csv(values, "");
    for (std::size_t chunk = 1; chunk < 40; ++chunk) {
        std::vector<CsvValues> output;
        CsvImporter parser({}, collect_csv, &output);
        for (std::size_t i = 0; i < text.size(); i += chunk) {
            CHECK(csv_feed(parser, std::string_view(text).substr(i, chunk)) == Result::ok);
        }
        CHECK(parser.finish() == Result::finished && parser.finish() == Result::finished);
        CHECK(parser.rows() == 2 && output.size() == 2);
        CHECK(output[0] == values && output[1] == values);
        CHECK(csv_feed(parser, "ignored") == Result::finished);
    }
    CsvValues reversed_header, reversed_values;
    for (std::size_t i = 0; i < header.size(); ++i) {
        reversed_header[i] = header[header.size() - i - 1];
        reversed_values[i] = values[header.size() - i - 1];
    }
    std::vector<CsvValues> output;
    CsvImporter reordered({}, collect_csv, &output);
    CHECK(csv_feed(reordered, encode_csv(reversed_header) + encode_csv(reversed_values)) == Result::ok);
    CHECK(reordered.finish() == Result::finished && output.size() == 1 && output[0] == values);
    std::size_t count = 0;
    CsvImporter pumped({}, count_csv, &count);
    ReadBuffer input{reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
    CHECK(pumped.pump(read_buffer, &input) == Result::finished && count == 2);
    std::string plain_header;
    for (const auto* name : header) {
        if (!plain_header.empty()) plain_header += ',';
        plain_header += name;
    }
    std::vector<CsvValues> plain_output;
    CsvImporter plain({}, collect_csv, &plain_output);
    CHECK(csv_feed(plain, plain_header + "\rAA:BB,name,[WPA2],2026-11-21 06:07:08,6,2437,-42,,,,,,,WIFI\r") == Result::ok);
    CHECK(plain.finish() == Result::finished && plain_output.size() == 1);
    CHECK(plain_output[0][0] == "AA:BB" && plain_output[0][1] == "name");
}

void csv_errors() {
    const auto head = csv_header();
    const std::array<std::string, 6> bad = {
        "\"unterminated", "ab\"cd,foo\n", "\"a\"junk,foo\n", "a,b\n",
        ",,,,,,,,,,,,,\n", std::string("a\0b", 3)
    };
    for (const auto& text : bad) {
        std::size_t count = 0;
        CsvImporter p({}, count_csv, &count);
        CHECK(csv_feed(p, head) == Result::ok);
        const auto result = csv_feed(p, text);
        CHECK(result != Result::ok || p.finish() != Result::finished);
        CHECK(count == 0);
    }
    std::size_t count = 0;
    CsvImporter empty({}, count_csv, &count);
    CHECK(empty.finish() == Result::invalid_schema);
    CsvImporter schema({}, count_csv, &count);
    CHECK(csv_feed(schema, "MAC,SSID,Type\n") == Result::invalid_schema);
    CsvValues duplicate;
    for (std::size_t i = 0; i < header.size(); ++i) duplicate[i] = header[i];
    duplicate[1] = "MAC";
    CsvImporter dupe({}, count_csv, &count);
    CHECK(csv_feed(dupe, encode_csv(duplicate)) == Result::invalid_schema);
    CsvImporter bounded({32, 1024}, count_csv, &count);
    CHECK(csv_feed(bounded, head) == Result::ok);
    CHECK(csv_feed(bounded, "MAC," + std::string(33, 'x')) == Result::too_large);
    CsvImporter raw({256, 256}, count_csv, &count);
    CHECK(csv_feed(raw, head) == Result::ok);
    CHECK(csv_feed(raw, "a,\"" + std::string(260, '"')) == Result::too_large);
    CsvImporter rejected({}, reject_csv, nullptr);
    CHECK(csv_feed(rejected, head + encode_csv(row_values())) == Result::callback_error);
    CHECK(rejected.rows() == 0 && rejected.finish() == Result::callback_error);
    CsvImporter stalled_parser({}, count_csv, &count);
    CHECK(stalled_parser.pump(stalled, nullptr) == Result::io_error);
}

struct FixedBuffer {
    std::array<std::uint8_t, 4096> bytes{};
    std::size_t size{0};
};
bool write_fixed(void* context, const std::uint8_t* bytes, std::size_t count) {
    auto& b = *static_cast<FixedBuffer*>(context);
    if (count > b.bytes.size() - b.size) return false;
    std::memcpy(b.bytes.data() + b.size, bytes, count);
    b.size += count;
    return true;
}
void allocation_bounds() {
    FixedBuffer buffer;
    auto observation = sample();
    observation.key.assign(256, 'k');
    observation.name.assign(256, 'n');
    observation.auth.assign(256, 'a');
    JournalWriter writer({}, write_fixed, &buffer);
    std::size_t observations = 0, rows = 0;
    JournalReader reader({}, count_observation, &observations);
    CsvImporter parser({}, count_csv, &rows);
    const auto text = csv_header() + encode_csv(row_values());
    const auto data_row = encode_csv(row_values());
    const auto writer_bytes = writer.allocated_bytes(), reader_bytes = reader.allocated_bytes();
    const auto csv_bytes = parser.allocated_bytes();
    const auto before = allocations.load();
    CHECK(csv_feed(parser, text) == Result::ok);
    for (std::size_t i = 0; i < 10000; ++i) {
        buffer.size = 0;
        CHECK(writer.append(observation) == Result::ok);
        CHECK(reader.feed(buffer.bytes.data(), buffer.size) == Result::ok);
        CHECK(csv_feed(parser, data_row) == Result::ok);
    }
    CHECK(reader.finish() == Result::finished && parser.finish() == Result::finished);
    CHECK(allocations.load() == before);
    CHECK(observations == 10000 && rows == 10001);
    CHECK(writer.allocated_bytes() == writer_bytes && reader.allocated_bytes() == reader_bytes);
    CHECK(parser.allocated_bytes() == csv_bytes);
    std::cout << "memory bytes: writer=" << writer_bytes << " reader=" << reader_bytes
              << " csv=" << csv_bytes << " (allocator metadata excluded)\n";
}

void deterministic_malformed_streams() {
    std::uint32_t state = 0xabc123U;
    std::array<std::uint8_t, 256> bytes{};
    const auto head = csv_header();
    for (unsigned run = 0; run < 3000; ++run) {
        for (auto& byte : bytes) {
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            byte = static_cast<std::uint8_t>(state);
        }
        std::size_t count = 0;
        JournalReader reader({32, 128}, count_observation, &count);
        const auto result = reader.feed(bytes.data(), state % bytes.size());
        CHECK(result == Result::ok || result == Result::corrupt);
        CHECK(count == 0);
        CsvImporter csv({64, 512}, count_csv, &count);
        CHECK(csv_feed(csv, head) == Result::ok);
        const auto parsed = csv.feed(bytes.data(), state % bytes.size());
        if (parsed == Result::ok) {
            const auto ended = csv.finish();
            CHECK(ended == Result::finished || ended == Result::invalid_csv ||
                  ended == Result::invalid_schema);
        } else {
            CHECK(parsed == Result::invalid_csv || parsed == Result::invalid_schema ||
                  parsed == Result::too_large);
        }
    }
}

void constructors() {
    bool threw = false;
    try { JournalWriter p({0, 2048}, write_vector, nullptr); }
    catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { JournalWriter p({}, nullptr, nullptr); }
    catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { JournalReader p({1, 83}, count_observation, nullptr); }
    catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
    threw = false;
    try { CsvImporter p({1024, 512}, count_csv, nullptr); }
    catch (const std::invalid_argument&) { threw = true; }
    CHECK(threw);
}
}

void* operator new(std::size_t size) {
    if (void* p = std::malloc(size == 0 ? 1 : size)) { ++allocations; return p; }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete[](p); }

int main() {
    journal_roundtrip_and_tail();
    journal_faults_and_bounds();
    semantic_frame_validation();
    csv_roundtrip();
    csv_errors();
    allocation_bounds();
    constructors();
    deterministic_malformed_streams();
    std::cout << checks << " deterministic checks passed\n";
}
