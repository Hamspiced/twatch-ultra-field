// SPDX-License-Identifier: GPL-3.0-only
#include "vault.hpp"
#include <algorithm>

namespace provisioning {
namespace {
template<class T> struct Wipe {
    T& object;
    ~Wipe() { secure_zero(object.data(), object.size() * sizeof(object[0])); }
};
void put32(std::uint8_t* output, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) output[i] = static_cast<std::uint8_t>(value >> (i * 8));
}
std::uint32_t get32(const std::uint8_t* bytes) {
    std::uint32_t value = 0;
    for (unsigned i = 0; i < 4; ++i) value |= std::uint32_t{bytes[i]} << (i * 8);
    return value;
}
template<std::size_t N> void encode_field(const std::array<char, N>& field,
                                         std::uint8_t*& cursor) {
    const auto value = text(field);
    std::copy(value.begin(), value.end(), cursor);
    cursor += N; // The output array was zeroed; padding is canonical.
}
template<std::size_t N> bool decode_field(std::array<char, N>& field,
                                         const std::uint8_t*& cursor) {
    bool ended = false;
    for (std::size_t i = 0; i < N; ++i) {
        if (!cursor[i]) ended = true;
        else if (ended) return false;
        field[i] = static_cast<char>(cursor[i]);
    }
    cursor += N;
    return ended;
}
bool decode(const std::array<std::uint8_t, plaintext_size>& bytes, Credentials& result) {
    if (bytes[0] != 'C' || bytes[1] != 'R' || bytes[2] != 'D' || bytes[3] != '1' ||
        bytes[4] != 1 || bytes[5] > 1) return false;
    for (unsigned i = 6; i < 10; ++i) if (bytes[i]) return false;
    auto* cursor = bytes.data() + 10;
    result.wigle_donate = bytes[5] != 0;
    return decode_field(result.wifi_ssid, cursor) && decode_field(result.wifi_password, cursor) &&
        decode_field(result.wigle_name, cursor) && decode_field(result.wigle_token, cursor) &&
        decode_field(result.wardrift_key, cursor) && decode_field(result.wdgwars_key, cursor) &&
        cursor == bytes.data() + bytes.size() && valid(result);
}
}
bool passphrase_valid(std::string_view phrase) {
    if (phrase.size() < 8 || phrase.size() > 128) return false;
    for (unsigned char c : phrase) if (c < 32 || c == 127) return false;
    return true;
}
VaultStatus seal(const Credentials& credentials, std::string_view phrase,
                 Crypto& crypto, VaultBlob& output, UnlockedKey* unlocked) {
    if (unlocked) unlocked->clear();
    if (!valid(credentials)) return VaultStatus::InvalidCredentials;
    if (!passphrase_valid(phrase)) return VaultStatus::InvalidPassphrase;
    VaultBlob temporary{};
    std::array<std::uint8_t, plaintext_size> plain{};
    Wipe<decltype(plain)> wipe_plain{plain};
    Key key{};
    Wipe<Key> wipe_key{key};
    temporary[0] = 'T'; temporary[1] = 'V'; temporary[2] = 'L'; temporary[3] = 'T';
    temporary[4] = 1; temporary[6] = header_size;
    put32(temporary.data() + 8, kdf_iterations);
    put32(temporary.data() + 12, plaintext_size);
    if (!crypto.random(temporary.data() + 16, 28) ||
        !crypto.derive(phrase, temporary.data() + 16, 16, kdf_iterations, key))
        return VaultStatus::CryptoUnavailable;
    plain[0] = 'C'; plain[1] = 'R'; plain[2] = 'D'; plain[3] = '1';
    plain[4] = 1; plain[5] = credentials.wigle_donate;
    auto* cursor = plain.data() + 10;
    encode_field(credentials.wifi_ssid, cursor); encode_field(credentials.wifi_password, cursor);
    encode_field(credentials.wigle_name, cursor); encode_field(credentials.wigle_token, cursor);
    encode_field(credentials.wardrift_key, cursor); encode_field(credentials.wdgwars_key, cursor);
    if (!crypto.encrypt(key, temporary.data() + 32, temporary.data(), header_size,
                        plain.data(), temporary.data() + header_size,
                        temporary.data() + header_size + plaintext_size))
        return VaultStatus::CryptoUnavailable;
    output = temporary;
    if (unlocked) {
        unlocked->key = key;
        std::copy_n(temporary.data() + 16, 16, unlocked->salt.data());
        unlocked->valid = true;
    }
    return VaultStatus::Ok;
}
VaultStatus unlock(const VaultBlob& blob, std::string_view phrase,
                   Crypto& crypto, Credentials& output, UnlockedKey* unlocked) {
    output.clear();
    if (unlocked) unlocked->clear();
    if (!passphrase_valid(phrase)) return VaultStatus::InvalidPassphrase;
    if (blob[0] != 'T' || blob[1] != 'V' || blob[2] != 'L' || blob[3] != 'T' ||
        blob[4] != 1 || blob[5] || blob[6] != header_size || blob[7] ||
        get32(blob.data() + 8) != kdf_iterations ||
        get32(blob.data() + 12) != plaintext_size) return VaultStatus::InvalidFormat;
    for (unsigned i = 44; i < header_size; ++i) if (blob[i]) return VaultStatus::InvalidFormat;
    Key key{};
    Wipe<Key> wipe_key{key};
    std::array<std::uint8_t, plaintext_size> plain{};
    Wipe<decltype(plain)> wipe_plain{plain};
    if (!crypto.derive(phrase, blob.data() + 16, 16, kdf_iterations, key))
        return VaultStatus::CryptoUnavailable;
    if (!crypto.decrypt(key, blob.data() + 32, blob.data(), header_size,
                        blob.data() + header_size, blob.data() + header_size + plaintext_size,
                        plain.data())) return VaultStatus::AuthenticationFailed;
    Credentials decoded;
    const bool ok = decode(plain, decoded);
    if (ok) {
        output = decoded;
        if (unlocked) {
            unlocked->key = key;
            std::copy_n(blob.data() + 16, 16, unlocked->salt.data());
            unlocked->valid = true;
        }
    }
    decoded.clear();
    return ok ? VaultStatus::Ok : VaultStatus::AuthenticationFailed;
}
VaultStatus reseal(const Credentials& credentials, const UnlockedKey& unlocked,
                   Crypto& crypto, VaultBlob& output) {
    if (!unlocked.valid) return VaultStatus::AuthenticationFailed;
    if (!valid(credentials)) return VaultStatus::InvalidCredentials;
    VaultBlob temporary{};
    temporary[0] = 'T'; temporary[1] = 'V'; temporary[2] = 'L'; temporary[3] = 'T';
    temporary[4] = 1; temporary[6] = header_size;
    put32(temporary.data() + 8, kdf_iterations);
    put32(temporary.data() + 12, plaintext_size);
    std::copy(unlocked.salt.begin(), unlocked.salt.end(), temporary.data() + 16);
    if (!crypto.random(temporary.data() + 32, 12)) return VaultStatus::CryptoUnavailable;
    std::array<std::uint8_t, plaintext_size> plain{};
    Wipe<decltype(plain)> wipe_plain{plain};
    plain[0] = 'C'; plain[1] = 'R'; plain[2] = 'D'; plain[3] = '1';
    plain[4] = 1; plain[5] = credentials.wigle_donate;
    auto* cursor = plain.data() + 10;
    encode_field(credentials.wifi_ssid, cursor); encode_field(credentials.wifi_password, cursor);
    encode_field(credentials.wigle_name, cursor); encode_field(credentials.wigle_token, cursor);
    encode_field(credentials.wardrift_key, cursor); encode_field(credentials.wdgwars_key, cursor);
    if (!crypto.encrypt(unlocked.key, temporary.data() + 32, temporary.data(), header_size,
                        plain.data(), temporary.data() + header_size,
                        temporary.data() + header_size + plaintext_size))
        return VaultStatus::CryptoUnavailable;
    output = temporary;
    return VaultStatus::Ok;
}
}
