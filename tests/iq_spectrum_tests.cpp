// SPDX-License-Identifier: GPL-3.0-only
#include "iq_spectrum.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <complex>
#include <iostream>

using namespace field::sdr;
namespace {
// Test-only independent DFT oracle; never compiled into the receiver.
bool dft(float* data, std::size_t count, void*) {
    std::array<float, fft_bins * 2> out{};
    constexpr double tau = 6.28318530717958647692;
    for (std::size_t k = 0; k < count; ++k) {
        std::complex<double> sum{};
        for (std::size_t n = 0; n < count; ++n) {
            const double angle = -tau * k * n / count;
            sum += std::complex<double>(data[2 * n], data[2 * n + 1]) *
                   std::complex<double>(std::cos(angle), std::sin(angle));
        }
        out[2 * k] = static_cast<float>(sum.real());
        out[2 * k + 1] = static_cast<float>(sum.imag());
    }
    std::copy(out.begin(), out.end(), data);
    return true;
}
bool failed_fft(float*, std::size_t, void*) { return false; }
std::uint32_t word(int i, int q) {
    return (static_cast<std::uint32_t>(i) & 1023) |
           ((static_cast<std::uint32_t>(q) & 1023) << 10) | 0xabc00000;
}
void carrier(std::array<std::uint32_t, capture_samples>& raw, int amplitude, bool reverse = false) {
    const int real[] = {amplitude, 0, -amplitude, 0};
    const int imaginary[] = {0, amplitude, 0, -amplitude};
    for (std::size_t n = 0; n < raw.size(); ++n)
        raw[n] = word(real[n % 4], (reverse ? -1 : 1) * imaginary[n % 4]);
}
}
int main() {
    assert(signed_iq10(0) == 0 && signed_iq10(511) == 511);
    assert(signed_iq10(512) == -512 && signed_iq10(1023) == -1);
    Workspace w;
    Frame result;
    std::array<std::uint32_t, capture_samples> raw{};
    assert(validate_capture(nullptr, 1, 123) == RawValidity::InvalidLength);
    assert(validate_capture(raw.data(), raw.size(), 123) == RawValidity::Constant);
    raw[10] = 123;
    assert(validate_capture(raw.data(), raw.size(), 123) == RawValidity::Unwritten);
    raw[10] = 1;
    assert(validate_capture(raw.data(), raw.size(), 123) == RawValidity::Valid);
    raw.fill(0);
    assert(!process_iq(raw.data(), raw.size(), w, dft, nullptr, result));
    prepare_window(w);
    assert(!process_iq(nullptr, raw.size(), w, dft, nullptr, result));
    assert(!process_iq(raw.data(), 255, w, dft, nullptr, result));
    assert(!process_iq(raw.data(), capture_samples + 1, w, dft, nullptr, result));
    assert(!process_iq(raw.data(), raw.size(), w, nullptr, nullptr, result));
    carrier(raw, 256);
    result.trigger_us = 1000; result.completed_us = 1128;
    assert(process_iq(raw.data(), raw.size(), w, dft, nullptr, result));
    const auto peak = std::max_element(result.dbfs.begin(), result.dbfs.end()) - result.dbfs.begin();
    assert(peak == 192 && std::abs(result.dbfs[192] + 6.0206f) < 0.005f);
    assert(result.trigger_us == 1000 && result.completed_us == 1128);
    assert(result.complex_samples == 2048 && result.nominal_coverage_us == 128);
    assert(result.equivalent_noise_bandwidth_hz > 93000 && result.equivalent_noise_bandwidth_hz < 95000);
    carrier(raw, 256, true);
    assert(process_iq(raw.data(), raw.size(), w, dft, nullptr, result));
    assert(std::max_element(result.dbfs.begin(), result.dbfs.end()) - result.dbfs.begin() == 64);
    carrier(raw, 511);
    assert(process_iq(raw.data(), fft_bins, w, dft, nullptr, result));
    assert(std::abs(result.dbfs[192] - 20 * std::log10(511.0 / 512.0)) < 0.005);
    assert(result.nominal_coverage_us == 16);
    carrier(raw, 256);
    for (std::size_t n = raw.size() / 2; n < raw.size(); ++n) {
        const int real[] = {128,0,-128,0}, imaginary[] = {0,128,0,-128};
        raw[n] = word(real[n % 4], imaginary[n % 4]);
    }
    assert(process_iq(raw.data(), raw.size(), w, dft, nullptr, result));
    assert(std::abs(result.dbfs[192] - 10 * std::log10(0.15625)) < 0.005);
    raw.fill(word(100, -100));
    assert(process_iq(raw.data(), raw.size(), w, dft, nullptr, result));
    for (const auto level : result.dbfs) assert(level == -160);
    result.dbfs.fill(42);
    assert(!process_iq(raw.data(), raw.size(), w, failed_fft, nullptr, result));
    for (const auto level : result.dbfs) assert(level == 42);
    std::cout << "IQ10 signs, FFT orientation, coherent dBFS, linear averaging, DC/window and failure tests passed\n";
}
