// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "spectrum_view.hpp"
#include "core/spectrum_session/session.hpp"
namespace spectrum_view {
void history_frame(const watch::LoRaSpectrum& source, std::uint64_t now_ms,
                   bool logarithmic, Frame& output);
}
