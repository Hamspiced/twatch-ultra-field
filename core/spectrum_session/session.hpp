// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "core/runtime/runtime.hpp"
#include "core/lora_survey/survey.hpp"
#include "spectrum_history/history.h"
#include <array>

namespace watch {
class LoRaSpectrum final : public SpectrumPort {
public:
    static constexpr std::size_t bins = 32;
    LoRaSpectrum(lora_survey::Radio& radio, lora_survey::BandProfile band);
    bool start(SpectrumMode mode) override;
    void stop() override;
    void tick(std::uint64_t now) override;
    void maintain() override;
    bool released() const override { return radio_.released(); }
    bool healthy() const override { return !fault_; }
    bool available() const { return band_.hardware_verified; }
    const field::spectrum::History& history() const { return history_; }
    field::spectrum::SegmentId segment() const { return segment_; }
    const std::array<std::optional<lora_survey::Sample>, bins>& latest() const { return latest_; }
    const lora_survey::Survey& survey() const { return survey_; }
    const lora_survey::Config& config() const { return config_; }
private:
    void sample(const lora_survey::Sample& sample);
    lora_survey::Radio& radio_;
    lora_survey::BandProfile band_;
    lora_survey::Config config_;
    field::spectrum::History history_;
    lora_survey::Survey survey_;
    field::spectrum::SegmentId segment_ = 0;
    std::array<std::optional<lora_survey::Sample>, bins> latest_{};
    std::uint64_t now_ = 0, latest_end_us_ = 0;
    bool fault_ = false;
};
}
