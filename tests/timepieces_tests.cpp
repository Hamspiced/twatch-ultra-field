// SPDX-License-Identifier: GPL-3.0-only
#include "timepieces.hpp"
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace timepieces;
namespace {
DailyOccurrence occurrence(const Engine& engine, std::int64_t day, std::int64_t due) {
    return {true, day, due, engine.snapshot().alarm_revision};
}
void enable(Engine& engine) {
    auto config = engine.snapshot().alarm;
    config.enabled = true;
    CHECK(engine.configure_alarm(config));
}
void durations() {
    Engine engine(100);
    CHECK(!engine.start_countdown(0));
    CHECK(!engine.start_countdown(max_countdown_ms + 1));
    CHECK(engine.start_countdown(1000));
    engine.start_stopwatch();
    CHECK(!engine.tick(599, 999999).countdown_finished);
    CHECK(engine.snapshot().countdown_remaining_ms == 501);
    CHECK(engine.snapshot().stopwatch_elapsed_ms == 499);
    CHECK(engine.lap());
    CHECK(engine.snapshot().laps_ms[0] == 499);
    CHECK(!engine.tick(99, -999999).accepted);
    CHECK(engine.snapshot().countdown_remaining_ms == 501);
    CHECK(!engine.tick(1099, -999999).countdown_finished);
    CHECK(engine.tick(1100, 0).countdown_finished);
    CHECK(engine.snapshot().countdown == CountdownState::Finished);
    CHECK(!engine.tick(1100, 999999).countdown_finished);
    CHECK(!engine.tick(5000, -999999).countdown_finished);
    engine.pause_stopwatch();
    const auto paused = engine.snapshot().stopwatch_elapsed_ms;
    CHECK(!engine.lap());
    engine.tick(7000);
    CHECK(engine.snapshot().stopwatch_elapsed_ms == paused);
    engine.start_stopwatch();
    engine.tick(7500);
    CHECK(engine.snapshot().stopwatch_elapsed_ms == paused + 500);
    while (engine.snapshot().lap_count < max_laps) CHECK(engine.lap());
    CHECK(!engine.lap());
    CHECK(engine.snapshot().lap_count == 16);
    const auto copied = engine.snapshot();
    engine.reset_stopwatch();
    CHECK(engine.snapshot().stopwatch_elapsed_ms == 0);
    CHECK(engine.snapshot().lap_count == 0 && !engine.snapshot().stopwatch_running);
    CHECK(copied.lap_count == 16);
    CHECK(engine.start_countdown(max_countdown_ms));
    engine.cancel_countdown();
    CHECK(!engine.tick(1000000000000ull).countdown_finished);
    CHECK(engine.snapshot().countdown == CountdownState::Idle);
    Engine maximum;
    maximum.start_stopwatch();
    maximum.tick(std::numeric_limits<std::uint64_t>::max());
    CHECK(maximum.snapshot().stopwatch_elapsed_ms == std::numeric_limits<std::uint64_t>::max());
    CHECK(maximum.lap());
    CHECK(!maximum.tick(0).accepted);
    CHECK(maximum.snapshot().stopwatch_elapsed_ms == std::numeric_limits<std::uint64_t>::max());
}
void alarm_boundaries() {
    Engine engine;
    auto due = occurrence(engine, 100, 1000);
    CHECK(!engine.tick(0, 1000, due).daily_alarm);
    enable(engine);
    CHECK(!engine.tick(0, 1000, due).daily_alarm); // old configuration revision
    due = occurrence(engine, 100, 1000);
    CHECK(!engine.tick(1, 999, due).daily_alarm);
    CHECK(!engine.tick(2, std::nullopt, due).daily_alarm);
    CHECK(engine.tick(3, 1000, due).daily_alarm);
    CHECK(engine.snapshot().ringing);
    CHECK(!engine.tick(3, 1000, due).daily_alarm);
    engine.dismiss_alarm();
    CHECK(!engine.tick(4, 900, due).daily_alarm);
    CHECK(!engine.tick(5, 1000, due).daily_alarm); // backward RTC correction then replay
    auto folded = occurrence(engine, 100, 4600);
    CHECK(!engine.tick(6, 4600, folded).daily_alarm); // second DST-fold occurrence
    CHECK(!engine.tick(7, 1000, occurrence(engine, 99, 1000)).daily_alarm); // date fold
    CHECK(engine.tick(8, 1060, occurrence(engine, 101, 1000)).daily_alarm); // inclusive grace
    engine.dismiss_alarm();
    auto next = occurrence(engine, 102, 2000);
    const auto skip = engine.tick(9, 2061, next);
    CHECK(skip.skipped_stale_alarm && !skip.daily_alarm && !engine.snapshot().ringing);
    CHECK(!engine.tick(10, 2000, next).daily_alarm); // stale day cannot replay after correction
    CHECK(!engine.tick(11, 2061, next).skipped_stale_alarm); // skip event is one-shot
    next = occurrence(engine, 103, 3000);
    next.valid = false; // nonexistent local time skipped by caller's DST resolver
    CHECK(!engine.tick(12, 3000, next).daily_alarm);
    next.valid = true;
    CHECK(engine.tick(13, 3000, next).daily_alarm);
    auto config = engine.snapshot().alarm;
    ++config.hour;
    CHECK(engine.configure_alarm(config));
    CHECK(!engine.snapshot().ringing);
    CHECK(!engine.tick(14, 4000, occurrence(engine, 103, 4000)).daily_alarm);
    Engine restored;
    enable(restored);
    restored.restore_alarm_memory(engine.alarm_memory());
    CHECK(!restored.tick(1, 4000, occurrence(restored, 103, 4000)).daily_alarm);
    restored.restore_alarm_memory({true, 1});
    restored.restore_alarm_memory({});
    CHECK(restored.alarm_memory().day_id == 103);
    CHECK(restored.tick(2, 5000, occurrence(restored, 104, 5000)).daily_alarm);
    restored.dismiss_alarm();
    const auto jump = restored.tick(3, 1000000, occurrence(restored, 200, 6000));
    CHECK(jump.skipped_stale_alarm && !jump.daily_alarm);
    CHECK(!restored.tick(4, 6000, occurrence(restored, 150, 6000)).daily_alarm);
    Engine extreme;
    enable(extreme);
    CHECK(extreme.tick(0, std::numeric_limits<std::int64_t>::max(),
                       occurrence(extreme, 1, std::numeric_limits<std::int64_t>::min())).skipped_stale_alarm);
}
void snooze_and_validation() {
    Engine engine;
    auto config = engine.snapshot().alarm;
    config.hour = 24; CHECK(!engine.configure_alarm(config));
    config.hour = 7; config.minute = 60; CHECK(!engine.configure_alarm(config));
    config.minute = 0; config.snooze_minutes = 0; CHECK(!engine.configure_alarm(config));
    config.snooze_minutes = 61; CHECK(!engine.configure_alarm(config));
    config.snooze_minutes = 1; config.catchup_seconds = 301; CHECK(!engine.configure_alarm(config));
    config.catchup_seconds = 0; config.enabled = true;
    CHECK(engine.configure_alarm(config));
    const auto revision = engine.snapshot().alarm_revision;
    CHECK(engine.configure_alarm(config) && engine.snapshot().alarm_revision == revision);
    CHECK(!engine.snooze());
    CHECK(engine.tick(0, -100, occurrence(engine, -1, -100)).daily_alarm);
    CHECK(engine.snooze());
    CHECK(!engine.snapshot().ringing && engine.snapshot().snoozed);
    CHECK(!engine.snooze());
    CHECK(!engine.tick(59999, -1000000).snooze_alarm);
    CHECK(engine.snapshot().snooze_remaining_ms == 1);
    CHECK(engine.tick(60000, 1000000).snooze_alarm);
    CHECK(engine.snapshot().ringing && !engine.snapshot().snoozed);
    CHECK(!engine.tick(60001).snooze_alarm);
    CHECK(engine.snooze());
    engine.dismiss_alarm();
    CHECK(!engine.tick(120001).snooze_alarm);
    CHECK(engine.tick(120002, 1000, occurrence(engine, 0, 1000)).daily_alarm);
    CHECK(engine.snooze());
    config.enabled = false;
    CHECK(engine.configure_alarm(config));
    CHECK(!engine.tick(1000000, 2000, occurrence(engine, 1, 2000)).snooze_alarm);
    CHECK(!engine.snapshot().ringing && !engine.snapshot().snoozed);
    CHECK(engine.start_countdown(10));
    engine.start_stopwatch();
    config.enabled = true;
    CHECK(engine.configure_alarm(config));
    const auto events = engine.tick(1000010, 3000, occurrence(engine, 2, 3000));
    CHECK(events.daily_alarm && events.countdown_finished);
    CHECK(engine.snapshot().stopwatch_elapsed_ms == 10);
}
void settings() {
    Settings s;
    CHECK(s.gps_interval_hours == 24 && std::string(s.timezone_rule.data()) == "UTC0");
    CHECK(!s.set_gps_interval(0) && !s.set_gps_interval(25));
    CHECK(s.set_gps_interval(48) && s.set_gps_interval(24));
    CHECK(!s.set_timezone_rule("") && !s.set_timezone_rule(std::string(64, 'A')));
    CHECK(!s.set_timezone_rule("EST 5") && !s.set_timezone_rule("UTC0\n"));
    CHECK(!s.set_timezone_rule(std::string("UT\0C0", 5)));
    CHECK(!s.set_timezone_rule("\xff"));
    CHECK(s.set_timezone_rule("EST5EDT,M3.2.0/2,M11.1.0/2"));
    CHECK(s.set_timezone_rule(s.timezone_rule.data()));
    CHECK(s.set_timezone_rule(std::string(63, 'A')));
    CHECK(s.timezone_rule[63] == '\0');
    CHECK(!s.set_brightness(4) && !s.set_brightness(101));
    CHECK(s.set_brightness(5) && s.set_brightness(100));
    CHECK(!s.set_display_timeout(4) && !s.set_display_timeout(301));
    CHECK(s.set_display_timeout(5) && s.set_display_timeout(300));
}
}
int main() {
    durations();
    alarm_boundaries();
    snooze_and_validation();
    settings();
    std::cout << "Timepieces monotonic durations, alarm replay/correction/DST/grace, snooze and settings passed\n";
}
