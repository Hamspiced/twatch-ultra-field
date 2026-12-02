// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace field::power {
enum class Register : unsigned {
    Status1,Status2,Modules,Adc,Detection,GaugeControl,Percent,
    BatteryHigh,BatteryLow,VbusHigh,VbusLow,Precharge,FastCharge,Termination,ChargeVoltage,
    Thermal,Timer,TsControl,ColdThreshold,HotThreshold,TsHigh,TsLow,DieHigh,DieLow,Count
};
struct Snapshot {
    std::array<std::uint8_t,static_cast<unsigned>(Register::Count)> bytes{};
    std::uint32_t valid_mask=0;
    std::uint64_t captured_ms=0;
    std::optional<std::uint8_t> get(Register reg)const;
};
struct Reader {
    void* context=nullptr;
    bool(*read)(void*,std::uint8_t,std::uint8_t*,std::size_t)=nullptr;
};
// Exactly fifteen bounded register-read transactions, no configuration writes,
// gauge reset, calibration, charger operation or power-policy decisions.
Snapshot sample(Reader,std::uint64_t now_ms);
struct Decoded {
    std::optional<bool> usb_good,battery_detection,gauge_enabled,general_adc_enabled;
    std::optional<bool> battery_adc_enabled,vbus_adc_enabled;
    std::optional<bool> battery_present,charge_enabled;
    std::optional<std::uint8_t> raw_percent,charge_phase;
    std::optional<std::uint16_t> raw_battery_mv,raw_vbus_mv,battery_mv,vbus_mv;
    std::optional<std::uint16_t> precharge_ma,fast_charge_ma,termination_ma,charge_voltage_mv;
    std::optional<std::uint16_t> ts_adc,die_adc;
    std::optional<std::uint8_t> current_direction;
    bool charging=false;
    bool percent_prerequisites=false;
};
Decoded decode(const Snapshot&);
struct Labels {
    std::array<char,32> battery{};
    std::array<char,96> power{};
};
Labels labels(const Decoded&);
}
