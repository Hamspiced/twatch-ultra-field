// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace watch_time {

using UtcSeconds = std::int64_t;
using MonoMs = std::uint64_t;
constexpr MonoMs hour_ms = 3600000;
constexpr UtcSeconds min_utc = 1577836800; // 2020-01-01 inclusive.
constexpr UtcSeconds max_utc = 4102444800; // 2100-01-01 exclusive.
bool valid_utc(UtcSeconds utc);

struct Config {
    MonoMs routine_interval_ms = 24 * hour_ms; // Clamped to [24h, 48h].
    MonoMs acquisition_timeout_ms = 120000;
    MonoMs retry_backoff_ms = 15 * 60000;
    MonoMs sample_max_age_ms = 2000;
    MonoMs fresh_for_ms = 48 * hour_ms;
};

// Serialize fields explicitly; this is not an on-disk binary layout.
struct PersistedState {
    std::uint32_t version = 1;
    bool has_last_success = false;
    UtcSeconds last_success_utc = 0;
};

struct GnssSample {
    bool time_valid = false;
    UtcSeconds utc = 0;
    MonoMs captured_at_ms = 0; // Same monotonic epoch as Input::now_ms.
};

struct Input {
    MonoMs now_ms = 0;
    std::optional<UtcSeconds> rtc_utc;
    std::optional<GnssSample> gnss;
    bool low_battery = false;
    bool acquisition_allowed = true;
    bool manual_sync = false; // One-update command, not a held button state.
    bool cancel = false;      // Wins over manual_sync.
};

enum class State { Idle, Acquiring, Backoff };
enum class Quality { Unset, RtcHoldover, Fresh };
enum class Event {
    Started, Succeeded, TimedOut, Cancelled, Suppressed,
    InvalidSample, MonotonicReset, PersistenceRejected, RtcChanged
};

struct Correction {
    UtcSeconds new_utc = 0;
    std::optional<UtcSeconds> previous_utc;
    std::optional<std::int64_t> delta_seconds;
};

struct Output {
    State state = State::Idle;
    Quality quality = Quality::Unset;
    std::optional<UtcSeconds> utc;
    // Ownership vote only: false must NOT power off another consumer's GNSS.
    bool gnss_power_requested = false;
    bool acquisition_suppressed = false;
    bool manual_pending = false;
    MonoMs routine_remaining_ms = 0;
    MonoMs retry_remaining_ms = 0;
    MonoMs acquisition_remaining_ms = 0;
    std::optional<Correction> correction; // Apply to hardware RTC once.
    PersistedState persistence;
    bool persistence_dirty = false; // Persist this output once, including rejection.
    std::array<Event, 6> events{};
    std::size_t event_count = 0;
};

// Allocation-free, single-threaded; call update regularly with an extended,
// nonwrapping monotonic counter. RTC reads are snapshots, not elapsed clocks.
class Policy {
public:
    explicit Policy(Config config = {}, PersistedState persisted = {});
    Output update(const Input& input);
    const Config& config() const { return config_; }
private:
    Config config_;
    PersistedState persisted_;
    State state_ = State::Idle;
    bool initialized_ = false;
    bool reject_persistence_ = false;
    bool manual_pending_ = false;
    bool age_known_ = false;
    bool retry_pending_ = false;
    std::optional<UtcSeconds> previous_rtc_;
    MonoMs previous_ms_ = 0;
    MonoMs attempt_start_ms_ = 0;
    MonoMs routine_remaining_ms_ = 0;
    MonoMs retry_remaining_ms_ = 0;
    MonoMs acquisition_elapsed_ms_ = 0;
    MonoMs sync_age_ms_ = 0;
};

} // namespace watch_time
