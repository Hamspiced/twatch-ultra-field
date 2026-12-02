// SPDX-License-Identifier: GPL-3.0-only
#include "pmu_diagnostics.hpp"
#include <cstdio>

namespace field::power {
std::optional<std::uint8_t> Snapshot::get(Register reg)const{
    const auto index=static_cast<unsigned>(reg);
    return index<bytes.size()&&(valid_mask&(1u<<index))
        ?std::optional<std::uint8_t>(bytes[index]):std::nullopt;
}
Snapshot sample(Reader reader,std::uint64_t now){
    Snapshot out;out.captured_ms=now;
    if(!reader.read)return out;
    struct Read {std::uint8_t address,count;Register first;};
    constexpr Read reads[]{
        {0x00,2,Register::Status1},{0x18,1,Register::Modules},
        {0x30,1,Register::Adc},{0x68,1,Register::Detection},
        {0xa2,1,Register::GaugeControl},{0xa4,1,Register::Percent},
        {0x34,2,Register::BatteryHigh},{0x38,2,Register::VbusHigh},
        {0x61,4,Register::Precharge},{0x65,1,Register::Thermal},{0x67,1,Register::Timer},
        {0x50,1,Register::TsControl},{0x54,2,Register::ColdThreshold},
        {0x36,2,Register::TsHigh},{0x3c,2,Register::DieHigh}
    };
    for(const auto& request:reads){
        std::array<std::uint8_t,4> bytes{};
        if(!reader.read(reader.context,request.address,bytes.data(),request.count))continue;
        for(unsigned i=0;i<request.count;++i){
            const auto index=static_cast<unsigned>(request.first)+i;
            out.bytes[index]=bytes[i];out.valid_mask|=1u<<index;
        }
    }
    return out;
}
namespace {
std::optional<bool> bit(std::optional<std::uint8_t> value,unsigned mask){
    return value?std::optional<bool>((*value&mask)!=0):std::nullopt;
}
std::optional<std::uint16_t> voltage(const Snapshot& s,Register high,Register low,unsigned mask){
    const auto h=s.get(high),l=s.get(low);
    if(!h||!l)return {};
    return static_cast<std::uint16_t>(((*h&mask)<<8)|*l);
}
bool yes(std::optional<bool> value){return value&&*value;}
}
Decoded decode(const Snapshot& s){
    Decoded out;
    out.usb_good=bit(s.get(Register::Status1),0x20);
    out.battery_detection=bit(s.get(Register::Detection),1);
    out.gauge_enabled=bit(s.get(Register::Modules),8);
    out.charge_enabled=bit(s.get(Register::Modules),2);
    // Datasheet REG30: bit5 is its own general-purpose channel, not a master enable.
    out.general_adc_enabled=bit(s.get(Register::Adc),0x20);
    out.battery_adc_enabled=bit(s.get(Register::Adc),1);
    out.vbus_adc_enabled=bit(s.get(Register::Adc),4);
    if(yes(out.battery_detection))out.battery_present=bit(s.get(Register::Status1),8);
    const auto percent=s.get(Register::Percent);
    if(percent&&*percent<=100)out.raw_percent=percent;
    if(const auto status=s.get(Register::Status2)){
        out.charge_phase=*status&7;out.current_direction=(*status>>5)&3;
    }
    out.raw_battery_mv=voltage(s,Register::BatteryHigh,Register::BatteryLow,0x3f);
    out.raw_vbus_mv=voltage(s,Register::VbusHigh,Register::VbusLow,0x3f);
    if(yes(out.battery_adc_enabled)&&yes(out.battery_present)&&
       out.raw_battery_mv&&*out.raw_battery_mv>0&&*out.raw_battery_mv<=5500)
        out.battery_mv=out.raw_battery_mv;
    if(yes(out.vbus_adc_enabled)&&yes(out.usb_good)&&
       out.raw_vbus_mv&&*out.raw_vbus_mv>0&&*out.raw_vbus_mv<=6500)
        out.vbus_mv=out.raw_vbus_mv;
    // Prerequisites are not evidence of battery-model calibration or SOC accuracy.
    out.percent_prerequisites=yes(out.gauge_enabled)&&yes(out.battery_present)&&out.raw_percent.has_value();
    if(const auto pre=s.get(Register::Precharge);pre&&(*pre&15)<=8)out.precharge_ma=(*pre&15)*25;
    if(const auto fast=s.get(Register::FastCharge);fast&&(*fast&31)<=16){
        const unsigned code=*fast&31;out.fast_charge_ma=code<=8?code*25:200+(code-8)*100;
    }
    if(const auto term=s.get(Register::Termination);term&&(*term&15)<=8)out.termination_ma=(*term&15)*25;
    if(const auto cv=s.get(Register::ChargeVoltage)){
        constexpr std::uint16_t volts[]{5000,4000,4100,4200,4350,4400};
        const unsigned code=*cv&7;if(code<6)out.charge_voltage_mv=volts[code];
    }
    out.ts_adc=voltage(s,Register::TsHigh,Register::TsLow,0x3f);
    out.die_adc=voltage(s,Register::DieHigh,Register::DieLow,0x3f);
    out.charging=yes(out.charge_enabled)&&yes(out.usb_good)&&yes(out.battery_present)&&
        out.charge_phase&&*out.charge_phase<=3&&out.current_direction&&*out.current_direction==1;
    return out;
}
Labels labels(const Decoded& d){
    Labels out;
    if(d.raw_percent)
        std::snprintf(out.battery.data(),out.battery.size(),"Raw SOC %u%% / gauge %s",*d.raw_percent,
            d.gauge_enabled?(*d.gauge_enabled?"on":"off"):"?");
    else std::snprintf(out.battery.data(),out.battery.size(),"SOC unknown / gauge %s",
        d.gauge_enabled?(*d.gauge_enabled?"on":"off"):"?");
    char battery[36]="VBAT unavailable";
    if(d.battery_mv)std::snprintf(battery,sizeof(battery),"VBAT %u.%03u V",
        *d.battery_mv/1000,*d.battery_mv%1000);
    const char* usb=d.usb_good?(*d.usb_good?"USB power present":"USB power not detected"):"USB state unknown";
    const char* charge="Charge state unknown";
    if(d.charge_enabled&&!*d.charge_enabled)charge="Charging disabled";
    else if(yes(d.charge_enabled)&&d.charge_phase){
        if(*d.charge_phase==4)charge="Charge complete (PMU)";
        else if(d.charging)charge="Charging (PMU status)";
        else if(*d.charge_phase==5)charge="Charging enabled; waiting";
    }
    std::snprintf(out.power.data(),out.power.size(),"%s / %s\n%s",battery,usb,charge);
    return out;
}
}
