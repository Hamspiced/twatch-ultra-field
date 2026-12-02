// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/surface.hpp"
#include "field_ui/settings.hpp"
#include "wardrive/source.hpp"
#include "spectrum_view/spectrum_view.hpp"
#include "watch_time/watch_time.hpp"
#include <array>

namespace field_ui {
void present_themes(Surface&,const PublicSettings&);
void present_sources(Surface&,const wardrive::SourceInfo*,std::size_t count,
                     unsigned selected,bool reconnect_supported,const char* status);
void present_analysis(Surface&,const spectrum_view::Frame&,bool can_peak,bool can_floor,bool can_occupancy);
void present_gnss(Surface&,const watch_time::Output&,const char* actual_receiver_status);
void present_menu(Surface&);
}
