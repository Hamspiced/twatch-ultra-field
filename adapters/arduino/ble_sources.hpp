// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "board_logic.hpp"
#include "iosesp.hpp"
#include <array>
#include <optional>

namespace field::arduino {
enum class BleMode : std::uint8_t { None, Passive, Piglet };
enum class BleState : std::uint8_t {
    Stopped, Starting, Scanning, Connecting, Discovering, Subscribing,
    Ready, Backoff, Stopping, Fault
};
enum class BleSignal {
    None, StackReady, PeerFound, Connected, ServiceReady, Subscribed,
    Disconnected, Stopped, Failed, Fatal
};
enum class BleAction { None, Initialize, ScanPassive, ScanPiglet, Connect, Discover, Subscribe, Disconnect };
struct BleDeadlines {
    std::uint32_t startup_ms = 10000, discovery_ms = 15000, connect_ms = 10000;
    std::uint32_t service_ms = 7000, subscribe_ms = 5000, shutdown_ms = 3000, retry_ms = 5000;
};
class BleLinkMachine {
public:
    explicit BleLinkMachine(BleDeadlines deadlines = {});
    BleAction update(std::uint64_t now_ms, BleMode requested, BleSignal signal = BleSignal::None);
    BleState state() const { return state_; }
    BleMode mode() const { return mode_; }
private:
    BleAction enter(BleState state, std::uint64_t now, BleAction action);
    BleState state_ = BleState::Stopped;
    BleMode mode_ = BleMode::None;
    BleDeadlines deadlines_;
    std::uint64_t entered_ = 0, previous_ = 0;
    bool initialized_ = false, stack_ready_ = false, retry_ = false;
};
struct Advertisement {
    std::array<std::uint8_t, 6> address{};
    std::uint8_t address_type = 0;
    std::int16_t rssi = -100;
    std::array<std::uint8_t, 32> name{};
    std::size_t name_size = 0;
    std::optional<std::uint16_t> manufacturer;
    bool iosesp_service = false;
    wardrive::ObservationMetadata metadata;
};
// Legacy AD payload only (<=62 bytes including optional scan response).
bool decode_advertisement(const std::uint8_t* bytes, std::size_t size, Advertisement& output);
struct BlePacket {
    enum class Kind : std::uint8_t { Advertisement, Notification };
    Kind kind = Kind::Advertisement;
    std::uint64_t receipt_ms = 0; // Extended watch monotonic domain.
    std::array<std::uint8_t, 6> address{};
    std::uint8_t address_type = 0;
    std::int16_t rssi = -100;
    std::array<std::uint8_t, 512> bytes{};
    std::uint16_t size = 0;
    bool connectable = false;
    std::uint16_t connection = 0xffff, attribute_handle = 0;
};
class BleBackend {
public:
    virtual ~BleBackend() = default;
    // Exclusive owner retained until asynchronous shutdown finishes, even on stop.
    virtual bool acquire(BleMode mode) = 0;
    virtual void release(BleMode mode) = 0;
    virtual BleState state(BleMode mode) const = 0;
    virtual bool pop(BleMode mode, BlePacket& packet) = 0;
    virtual bool send(const iosesp::CommandFrame& frame) = 0;
    virtual void reconnect() = 0;
};
class PassiveBleSource final : public wardrive::ScanSource {
public:
    PassiveBleSource(std::uint8_t id, BleBackend& backend, const ContextProvider& context)
        : id_(id), backend_(backend), context_(context) {}
    ~PassiveBleSource() override { stop(); }
    PassiveBleSource(const PassiveBleSource&) = delete;
    PassiveBleSource& operator=(const PassiveBleSource&) = delete;
    wardrive::SourceInfo info() const override;
    bool start() override;
    void stop() override;
    std::optional<wardrive::Observation> poll(std::uint64_t now_ms) override;
    std::uint64_t rejected() const { return rejected_; }
private:
    std::uint8_t id_;
    BleBackend& backend_;
    const ContextProvider& context_;
    bool active_ = false;
    std::uint64_t rejected_ = 0;
};
class PigletSource final : public wardrive::ScanSource {
public:
    struct Diagnostics {
        std::optional<iosesp::Caps> capabilities;
        std::optional<std::uint32_t> node_uptime_ms;
        std::optional<std::uint16_t> satellites;
        std::uint32_t node_aps = 0, node_scans = 0;
        bool status_known = false;
        std::uint64_t receipt_ms = 0;
    };
    PigletSource(std::uint8_t id, BleBackend& backend, const ContextProvider& context);
    ~PigletSource() override { stop(); }
    PigletSource(const PigletSource&) = delete;
    PigletSource& operator=(const PigletSource&) = delete;
    wardrive::SourceInfo info() const override;
    bool start() override;
    void stop() override;
    std::optional<wardrive::Observation> poll(std::uint64_t now_ms) override;
    bool command(std::uint64_t now_ms, iosesp::Command command, iosesp::Channels channels = {});
    void channels(iosesp::Channels channels) { channels_ = channels; } // Applied on next connection.
    std::uint64_t failures() const { return failures_; }
    std::uint64_t dropped() const { return dropped_; }
    const Diagnostics& diagnostics() const { return diagnostics_; }
private:
    static void receive(void*, const iosesp::Event&);
    void reset_protocol();
    void fail();
    struct Record {
        iosesp::Ap ap;
        std::optional<wardrive::Location> location;
        std::uint64_t receipt_ms = 0;
    };
    std::uint8_t id_;
    BleBackend& backend_;
    const ContextProvider& context_;
    iosesp::Client client_;
    iosesp::Channels channels_;
    std::array<Record, 8> records_{};
    std::size_t head_ = 0, count_ = 0;
    std::optional<wardrive::Location> gps_;
    bool active_ = false, linked_ = false, initialized_ = false;
    bool stream_wanted_ = true, configured_ = false, protocol_error_ = false;
    std::uint64_t packet_receipt_ = 0, link_at_ = 0, command_at_ = 0;
    std::uint64_t last_valid_ = 0, previous_ = 0, failures_ = 0, dropped_ = 0;
    Diagnostics diagnostics_;
};
} // namespace field::arduino
