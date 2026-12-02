// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/surface.hpp"
#include "gnss_diagnostics/diagnostics.hpp"

namespace field_ui {
void present_receiver_measurements(Surface&, const field::gnss::Snapshot*, const char* status);
void present_satellite_measurements(Surface&, const field::gnss::Snapshot*, std::size_t page);
}
