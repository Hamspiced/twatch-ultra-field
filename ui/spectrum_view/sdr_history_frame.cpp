// SPDX-License-Identifier: GPL-3.0-only
#include "sdr_history_frame.hpp"
#include <cmath>
#include <cstdio>
#include <limits>

namespace spectrum_view {
namespace {
std::uint8_t level(double dbfs) {
    return static_cast<std::uint8_t>(std::clamp((dbfs + 140) * 255 / 140, 0.0, 255.0));
}
}
void sdr_history_frame(const watch::SpectrumRouter& router, std::uint64_t now_ms,
                       bool logarithmic, Frame& out) {
    out.trace.fill({}); out.waterfall.fill({});
    out.selected_source = SelectedSource::EspSdr;
    out.esp_available = router.sdr_available();
    out.esp_channel = router.settings().channel;
    out.source = out.esp_available ? Source::Fft : Source::Unavailable;
    out.has_samples = false; out.logarithmic_time = logarithmic;
    out.running = !router.released();
    out.level_range = "-140..0 dBFS/bin";
    out.age_range = logarithmic ? "Age 0..180s / log" : "Age 0..180s / linear";
    char text[64];
    std::snprintf(text, sizeof(text), "%u MHz / 16 MHz span / FFT256 / 2-bin peak",
        2407 + 5 * out.esp_channel);
    out.frequency = text;
    switch (router.phase()) {
    case watch::RouterPhase::Quiescing: out.esp_status = "Wait\nradio\nrelease"; break;
    case watch::RouterPhase::Starting: out.esp_status = "Starting\nADC"; break;
    case watch::RouterPhase::Receiving:
        if (const auto* data = router.latest()) {
            std::snprintf(text, sizeof(text), "FFT256\n%uus\nbr%lluus\ngaps",
                data->nominal_coverage_us,
                static_cast<unsigned long long>(data->completed_us - data->trigger_us));
            out.esp_status = text;
        } else out.esp_status = "ADC ready\nno frames";
        break;
    case watch::RouterPhase::Stopping: out.esp_status = "Stopping\nADC"; break;
    case watch::RouterPhase::Resuming: out.esp_status = "Resume\nBLE"; break;
    case watch::RouterPhase::Fault:
        std::snprintf(text, sizeof(text), "Fault %d\nstopped", router.metrics().backend_error);
        out.esp_status = text; break;
    default: out.esp_status = out.esp_available ? "ESP ready\nno auto\ncapture" : "ESP\nunavailable"; break;
    }
    if (!router.healthy() && !router.released()) out.esp_status = "RF fault\nrelease\npending";
    out.status = out.esp_status.c_str();
    const auto* history = router.history();
    if (!history || !router.segment() || !router.latest() ||
        now_ms > std::numeric_limits<std::uint64_t>::max() / 1000) return;
    const auto now = now_ms * 1000;
    std::array<field::spectrum::Interval, row_count> rows{};
    std::uint64_t young = 0;
    for (std::size_t row = 0; row < row_count; ++row) {
        const double fraction = double(row + 1) / row_count;
        const auto old = static_cast<std::uint64_t>(logarithmic ?
            200000 * std::expm1(fraction * std::log1p(900.0)) : fraction * 180000000);
        rows[row] = {now > old ? now - old : 0, now > young ? now - young : 0};
        young = old;
    }
    const auto* latest = router.latest();
    for (std::size_t x = 0; x < bin_count; ++x) {
        const auto a = x * 2, b = a + 1;
        if (latest && latest->completed_us <= now && now - latest->completed_us <= 5000000) {
            out.trace[x] = {level(std::max(latest->dbfs[a], latest->dbfs[b])), 255};
            out.has_samples = true;
        }
        for (std::size_t row = 0; row < row_count; ++row) {
            if (rows[row].start_us >= rows[row].end_us) continue;
            const auto left = history->query(router.segment(), a, rows[row]);
            const auto right = history->query(router.segment(), b, rows[row]);
            if (!left.has_observations && !right.has_observations) continue;
            const auto power = std::max(left.mean_linear_power, right.mean_linear_power);
            if (!(power > 0)) continue;
            const auto coverage = std::max(left.coverage, right.coverage);
            const auto visible_coverage = static_cast<std::uint8_t>(
                std::clamp(coverage * 255, 1.0, coverage < 1 ? 254.0 : 255.0));
            out.waterfall[row * bin_count + x] = {level(10 * std::log10(power)), visible_coverage};
            out.has_samples = true;
        }
    }
}
}
