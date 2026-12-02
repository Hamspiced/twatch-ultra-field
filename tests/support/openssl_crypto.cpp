// SPDX-License-Identifier: GPL-3.0-only
#include "openssl_crypto.hpp"
#include <openssl/evp.h>
#include <openssl/rand.h>

bool OpenSslCrypto::random(std::uint8_t* out, std::size_t size) {
    return size <= 64 && RAND_bytes(out, static_cast<int>(size)) == 1;
}
bool OpenSslCrypto::derive(std::string_view phrase, const std::uint8_t* salt,
                          std::size_t size, std::uint32_t iterations, provisioning::Key& key) {
    return phrase.size() <= 128 && size == 16 && iterations == provisioning::kdf_iterations &&
        PKCS5_PBKDF2_HMAC(phrase.data(), phrase.size(), salt, size, iterations,
                         EVP_sha256(), key.size(), key.data()) == 1;
}
bool OpenSslCrypto::encrypt(const provisioning::Key& key, const std::uint8_t* nonce,
                           const std::uint8_t* aad, std::size_t aad_size,
                           const std::uint8_t* plain, std::uint8_t* cipher, std::uint8_t* tag) {
    auto* c = EVP_CIPHER_CTX_new();
    if (!c) return false;
    int count = 0, tail = 0;
    const bool ok = EVP_EncryptInit_ex(c, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
        EVP_EncryptInit_ex(c, nullptr, nullptr, key.data(), nonce) == 1 &&
        EVP_EncryptUpdate(c, nullptr, &count, aad, aad_size) == 1 &&
        EVP_EncryptUpdate(c, cipher, &count, plain, provisioning::plaintext_size) == 1 &&
        count == provisioning::plaintext_size &&
        EVP_EncryptFinal_ex(c, cipher + count, &tail) == 1 && tail == 0 &&
        EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, provisioning::tag_size, tag) == 1;
    EVP_CIPHER_CTX_free(c);
    return ok;
}
bool OpenSslCrypto::decrypt(const provisioning::Key& key, const std::uint8_t* nonce,
                           const std::uint8_t* aad, std::size_t aad_size,
                           const std::uint8_t* cipher, const std::uint8_t* tag,
                           std::uint8_t* plain) {
    auto* c = EVP_CIPHER_CTX_new();
    if (!c) return false;
    int count = 0, tail = 0;
    const bool ok = EVP_DecryptInit_ex(c, EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_IVLEN, 12, nullptr) == 1 &&
        EVP_DecryptInit_ex(c, nullptr, nullptr, key.data(), nonce) == 1 &&
        EVP_DecryptUpdate(c, nullptr, &count, aad, aad_size) == 1 &&
        EVP_DecryptUpdate(c, plain, &count, cipher, provisioning::plaintext_size) == 1 &&
        count == provisioning::plaintext_size &&
        EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, provisioning::tag_size,
                            const_cast<std::uint8_t*>(tag)) == 1 &&
        EVP_DecryptFinal_ex(c, plain + count, &tail) == 1 && tail == 0;
    EVP_CIPHER_CTX_free(c);
    return ok;
}
