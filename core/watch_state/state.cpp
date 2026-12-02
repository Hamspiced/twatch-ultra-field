// SPDX-License-Identifier: GPL-3.0-only
#include "state.hpp"
#include "timezone.hpp"
#include <algorithm>
#include <cstring>
#include <limits>
#include <string_view>

namespace watch_state {
namespace {
constexpr std::size_t crc_offset = 108;
std::uint32_t crc32(const std::uint8_t* data, std::size_t size) {
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
    }
    return crc ^ 0xffffffffu;
}
void write(Encoded& bytes, std::size_t offset, std::uint64_t value, std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) bytes[offset + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
std::uint64_t read(const std::uint8_t* bytes, std::size_t offset, std::size_t width) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < width; ++i) value |= static_cast<std::uint64_t>(bytes[offset + i]) << (i * 8);
    return value;
}
bool valid_day(std::int64_t day) {
    if (day < 19700101 || day > 99991231) return false;
    const auto year = static_cast<unsigned>(day / 10000);
    const auto month = static_cast<unsigned>((day / 100) % 100);
    const auto date = static_cast<unsigned>(day % 100);
    if (month < 1 || month > 12) return false;
    constexpr unsigned days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    return date >= 1 && date <= days[month - 1] + (month == 2 && leap ? 1u : 0u);
}
Status validate(const State& state, std::size_t& zone_size) {
    const auto& settings = state.settings;
    const auto end = std::find(settings.timezone_rule.begin(), settings.timezone_rule.end(), '\0');
    if (end == settings.timezone_rule.end()) return Status::InvalidSettings;
    zone_size = static_cast<std::size_t>(end - settings.timezone_rule.begin());
    if ((settings.gps_interval_hours != 24 && settings.gps_interval_hours != 48) ||
        settings.brightness_percent < 5 || settings.brightness_percent > 100 ||
        settings.display_timeout_seconds < 5 || settings.display_timeout_seconds > 300 ||
        !timepieces::Timezone::validate_rule(std::string_view(settings.timezone_rule.data(), zone_size)))
        return Status::InvalidSettings;
    const auto& alarm = state.alarm;
    if (alarm.hour > 23 || alarm.minute > 59 || alarm.snooze_minutes < 1 ||
        alarm.snooze_minutes > 60 || alarm.catchup_seconds > 300) return Status::InvalidAlarm;
    if (state.alarm_memory.consumed ? !valid_day(state.alarm_memory.day_id) : state.alarm_memory.day_id != 0)
        return Status::InvalidAlarmMemory;
    if (state.clock.version != 1 ||
        (state.clock.has_last_success ?
         state.clock.last_success_utc < watch_time::min_utc ||
         state.clock.last_success_utc >= watch_time::max_utc : state.clock.last_success_utc != 0))
        return Status::InvalidClock;
    return Status::Ok;
}
}

Status encode(const State& state, Encoded& output) {
    std::size_t zone_size = 0;
    const auto status = validate(state, zone_size);
    if (status != Status::Ok) return status;
    Encoded bytes{};
    bytes[0] = 'W'; bytes[1] = 'S'; bytes[2] = 'T'; bytes[3] = 'P';
    write(bytes, 4, format_version, 2);
    write(bytes, 6, encoded_size, 2);
    bytes[8] = state.settings.gps_interval_hours;
    bytes[9] = state.settings.brightness_percent;
    write(bytes, 10, state.settings.display_timeout_seconds, 2);
    bytes[12] = static_cast<std::uint8_t>(zone_size);
    std::memcpy(bytes.data() + 13, state.settings.timezone_rule.data(), zone_size);
    bytes[77] = static_cast<std::uint8_t>((state.alarm.enabled ? 1u : 0u) |
                                        (state.alarm_memory.consumed ? 2u : 0u) |
                                        (state.clock.has_last_success ? 4u : 0u));
    bytes[78] = state.alarm.hour;
    bytes[79] = state.alarm.minute;
    bytes[80] = state.alarm.snooze_minutes;
    write(bytes, 81, state.alarm.catchup_seconds, 2);
    write(bytes, 83, static_cast<std::uint64_t>(state.alarm_memory.day_id), 8);
    write(bytes, 91, state.clock.version, 4);
    write(bytes, 95, static_cast<std::uint64_t>(state.clock.last_success_utc), 8);
    write(bytes, crc_offset, crc32(bytes.data(), crc_offset), 4);
    output = bytes;
    return Status::Ok;
}

Status decode(const std::uint8_t* bytes, std::size_t size, State& output) {
    if (!bytes) return Status::NullBuffer;
    if (size != encoded_size) return Status::InvalidSize;
    if (bytes[0] != 'W' || bytes[1] != 'S' || bytes[2] != 'T' || bytes[3] != 'P') return Status::BadMagic;
    if (read(bytes, 4, 2) != format_version) return Status::UnsupportedVersion;
    if (read(bytes, 6, 2) != encoded_size) return Status::InvalidSize;
    if (read(bytes, crc_offset, 4) != crc32(bytes, crc_offset)) return Status::BadChecksum;
    if (bytes[77] & 0xf8u) return Status::InvalidFlags;
    for (std::size_t i = 103; i < crc_offset; ++i) if (bytes[i]) return Status::NonCanonical;
    const auto zone_size = bytes[12];
    if (zone_size < 1 || zone_size > 63) return Status::InvalidSettings;
    for (std::size_t i = 0; i < zone_size; ++i) if (!bytes[13 + i]) return Status::NonCanonical;
    for (std::size_t i = zone_size; i < 64; ++i) if (bytes[13 + i]) return Status::NonCanonical;
    const auto day = read(bytes, 83, 8);
    const auto utc = read(bytes, 95, 8);
    if (day > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        return Status::InvalidAlarmMemory;
    if (utc > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return Status::InvalidClock;
    State candidate;
    candidate.settings.gps_interval_hours = bytes[8];
    candidate.settings.brightness_percent = bytes[9];
    candidate.settings.display_timeout_seconds = static_cast<std::uint16_t>(read(bytes, 10, 2));
    std::memcpy(candidate.settings.timezone_rule.data(), bytes + 13, 64);
    candidate.alarm.enabled = (bytes[77] & 1u) != 0;
    candidate.alarm_memory.consumed = (bytes[77] & 2u) != 0;
    candidate.clock.has_last_success = (bytes[77] & 4u) != 0;
    candidate.alarm.hour = bytes[78];
    candidate.alarm.minute = bytes[79];
    candidate.alarm.snooze_minutes = bytes[80];
    candidate.alarm.catchup_seconds = static_cast<std::uint16_t>(read(bytes, 81, 2));
    candidate.alarm_memory.day_id = static_cast<std::int64_t>(day);
    candidate.clock.version = static_cast<std::uint32_t>(read(bytes, 91, 4));
    candidate.clock.last_success_utc = static_cast<std::int64_t>(utc);
    std::size_t checked_size = 0;
    const auto status = validate(candidate, checked_size);
    if (status != Status::Ok) return status;
    output = candidate;
    return Status::Ok;
}
}
