// SPDX-License-Identifier: GPL-3.0-only
#include "history_frame.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace spectrum_view {
namespace {
std::uint8_t level(double dbm) {
    return static_cast<std::uint8_t>(std::clamp((dbm + 130) * 255 / 100, 0.0, 255.0));
}
}
void history_frame(const watch::LoRaSpectrum& source, std::uint64_t now_ms,
                   bool logarithmic, Frame& out) {
    out.trace.fill({});
    out.waterfall.fill({});
    out.lora_available = source.available();
    out.source = source.available() ? Source::LoRaRssi : Source::Unavailable;
    out.running = source.survey().state() != lora_survey::State::Stopped &&
                  source.survey().state() != lora_survey::State::Error;
    out.logarithmic_time = logarithmic;
    out.level_range = "-30\n...\n-130\ndBm est.";
    out.age_range = logarithmic ? "Age\n0..180s\nlog time" : "Age\n0..180s\nlinear";
    out.status = !source.available() ? "LoRa band\nunconfirmed" :
                 !source.healthy() ? "Radio\nfault" : "Sampled\npoints\n(not FFT)";
    char frequency[64];
    const auto& config = source.config();
    std::snprintf(frequency, sizeof(frequency), "%.3f .. %.3f MHz / %.1f kHz step",
        config.start_hz / 1e6, (config.start_hz + std::uint64_t{config.step_hz} *
        (config.bins ? config.bins - 1 : 0)) / 1e6, config.step_hz / 1000.0);
    out.frequency = frequency;
    out.has_samples = false;
    if (!source.segment() || now_ms > std::numeric_limits<std::uint64_t>::max() / 1000)
        return;
    const auto now = now_ms * 1000;
    std::array<field::spectrum::Interval, row_count> intervals{};
    auto age = [logarithmic](double fraction) {
        return logarithmic ? 200000.0 * std::expm1(fraction * std::log1p(900.0)) :
                             fraction * 180000000.0;
    };
    for (std::size_t row = 0; row < row_count; ++row) {
        const auto young = static_cast<std::uint64_t>(age(double(row) / row_count));
        const auto old = static_cast<std::uint64_t>(age(double(row + 1) / row_count));
        intervals[row] = {now > old ? now - old : 0, now > young ? now - young : 0};
    }
    for (std::size_t bin = 0; bin < watch::LoRaSpectrum::bins; ++bin) {
        const auto x0 = bin * bin_count / watch::LoRaSpectrum::bins;
        const auto x1 = (bin + 1) * bin_count / watch::LoRaSpectrum::bins;
        const auto& sample = source.latest()[bin];
        if (sample && sample->captured_ms <= now_ms &&
            now_ms - sample->captured_ms <= std::max<std::uint64_t>(5000,
                source.survey().last_sweep_ms() * 2)) {
            for (auto x = x0; x < x1; ++x) out.trace[x] = {level(sample->rssi_dbm), 1};
            out.has_samples = true;
        }
        for (std::size_t row = 0; row < row_count; ++row) {
            const auto interval = intervals[row];
            if (interval.start_us >= interval.end_us) continue;
            const auto query = source.history().query(source.segment(), bin, interval);
            if (!query.has_observations || query.mean_linear_power <= 0) continue;
            const Cell cell{level(10 * std::log10(query.mean_linear_power)), 1};
            for (auto x = x0; x < x1; ++x) out.waterfall[row * bin_count + x] = cell;
            out.has_samples = true;
        }
    }
}
}
