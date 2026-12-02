// SPDX-License-Identifier: GPL-3.0-only
#include "timepieces.hpp"
#include <algorithm>
#include <cstring>
#include <limits>

namespace timepieces {
namespace {
std::uint64_t add_saturated(std::uint64_t value, std::uint64_t delta) {
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    return maximum - value < delta ? maximum : value + delta;
}
bool same(const AlarmConfig& a, const AlarmConfig& b) {
    return a.enabled == b.enabled && a.hour == b.hour && a.minute == b.minute &&
           a.snooze_minutes == b.snooze_minutes && a.catchup_seconds == b.catchup_seconds;
}
}
Engine::Engine(std::uint64_t initial_monotonic_ms) : last_monotonic_ms_(initial_monotonic_ms) {}

Events Engine::tick(std::uint64_t now, std::optional<std::int64_t> utc, DailyOccurrence occurrence) {
    Events events;
    if (now < last_monotonic_ms_) {
        events.accepted = false;
        return events;
    }
    const auto delta = now - last_monotonic_ms_;
    last_monotonic_ms_ = now;
    if (state_.countdown == CountdownState::Running) {
        if (delta >= state_.countdown_remaining_ms) {
            state_.countdown_remaining_ms = 0;
            state_.countdown = CountdownState::Finished;
            events.countdown_finished = true;
        } else state_.countdown_remaining_ms -= delta;
    }
    if (state_.stopwatch_running)
        state_.stopwatch_elapsed_ms = add_saturated(state_.stopwatch_elapsed_ms, delta);
    if (state_.snoozed) {
        if (delta >= state_.snooze_remaining_ms) {
            state_.snooze_remaining_ms = 0;
            state_.snoozed = false;
            state_.ringing = true;
            events.snooze_alarm = true;
        } else state_.snooze_remaining_ms -= delta;
    }
    if (state_.alarm.enabled && utc && occurrence.valid &&
        occurrence.config_revision == state_.alarm_revision &&
        (!alarm_memory_.consumed || occurrence.day_id > alarm_memory_.day_id) &&
        *utc >= occurrence.due_utc_seconds) {
        // Unsigned subtraction avoids signed overflow across the full UTC domain.
        const auto late = static_cast<std::uint64_t>(*utc) -
                          static_cast<std::uint64_t>(occurrence.due_utc_seconds);
        alarm_memory_ = {true, occurrence.day_id};
        if (late <= state_.alarm.catchup_seconds) {
            state_.ringing = true;
            state_.snoozed = false;
            state_.snooze_remaining_ms = 0;
            events.daily_alarm = true;
        } else events.skipped_stale_alarm = true;
    }
    return events;
}
bool Engine::start_countdown(std::uint64_t duration) {
    if (!duration || duration > max_countdown_ms) return false;
    state_.countdown_remaining_ms = duration;
    state_.countdown = CountdownState::Running;
    return true;
}
void Engine::cancel_countdown() {
    state_.countdown = CountdownState::Idle;
    state_.countdown_remaining_ms = 0;
}
void Engine::start_stopwatch() { state_.stopwatch_running = true; }
void Engine::pause_stopwatch() { state_.stopwatch_running = false; }
bool Engine::lap() {
    if (!state_.stopwatch_running || state_.lap_count == max_laps) return false;
    state_.laps_ms[state_.lap_count++] = state_.stopwatch_elapsed_ms;
    return true;
}
void Engine::reset_stopwatch() {
    state_.stopwatch_running = false;
    state_.stopwatch_elapsed_ms = 0;
    state_.laps_ms.fill(0);
    state_.lap_count = 0;
}
bool Engine::configure_alarm(AlarmConfig config) {
    if (config.hour > 23 || config.minute > 59 || config.snooze_minutes < 1 ||
        config.snooze_minutes > 60 || config.catchup_seconds > 300) return false;
    if (same(config, state_.alarm)) return true;
    if (state_.alarm_revision == std::numeric_limits<std::uint32_t>::max()) return false;
    state_.alarm = config;
    ++state_.alarm_revision;
    dismiss_alarm();
    return true;
}
bool Engine::snooze() {
    if (!state_.ringing || !state_.alarm.enabled) return false;
    state_.ringing = false;
    state_.snoozed = true;
    state_.snooze_remaining_ms = static_cast<std::uint64_t>(state_.alarm.snooze_minutes) * 60 * 1000;
    return true;
}
void Engine::dismiss_alarm() {
    state_.ringing = false;
    state_.snoozed = false;
    state_.snooze_remaining_ms = 0;
}
void Engine::restore_alarm_memory(AlarmMemory memory) {
    if (memory.consumed && (!alarm_memory_.consumed || memory.day_id > alarm_memory_.day_id))
        alarm_memory_ = memory;
}
bool Settings::set_gps_interval(unsigned hours) {
    if (hours != 24 && hours != 48) return false;
    gps_interval_hours = static_cast<std::uint8_t>(hours);
    return true;
}
bool Settings::set_timezone_rule(std::string_view rule) {
    if (rule.empty() || rule.size() >= timezone_rule.size()) return false;
    for (const unsigned char c : rule)
        if (c < 33 || c > 126) return false;
    std::memmove(timezone_rule.data(), rule.data(), rule.size());
    timezone_rule[rule.size()] = '\0';
    return true;
}
bool Settings::set_brightness(unsigned percent) {
    if (percent < 5 || percent > 100) return false;
    brightness_percent = static_cast<std::uint8_t>(percent);
    return true;
}
bool Settings::set_display_timeout(unsigned seconds) {
    if (seconds < 5 || seconds > 300) return false;
    display_timeout_seconds = static_cast<std::uint16_t>(seconds);
    return true;
}
}
