// SPDX-License-Identifier: GPL-3.0-only
#include "iq_spectrum.hpp"
#include <algorithm>
#include <cmath>

namespace field::sdr {
int signed_iq10(std::uint32_t value) {
    const int n = static_cast<int>(value & 1023u);
    return n >= 512 ? n - 1024 : n;
}
RawValidity validate_capture(const volatile std::uint32_t* raw, std::size_t count,
                             std::uint32_t unwritten) {
    if (!raw || count == 0 || count > capture_samples) return RawValidity::InvalidLength;
    const auto first = raw[0] & 0xfffffu;
    bool changing = false;
    for (std::size_t n = 0; n < count; ++n) {
        const auto value = raw[n];
        if (value == unwritten) return RawValidity::Unwritten;
        changing = changing || (value & 0xfffffu) != first;
    }
    return changing ? RawValidity::Valid : RawValidity::Constant;
}
void prepare_window(Workspace& w) {
    constexpr double pi = 3.14159265358979323846;
    w.window_sum = w.window_energy = 0;
    for (std::size_t n = 0; n < fft_bins; ++n) {
        const float v = static_cast<float>(0.5 - 0.5 * std::cos(2 * pi * n / (fft_bins - 1)));
        w.window[n] = v;
        w.window_sum += v;
        w.window_energy += v * v;
    }
}
bool process_iq(const volatile std::uint32_t* raw, std::size_t count, Workspace& w,
                Transform fft, void* context, Frame& out) {
    if (!raw || !fft || count == 0 || count > capture_samples ||
        count % fft_bins || w.window_sum <= 0) return false;
    w.power.fill(0);
    const auto blocks = count / fft_bins;
    for (std::size_t block = 0; block < blocks; ++block) {
        float mean_i = 0, mean_q = 0;
        for (std::size_t n = 0; n < fft_bins; ++n) {
            const auto word = raw[block * fft_bins + n];
            const float i = signed_iq10(word), q = signed_iq10(word >> 10);
            w.iq[2 * n] = i; w.iq[2 * n + 1] = q;
            mean_i += i; mean_q += q;
        }
        mean_i /= fft_bins; mean_q /= fft_bins;
        for (std::size_t n = 0; n < fft_bins; ++n) {
            w.iq[2 * n] = (w.iq[2 * n] - mean_i) * w.window[n];
            w.iq[2 * n + 1] = (w.iq[2 * n + 1] - mean_q) * w.window[n];
        }
        if (!fft(w.iq.data(), fft_bins, context)) return false;
        const float scale = 1.0f / (512.0f * w.window_sum);
        for (std::size_t n = 0; n < fft_bins; ++n) {
            const float i = w.iq[2 * n] * scale, q = w.iq[2 * n + 1] * scale;
            const float power = (i * i + q * q) / blocks;
            if (!std::isfinite(power)) return false;
            w.power[n] += power;
        }
    }
    for (std::size_t n = 0; n < fft_bins; ++n) {
        const float p = w.power[(n + fft_bins / 2) % fft_bins];
        out.dbfs[n] = 10 * std::log10(std::max(p, 1e-16f));
    }
    out.complex_samples = static_cast<std::uint32_t>(count);
    out.nominal_coverage_us = static_cast<std::uint32_t>(count * 1000000ULL / sample_rate_hz);
    out.equivalent_noise_bandwidth_hz = sample_rate_hz * w.window_energy /
                                       (w.window_sum * w.window_sum);
    return true;
}
}
