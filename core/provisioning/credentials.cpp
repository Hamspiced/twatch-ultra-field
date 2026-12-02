// SPDX-License-Identifier: GPL-3.0-only
#include "credentials.hpp"

namespace provisioning {
void secure_zero(void* data, std::size_t size) noexcept {
    auto* bytes = static_cast<volatile unsigned char*>(data);
    while (size--) *bytes++ = 0;
}
void Credentials::clear() noexcept {
    secure_zero(wifi_ssid.data(), wifi_ssid.size());
    secure_zero(wifi_password.data(), wifi_password.size());
    secure_zero(wigle_name.data(), wigle_name.size());
    secure_zero(wigle_token.data(), wigle_token.size());
    secure_zero(wardrift_key.data(), wardrift_key.size());
    secure_zero(wdgwars_key.data(), wdgwars_key.size());
    wigle_donate = false;
}
namespace {
template<std::size_t N> bool field_valid(const std::array<char, N>& value,
                                        bool spaces, bool unicode = false) {
    const auto content = text(value);
    if (content.size() == N) return false;
    for (unsigned char c : content)
        if (c < (spaces ? 32 : 33) || c == 127 || (!unicode && c > 126)) return false;
    return true;
}
bool hexadecimal(std::string_view value) {
    for (char c : value)
        if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F') ||
              (c >= 'a' && c <= 'f'))) return false;
    return true;
}
}
bool valid(const Credentials& value) noexcept {
    if (!field_valid(value.wifi_ssid, true, true) ||
        !field_valid(value.wifi_password, true, true) ||
        !field_valid(value.wigle_name, false) || !field_valid(value.wigle_token, false) ||
        !field_valid(value.wardrift_key, false) || !field_valid(value.wdgwars_key, false) ||
        text(value.wigle_name).find(':') != std::string_view::npos) return false;
    const auto ssid = text(value.wifi_ssid), password = text(value.wifi_password);
    if (ssid.empty() && !password.empty()) return false;
    return password.empty() || (password.size() >= 8 && password.size() <= 63) ||
        (password.size() == 64 && hexadecimal(password));
}
bool configured(const Credentials& value, Provider provider) noexcept {
    if (!valid(value)) return false;
    switch (provider) {
        case Provider::WiGLE: return !text(value.wigle_name).empty() && !text(value.wigle_token).empty();
        case Provider::Wardrift: return !text(value.wardrift_key).empty();
        case Provider::WDGWars: return !text(value.wdgwars_key).empty();
    }
    return false;
}
bool network_configured(const Credentials& value) noexcept {
    return valid(value) && !text(value.wifi_ssid).empty();
}
}
