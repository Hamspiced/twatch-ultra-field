// SPDX-License-Identifier: GPL-3.0-only
#include "history.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace field::spectrum {
namespace {
constexpr Time max_time = std::numeric_limits<Time>::max();

std::size_t checked_product(std::size_t a, std::size_t b) {
    if (b != 0 && a > std::numeric_limits<std::size_t>::max() / b) {
        throw std::invalid_argument("history capacity overflow");
    }
    return a * b;
}
}

History::History(Limits limits) : limits_(limits) {
    if (limits.bin_count == 0 || limits.levels == 0 || limits.levels > 32 ||
        limits.slots_per_level < 2 || limits.max_segments == 0 ||
        limits.base_interval_us == 0 || limits.max_capture_cells == 0 ||
        limits.base_interval_us > (max_time >> (limits.levels - 1))) {
        throw std::invalid_argument("invalid history limits");
    }
    const auto bins = checked_product(limits.bin_count, limits.max_segments);
    const auto levels = checked_product(bins, limits.levels);
    const auto buckets = checked_product(levels, limits.slots_per_level);
    // Validate byte arithmetic as well as element counts before allocating.
    checked_product(buckets, sizeof(Bucket));
    checked_product(levels, sizeof(Level));
    checked_product(bins, sizeof(Bin));
    checked_product(limits.max_segments, sizeof(Segment));
    buckets_.resize(buckets);
    levels_.resize(levels);
    bins_.resize(bins);
    segments_.resize(limits.max_segments);
}

Time History::width(std::size_t level) const noexcept {
    return limits_.base_interval_us << level;
}

Time History::cell_end(Time start, Time span) const noexcept {
    return start > max_time - span ? max_time : start + span;
}

std::size_t History::bin_index(std::size_t segment, std::size_t bin) const noexcept {
    return segment * limits_.bin_count + bin;
}

std::size_t History::level_index(std::size_t bin, std::size_t level) const noexcept {
    return bin * limits_.levels + level;
}

History::Bucket& History::bucket(std::size_t li, std::size_t slot) {
    return buckets_[li * limits_.slots_per_level + slot];
}

const History::Bucket& History::bucket(std::size_t li, std::size_t slot) const {
    return buckets_[li * limits_.slots_per_level + slot];
}

Status History::begin_segment(Config config, Time start_us, SegmentId& id) {
    if (config.frequency_start_hz == 0 || config.frequency_step_hz == 0 ||
        limits_.bin_count - 1 >
            (max_time - config.frequency_start_hz) / config.frequency_step_hz) {
        return Status::invalid_config;
    }
    if (started_ && (start_us < latest_end_ || start_us < segments_[active_].start)) {
        return Status::nonmonotonic;
    }
    if (next_id_ == 0) {
        return Status::exhausted;
    }
    if (started_) {
        segments_[active_].end = start_us;
        segments_[active_].closed = true;
        active_ = (active_ + 1) % limits_.max_segments;
    }
    for (std::size_t b = 0; b < limits_.bin_count; ++b) {
        const auto bi = bin_index(active_, b);
        bins_[bi] = {};
        for (std::size_t l = 0; l < limits_.levels; ++l) {
            levels_[level_index(bi, l)] = {};
        }
    }
    segments_[active_] = {next_id_++, config, start_us, 0, false};
    id = segments_[active_].id;
    latest_end_ = start_us;
    started_ = true;
    return Status::ok;
}

Status History::configuration(SegmentId segment, Config& config) const {
    for (const auto& retained : segments_) {
        if (retained.id == segment && segment != 0) {
            config = retained.config;
            return Status::ok;
        }
    }
    return Status::unknown_segment;
}

void History::merge(Bucket& target, const Bucket& value) {
    const Time total = target.observed + value.observed;
    const long double fraction =
        static_cast<long double>(value.observed) / total;
    // Convex interpolation avoids power*duration overflow.
    target.mean = static_cast<double>(
        static_cast<long double>(target.mean) +
        (static_cast<long double>(value.mean) - target.mean) * fraction);
    target.observed = total;
    target.support_start = std::min(target.support_start, value.support_start);
    target.support_end = std::max(target.support_end, value.support_end);
    target.peak = std::max(target.peak, value.peak);
}

void History::insert(std::size_t bi, std::size_t level, Bucket value) {
    const auto li = level_index(bi, level);
    auto& ring = levels_[li];
    if (ring.count != 0) {
        auto& last = bucket(li, (ring.head + ring.count - 1) % limits_.slots_per_level);
        if (last.start == value.start) {
            merge(last, value);
            return;
        }
    }
    if (ring.count == limits_.slots_per_level) {
        auto oldest = bucket(li, ring.head);
        ring.head = (ring.head + 1) % limits_.slots_per_level;
        --ring.count;
        if (level + 1 < limits_.levels) {
            oldest.start = (oldest.start / width(level + 1)) * width(level + 1);
            insert(bi, level + 1, oldest);
        } else {
            auto& bin = bins_[bi];
            bin.discarded = true;
            bin.discarded_before =
                std::max(bin.discarded_before, oldest.support_end);
        }
    }
    bucket(li, (ring.head + ring.count) % limits_.slots_per_level) = value;
    ++ring.count;
}

Status History::append(std::size_t bin, Capture capture) {
    if (!started_) return Status::no_segment;
    if (bin >= limits_.bin_count) return Status::invalid_bin;
    if (capture.start_us >= capture.end_us ||
        capture.start_us < segments_[active_].start) return Status::invalid_interval;
    if (!std::isfinite(capture.linear_power) || capture.linear_power < 0) {
        return Status::invalid_power;
    }
    auto bi = bin_index(active_, bin);
    auto& state = bins_[bi];
    if (state.has_capture && capture.start_us < state.last_end) {
        return Status::nonmonotonic;
    }
    const Time first = capture.start_us / width(0);
    const Time last = (capture.end_us - 1) / width(0);
    if (last - first >= limits_.max_capture_cells) return Status::capture_too_long;
    if (capture.valid) {
        Time cursor = capture.start_us;
        while (cursor < capture.end_us) {
            const Time start = (cursor / width(0)) * width(0);
            const Time end = std::min(capture.end_us, cell_end(start, width(0)));
            insert(bi, 0, {start, cursor, end, end - cursor,
                          capture.linear_power, capture.linear_power});
            cursor = end;
        }
    }
    state.last_end = capture.end_us;
    state.has_capture = true;
    latest_end_ = std::max(latest_end_, capture.end_us);
    return Status::ok;
}

Query History::query(SegmentId segment, std::size_t bin, Interval interval) const {
    Query result;
    if (bin >= limits_.bin_count) { result.status = Status::invalid_bin; return result; }
    if (interval.start_us >= interval.end_us) {
        result.status = Status::invalid_interval; return result;
    }
    std::size_t si = segments_.size();
    for (std::size_t s = 0; s < segments_.size(); ++s) {
        if (segments_[s].id == segment && segment != 0) { si = s; break; }
    }
    if (si == segments_.size()) { result.status = Status::unknown_segment; return result; }
    const auto bi = bin_index(si, bin);
    result.retention_truncated =
        bins_[bi].discarded && interval.start_us < bins_[bi].discarded_before;
    long double observed = 0, lower = 0, upper = 0, mean = 0;
    for (std::size_t l = 0; l < limits_.levels; ++l) {
        const auto li = level_index(bi, l);
        const auto& ring = levels_[li];
        for (std::size_t i = 0; i < ring.count; ++i) {
            const auto& cell = bucket(li, (ring.head + i) % limits_.slots_per_level);
            const auto start = cell.support_start;
            const auto end = cell.support_end;
            if (end <= interval.start_us || start >= interval.end_us || end <= start) continue;
            const Time overlap = std::min(end, interval.end_us) -
                                 std::max(start, interval.start_us);
            const Time span = end - start;
            const bool full = overlap == span;
            const long double contribution =
                static_cast<long double>(cell.observed) * overlap / span;
            const long double next = observed + contribution;
            mean += (static_cast<long double>(cell.mean) - mean) * (contribution / next);
            observed = next;
            lower += cell.observed > span - overlap ? cell.observed - (span - overlap) : 0;
            upper += std::min(cell.observed, overlap);
            result.has_observations = true;
            result.exact = result.exact && full;
            result.peak_linear_power = std::max(result.peak_linear_power, cell.peak);
            if (full) result.guaranteed_peak_linear_power =
                std::max(result.guaranteed_peak_linear_power, cell.peak);
            result.coarsest_interval_us = std::max(result.coarsest_interval_us, width(l));
        }
    }
    const long double duration = interval.end_us - interval.start_us;
    result.observed_us = static_cast<double>(observed);
    result.observed_lower_us = static_cast<double>(std::min(lower, duration));
    result.observed_upper_us = static_cast<double>(std::min(upper, duration));
    result.coverage = static_cast<double>(std::min(observed / duration, 1.0L));
    result.mean_linear_power = static_cast<double>(mean);
    result.exact = result.exact && !result.retention_truncated;
    return result;
}

bool History::logarithmic_row(Time now, std::size_t row, Interval& result) const {
    const std::size_t shift = row == 0 ? 0 : row;
    if (shift >= 64 || limits_.base_interval_us > (max_time >> shift)) return false;
    const Time older = limits_.base_interval_us << shift;
    const Time younger = row == 0 ? 0 : older / 2;
    result = {now > older ? now - older : 0, now > younger ? now - younger : 0};
    return true;
}

std::size_t History::allocated_bytes() const noexcept {
    return sizeof(*this) + buckets_.capacity() * sizeof(Bucket) +
        levels_.capacity() * sizeof(Level) + bins_.capacity() * sizeof(Bin) +
        segments_.capacity() * sizeof(Segment);
}

std::size_t History::retained_bucket_count() const noexcept {
    std::size_t count = 0;
    for (const auto& level : levels_) count += level.count;
    return count;
}

} // namespace field::spectrum
