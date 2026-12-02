// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "manual_time.hpp"
#include "state.hpp"

namespace manual_time {
struct State {
    watch_state::State watch;
    Metadata manual;
};
inline constexpr std::size_t encoded_size = 144;
inline constexpr std::uint16_t format_version = 2;
using Encoded = std::array<std::uint8_t, encoded_size>;
enum class CodecStatus {
    Ok, NullBuffer, InvalidSize, BadMagic, UnsupportedVersion, BadChecksum,
    NonCanonical, InvalidLegacyState, InvalidMetadata
};
struct DecodeStatus {
    CodecStatus code = CodecStatus::Ok;
    bool migrated_v1 = false;
    watch_state::Status legacy = watch_state::Status::Ok;
};
// V2 WSTM envelope: versionLE16=2, lengthLE16=144, embedded canonical112B WSTP
// V1 record at8..119, source120, manual-present bit0 at121, reserved122..123,
// anchor UTCLE64 at124..131, reserved132..139, CRC32/ISO-HDLC at140..143.
// Decoder also accepts exactly112B V1. No settings/alarm/GPS history is dropped.
// Pure codec; parent should retain the old NVS record/key until V2 save succeeds.
// CRC detects accidental corruption, not malicious modification/authentication.
CodecStatus encode(const State&, Encoded& output);
DecodeStatus decode(const std::uint8_t*, std::size_t size, State& output);
} // namespace manual_time
