// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "provisioning/vault.hpp"
class OpenSslCrypto : public provisioning::Crypto {
public:
    bool random(std::uint8_t*, std::size_t) override;
    bool derive(std::string_view, const std::uint8_t*, std::size_t,
                std::uint32_t, provisioning::Key&) override;
    bool encrypt(const provisioning::Key&, const std::uint8_t*, const std::uint8_t*,
                 std::size_t, const std::uint8_t*, std::uint8_t*, std::uint8_t*) override;
    bool decrypt(const provisioning::Key&, const std::uint8_t*, const std::uint8_t*,
                 std::size_t, const std::uint8_t*, const std::uint8_t*, std::uint8_t*) override;
};
