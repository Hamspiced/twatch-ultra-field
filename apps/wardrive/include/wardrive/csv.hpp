// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive/store.hpp"
#include <functional>
#include <string_view>

namespace wardrive {
using WriteChunk = std::function<bool(std::string_view)>;
enum class ExportMode { Local, Upload };
struct ExportResult { bool ok; std::size_t rows; };
ExportResult export_csv(const ObservationStore& store, const PrivacyPolicy& privacy,
                        const WriteChunk& write, ExportMode mode = ExportMode::Local);
}
