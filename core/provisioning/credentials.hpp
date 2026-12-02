// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace provisioning {
void secure_zero(void* data, std::size_t size) noexcept;
template<std::size_t N> std::string_view text(const std::array<char, N>& field) {
    std::size_t length = 0;
    while (length < N && field[length]) ++length;
    return {field.data(), length};
}
template<std::size_t N> bool set(std::array<char, N>& field, std::string_view value) {
    if (value.size() >= N || value.find('\0') != std::string_view::npos) return false;
    std::array<char, N> temporary{};
    for (std::size_t i = 0; i < value.size(); ++i) temporary[i] = value[i];
    secure_zero(field.data(), field.size());
    field = temporary;
    secure_zero(temporary.data(), temporary.size());
    return true;
}
enum class Provider : std::uint8_t { WiGLE = 0, Wardrift = 1, WDGWars = 2 };
struct Credentials {
    std::array<char, 33> wifi_ssid{};
    std::array<char, 65> wifi_password{};
    std::array<char, 129> wigle_name{}, wigle_token{};
    std::array<char, 257> wardrift_key{}, wdgwars_key{};
    bool wigle_donate = false;
    void clear() noexcept;
};
bool valid(const Credentials&) noexcept;
bool configured(const Credentials&, Provider) noexcept;
// A nonempty SSID with an empty password explicitly represents an open network.
bool network_configured(const Credentials&) noexcept;
}
