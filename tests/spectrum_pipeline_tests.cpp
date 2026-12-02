// SPDX-License-Identifier: GPL-3.0-only
#include "spectrum_view/history_frame.hpp"
#include <cstdlib>
#include <memory>
struct Radio final : lora_survey::Radio {
    bool active = false;
    bool begin_survey(std::uint32_t) override { active = true; return true; }
    bool tune_receive(std::uint32_t) override { return active; }
    std::optional<float> instantaneous_rssi_dbm() override { return -60; }
    void restore() override { active = false; }
    bool released() const override { return !active; }
};
int main() {
    Radio radio;
    watch::LoRaSpectrum spectrum(radio, {902000000, 928000000, true});
    if (!spectrum.start(watch::SpectrumMode::LoRaSurvey)) return 1;
    for (std::uint64_t now = 0; now < 2000; ++now) spectrum.tick(now);
    auto frame = std::make_unique<spectrum_view::Frame>();
    spectrum_view::history_frame(spectrum, 2000, true, *frame);
    if (!frame->has_samples || frame->source != spectrum_view::Source::LoRaRssi) return 2;
    bool saw_marker = false;
    for (const auto& cell : frame->waterfall) {
        if (cell.coverage == 255) return 3;
        saw_marker = saw_marker || cell.coverage != 0;
    }
    if (!saw_marker) return 4;
    spectrum.stop();
    if (!spectrum.released()) return 5;
}
