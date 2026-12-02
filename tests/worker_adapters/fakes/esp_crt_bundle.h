#pragma once
#include <cstddef>
#include <cstdint>
#define ESP_OK 0
inline int esp_crt_bundle_set(const std::uint8_t*, std::size_t) { return ESP_OK; }
