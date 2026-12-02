// SPDX-License-Identifier: GPL-3.0-only
#include "state_codec.hpp"
#include <algorithm>
#include <limits>

namespace manual_time {
namespace {
std::uint32_t crc(const std::uint8_t* bytes, std::size_t size) {
    std::uint32_t value = 0xffffffff;
    for (std::size_t i = 0; i < size; ++i) {
        value ^= bytes[i];
        for (unsigned j = 0; j < 8; ++j) value = (value >> 1) ^ ((value & 1) ? 0xedb88320 : 0);
    }
    return value ^ 0xffffffff;
}
std::uint64_t read(const std::uint8_t* bytes, std::size_t start, unsigned count) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < count; ++i) value |= static_cast<std::uint64_t>(bytes[start + i]) << (i * 8);
    return value;
}
void write(Encoded& bytes, std::size_t start, std::uint64_t value, unsigned count) {
    for (unsigned i = 0; i < count; ++i) bytes[start + i] = static_cast<std::uint8_t>(value >> (i * 8));
}
bool valid(const State& state) {
    return valid_metadata(state.manual) &&
        (state.manual.source != Source::Gps || state.watch.clock.has_last_success);
}
} // namespace
CodecStatus encode(const State& state, Encoded& output) {
    watch_state::Encoded legacy;
    if (watch_state::encode(state.watch, legacy) != watch_state::Status::Ok) return CodecStatus::InvalidLegacyState;
    if (!valid(state)) return CodecStatus::InvalidMetadata;
    Encoded bytes{};
    bytes[0] = 'W'; bytes[1] = 'S'; bytes[2] = 'T'; bytes[3] = 'M';
    write(bytes, 4, format_version, 2);
    write(bytes, 6, encoded_size, 2);
    std::copy(legacy.begin(), legacy.end(), bytes.begin() + 8);
    bytes[120] = static_cast<std::uint8_t>(state.manual.source);
    bytes[121] = state.manual.has_manual_anchor ? 1 : 0;
    write(bytes, 124, static_cast<std::uint64_t>(state.manual.manual_anchor_utc), 8);
    write(bytes, 140, crc(bytes.data(), 140), 4);
    output = bytes;
    return CodecStatus::Ok;
}
DecodeStatus decode(const std::uint8_t* bytes, std::size_t size, State& output) {
    DecodeStatus status;
    auto reject = [&](CodecStatus error) { status.code = error; return status; };
    if (!bytes) return reject(CodecStatus::NullBuffer);
    if (size != watch_state::encoded_size && size != encoded_size) return reject(CodecStatus::InvalidSize);
    State candidate;
    if (size == watch_state::encoded_size) {
        status.legacy = watch_state::decode(bytes, size, candidate.watch);
        if (status.legacy != watch_state::Status::Ok) return reject(CodecStatus::InvalidLegacyState);
        candidate.manual.source = candidate.watch.clock.has_last_success ? Source::Gps : Source::RtcHoldover;
        status.migrated_v1 = true;
    } else {
        if (bytes[0] != 'W' || bytes[1] != 'S' || bytes[2] != 'T' || bytes[3] != 'M') return reject(CodecStatus::BadMagic);
        if (read(bytes, 4, 2) != format_version) return reject(CodecStatus::UnsupportedVersion);
        if (read(bytes, 6, 2) != encoded_size) return reject(CodecStatus::InvalidSize);
        if (read(bytes, 140, 4) != crc(bytes, 140)) return reject(CodecStatus::BadChecksum);
        if ((bytes[121] & 0xfe) || bytes[122] || bytes[123]) return reject(CodecStatus::NonCanonical);
        for (unsigned i = 132; i < 140; ++i) if (bytes[i]) return reject(CodecStatus::NonCanonical);
        status.legacy = watch_state::decode(bytes + 8, watch_state::encoded_size, candidate.watch);
        if (status.legacy != watch_state::Status::Ok) return reject(CodecStatus::InvalidLegacyState);
        const auto anchor = read(bytes, 124, 8);
        if (anchor > static_cast<std::uint64_t>(std::numeric_limits<Utc>::max())) return reject(CodecStatus::InvalidMetadata);
        candidate.manual = {static_cast<Source>(bytes[120]), bytes[121] != 0, static_cast<Utc>(anchor)};
        if (!valid(candidate)) return reject(CodecStatus::InvalidMetadata);
    }
    output = candidate;
    return status;
}
} // namespace manual_time
