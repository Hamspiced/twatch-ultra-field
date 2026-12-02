// SPDX-License-Identifier: GPL-3.0-only
#include "charging.hpp"

namespace field::power {
ChargerResult configure_cell_charger(ChargerIo io){
    if(!io.read||!io.write)return {};
    auto disabled=[&]{
        const int modules=io.read(io.context,0x18);
        return modules>=0&&io.write(io.context,0x18,static_cast<std::uint8_t>(modules&~2))&&
            io.read(io.context,0x18)==(modules&~2);
    };
    auto fail=[&](ChargerCode code){return ChargerResult{code,disabled()};};
    if(!disabled())return fail(ChargerCode::IoFailure);
    struct Setting {std::uint8_t address,mask,value;};
    constexpr Setting settings[]{
        {0x61,0x0f,4},    // 100mA precharge
        {0x62,0x1f,8},    // 200mA fast charge
        {0x63,0x1f,0x11}, // 25mA termination, enabled
        {0x64,0x07,3},    // 4.2V maximum
        {0x65,0x03,0},    // 60C die thermal regulation
        {0x67,0xf7,0x54}, // enabled 40min precharge / 8h charge timers, not slowed
        {0x68,0x01,1},    // battery detection
        {0x50,0x1f,6}     // NTC affects charger; 50uA when TS ADC is enabled
    };
    for(const auto& setting:settings){
        const int before=io.read(io.context,setting.address);
        if(before<0)return fail(ChargerCode::IoFailure);
        const auto wanted=static_cast<std::uint8_t>((before&~setting.mask)|setting.value);
        if(!io.write(io.context,setting.address,wanted))return fail(ChargerCode::IoFailure);
        const int after=io.read(io.context,setting.address);
        if(after<0)return fail(ChargerCode::IoFailure);
        if(after!=wanted)return fail(ChargerCode::ReadbackFailure);
    }
    const int adc=io.read(io.context,0x30),cold=io.read(io.context,0x54),hot=io.read(io.context,0x55);
    const int modules=io.read(io.context,0x18);
    if(adc<0||cold<0||hot<0||modules<0)return fail(ChargerCode::IoFailure);
    // Stock 10k NTC limits from the AXP2101 reference; never widen or bypass.
    if((adc&3)!=3||cold!=0x29||hot!=0x58||(modules&6)!=0)
        return fail(ChargerCode::ProtectionMismatch);
    const auto enabled=static_cast<std::uint8_t>(modules|2);
    if(!io.write(io.context,0x18,enabled))return fail(ChargerCode::IoFailure);
    const int after=io.read(io.context,0x18);
    if(after<0)return fail(ChargerCode::IoFailure);
    if(after!=enabled)return fail(ChargerCode::ReadbackFailure);
    return {ChargerCode::Ready,false};
}
}
