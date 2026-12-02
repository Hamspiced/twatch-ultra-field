// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/source.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>

namespace field::arduino {
struct Calendar {
    unsigned year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
};
std::optional<std::int64_t> utc_seconds(Calendar value);
std::optional<Calendar> utc_calendar(std::int64_t value);
std::optional<std::int64_t> decode_pcf85063(const std::uint8_t* registers, std::size_t size);
// Payload includes first register index followed by seven calendar registers.
std::optional<std::array<std::uint8_t, 8>> encode_pcf85063(std::int64_t utc, std::uint8_t control);
struct Fix {
    std::int64_t utc = 0;
    wardrive::Location location;
};
// Accepts a complete checksum-bearing RMC with active navigation status.
std::optional<Fix> parse_rmc(const char* sentence, std::size_t length,
                             std::uint64_t received_ms);
class RmcReceiver {
public:
    std::optional<Fix> feed(char byte, std::uint64_t received_ms);
    void clear() { used_ = 0; collecting_ = false; }
private:
    std::array<char, 128> sentence_{};
    std::size_t used_ = 0;
    bool collecting_ = false;
};
enum class DisplayLevel { Awake, Dim, Off };
class DisplayPolicy {
public:
    DisplayPolicy(std::uint32_t dim_ms = 15000, std::uint32_t off_ms = 30000)
        : dim_ms_(dim_ms), off_ms_(off_ms < dim_ms ? dim_ms : off_ms) {}
    void activity(std::uint64_t now) { last_ = now; }
    DisplayLevel level(std::uint64_t now) const {
        if (now < last_) return DisplayLevel::Awake;
        if (now - last_ >= off_ms_) return DisplayLevel::Off;
        if (now - last_ >= dim_ms_) return DisplayLevel::Dim;
        return DisplayLevel::Awake;
    }
private:
    std::uint64_t last_ = 0;
    std::uint32_t dim_ms_, off_ms_;
};
struct Context {
    std::optional<std::int64_t> utc;
    std::optional<wardrive::Location> location;
};
class ContextProvider {
public:
    virtual ~ContextProvider() = default;
    virtual Context context_at(std::uint64_t now) const = 0;
};
class AcceptedContext final : public ContextProvider {
public:
    void accept_utc(std::int64_t utc, std::uint64_t now) {
        utc_ = utc; accepted_ms_ = now;
    }
    void invalidate_utc() { utc_.reset(); }
    void location(std::optional<wardrive::Location> fix) { location_ = fix; }
    Context context_at(std::uint64_t now) const override;
private:
    std::optional<std::int64_t> utc_;
    std::optional<wardrive::Location> location_;
    std::uint64_t accepted_ms_ = 0;
};
struct WifiMetadata {
    std::uint16_t flags = 0, channel_width_mhz = 0, center_frequency_mhz = 0;
    std::uint8_t wifi_standard = 0;
};
static_assert(sizeof(WifiMetadata) <= 12);
static_assert(std::is_trivially_copyable<WifiMetadata>::value);
enum WifiAdvertisedPhy : std::uint8_t {
    WifiPhyB = 1u << 0, WifiPhyG = 1u << 1, WifiPhyN = 1u << 2,
    WifiPhyLr = 1u << 3, WifiPhyA = 1u << 4, WifiPhyAc = 1u << 5, WifiPhyAx = 1u << 6
};
enum class WifiSecondary : std::uint8_t { Unknown, None, Above, Below };
// AP-advertised capabilities/configuration, not a negotiated link PHY or
// measured RF bandwidth. Center/width mapping is limited to this 2.4-GHz source.
WifiMetadata wifi_advertised_metadata(
    std::uint8_t phy_flags, int primary_channel, unsigned bandwidth_mhz, WifiSecondary secondary);
struct Network {
    std::array<std::uint8_t, 6> bssid{};
    std::array<char, 33> ssid{};
    int rssi = -100, channel = 0;
    std::uint8_t auth = 0;
    WifiMetadata metadata;
};
enum class ScanStatus { Busy, Ready, Failed };
class WifiBackend {
public:
    static constexpr std::size_t capacity = 64;
    virtual ~WifiBackend() = default;
    virtual bool start() = 0;
    virtual void stop() = 0;
    virtual ScanStatus status() = 0;
    virtual std::size_t collect(Network* output, std::size_t capacity,
                                std::uint64_t& receipt_ms) = 0;
};
class WifiSource final : public wardrive::ScanSource {
public:
    WifiSource(std::uint8_t id, WifiBackend& io, const ContextProvider& context)
        : id_(id), io_(io), context_(context) {}
    ~WifiSource() override { stop(); }
    WifiSource(const WifiSource&) = delete;
    WifiSource& operator=(const WifiSource&) = delete;
    wardrive::SourceInfo info() const override;
    bool start() override;
    void stop() override;
    std::optional<wardrive::Observation> poll(std::uint64_t now_ms) override;
    std::uint64_t failures() const { return failures_; }
private:
    std::uint8_t id_;
    WifiBackend& io_;
    const ContextProvider& context_;
    std::array<Network, WifiBackend::capacity> records_{};
    Context batch_context_{};
    std::size_t count_ = 0, next_ = 0;
    std::uint64_t receipt_ = 0, next_scan_ = 0, failures_ = 0;
    bool active_ = false, scanning_ = false, first_ = false;
};
}
