// SPDX-License-Identifier: GPL-3.0-only
#include "spectrum_history/history.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <stdexcept>

namespace {
std::atomic<std::size_t> allocation_count{0};
int checks = 0;
void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) {
        std::cerr << "line " << line << ": " << expression << '\n';
        std::exit(1);
    }
}
#define CHECK(condition) check((condition), #condition, __LINE__)
bool near(double a, double b) {
    return std::abs(a - b) <= 1e-9 * std::max(1.0, std::abs(b));
}
using namespace field::spectrum;

SegmentId start(History& history, Time time = 0, std::uint64_t receiver = 0) {
    SegmentId id = 0;
    CHECK(history.begin_segment({868000000, 100000, receiver}, time, id) == Status::ok);
    return id;
}

void sequential_sweep() {
    History h({3, 4, 4, 2, 100, 100});
    auto id = start(h);
    CHECK(h.append(0, {0, 10, 2, true}) == Status::ok);
    CHECK(h.append(1, {10, 20, 4, true}) == Status::ok);
    CHECK(h.append(2, {20, 30, 6, true}) == Status::ok);
    for (std::size_t bin = 0; bin < 3; ++bin) {
        auto q = h.query(id, bin, {0, 30});
        CHECK(q.exact && q.has_observations);
        CHECK(near(q.observed_us, 10));
        CHECK(near(q.coverage, 1.0 / 3));
        CHECK(near(q.mean_linear_power, 2.0 * (bin + 1)));
    }
    CHECK(!h.query(id, 0, {10, 30}).has_observations);
    // Arrival order is independent across bins, not across captures of one bin.
    CHECK(h.append(0, {10, 15, 8, true}) == Status::ok);
    CHECK(h.append(0, {14, 16, 8, true}) == Status::nonmonotonic);
}

void gap_mean_peak() {
    History h({1, 5, 4, 1, 10, 1000});
    const auto id = start(h);
    CHECK(h.append(0, {0, 2, 1000, true}) == Status::ok);
    CHECK(h.append(0, {2, 10, 1, true}) == Status::ok);
    CHECK(h.append(0, {10, 20, 0, false}) == Status::ok);
    CHECK(h.append(0, {30, 40, 2, true}) == Status::ok);
    auto q = h.query(id, 0, {0, 40});
    CHECK(q.exact && !q.retention_truncated);
    CHECK(near(q.observed_us, 20));
    CHECK(near(q.observed_lower_us, 20) && near(q.observed_upper_us, 20));
    CHECK(near(q.mean_linear_power, (2000.0 + 8 + 20) / 20));
    CHECK(near(q.peak_linear_power, 1000));
    CHECK(!h.query(id, 0, {10, 30}).has_observations);
    // Force promotion; the short burst must not disappear into the mean.
    for (Time t = 40; t < 400; t += 10) {
        CHECK(h.append(0, {t, t + 10, 2, true}) == Status::ok);
    }
    q = h.query(id, 0, {0, 400});
    CHECK(q.exact && !q.retention_truncated);
    CHECK(q.coarsest_interval_us > 10);
    CHECK(near(q.peak_linear_power, 1000));
    CHECK(near(q.mean_linear_power, (2028.0 + 360 * 2) / 380));
    // Compaction loses interior timing, so it must expose uncertainty.
    q = h.query(id, 0, {1, 3});
    CHECK(q.has_observations && !q.exact);
    CHECK(q.observed_lower_us <= q.observed_us);
    CHECK(q.observed_us <= q.observed_upper_us);
    CHECK(q.peak_linear_power == 1000);
    CHECK(q.guaranteed_peak_linear_power == 0);
}

void invalid_and_atomic() {
    History h({2, 2, 2, 2, 10, 2});
    CHECK(h.append(0, {0, 1, 1, true}) == Status::no_segment);
    auto id = start(h);
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    CHECK(h.append(0, {0, 1, nan, true}) == Status::invalid_power);
    CHECK(h.append(0, {0, 1, inf, false}) == Status::invalid_power);
    CHECK(h.append(0, {0, 1, -1, false}) == Status::invalid_power);
    CHECK(h.append(0, {2, 2, 1, true}) == Status::invalid_interval);
    CHECK(h.append(2, {0, 1, 1, true}) == Status::invalid_bin);
    CHECK(h.append(0, {0, 21, 1, true}) == Status::capture_too_long);
    CHECK(!h.query(id, 0, {0, 50}).has_observations);
    CHECK(h.append(0, {0, 20, 0, true}) == Status::ok);
    CHECK(h.query(id, 0, {0, 20}).has_observations);
    CHECK(h.query(id, 0, {0, 0}).status == Status::invalid_interval);
    CHECK(h.query(id, 3, {0, 1}).status == Status::invalid_bin);
    SegmentId untouched = 999;
    CHECK(h.begin_segment({0, 1, 0}, 20, untouched) == Status::invalid_config);
    CHECK(untouched == 999);
    CHECK(h.begin_segment({1, 1, 0}, 19, untouched) == Status::nonmonotonic);
    CHECK(h.begin_segment({std::numeric_limits<Time>::max(), 1, 0}, 20, untouched) ==
          Status::invalid_config);
}

void segments_and_rows() {
    History h({1, 3, 2, 2, 10, 100});
    const auto first = start(h, 3);
    CHECK(h.append(0, {3, 8, 3, true}) == Status::ok);
    const auto second = start(h, 8, 42);
    CHECK(h.append(0, {8, 10, 99, true}) == Status::ok);
    CHECK(near(h.query(first, 0, {0, 20}).mean_linear_power, 3));
    CHECK(near(h.query(second, 0, {0, 20}).mean_linear_power, 99));
    Config config;
    CHECK(h.configuration(second, config) == Status::ok && config.receiver_config_id == 42);
    const auto third = start(h, 10, 43);
    CHECK(first != second && third != first);
    CHECK(h.query(first, 0, {0, 20}).status == Status::unknown_segment);
    CHECK(h.configuration(first, config) == Status::unknown_segment);
    CHECK(!h.query(third, 0, {0, 20}).has_observations);
    Interval row{};
    CHECK(h.logarithmic_row(100, 0, row) && row.start_us == 90 && row.end_us == 100);
    CHECK(h.logarithmic_row(100, 1, row) && row.start_us == 80 && row.end_us == 90);
    CHECK(h.logarithmic_row(100, 2, row) && row.start_us == 60 && row.end_us == 80);
    CHECK(h.logarithmic_row(5, 0, row) && row.start_us == 0 && row.end_us == 5);
    CHECK(!h.logarithmic_row(100, 64, row));
}

void memory_retention_and_oracle() {
    History h({2, 6, 4, 2, 10, 100});
    const auto id = start(h);
    const auto bytes = h.allocated_bytes();
    CHECK(h.bucket_capacity() == 2 * 6 * 4 * 2);
    const auto allocations = allocation_count.load();
    long double expected_weighted = 0;
    Time expected_duration = 0;
    double expected_peak = 0;
    for (Time t = 0; t < 800; t += 10) {
        const double power = static_cast<double>((t * 17) % 37);
        const Time duration = 1 + (t % 9);
        CHECK(h.append(0, {t, t + duration, power, true}) == Status::ok);
        expected_duration += duration;
        expected_weighted += power * duration;
        expected_peak = std::max(expected_peak, power);
    }
    auto q = h.query(id, 0, {0, 800});
    CHECK(!q.retention_truncated && q.exact);
    CHECK(near(q.observed_us, static_cast<double>(expected_duration)));
    CHECK(near(q.mean_linear_power, static_cast<double>(expected_weighted / expected_duration)));
    CHECK(q.peak_linear_power == expected_peak);
    // Deterministic arbitrary edges against uncompressed acquisition intervals.
    for (Time edge = 0; edge < 790; edge += 7) {
        const Time end = std::min<Time>(800, edge + 23);
        Time duration = 0;
        double peak = 0;
        for (Time t = 0; t < 800; t += 10) {
            const Time capture_end = t + 1 + (t % 9);
            if (capture_end <= edge || t >= end) continue;
            duration += std::min(capture_end, end) - std::max(t, edge);
            peak = std::max(peak, static_cast<double>((t * 17) % 37));
        }
        auto partial = h.query(id, 0, {edge, end});
        CHECK(!partial.retention_truncated);
        CHECK(partial.observed_lower_us <= static_cast<double>(duration) + 1e-9);
        CHECK(partial.observed_upper_us + 1e-9 >= static_cast<double>(duration));
        CHECK(partial.observed_us >= partial.observed_lower_us - 1e-9);
        CHECK(partial.observed_us <= partial.observed_upper_us + 1e-9);
        CHECK(partial.peak_linear_power >= peak);
        CHECK(partial.guaranteed_peak_linear_power <= peak);
        CHECK(partial.coverage <= 1 && partial.coverage >= 0);
    }
    for (Time t = 800; t < 200000; t += 10) {
        CHECK(h.append(0, {t, t + 7, 3, true}) == Status::ok);
        CHECK(h.retained_bucket_count() <= h.bucket_capacity());
        auto recent = h.query(id, 0, {t, t + 7});
        CHECK(recent.has_observations && recent.exact && near(recent.observed_us, 7));
    }
    q = h.query(id, 0, {0, 200000});
    CHECK(q.retention_truncated && !q.exact);
    CHECK(near(q.mean_linear_power, 3));
    CHECK(h.allocated_bytes() == bytes);
    CHECK(allocation_count.load() == allocations);
    std::cout << "memory: " << bytes << " bytes, capacity " << h.bucket_capacity()
              << ", retained " << h.retained_bucket_count() << '\n';
}

void limits_and_timestamp_edges() {
    auto invalid = [](Limits limits) {
        bool threw = false;
        try { History history(limits); } catch (const std::invalid_argument&) { threw = true; }
        CHECK(threw);
    };
    invalid({0, 1, 2, 1, 1, 1});
    invalid({1, 0, 2, 1, 1, 1});
    invalid({1, 33, 2, 1, 1, 1});
    invalid({1, 1, 1, 1, 1, 1});
    invalid({1, 1, 2, 0, 1, 1});
    invalid({1, 1, 2, 1, 0, 1});
    invalid({1, 2, 2, 1, std::numeric_limits<Time>::max(), 1});
    invalid({std::numeric_limits<std::size_t>::max(), 2, 2, 2, 1, 1});
    History h({1, 2, 2, 1, 10, 100});
    const auto max = std::numeric_limits<Time>::max();
    auto id = start(h, max - 100);
    CHECK(h.append(0, {max - 20, max, std::numeric_limits<double>::max(), true}) == Status::ok);
    auto q = h.query(id, 0, {max - 20, max});
    CHECK(q.exact && near(q.observed_us, 20));
    CHECK(std::isfinite(q.mean_linear_power));
    CHECK(q.mean_linear_power == std::numeric_limits<double>::max());
}
}

void* operator new(std::size_t size) {
    if (void* p = std::malloc(size == 0 ? 1 : size)) {
        ++allocation_count;
        return p;
    }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete[](p); }

int main() {
    sequential_sweep();
    gap_mean_peak();
    invalid_and_atomic();
    segments_and_rows();
    memory_retention_and_oracle();
    limits_and_timestamp_edges();
    std::cout << checks << " deterministic checks passed\n";
}
