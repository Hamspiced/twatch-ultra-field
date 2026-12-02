// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace timepieces {
inline constexpr std::size_t max_laps = 16;
inline constexpr std::uint64_t max_countdown_ms = 24 * 60 * 60 * 1000;

struct AlarmConfig {
    bool enabled = false;
    std::uint8_t hour = 7;
    std::uint8_t minute = 0;
    std::uint8_t snooze_minutes = 5;
    // Inclusive due-time grace; later observations consume the day without ringing.
    std::uint16_t catchup_seconds = 60;
};
struct DailyOccurrence {
    // Caller resolves the configured local time with its timezone/DST policy.
    // day_id is an ordered civil-date serial, identical across local-time folds.
    // Supply one chosen UTC occurrence or valid=false for a nonexistent time.
    // day_id must use the same ordered date epoch for the lifetime/persisted memory.
    bool valid = false;
    std::int64_t day_id = 0;
    std::int64_t due_utc_seconds = 0;
    std::uint32_t config_revision = 0;
};
struct AlarmMemory {
    bool consumed = false;
    std::int64_t day_id = 0;
};
enum class CountdownState { Idle, Running, Finished };
struct Snapshot {
    CountdownState countdown = CountdownState::Idle;
    std::uint64_t countdown_remaining_ms = 0;
    std::uint64_t stopwatch_elapsed_ms = 0;
    bool stopwatch_running = false;
    std::array<std::uint64_t, max_laps> laps_ms{};
    std::size_t lap_count = 0;
    AlarmConfig alarm;
    std::uint32_t alarm_revision = 1;
    bool ringing = false;
    bool snoozed = false;
    std::uint64_t snooze_remaining_ms = 0;
};
struct Events {
    bool accepted = true;
    bool countdown_finished = false;
    bool daily_alarm = false;
    bool snooze_alarm = false;
    bool skipped_stale_alarm = false;
};

class Engine {
public:
    explicit Engine(std::uint64_t initial_monotonic_ms = 0);
    // Commands apply at the last accepted tick; call tick before queued commands.
    // Backward monotonic samples are rejected atomically; UTC corrections are allowed.
    // Monotonic milliseconds must include elapsed sleep if timers should survive it.
    // Each fired OR stale-skipped date consumes a high watermark, preserved across
    // alarm edits. Older/equal dates never fire again, even after timezone/RTC folds.
    // The first observation may catch up within grace; no multi-day catchup occurs.
    // Events are returned once and must be consumed by the caller (no output drivers).
    Events tick(std::uint64_t monotonic_ms,
                std::optional<std::int64_t> utc_seconds = std::nullopt,
                DailyOccurrence occurrence = {});
    bool start_countdown(std::uint64_t duration_ms);
    void cancel_countdown();
    void start_stopwatch();
    void pause_stopwatch();
    bool lap();
    void reset_stopwatch();
    bool configure_alarm(AlarmConfig config);
    bool snooze();
    void dismiss_alarm();
    Snapshot snapshot() const { return state_; }
    AlarmMemory alarm_memory() const { return alarm_memory_; }
    // Merge-only high watermark: old persisted data cannot lower the replay guard.
    // Persist/restore this with the alarm configuration to avoid reboot duplicates.
    void restore_alarm_memory(AlarmMemory memory);
private:
    Snapshot state_;
    AlarmMemory alarm_memory_;
    std::uint64_t last_monotonic_ms_;
};

struct Settings {
    std::uint8_t gps_interval_hours = 24;
    std::array<char, 64> timezone_rule{{'U', 'T', 'C', '0', '\0'}};
    std::uint8_t brightness_percent = 50;
    std::uint16_t display_timeout_seconds = 30;
    bool set_gps_interval(unsigned hours);
    // Storage validation only, not a POSIX TZ parser or geographical timezone DB.
    bool set_timezone_rule(std::string_view rule);
    bool set_brightness(unsigned percent);       // 5..100
    bool set_display_timeout(unsigned seconds); // 5..300
};
}
