// SPDX-License-Identifier: GPL-3.0-only
#include "vault_crypto.hpp"
#include <bootloader_random.h>
#include <esp_random.h>
#include <mbedtls/gcm.h>
#include <mbedtls/pkcs5.h>

namespace field::arduino {
VaultCrypto::VaultCrypto() { mbedtls_ctr_drbg_init(&drbg_); }
VaultCrypto::~VaultCrypto() { mbedtls_ctr_drbg_free(&drbg_); }
int VaultCrypto::entropy(void* context, unsigned char* output, std::size_t size) {
    auto& self = *static_cast<VaultCrypto*>(context);
    if (!self.early_seeding_) return MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;
    esp_fill_random(output, size);
    return 0;
}
bool VaultCrypto::begin_before_radios() {
    if (ready_) return true;
    static constexpr unsigned char personalization[] = "twatch-credential-vault-v1";
    bootloader_random_enable();
    early_seeding_ = true;
    const auto result = mbedtls_ctr_drbg_seed(&drbg_, entropy, this, personalization,
                                             sizeof(personalization) - 1);
    early_seeding_ = false;
    bootloader_random_disable();
    if (result != 0) return false;
    // No unsafe later hardware reseed. Exhaustion fails closed until reboot.
    mbedtls_ctr_drbg_set_reseed_interval(&drbg_, 2048);
    ready_ = true;
    requests_ = 0;
    return true;
}
bool VaultCrypto::random(std::uint8_t* output, std::size_t size) {
    if (!ready_ || !output || size > 64 || requests_ >= 1024) return false;
    ++requests_;
    return mbedtls_ctr_drbg_random(&drbg_, output, size) == 0;
}
bool VaultCrypto::derive(std::string_view passphrase, const std::uint8_t* salt,
                        std::size_t salt_size, std::uint32_t iterations,
                        provisioning::Key& key) {
    return mbedtls_pkcs5_pbkdf2_hmac_ext(MBEDTLS_MD_SHA256,
        reinterpret_cast<const unsigned char*>(passphrase.data()), passphrase.size(),
        salt, salt_size, iterations, key.size(), key.data()) == 0;
}
bool VaultCrypto::encrypt(const provisioning::Key& key, const std::uint8_t* nonce,
                         const std::uint8_t* aad, std::size_t aad_size,
                         const std::uint8_t* plain, std::uint8_t* cipher, std::uint8_t* tag) {
    mbedtls_gcm_context context;
    mbedtls_gcm_init(&context);
    int result = mbedtls_gcm_setkey(&context, MBEDTLS_CIPHER_ID_AES, key.data(), 256);
    if (!result) result = mbedtls_gcm_crypt_and_tag(&context, MBEDTLS_GCM_ENCRYPT,
        provisioning::plaintext_size, nonce, 12, aad, aad_size, plain, cipher,
        provisioning::tag_size, tag);
    mbedtls_gcm_free(&context);
    return result == 0;
}
bool VaultCrypto::decrypt(const provisioning::Key& key, const std::uint8_t* nonce,
                         const std::uint8_t* aad, std::size_t aad_size,
                         const std::uint8_t* cipher, const std::uint8_t* tag,
                         std::uint8_t* plain) {
    mbedtls_gcm_context context;
    mbedtls_gcm_init(&context);
    int result = mbedtls_gcm_setkey(&context, MBEDTLS_CIPHER_ID_AES, key.data(), 256);
    if (!result) result = mbedtls_gcm_auth_decrypt(&context, provisioning::plaintext_size,
        nonce, 12, aad, aad_size, tag, provisioning::tag_size, cipher, plain);
    mbedtls_gcm_free(&context);
    return result == 0;
}
}
