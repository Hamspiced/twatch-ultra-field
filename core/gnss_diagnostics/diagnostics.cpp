// SPDX-License-Identifier: GPL-3.0-only
#include "diagnostics.hpp"
#include <algorithm>
#include <limits>
#include <new>

namespace field::gnss {
namespace {
void increment(std::uint32_t& value) noexcept { if (value != UINT32_MAX) ++value; }
bool old(std::uint64_t now, std::uint64_t received, std::uint64_t ttl) noexcept {
    return now < received || now - received > ttl;
}
int hex(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
bool integer(std::string_view text, int minimum, int maximum, int& value) noexcept {
    if (text.empty() || text.size() > 6) return false;
    std::size_t at = 0; bool negative = false;
    if (text.front() == '-') { if (minimum >= 0 || text.size() == 1) return false; negative = true; ++at; }
    int parsed = 0;
    for (; at < text.size(); ++at) {
        if (text[at] < '0' || text[at] > '9') return false;
        parsed = parsed * 10 + text[at] - '0';
    }
    value = negative ? -parsed : parsed;
    return value >= minimum && value <= maximum;
}
template<class T> bool optional_integer(std::string_view text, int minimum, int maximum,
                                       std::optional<T>& value) noexcept {
    if (text.empty()) { value.reset(); return true; }
    int parsed = 0;
    if (!integer(text, minimum, maximum, parsed)) return false;
    value = static_cast<T>(parsed); return true;
}
bool dop(std::string_view text, std::optional<float>& out) noexcept {
    if (text.empty()) { out.reset(); return true; }
    if (text.size() > 9) return false;
    double value = 0, scale = 0.1;
    bool decimal = false, any = false, fraction = false;
    for (const char c : text) {
        if (c == '.') { if (decimal) return false; decimal = true; continue; }
        if (c < '0' || c > '9') return false;
        any = true;
        if (decimal) { value += (c - '0') * scale; scale *= 0.1; fraction = true; }
        else value = value * 10 + c - '0';
        if (value > 9999) return false;
    }
    if (!any || (decimal && !fraction)) return false;
    out = static_cast<float>(value); return true;
}
std::array<char, 3> talker(std::string_view command) noexcept {
    return {command[0], command[1], '\0'};
}
bool bit(const std::array<std::uint64_t, 2>& mask, unsigned message) noexcept {
    return (mask[(message - 1) / 64] & (std::uint64_t{1} << ((message - 1) % 64))) != 0;
}
void set_bit(std::array<std::uint64_t, 2>& mask, unsigned message) noexcept {
    mask[(message - 1) / 64] |= std::uint64_t{1} << ((message - 1) % 64);
}
}
void Parser::reset(std::uint64_t now, bool powered) noexcept {
    const auto generation = state_.power_generation == UINT64_MAX ? UINT64_MAX : state_.power_generation + 1;
    // Initialize directly in caller storage; no multi-kilobyte stack temporary.
    state_.~Snapshot(); ::new (static_cast<void*>(&state_)) Snapshot{};
    state_.power_generation = generation; state_.powered = powered; state_.captured_ms = now;
    line_.fill(0); message_masks_.fill({}); satellite_source_.fill(0); satellite_message_.fill(0);
    used_ = 0; last_byte_ms_ = now; collecting_ = dropping_ = false;
}
FeedResult Parser::feed(char byte, std::uint64_t now) noexcept {
    if (!state_.powered) return FeedResult::none;
    if (now < last_byte_ms_) {
        increment(state_.counters.clock_regressions);
        collecting_ = dropping_ = false; used_ = 0;
    }
    last_byte_ms_ = now;
    if (byte == '$') { collecting_ = true; dropping_ = false; used_ = 0; return FeedResult::none; }
    if (byte == '\r' || byte == '\n') {
        if (!collecting_) { dropping_ = false; return FeedResult::none; }
        collecting_ = false;
        const auto result = sentence(now);
        used_ = 0; line_.fill(0); return result;
    }
    if (!collecting_ || dropping_) return FeedResult::none;
    const auto code = static_cast<unsigned char>(byte);
    if (code < 32 || code > 126) {
        collecting_ = false; used_ = 0; increment(state_.counters.malformed_sentences);
        return FeedResult::malformed;
    }
    if (used_ == line_.size()) {
        collecting_ = false; dropping_ = true; used_ = 0;
        state_.input_truncated = true; increment(state_.counters.overlong_sentences);
        return FeedResult::overlong;
    }
    line_[used_++] = byte; return FeedResult::none;
}
FeedResult Parser::sentence(std::uint64_t now) noexcept {
    if (used_ < 4 || line_[used_ - 3] != '*' || hex(line_[used_ - 2]) < 0 || hex(line_[used_ - 1]) < 0) {
        increment(state_.counters.malformed_sentences); return FeedResult::malformed;
    }
    const auto star = used_ - 3;
    unsigned checksum = 0;
    for (std::size_t i = 0; i < star; ++i) checksum ^= static_cast<unsigned char>(line_[i]);
    if (checksum != static_cast<unsigned>(hex(line_[used_ - 2]) * 16 + hex(line_[used_ - 1]))) {
        increment(state_.counters.checksum_errors); return FeedResult::bad_checksum;
    }
    increment(state_.counters.valid_sentences); state_.last_sentence_ms = now;
    const std::string_view body(line_.data(), star);
    const auto separator = body.find(',');
    const auto command = body.substr(0, separator);
    if (command.size() != 5 || command[0] < 'A' || command[0] > 'Z' ||
        command[1] < 'A' || command[1] > 'Z' ||
        (command.substr(2) != "GSV" && command.substr(2) != "GSA" && command.substr(2) != "GGA")) {
        increment(state_.counters.unsupported_sentences); return FeedResult::unsupported;
    }
    Fields fields{}; std::size_t count = 0, start = 0;
    for (std::size_t i = 0; i <= body.size(); ++i) {
        if (i < body.size() && body[i] != ',') continue;
        if (count == fields.size()) {
            state_.input_truncated = true; increment(state_.counters.malformed_sentences);
            return FeedResult::malformed;
        }
        fields[count++] = body.substr(start, i - start); start = i + 1;
    }
    const bool accepted = command.substr(2) == "GSV" ? gsv(fields, count, now) :
        command.substr(2) == "GGA" ? gga(fields, count, now) : gsa(fields, count, now);
    if (!accepted) { increment(state_.counters.malformed_sentences); return FeedResult::malformed; }
    state_.has_data = true; state_.last_measurement_ms = now;
    return FeedResult::accepted;
}
void Parser::erase_satellites(std::size_t source, unsigned message) noexcept {
    for (std::size_t i = 0; i < state_.satellite_count;) {
        if (satellite_source_[i] != source || (message && satellite_message_[i] != message)) { ++i; continue; }
        for (std::size_t j = i + 1; j < state_.satellite_count; ++j) {
            state_.satellites[j - 1] = state_.satellites[j];
            satellite_source_[j - 1] = satellite_source_[j]; satellite_message_[j - 1] = satellite_message_[j];
        }
        --state_.satellite_count; state_.satellites[state_.satellite_count] = {};
        satellite_source_[state_.satellite_count] = satellite_message_[state_.satellite_count] = 0;
    }
}
bool Parser::gsv(const Fields& fields, std::size_t count, std::uint64_t now) noexcept {
    int expected = 0, message = 0, reported = 0;
    if (count < 4 || !integer(fields[1], 1, 99, expected) || !integer(fields[2], 1, expected, message) ||
        !integer(fields[3], 0, 999, reported)) return false;
    const auto remaining = count - 4;
    const bool signal_present = remaining % 4 == 1;
    const auto satellite_fields = remaining - (signal_present ? 1 : 0);
    if (satellite_fields % 4 || satellite_fields / 4 > 4) return false;
    std::optional<std::uint8_t> signal;
    if (signal_present && !optional_integer(fields[count - 1], 0, 255, signal)) return false;
    const auto source_talker = talker(fields[0]);
    std::array<Satellite, 4> parsed{};
    std::size_t parsed_count = 0;
    for (std::size_t n = 0; n < satellite_fields / 4; ++n) {
        const auto field = 4 + n * 4;
        if (fields[field].empty()) {
            if (!fields[field + 1].empty() || !fields[field + 2].empty() || !fields[field + 3].empty()) return false;
            continue;
        }
        int prn = 0;
        Satellite row;
        if (!integer(fields[field], 1, 999, prn) ||
            !optional_integer(fields[field + 1], -90, 90, row.elevation_deg) ||
            !optional_integer(fields[field + 2], 0, 360, row.azimuth_deg) ||
            !optional_integer(fields[field + 3], 0, 99, row.cn0_dbhz)) return false;
        row.talker = source_talker; row.signal_id = signal; row.prn = static_cast<std::uint16_t>(prn);
        row.received_ms = now; row.stale = false; parsed[parsed_count++] = row;
    }
    if (parsed_count && reported == 0) return false;
    std::size_t source = 0;
    for (; source < state_.gsv_count; ++source)
        if (state_.gsv_cycles[source].talker == source_talker && state_.gsv_cycles[source].signal_id == signal) break;
    if (source == state_.gsv_count) {
        if (source == source_capacity) {
            increment(state_.counters.dropped_sources);
            for (std::size_t n = 0; n < parsed_count; ++n) increment(state_.counters.dropped_satellites);
            return true;
        }
        ++state_.gsv_count;
    }
    auto& cycle = state_.gsv_cycles[source];
    auto& mask = message_masks_[source];
    const bool restart = cycle.complete || cycle.messages_expected != expected ||
        cycle.satellites_reported != reported || old(now, cycle.received_ms, config_.multipart_gap_ms) ||
        (message == 1 && bit(mask, 1));
    if (restart) {
        erase_satellites(source); mask = {}; cycle = {};
    }
    cycle.talker = source_talker; cycle.signal_id = signal;
    cycle.messages_expected = static_cast<std::uint8_t>(expected);
    cycle.satellites_reported = static_cast<std::uint16_t>(reported);
    cycle.received_ms = now; cycle.stale = false;
    cycle.truncated |= reported > static_cast<int>(satellite_capacity);
    erase_satellites(source, static_cast<unsigned>(message));
    for (std::size_t n = 0; n < parsed_count; ++n) {
        std::size_t slot = 0;
        for (; slot < state_.satellite_count; ++slot)
            if (satellite_source_[slot] == source && state_.satellites[slot].prn == parsed[n].prn) break;
        if (slot == state_.satellite_count) {
            if (slot == satellite_capacity) {
                cycle.truncated = true; increment(state_.counters.dropped_satellites); continue;
            }
            ++state_.satellite_count;
        }
        state_.satellites[slot] = parsed[n]; satellite_source_[slot] = static_cast<std::uint8_t>(source);
        satellite_message_[slot] = static_cast<std::uint8_t>(message);
    }
    if (!bit(mask, static_cast<unsigned>(message))) ++cycle.messages_received;
    set_bit(mask, static_cast<unsigned>(message));
    cycle.complete = true;
    for (unsigned n = 1; n <= static_cast<unsigned>(expected); ++n)
        if (!bit(mask, n)) { cycle.complete = false; break; }
    if (cycle.complete) {
        std::size_t retained = 0;
        for (std::size_t n = 0; n < state_.satellite_count; ++n) retained += satellite_source_[n] == source;
        if (retained != static_cast<std::size_t>(reported)) cycle.truncated = true;
    }
    return true;
}
bool Parser::gga(const Fields& fields, std::size_t count, std::uint64_t now) noexcept {
    if (count < 9) return false;
    GgaStatus value;
    if (!optional_integer(fields[6], 0, 9, value.quality) ||
        !optional_integer(fields[7], 0, 999, value.satellites_used) || !dop(fields[8], value.hdop)) return false;
    value.talker = talker(fields[0]); value.received_ms = now;
    value.present = true; value.stale = false; value.truncated = count < 15 || count > 15;
    state_.gga = value; return true;
}
bool Parser::gsa(const Fields& fields, std::size_t count, std::uint64_t now) noexcept {
    if (count < 18) return false;
    GsaStatus value;
    if (!fields[1].empty()) {
        if (fields[1] != "A" && fields[1] != "M") return false;
        value.mode = fields[1][0];
    }
    if (!optional_integer(fields[2], 1, 3, value.fix_dimension) ||
        !dop(fields[15], value.pdop) || !dop(fields[16], value.hdop) || !dop(fields[17], value.vdop) ||
        (count >= 19 && !optional_integer(fields[18], 0, 99, value.system_id))) return false;
    for (std::size_t i = 3; i < 15; ++i) {
        if (fields[i].empty()) continue;
        int prn = 0;
        if (!integer(fields[i], 1, 999, prn)) return false;
        value.used_prns[value.used_prn_count++] = static_cast<std::uint16_t>(prn);
    }
    value.talker = talker(fields[0]); value.received_ms = now; value.stale = false; value.truncated = count > 19;
    std::size_t slot = 0;
    for (; slot < state_.gsa_count; ++slot)
        if (state_.gsa[slot].talker == value.talker && state_.gsa[slot].system_id == value.system_id) break;
    if (slot == state_.gsa_count) {
        if (slot == source_capacity) { increment(state_.counters.dropped_sources); return true; }
        ++state_.gsa_count;
    }
    state_.gsa[slot] = value; return true;
}
void Parser::snapshot(std::uint64_t now, Snapshot& out) const noexcept {
    out = state_; out.captured_ms = now;
    out.complete = out.gsv_count != 0; out.truncated = out.input_truncated || out.counters.dropped_sources != 0;
    bool fresh = false;
    for (std::size_t i = 0; i < out.satellite_count; ++i) {
        auto& row = out.satellites[i];
        row.stale = !out.powered || old(now, row.received_ms, config_.satellite_stale_ms); fresh |= !row.stale;
    }
    for (std::size_t i = 0; i < out.gsv_count; ++i) {
        auto& cycle = out.gsv_cycles[i];
        cycle.stale = !out.powered || old(now, cycle.received_ms, config_.satellite_stale_ms);
        out.complete &= cycle.complete; out.truncated |= cycle.truncated; fresh |= !cycle.stale;
    }
    for (std::size_t i = 0; i < out.gsa_count; ++i) {
        auto& status = out.gsa[i];
        status.stale = !out.powered || old(now, status.received_ms, config_.solution_stale_ms);
        out.truncated |= status.truncated; fresh |= !status.stale;
    }
    out.gga.stale = !out.powered || !out.gga.present || old(now, out.gga.received_ms, config_.solution_stale_ms);
    out.truncated |= out.gga.truncated; fresh |= !out.gga.stale;
    out.stale = !fresh;
}
}
