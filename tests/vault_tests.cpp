// SPDX-License-Identifier: GPL-3.0-only
#include "support/openssl_crypto.hpp"
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#define CHECK(x) do { if (!(x)) { std::cerr << "Vault test failure at line " << __LINE__ << '\n'; std::exit(1); } } while (false)
class FixtureCrypto final : public OpenSslCrypto {
    bool random(std::uint8_t* out, std::size_t size) override {
        for (std::size_t i = 0; i < size; ++i) out[i] = static_cast<std::uint8_t>(i + 1);
        return true;
    }
};
int main() {
    using namespace provisioning;
    Credentials credentials;
    CHECK(set(credentials.wifi_ssid, "dummy-network"));
    CHECK(set(credentials.wifi_password, "dummy-password"));
    CHECK(set(credentials.wigle_name, "dummy-user"));
    CHECK(set(credentials.wigle_token, "dummy-token"));
    CHECK(set(credentials.wardrift_key, "dummy-wardrift"));
    CHECK(set(credentials.wdgwars_key, "dummy-wdgwars"));
    CHECK(valid(credentials) && configured(credentials, Provider::Wardrift));
    FixtureCrypto fixture;
    VaultBlob blob, expected{};
    CHECK(seal(credentials, "test-only vault passphrase", fixture, blob) == VaultStatus::Ok);
    std::ifstream file(VAULT_FIXTURE_PATH, std::ios::binary);
    CHECK(static_cast<bool>(file.read(reinterpret_cast<char*>(expected.data()), expected.size())));
    CHECK(blob == expected);
    Credentials restored;
    CHECK(unlock(blob, "test-only vault passphrase", fixture, restored) == VaultStatus::Ok);
    CHECK(text(restored.wardrift_key) == "dummy-wardrift");
    CHECK(unlock(blob, "wrong test passphrase", fixture, restored) == VaultStatus::AuthenticationFailed);
    CHECK(text(restored.wardrift_key).empty());
    for (auto index : {std::size_t{16}, std::size_t{32}, header_size,
                       header_size + 100, vault_size - 1}) {
        auto altered = blob; altered[index] ^= 1;
        CHECK(unlock(altered, "test-only vault passphrase", fixture, restored) ==
              VaultStatus::AuthenticationFailed);
    }
    auto bad_header = blob; bad_header[8] ^= 1;
    CHECK(unlock(bad_header, "test-only vault passphrase", fixture, restored) == VaultStatus::InvalidFormat);
    CHECK(seal(credentials, "short", fixture, expected) == VaultStatus::InvalidPassphrase);
    OpenSslCrypto random;
    UnlockedKey unlocked;
    CHECK(seal(credentials, "test-only vault passphrase", random, expected, &unlocked) == VaultStatus::Ok);
    CHECK(expected != blob);
    CHECK(unlock(expected, "test-only vault passphrase", random, restored) == VaultStatus::Ok);
    auto previous = expected;
    CHECK(set(credentials.wardrift_key, "dummy-replacement"));
    CHECK(reseal(credentials, unlocked, random, expected) == VaultStatus::Ok);
    CHECK(expected != previous);
    CHECK(unlock(expected, "test-only vault passphrase", random, restored) == VaultStatus::Ok);
    CHECK(text(restored.wardrift_key) == "dummy-replacement");
    CHECK(set(restored.wardrift_key, text(restored.wardrift_key)));
    CHECK(text(restored.wardrift_key) == "dummy-replacement");
    unlocked.clear();
    CHECK(reseal(credentials, unlocked, random, expected) == VaultStatus::AuthenticationFailed);
    CHECK(!set(restored.wdgwars_key, std::string_view("invalid\0key", 11)));
    Credentials invalid;
    set(invalid.wifi_ssid, "dummy"); set(invalid.wifi_password, "short");
    CHECK(!valid(invalid));
    credentials.clear(); restored.clear(); invalid.clear();
    std::cout << "Real PBKDF2/AES-GCM cross-backend fixture, tamper, masking-contract and validation checks passed\n";
}
