// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <type_traits>

namespace field::gnss {
inline constexpr std::size_t satellite_capacity = 64, source_capacity = 8;
struct Satellite {
    std::array<char, 3> talker{};
    std::uint16_t prn = 0;
    std::optional<std::uint8_t> signal_id;
    std::optional<std::int16_t> elevation_deg;
    std::optional<std::uint16_t> azimuth_deg;
    std::optional<std::uint8_t> cn0_dbhz;
    std::uint64_t received_ms = 0;
    bool stale = true;
};
struct GsvCycle {
    std::array<char, 3> talker{};
    std::optional<std::uint8_t> signal_id;
    std::uint16_t satellites_reported = 0;
    std::uint8_t messages_expected = 0, messages_received = 0;
    std::uint64_t received_ms = 0;
    bool complete = false, truncated = false, stale = true;
};
struct GgaStatus {
    std::array<char, 3> talker{};
    std::optional<std::uint8_t> quality;
    std::optional<std::uint16_t> satellites_used;
    std::optional<float> hdop;
    std::uint64_t received_ms = 0;
    bool present = false, truncated = false, stale = true;
};
struct GsaStatus {
    std::array<char, 3> talker{};
    std::optional<std::uint8_t> system_id;
    std::optional<char> mode;
    std::optional<std::uint8_t> fix_dimension;
    std::array<std::uint16_t, 12> used_prns{};
    std::uint8_t used_prn_count = 0;
    std::optional<float> pdop, hdop, vdop;
    std::uint64_t received_ms = 0;
    bool truncated = false, stale = true;
};
struct Counters {
    std::uint32_t valid_sentences = 0, checksum_errors = 0, malformed_sentences = 0;
    std::uint32_t overlong_sentences = 0, unsupported_sentences = 0;
    std::uint32_t dropped_satellites = 0, dropped_sources = 0, clock_regressions = 0;
};
struct Snapshot {
    std::array<Satellite, satellite_capacity> satellites{};
    std::array<GsvCycle, source_capacity> gsv_cycles{};
    std::array<GsaStatus, source_capacity> gsa{};
    std::size_t satellite_count = 0, gsv_count = 0, gsa_count = 0;
    GgaStatus gga{};
    Counters counters{};
    std::uint64_t power_generation = 0, last_sentence_ms = 0, last_measurement_ms = 0, captured_ms = 0;
    bool powered = false, has_data = false, complete = false;
    bool truncated = false, input_truncated = false, stale = true;
};
static_assert(std::is_trivially_copyable<Snapshot>::value);
static_assert(sizeof(Snapshot) <= 8192);
struct Config {
    std::uint64_t satellite_stale_ms = 15000;
    std::uint64_t solution_stale_ms = 5000;
    std::uint64_t multipart_gap_ms = 5000;
};
enum class FeedResult { none, accepted, unsupported, bad_checksum, malformed, overlong };
// Serialized app-task owner only. Allocate Parser and caller snapshot in PSRAM
// on target; no dynamic allocation, task, mutex, ISR data or UART owner here.
// GSV identity is RAW talker+PRN+optional signal ID. No constellation inference
// or GSA-to-GSV matching is guessed from ambiguous GN/PRN numbers.
// All optionals describe actual supplied fields: empty CN0 is NOT zero.
// This parser never accepts/invalidates UTC or a position and never votes power.
class Parser {
public:
    explicit Parser(Config config = {}) noexcept : config_(config) { reset(); }
    void reset(std::uint64_t now_ms = 0, bool powered = false) noexcept;
    FeedResult feed(char byte, std::uint64_t received_ms) noexcept;
    void snapshot(std::uint64_t now_ms, Snapshot& output) const noexcept;
private:
    using Fields = std::array<std::string_view, 32>;
    Config config_;
    Snapshot state_{};
    std::array<char, 192> line_{};
    std::array<std::array<std::uint64_t, 2>, source_capacity> message_masks_{};
    std::array<std::uint8_t, satellite_capacity> satellite_source_{}, satellite_message_{};
    std::size_t used_ = 0;
    std::uint64_t last_byte_ms_ = 0;
    bool collecting_ = false, dropping_ = false;
    FeedResult sentence(std::uint64_t now_ms) noexcept;
    bool gsv(const Fields&, std::size_t, std::uint64_t) noexcept;
    bool gga(const Fields&, std::size_t, std::uint64_t) noexcept;
    bool gsa(const Fields&, std::size_t, std::uint64_t) noexcept;
    void erase_satellites(std::size_t source, unsigned message = 0) noexcept;
};
static_assert(sizeof(Parser) <= 9216);
}
