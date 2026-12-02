// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "spectrum_view.hpp"
#include "core/sdr_runtime/router.hpp"
namespace spectrum_view {
void sdr_history_frame(const watch::SpectrumRouter&, std::uint64_t now_ms,
                       bool logarithmic, Frame&);
}
