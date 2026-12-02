// SPDX-License-Identifier: GPL-3.0-only
#include "state.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace watch_state;
namespace {
void zone(State& state, std::string_view text) {
    CHECK(text.size() < state.settings.timezone_rule.size());
    state.settings.timezone_rule.fill(0);
    std::memcpy(state.settings.timezone_rule.data(), text.data(), text.size());
}
bool equal(const State& a, const State& b) {
    return a.settings.gps_interval_hours == b.settings.gps_interval_hours &&
        a.settings.brightness_percent == b.settings.brightness_percent &&
        a.settings.display_timeout_seconds == b.settings.display_timeout_seconds &&
        a.settings.timezone_rule == b.settings.timezone_rule &&
        a.alarm.enabled == b.alarm.enabled && a.alarm.hour == b.alarm.hour &&
        a.alarm.minute == b.alarm.minute && a.alarm.snooze_minutes == b.alarm.snooze_minutes &&
        a.alarm.catchup_seconds == b.alarm.catchup_seconds &&
        a.alarm_memory.consumed == b.alarm_memory.consumed &&
        a.alarm_memory.day_id == b.alarm_memory.day_id &&
        a.clock.version == b.clock.version && a.clock.has_last_success == b.clock.has_last_success &&
        a.clock.last_success_utc == b.clock.last_success_utc;
}
State sample() {
    State state;
    state.settings.gps_interval_hours = 48;
    state.settings.brightness_percent = 100;
    state.settings.display_timeout_seconds = 300;
    zone(state, "EST5EDT,M3.2.0,M11.1.0");
    state.alarm = {true, 23, 59, 60, 300};
    state.alarm_memory = {true, 20240229};
    state.clock = {1, true, watch_time::max_utc - 1};
    return state;
}
void write(Encoded& bytes, std::size_t offset, std::uint64_t value, std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (8 * i));
}
void repair_crc(Encoded& bytes) {
    std::uint32_t value = ~0u;
    for (std::size_t i = 0; i < 108; ++i) {
        value ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit) {
            const bool low = (value & 1u) != 0;
            value >>= 1;
            if (low) value ^= 0xedb88320u;
        }
    }
    write(bytes, 108, value ^ ~0u, 4);
}
void bad_wire(Encoded bytes, Status expected) {
    repair_crc(bytes); // Validate payload checks independently of corruption detection.
    State output = sample();
    const State original = output;
    CHECK(decode(bytes, output) == expected);
    CHECK(equal(output, original));
}
void bad_encode(const State& state, Status expected) {
    Encoded output;
    output.fill(0xa5);
    const auto original = output;
    CHECK(encode(state, output) == expected);
    CHECK(output == original);
}
void golden_and_roundtrip() {
    static_assert(encoded_size <= 128);
    Encoded bytes;
    CHECK(encode({}, bytes) == Status::Ok);
    // Independently generated with Python struct.pack_into + zlib.crc32.
    constexpr std::string_view golden =
        "575354500100700018321e000455544330000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000700053c0000000000000000000100000000000000000000000000000000907eec78";
    CHECK(golden.size() == encoded_size * 2);
    auto hex = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    for (std::size_t i = 0; i < encoded_size; ++i)
        CHECK(bytes[i] == static_cast<std::uint8_t>(hex(golden[i * 2]) * 16 + hex(golden[i * 2 + 1])));
    State decoded = sample();
    CHECK(decode(bytes, decoded) == Status::Ok);
    CHECK(equal(decoded, {}));
    const auto state = sample();
    CHECK(encode(state, bytes) == Status::Ok);
    CHECK(bytes[77] == 7);
    CHECK(bytes[10] == 44 && bytes[11] == 1); // 300 little endian
    CHECK(decode(bytes, decoded) == Status::Ok && equal(state, decoded));
    Encoded again;
    CHECK(encode(decoded, again) == Status::Ok && bytes == again);
    State low;
    low.settings.brightness_percent = 5;
    low.settings.display_timeout_seconds = 5;
    low.alarm = {false, 0, 0, 1, 0};
    low.clock = {1, true, watch_time::min_utc};
    low.alarm_memory = {true, 19700101};
    CHECK(encode(low, bytes) == Status::Ok && decode(bytes, decoded) == Status::Ok && equal(low, decoded));
    low.alarm_memory.day_id = 99991231;
    CHECK(encode(low, bytes) == Status::Ok);
    zone(low, std::string(62, 'A') + "0");
    CHECK(encode(low, bytes) == Status::Ok && decode(bytes, decoded) == Status::Ok);
    CHECK(bytes[12] == 63 && decoded.settings.timezone_rule[63] == '\0');
    // Native inactive text tails are normalized, never leaked into the record.
    low = {};
    low.settings.timezone_rule[63] = 'X';
    CHECK(encode(low, bytes) == Status::Ok);
    CHECK(bytes[76] == 0);
    CHECK(decode(bytes, decoded) == Status::Ok && decoded.settings.timezone_rule[63] == '\0');
}
void malformed() {
    Encoded base;
    CHECK(encode({}, base) == Status::Ok);
    State output = sample();
    const auto original = output;
    CHECK(decode(nullptr, encoded_size, output) == Status::NullBuffer && equal(output, original));
    for (std::size_t size = 0; size < encoded_size; ++size)
        CHECK(decode(base.data(), size, output) == Status::InvalidSize && equal(output, original));
    CHECK(decode(base.data(), encoded_size + 1, output) == Status::InvalidSize);
    for (std::size_t index = 0; index < encoded_size; ++index) {
        for (unsigned bit = 0; bit < 8; ++bit) {
            auto bytes = base;
            bytes[index] ^= static_cast<std::uint8_t>(1u << bit);
            CHECK(decode(bytes, output) != Status::Ok);
            CHECK(equal(output, original));
        }
    }
    auto bytes = base; bytes[0] = 'X'; bad_wire(bytes, Status::BadMagic);
    bytes = base; bytes[4] = 2; bad_wire(bytes, Status::UnsupportedVersion);
    bytes = base; bytes[6] = 111; bad_wire(bytes, Status::InvalidSize);
    bytes = base; bytes[20] ^= 1; CHECK(decode(bytes, output) == Status::BadChecksum);
    for (unsigned flag = 8; flag < 256; flag <<= 1) {
        bytes = base; bytes[77] = static_cast<std::uint8_t>(flag);
        bad_wire(bytes, Status::InvalidFlags);
    }
    for (std::size_t i = 103; i < 108; ++i) { bytes = base; bytes[i] = 1; bad_wire(bytes, Status::NonCanonical); }
    bytes = base; bytes[12] = 0; bad_wire(bytes, Status::InvalidSettings);
    bytes = base; bytes[12] = 64; bad_wire(bytes, Status::InvalidSettings);
    bytes = base; bytes[14] = 0; bad_wire(bytes, Status::NonCanonical);
    bytes = base; bytes[76] = 1; bad_wire(bytes, Status::NonCanonical);
    bytes = base; std::fill(bytes.begin() + 13, bytes.begin() + 77, 0);
    bytes[12] = 3; bytes[13] = 'B'; bytes[14] = 'A'; bytes[15] = 'D';
    bad_wire(bytes, Status::InvalidSettings); // printable but invalid POSIX TZ
    bytes = base; bytes[8] = 25; bad_wire(bytes, Status::InvalidSettings);
    bytes = base; bytes[9] = 4; bad_wire(bytes, Status::InvalidSettings);
    bytes = base; write(bytes, 10, 301, 2); bad_wire(bytes, Status::InvalidSettings);
    bytes = base; bytes[78] = 24; bad_wire(bytes, Status::InvalidAlarm);
    bytes = base; bytes[79] = 60; bad_wire(bytes, Status::InvalidAlarm);
    bytes = base; bytes[80] = 0; bad_wire(bytes, Status::InvalidAlarm);
    bytes = base; write(bytes, 81, 301, 2); bad_wire(bytes, Status::InvalidAlarm);
    bytes = base; write(bytes, 83, 20240101, 8); bad_wire(bytes, Status::InvalidAlarmMemory); // absent flag
    for (const auto day : {0ull, 20240230ull, 21000229ull, 20241301ull, 19691231ull,
                           std::numeric_limits<unsigned long long>::max()}) {
        bytes = base; bytes[77] = 2; write(bytes, 83, day, 8); bad_wire(bytes, Status::InvalidAlarmMemory);
    }
    bytes = base; write(bytes, 91, 2, 4); bad_wire(bytes, Status::InvalidClock);
    bytes = base; write(bytes, 95, watch_time::min_utc, 8); bad_wire(bytes, Status::InvalidClock); // absent flag
    for (const auto utc : {0ull, static_cast<unsigned long long>(watch_time::min_utc - 1),
                           static_cast<unsigned long long>(watch_time::max_utc),
                           std::numeric_limits<unsigned long long>::max()}) {
        bytes = base; bytes[77] = 4; write(bytes, 95, utc, 8); bad_wire(bytes, Status::InvalidClock);
    }
    CHECK(equal(output, original));
}
void invalid_native() {
    State state;
    state.settings.gps_interval_hours = 25; bad_encode(state, Status::InvalidSettings);
    state = {}; state.settings.brightness_percent = 101; bad_encode(state, Status::InvalidSettings);
    state = {}; state.settings.display_timeout_seconds = 0; bad_encode(state, Status::InvalidSettings);
    state = {}; state.settings.timezone_rule.fill('A'); bad_encode(state, Status::InvalidSettings);
    state = {}; zone(state, "EST5EDT"); bad_encode(state, Status::InvalidSettings);
    state = {}; state.alarm.hour = 24; bad_encode(state, Status::InvalidAlarm);
    state = {}; state.alarm.minute = 60; bad_encode(state, Status::InvalidAlarm);
    state = {}; state.alarm.snooze_minutes = 61; bad_encode(state, Status::InvalidAlarm);
    state = {}; state.alarm.catchup_seconds = 301; bad_encode(state, Status::InvalidAlarm);
    state = {}; state.alarm_memory = {true, -1}; bad_encode(state, Status::InvalidAlarmMemory);
    state = {}; state.alarm_memory.day_id = 20240101; bad_encode(state, Status::InvalidAlarmMemory);
    state = {}; state.clock.version = 2; bad_encode(state, Status::InvalidClock);
    state = {}; state.clock.last_success_utc = watch_time::min_utc; bad_encode(state, Status::InvalidClock);
    state = {}; state.clock = {1, true, -1}; bad_encode(state, Status::InvalidClock);
}
}
int main() {
    const auto* current = std::getenv("TZ");
    const bool had_tz = current != nullptr;
    const std::string before = current ? current : "";
    golden_and_roundtrip();
    malformed();
    invalid_native();
    const auto* after = std::getenv("TZ");
    CHECK((after != nullptr) == had_tz);
    CHECK(!after || std::string(after) == before); // syntax-only dependency does not configure global TZ
    std::cout << "Watch state 112-byte golden/CRC, 896 bit flips, malformed bounds and atomic output passed\n";
}
