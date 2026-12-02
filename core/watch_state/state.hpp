// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "timepieces.hpp"
#include "watch_time.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace watch_state {
struct State {
    timepieces::Settings settings;
    timepieces::AlarmConfig alarm;
    timepieces::AlarmMemory alarm_memory;
    watch_time::PersistedState clock;
};
inline constexpr std::size_t encoded_size = 112;
inline constexpr std::uint16_t format_version = 1;
using Encoded = std::array<std::uint8_t, encoded_size>;
enum class Status {
    Ok, NullBuffer, InvalidSize, BadMagic, UnsupportedVersion, BadChecksum,
    InvalidFlags, NonCanonical, InvalidSettings, InvalidAlarm, InvalidAlarmMemory, InvalidClock
};
// No I/O or global TZ mutation. Both operations leave output unchanged on failure.
// CRC32/ISO-HDLC detects accidental corruption; it is not authentication.
Status encode(const State& state, Encoded& output);
Status decode(const std::uint8_t* bytes, std::size_t size, State& output);
inline Status decode(const Encoded& bytes, State& output) {
    return decode(bytes.data(), bytes.size(), output);
}

// V1 little-endian wire layout, independent of native struct padding:
// 0..3 magic WSTP; 4..5 version; 6..7 total length112; 8 GPS hours; 9 brightness;
// 10..11 timeout seconds; 12 TZ byte length1..63; 13..76 TZ bytes + zero padding;
// 77 flags (bit0 alarm enabled, bit1 consumed day, bit2 last sync present);
// 78 hour;79 minute;80 snooze minutes;81..82 grace seconds;83..90 YYYYMMDD day;
// 91..94 clock state version1;95..102 last-success UTC;103..107 reserved zero;
// 108..111 CRC32 over bytes0..107 (poly0xedb88320, init/final xor0xffffffff).
// Absent consumed day/last sync MUST have a zero numeric field. Consumed dates
// use the timezone adapter's Gregorian YYYYMMDD identity, years1970..9999.
}
