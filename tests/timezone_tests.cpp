// SPDX-License-Identifier: GPL-3.0-only
#include "timezone.hpp"
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <limits>
#include <string>

#define CHECK(x) do { if (!(x)) { std::cerr << __LINE__ << ": " #x "\n"; std::exit(1); } } while (false)
using namespace timepieces;
namespace {
void syntax() {
    for (const auto* rule : {
            "UTC0", "GMT+0", "ABC-24:59:59", "<+03>-3", "<123>0",
            "EST5EDT,M3.2.0,M11.1.0", "EST5EDT4,M3.2.0/02:30:45,M11.1.0/2",
            "AAA0BBB,J1/0,J365/23", "AAA0BBB,0/-1,365/+167:59:59",
            "AAA0BBB,M1.1.0,M12.5.6", "AAA0BBB-0:30,J60,J300"})
        CHECK(Timezone::validate_rule(rule));
    Timezone zone;
    CHECK(zone.configure("UTC0") == TimezoneStatus::Ok);
    for (const auto* rule : {
            "", "UTC", "UT0", "UTC25", "UTC000", "UTC0:1", "UTC0:60", "UTC0:00:60",
            "UTC+", "UTC--1", "UTC0 ", " UTC0", "UTC0\n", ":/etc/localtime",
            "America/New_York", "<+1>0", "<1230", "<A_B>0", "UTC0junk",
            "EST5EDT", "EST5EDT,", "EST5EDT,M3.2.0", "EST5EDT,M0.2.0,M11.1.0",
            "EST5EDT,M13.2.0,M11.1.0", "EST5EDT,M3.0.0,M11.1.0",
            "EST5EDT,M3.6.0,M11.1.0", "EST5EDT,M3.2.7,M11.1.0",
            "EST5EDT,M3.2.0/,M11.1.0", "EST5EDT,M3.2.0/168,M11.1.0",
            "EST5EDT,J0,J365", "EST5EDT,J366,J365", "EST5EDT,366,365",
            "EST5EDT,M3.2.0,M11.1.0garbage", "EST5EDT,M3.2.0,M11.1.0,",
            "EST5EDT,M3.2.0/2:3,M11.1.0", "UTC0\377"})
    {
        CHECK(!Timezone::validate_rule(rule));
        CHECK(zone.configure(rule) == TimezoneStatus::InvalidRule);
        CHECK(std::string(std::getenv("TZ")) == "UTC0");
        CHECK(std::string(zone.rule()) == "UTC0");
        DailyOccurrence occurrence;
        CHECK(zone.resolve({2024, 1, 1}, 0, 0, 1, occurrence) == TimezoneStatus::Ok);
        CHECK(occurrence.due_utc_seconds == 1704067200);
    }
    CHECK(!Timezone::validate_rule(std::string(64, 'A')));
    CHECK(!Timezone::validate_rule(std::string("UTC0\0EST5", 9)));
    CHECK(Timezone::validate_rule(std::string(62, 'A') + "0"));
    CHECK(zone.configure(zone.rule()) == TimezoneStatus::Ok); // safe self configure
}
void utc_and_dates() {
    Timezone zone;
    DailyOccurrence occurrence{true, 999, 999, 999};
    CHECK(zone.resolve({2024, 1, 1}, 0, 0, 7, occurrence) == TimezoneStatus::NotConfigured);
    CHECK(!occurrence.valid);
    CHECK(zone.configure("UTC0") == TimezoneStatus::Ok);
    CHECK(zone.resolve({2024, 1, 1}, 0, 0, 7, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.valid && occurrence.day_id == 20240101);
    CHECK(occurrence.due_utc_seconds == 1704067200 && occurrence.config_revision == 7);
    CHECK(zone.resolve({1970, 1, 1}, 0, 0, 1, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.due_utc_seconds == 0);
    CHECK(zone.resolve({2000, 2, 29}, 23, 59, 1, occurrence) == TimezoneStatus::Ok);
    CHECK(zone.resolve({2024, 2, 29}, 0, 0, 1, occurrence) == TimezoneStatus::Ok);
    CHECK(zone.resolve({9999, 12, 31}, 23, 59, 1, occurrence) == TimezoneStatus::Ok);
    for (auto date : {CivilDate{1969, 12, 31}, CivilDate{10000, 1, 1}, CivilDate{2024, 0, 1},
                      CivilDate{2024, 13, 1}, CivilDate{2024, 1, 0}, CivilDate{2024, 4, 31},
                      CivilDate{2023, 2, 29}, CivilDate{2100, 2, 29},
                      CivilDate{std::numeric_limits<int>::max(), 1, 1}})
    {
        CHECK(zone.resolve(date, 0, 0, 1, occurrence) == TimezoneStatus::InvalidDate);
        CHECK(!occurrence.valid);
    }
    CHECK(zone.resolve({2024, 1, 1}, 24, 0, 1, occurrence) == TimezoneStatus::InvalidTime);
    CHECK(zone.resolve({2024, 1, 1}, 0, 60, 1, occurrence) == TimezoneStatus::InvalidTime);
    CivilDate date;
    CHECK(zone.local_date(1704067200, date) == TimezoneStatus::Ok);
    CHECK(date.year == 2024 && date.month == 1 && date.day == 1);
    CHECK(zone.local_date(std::numeric_limits<std::int64_t>::max(), date) != TimezoneStatus::Ok);
    CHECK(zone.local_date(std::numeric_limits<std::int64_t>::min(), date) != TimezoneStatus::Ok);
    CHECK(zone.resolve_for_utc(1704067200, 7, 30, 5, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.day_id == 20240101 && occurrence.due_utc_seconds == 1704094200);
    CHECK(zone.configure("UTC-0:00:01") == TimezoneStatus::Ok);
    CHECK(zone.resolve({1970, 1, 1}, 0, 0, 1, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.due_utc_seconds == -1); // mktime(-1) is not inherently an error
}
void gap_fold_and_engine() {
    Timezone zone;
    CHECK(zone.configure("EST5EDT,M3.2.0,M11.1.0") == TimezoneStatus::Ok);
    CHECK(zone.configure("EST5EDT,M3.2.7,M11.1.0") == TimezoneStatus::InvalidRule);
    CHECK(std::string(zone.rule()) == "EST5EDT,M3.2.0,M11.1.0");
    DailyOccurrence occurrence;
    CHECK(zone.resolve({2024, 3, 10}, 2, 30, 3, occurrence) == TimezoneStatus::NonexistentLocalTime);
    CHECK(!occurrence.valid && occurrence.day_id == 20240310 && occurrence.config_revision == 3);
    CHECK(zone.resolve({2024, 3, 10}, 1, 59, 3, occurrence) == TimezoneStatus::Ok);
    const auto before_gap = occurrence.due_utc_seconds;
    CHECK(zone.resolve({2024, 3, 10}, 3, 0, 3, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.due_utc_seconds - before_gap == 60);
    CHECK(zone.resolve({2024, 11, 3}, 1, 30, 3, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.due_utc_seconds == 1730611800); // first: 05:30Z, second is 06:30Z
    const auto first = occurrence;
    CHECK(zone.resolve({2024, 11, 3}, 2, 30, 3, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.due_utc_seconds - first.due_utc_seconds == 7200);
    CHECK(zone.resolve({2024, 1, 1}, 7, 0, 3, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.due_utc_seconds == 1704110400); // winter UTC-5
    CHECK(zone.resolve({2024, 7, 1}, 7, 0, 3, occurrence) == TimezoneStatus::Ok);
    CHECK(occurrence.due_utc_seconds == 1719831600); // summer UTC-4
    CivilDate date;
    CHECK(zone.local_date(1704067200, date) == TimezoneStatus::Ok);
    CHECK(date.year == 2023 && date.month == 12 && date.day == 31);
    Engine engine;
    auto config = engine.snapshot().alarm;
    config.enabled = true;
    config.hour = 1;
    config.minute = 30;
    CHECK(engine.configure_alarm(config));
    const auto revision = engine.snapshot().alarm_revision;
    CHECK(zone.resolve({2024, 11, 3}, 1, 30, revision, occurrence) == TimezoneStatus::Ok);
    CHECK(engine.tick(0, first.due_utc_seconds, occurrence).daily_alarm);
    engine.dismiss_alarm();
    CHECK(zone.resolve_for_utc(first.due_utc_seconds + 3600, 1, 30, revision, occurrence) == TimezoneStatus::Ok);
    CHECK(!engine.tick(3600000, first.due_utc_seconds + 3600, occurrence).daily_alarm);
    CHECK(occurrence.day_id == 20241103);
    // The helper detects another owner changing the global zone.
    Timezone other;
    CHECK(other.configure("UTC0") == TimezoneStatus::Ok);
    CHECK(zone.resolve({2024, 1, 1}, 0, 0, 1, occurrence) == TimezoneStatus::GlobalTimezoneChanged);
    CHECK(!occurrence.valid);
    CHECK(zone.configure("EST5EDT,M3.2.0,M11.1.0") == TimezoneStatus::Ok);
    CHECK(other.resolve({2024, 1, 1}, 0, 0, 1, occurrence) == TimezoneStatus::GlobalTimezoneChanged);
}
}
int main() {
    syntax();
    utc_and_dates();
    gap_fold_and_engine();
    std::cout << "POSIX syntax/atomic configure, UTC civil dates, DST gap/fold and alarm adapter passed\n";
}
