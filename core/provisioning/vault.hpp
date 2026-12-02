// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "credentials.hpp"

namespace provisioning {
inline constexpr std::size_t plaintext_size = 880, header_size = 64;
inline constexpr std::size_t tag_size = 16, vault_size = header_size + plaintext_size + tag_size;
inline constexpr std::uint32_t kdf_iterations = 600000;
using VaultBlob = std::array<std::uint8_t, vault_size>;
using Key = std::array<std::uint8_t, 32>;
struct UnlockedKey {
    Key key{};
    std::array<std::uint8_t, 16> salt{};
    bool valid = false;
    void clear() noexcept {
        secure_zero(key.data(), key.size());
        secure_zero(salt.data(), salt.size());
        valid = false;
    }
};
class Crypto {
public:
    virtual ~Crypto() = default;
    virtual bool random(std::uint8_t*, std::size_t) = 0;
    virtual bool derive(std::string_view passphrase, const std::uint8_t* salt,
                        std::size_t salt_size, std::uint32_t iterations, Key&) = 0;
    virtual bool encrypt(const Key&, const std::uint8_t* nonce, const std::uint8_t* aad,
                         std::size_t aad_size, const std::uint8_t* plaintext,
                         std::uint8_t* ciphertext, std::uint8_t* tag) = 0;
    virtual bool decrypt(const Key&, const std::uint8_t* nonce, const std::uint8_t* aad,
                         std::size_t aad_size, const std::uint8_t* ciphertext,
                         const std::uint8_t* tag, std::uint8_t* plaintext) = 0;
};
enum class VaultStatus { Ok, InvalidCredentials, InvalidPassphrase, InvalidFormat,
                         CryptoUnavailable, AuthenticationFailed };
// PBKDF2-HMAC-SHA256 -> AES-256-GCM. Salt16, nonce12, authenticated header64.
// Call on a crypto worker: the deliberately costly KDF must not block the UI.
// Failed decryption clears output. No credential/key/passphrase logging.
VaultStatus seal(const Credentials&, std::string_view passphrase, Crypto&, VaultBlob&,
                 UnlockedKey* unlocked = nullptr);
VaultStatus unlock(const VaultBlob&, std::string_view passphrase, Crypto&, Credentials&,
                   UnlockedKey* unlocked = nullptr);
VaultStatus reseal(const Credentials&, const UnlockedKey&, Crypto&, VaultBlob&);
bool passphrase_valid(std::string_view);
}
