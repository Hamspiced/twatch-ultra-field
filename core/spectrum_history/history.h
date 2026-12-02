// SPDX-License-Identifier: GPL-3.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace field::spectrum {

using Time = std::uint64_t;
using SegmentId = std::uint64_t;

struct Limits {
    std::size_t bin_count{32};
    std::size_t levels{8};
    std::size_t slots_per_level{4};
    std::size_t max_segments{2};
    Time base_interval_us{1000};
    std::size_t max_capture_cells{4096};
};

struct Config {
    std::uint64_t frequency_start_hz{1};
    std::uint64_t frequency_step_hz{1};
    // Caller changes this identifier for every incompatible bandwidth/gain/mode.
    std::uint64_t receiver_config_id{0};
};

struct Capture {
    Time start_us;
    Time end_us;
    double linear_power;
    bool valid{true};
};

struct Interval {
    Time start_us;
    Time end_us;
};

enum class Status {
    ok, invalid_config, invalid_interval, invalid_power, invalid_bin,
    no_segment, unknown_segment, nonmonotonic, capture_too_long, exhausted
};

struct Query {
    Status status{Status::ok};
    // True means retained data may intersect; lower bound >0 confirms coverage.
    bool has_observations{false};
    bool exact{true};
    bool retention_truncated{false};
    // Statistics describe RETAINED data only when retention_truncated is true.
    // Partial cells use a uniform-in-time estimate, NOT new samples.
    double observed_us{0};
    double coverage{0};
    double observed_lower_us{0};
    double observed_upper_us{0};
    double mean_linear_power{0};
    // Upper bound for partial cells: a peak may have occurred outside the query.
    double peak_linear_power{0};
    // Peak from cells completely contained in the query, zero if none.
    double guaranteed_peak_linear_power{0};
    Time coarsest_interval_us{0};
};

class History {
public:
    // Invalid limits throw invalid_argument; allocation is confined to construction.
    explicit History(Limits limits);
    History(const History&) = delete;
    History& operator=(const History&) = delete;
    History(History&&) = delete;
    History& operator=(History&&) = delete;

    Status begin_segment(Config config, Time start_us, SegmentId& id);
    Status configuration(SegmentId segment, Config& config) const;
    Status append(std::size_t bin, Capture capture);
    Query query(SegmentId segment, std::size_t bin, Interval interval) const;
    // Row 0 spans [now-base,now); row r>0 spans ages [base*2^(r-1),base*2^r).
    // Startup rows clamp at time zero; empty rows are allowed.
    bool logarithmic_row(Time now_us, std::size_t row, Interval& result) const;
    std::size_t allocated_bytes() const noexcept;
    std::size_t bucket_capacity() const noexcept { return buckets_.size(); }
    std::size_t retained_bucket_count() const noexcept;
    const Limits& limits() const noexcept { return limits_; }

private:
    struct Bucket {
        Time start{0};
        Time support_start{0};
        Time support_end{0};
        Time observed{0};
        double mean{0};
        double peak{0};
    };
    struct Level {
        std::size_t head{0};
        std::size_t count{0};
    };
    struct Bin {
        Time last_end{0};
        Time discarded_before{0};
        bool has_capture{false};
        bool discarded{false};
    };
    struct Segment {
        SegmentId id{0};
        Config config{};
        Time start{0};
        Time end{0};
        bool closed{false};
    };
    Limits limits_;
    std::vector<Bucket> buckets_;
    std::vector<Level> levels_;
    std::vector<Bin> bins_;
    std::vector<Segment> segments_;
    std::size_t active_{0};
    SegmentId next_id_{1};
    Time latest_end_{0};
    bool started_{false};

    Time width(std::size_t level) const noexcept;
    Time cell_end(Time start, Time width) const noexcept;
    std::size_t bin_index(std::size_t segment, std::size_t bin) const noexcept;
    std::size_t level_index(std::size_t bin, std::size_t level) const noexcept;
    Bucket& bucket(std::size_t level_index, std::size_t slot);
    const Bucket& bucket(std::size_t level_index, std::size_t slot) const;
    void insert(std::size_t bin, std::size_t level, Bucket value);
    static void merge(Bucket& target, const Bucket& value);
};

} // namespace field::spectrum
