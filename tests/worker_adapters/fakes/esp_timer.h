#pragma once
#include <chrono>
#include <cstdint>
#include <atomic>
namespace fake { inline std::atomic<std::int64_t> timer_offset_us{0}; }
inline std::int64_t esp_timer_get_time() {
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count() + fake::timer_offset_us.load();
}
