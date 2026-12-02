// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace iosesp {
constexpr std::size_t header_size = 12;
constexpr std::size_t max_payload = 512;
constexpr std::size_t max_line = 384;
constexpr std::size_t max_channels = 48;
inline constexpr char service_uuid[] = "47686F73-7445-5350-4272-696467655376";
inline constexpr char rx_uuid[] = "0147686F-7374-4553-5042-726964675852";
inline constexpr char tx_uuid[] = "0247686F-7374-4553-5042-726964675854";

struct Channels {
    std::array<std::uint8_t, max_channels> values{};
    std::size_t count = 0;
};
struct Ap {
    std::uint32_t node_uptime_ms = 0; // Node millis(), NOT host UTC/monotonic time.
    std::array<std::uint8_t, 6> bssid{};
    std::array<std::uint8_t, 32> ssid{};
    std::size_t ssid_size = 0; // Bytes, possibly NUL/non-UTF-8.
    std::int16_t rssi_dbm = 0;
    std::uint8_t channel = 0;
    std::array<char, 16> auth{}; // Exact received token; no security-mode inference.
    bool hidden = false;
};
struct Gps {
    std::uint32_t node_uptime_ms = 0; // No UTC is present in this protocol.
    double latitude = 0;
    double longitude = 0;
    double altitude_m = 0;
    std::uint16_t satellites = 0;
    bool fix = false;
};
struct Caps {
    std::array<char, 24> firmware{};
    std::array<char, 24> chip{};
    bool band_2g = false;
    bool band_5g = false;
    bool ota = false;
    bool bluetooth = false;
    bool gps = false;
    bool capture = false;
    Channels channels;
};
enum class Kind { Ack, Ap, Gps, Caps, Plan, Status, Begin, End, Mode, Unknown, Malformed };
struct Event {
    Kind kind = Kind::Malformed;
    std::uint32_t frame_id = 0;
    std::uint8_t status = 0;
    Ap ap;
    Gps gps;
    Caps caps;
    Channels plan;
    std::uint32_t aps = 0;
    std::uint32_t scans = 0;
    std::array<char, 32> detail{}; // Mode or end reason.
};
using EventSink = void (*)(void*, const Event&);
struct Stats {
    std::uint64_t frames = 0;
    std::uint64_t malformed = 0;
    std::uint64_t discarded_bytes = 0;
    std::uint64_t unknown_lines = 0;
};

// Single-threaded, allocation-free. Sink runs synchronously, must copy retained
// events and must not recursively call feed/reset. Payloads have no checksum.
class Parser {
public:
    Parser(EventSink sink = nullptr, void* context = nullptr);
    void feed(const std::uint8_t* bytes, std::size_t size);
    void reset(); // Reconnect or explicit transport gap; retains counters.
    const Stats& stats() const { return stats_; }
private:
    void process_frame();
    void line(std::string_view text, std::uint32_t id);
    void emit(const Event& event);
    void malformed(std::uint32_t id);
    EventSink sink_;
    void* context_;
    Stats stats_;
    std::array<std::uint8_t, header_size + max_payload> frame_{};
    std::size_t frame_size_ = 0;
    std::array<char, max_line> line_{};
    std::size_t line_size_ = 0;
    bool dropping_line_ = false;
    std::uint32_t line_id_ = 0;
};

enum class Command { Start, Stop, Channels, Caps };
enum class State { Disconnected, Ready, Starting, Streaming, Stopping };
struct CommandFrame {
    std::array<std::uint8_t, 256> bytes{};
    std::size_t size = 0;
    std::uint32_t id = 0;
};

class Client {
public:
    Client(EventSink sink = nullptr, void* context = nullptr);
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    Client(Client&&) = delete;
    Client& operator=(Client&&) = delete;
    void connected(); // Transport already connected and notifications configured.
    void disconnected();
    void feed(const std::uint8_t* bytes, std::size_t size);
    // At most one pending ACK. Empty channels means all; duplicates/zero rejected.
    std::optional<CommandFrame> command(Command command, Channels channels = {});
    State state() const { return state_; }
    bool awaiting_ack() const { return pending_.has_value(); }
    const Stats& stats() const { return parser_.stats(); }
private:
    static void receive(void* context, const Event& event);
    Parser parser_;
    EventSink sink_;
    void* context_;
    State state_ = State::Disconnected;
    State before_command_ = State::Disconnected;
    std::optional<Command> pending_;
    std::uint32_t pending_id_ = 0;
    std::uint32_t next_id_ = 1;
};
} // namespace iosesp
