// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>

namespace field::power {
struct ChargerIo {
    void* context=nullptr;
    int(*read)(void*,std::uint8_t)=nullptr;
    bool(*write)(void*,std::uint8_t,std::uint8_t)=nullptr;
};
enum class ChargerCode : std::uint8_t {Ready,IoFailure,ReadbackFailure,ProtectionMismatch};
struct ChargerResult {ChargerCode code=ChargerCode::IoFailure;bool disabled_verified=false;};
// Caller holds the board PMU mutex. Cell charger is enabled only after all
// settings/protections are read back; backup charger and unrelated bits stay off/unchanged.
ChargerResult configure_cell_charger(ChargerIo);
}
