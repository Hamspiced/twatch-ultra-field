// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "provisioning/vault.hpp"
#include <mbedtls/ctr_drbg.h>

namespace field::arduino {
class VaultCrypto final : public provisioning::Crypto {
public:
    VaultCrypto();
    ~VaultCrypto() override;
    // Setup task only, before ANY RF, SAR ADC or I2S initialization. Later random
    // requests use a private seeded DRBG and never touch shared entropy hardware.
    bool begin_before_radios();
    bool random(std::uint8_t*, std::size_t) override;
    bool derive(std::string_view, const std::uint8_t*, std::size_t,
                std::uint32_t, provisioning::Key&) override;
    bool encrypt(const provisioning::Key&, const std::uint8_t*, const std::uint8_t*,
                 std::size_t, const std::uint8_t*, std::uint8_t*, std::uint8_t*) override;
    bool decrypt(const provisioning::Key&, const std::uint8_t*, const std::uint8_t*,
                 std::size_t, const std::uint8_t*, const std::uint8_t*, std::uint8_t*) override;
private:
    static int entropy(void*, unsigned char*, std::size_t);
    mbedtls_ctr_drbg_context drbg_;
    bool early_seeding_ = false, ready_ = false;
    unsigned requests_ = 0;
};
}
