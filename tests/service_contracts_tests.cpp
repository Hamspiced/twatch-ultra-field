// SPDX-License-Identifier: GPL-3.0-only
#include "contracts.hpp"
#include <cstdlib>
#include <iostream>
#include <type_traits>

using namespace service_settings;
#define CHECK(x) do { if (!(x)) { std::cerr << "Contract check failed at line " << __LINE__ << "\n"; std::exit(1); } } while (false)
int main() {
    SecretPayload payload;
    static_assert(std::is_trivially_copyable<Command>::value);
    static_assert(sizeof(payload.credentials.wigle_name) == 129);
    static_assert(sizeof(payload.credentials.wigle_token) == 129);
    static_assert(sizeof(payload.credentials.wardrift_key) == 257);
    static_assert(sizeof(payload.credentials.wdgwars_key) == 257);
    static_assert(sizeof(payload.credentials.wifi_ssid) == 33);
    static_assert(sizeof(payload.credentials.wifi_password) == 65);
    static_assert(sizeof(payload.passphrase) == 129);
    static_assert(static_cast<unsigned>(Provider::WiGLE) == 0);
    static_assert(static_cast<unsigned>(Provider::Wardrift) == 1);
    static_assert(static_cast<unsigned>(Provider::WDGWars) == 2);
    payload.credentials.wardrift_key.fill('x');
    payload.passphrase.fill('y');
    SecretPayload copy = payload;
    payload.clear();
    for (char c : payload.credentials.wardrift_key) CHECK(c == 0);
    for (char c : payload.passphrase) CHECK(c == 0);
    CHECK(copy.credentials.wardrift_key[0] != 0);
    copy.clear();
    for (char c : copy.credentials.wardrift_key) CHECK(c == 0);
    Model model;
    CHECK(model.run_count == 0 && model.vault == Vault::NotCreated);
    std::cout << "Credential caps, stable providers and explicit secret clearing passed\n";
}
