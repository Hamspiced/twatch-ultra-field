// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace field::sdr {
constexpr std::size_t fft_bins = 256;
constexpr std::size_t capture_samples = 2048;
constexpr std::uint32_t sample_rate_hz = 16000000;
struct Frame {
    // FFT-shifted, coherent-tone-corrected dBFS/bin. Complex ADC full scale=512.
    // Not antenna dBm, not calibrated power spectral density, and AGC can vary.
    std::array<float, fft_bins> dbfs{};
    std::uint64_t sequence = 0;
    std::uint64_t trigger_us = 0, completed_us = 0, gap_lower_bound_us = 0;
    std::uint32_t center_hz = 0, span_hz = sample_rate_hz;
    std::uint32_t complex_samples = capture_samples, nominal_coverage_us = 128;
    float equivalent_noise_bandwidth_hz = 0;
    // Trigger/completion bracket includes setup/poll overhead; it is not airtime.
    // Only nominal_coverage_us of ADC data exists; never fill the revisit gap.
    bool timing_is_bracket = true, hardware_agc = true, dc_removed = true;
};
struct Workspace {
    alignas(16) std::array<float, fft_bins * 2> iq{};
    alignas(16) std::array<float, fft_bins> twiddle{};
    std::array<float, fft_bins> window{}, power{};
    float window_sum = 0, window_energy = 0;
};
using Transform = bool (*)(float* interleaved_complex, std::size_t count, void* context);
int signed_iq10(std::uint32_t word);
enum class RawValidity { Valid, InvalidLength, Unwritten, Constant };
RawValidity validate_capture(const volatile std::uint32_t* raw, std::size_t count,
                             std::uint32_t unwritten);
void prepare_window(Workspace& workspace);
// No allocation, no receiver calls, no fallback samples. Raw words are ADC I/Q10.
bool process_iq(const volatile std::uint32_t* raw, std::size_t count, Workspace& workspace,
                Transform fft, void* context, Frame& output);
}
