// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "provisioning/vault.hpp"
#include "fake_rtos.hpp"
namespace fake {
inline std::atomic<bool> kdf_block{false}, kdf_started{false}, kdf_release{false};
}
namespace field::arduino {
class VaultCrypto final : public provisioning::Crypto {
public:
    bool random(std::uint8_t* p, std::size_t n) override {
        std::memset(p, 0x11, n); return fake::kdf_block.load();
    }
    bool derive(std::string_view, const std::uint8_t*, std::size_t, std::uint32_t, provisioning::Key&) override {
        fake::kdf_started.store(true);
        while (!fake::kdf_release.load()) std::this_thread::yield();
        return false;
    }
    bool encrypt(const provisioning::Key&, const std::uint8_t*, const std::uint8_t*, std::size_t,
                 const std::uint8_t*, std::uint8_t*, std::uint8_t*) override { return false; }
    bool decrypt(const provisioning::Key&, const std::uint8_t*, const std::uint8_t*, std::size_t,
                 const std::uint8_t*, const std::uint8_t*, std::uint8_t*) override { return false; }
};
}
