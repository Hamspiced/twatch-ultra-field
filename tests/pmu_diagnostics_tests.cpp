// SPDX-License-Identifier: GPL-3.0-only
#include "pmu_diagnostics.hpp"
#include "watch_control/battery.hpp"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace field::power;
struct Bus {
    std::array<std::uint8_t,256> bytes{};
    std::vector<unsigned> addresses,counts;
    int fail=-1;
    static bool read(void* c,std::uint8_t address,std::uint8_t* out,std::size_t count){
        auto& bus=*static_cast<Bus*>(c);bus.addresses.push_back(address);bus.counts.push_back(unsigned(count));
        CHECK(count>0&&count<=4);
        for(unsigned i=0;i<count;++i)out[i]=bus.bytes[address+i];
        return address!=bus.fail;
    }
    Reader reader(){return {this,read};}
    Bus(){
        bytes[0]=0x28;bytes[1]=5;bytes[0x18]=8;bytes[0x30]=0x25;bytes[0x68]=1;
        bytes[0xa2]=0x10;bytes[0xa4]=0;
        bytes[0x34]=0x10;bytes[0x35]=0x04; // 4100mV fixture.
        bytes[0x38]=0x13;bytes[0x39]=0x88; // 5000mV fixture.
        bytes[0x61]=4;bytes[0x62]=8;bytes[0x63]=0x11;bytes[0x64]=3;
        bytes[0x65]=0;bytes[0x67]=0x54;bytes[0x50]=6;bytes[0x54]=0x29;bytes[0x55]=0x58;
        bytes[0x36]=3;bytes[0x37]=0xe8;bytes[0x3c]=0x1c;bytes[0x3d]=0x6a;
    }
};
int main(){
    Bus bus;const auto before=bus.bytes;
    auto snapshot=sample(bus.reader(),1234);auto d=decode(snapshot);
    const auto all=(1u<<static_cast<unsigned>(Register::Count))-1;
    CHECK(snapshot.captured_ms==1234&&snapshot.valid_mask==all&&bus.bytes==before);
    CHECK(bus.addresses==std::vector<unsigned>({0,0x18,0x30,0x68,0xa2,0xa4,0x34,0x38,0x61,0x65,0x67,0x50,0x54,0x36,0x3c}));
    CHECK(bus.counts==std::vector<unsigned>({2,1,1,1,1,1,2,2,4,1,1,1,2,2,2}));
    CHECK(d.battery_mv&&*d.battery_mv==4100&&d.vbus_mv&&*d.vbus_mv==5000);
    CHECK(d.raw_percent&&*d.raw_percent==0&&d.percent_prerequisites);
    auto text=labels(d);
    CHECK(std::strstr(text.battery.data(),"Raw SOC 0%"));
    CHECK(std::strstr(text.power.data(),"VBAT 4.100 V"));
    CHECK(std::strstr(text.power.data(),"USB power present"));
    CHECK(std::strstr(text.power.data(),"Charging disabled"));
    watch::BatteryGuard guard;guard.observe(0);CHECK(guard.critical());
    (void)decode(snapshot);CHECK(guard.critical()); // Diagnostics do not feed or override admission.
    CHECK(d.precharge_ma==100&&d.fast_charge_ma==200&&d.termination_ma==25&&d.charge_voltage_mv==4200);
    for(unsigned address:std::array<unsigned,15>{0,0x18,0x30,0x68,0xa2,0xa4,0x34,0x38,0x61,0x65,0x67,0x50,0x54,0x36,0x3c}){
        Bus failed;failed.fail=static_cast<int>(address);
        auto partial=sample(failed.reader(),2000);CHECK(failed.addresses.size()==15&&partial.valid_mask!=all);
        auto value=decode(partial);
        if(address==0||address==0x30||address==0x68||address==0x34)CHECK(!value.battery_mv);
        if(address==0||address==0x30||address==0x38)CHECK(!value.vbus_mv);
        if(address==0xa4)CHECK(!value.raw_percent);
        if(address==0x18)CHECK(!value.charge_enabled&&!value.gauge_enabled&&!value.percent_prerequisites);
        if(address==0xa2)CHECK(!partial.get(Register::GaugeControl));
        if(address==0x61)CHECK(!value.precharge_ma&&!value.fast_charge_ma&&!value.termination_ma&&!value.charge_voltage_mv);
        if(address==0x36)CHECK(!value.ts_adc);
        if(address==0x3c)CHECK(!value.die_adc);
    }
    bus.bytes[0x30]=5;d=decode(sample(bus.reader(),0));
    CHECK(d.battery_mv&&*d.battery_mv==4100&&d.vbus_mv&&*d.vbus_mv==5000);
    CHECK(d.general_adc_enabled&&!*d.general_adc_enabled);
    bus.bytes[0x30]=0x20;d=decode(sample(bus.reader(),0));
    CHECK(d.raw_battery_mv&&*d.raw_battery_mv==4100&&!d.battery_mv&&!d.vbus_mv);
    CHECK(std::strstr(labels(d).power.data(),"VBAT unavailable"));
    bus=Bus{};bus.bytes[0x30]=0x1f;bus.bytes[0x34]=0x0b;bus.bytes[0x35]=0xdf;
    d=decode(sample(bus.reader(),0));
    CHECK(d.battery_mv&&*d.battery_mv==3039&&d.vbus_mv&&*d.vbus_mv==5000);
    CHECK(std::strstr(labels(d).power.data(),"VBAT 3.039 V"));
    bus=Bus{};bus.bytes[0x68]=0;d=decode(sample(bus.reader(),0));
    CHECK(!d.battery_present&&!d.battery_mv&&!d.percent_prerequisites);
    bus=Bus{};bus.bytes[0]=0x20;d=decode(sample(bus.reader(),0));
    CHECK(d.battery_present&&!*d.battery_present&&!d.battery_mv);
    bus=Bus{};bus.bytes[0x18]=0;d=decode(sample(bus.reader(),0));
    CHECK(!d.percent_prerequisites&&std::strstr(labels(d).battery.data(),"gauge off"));
    bus=Bus{};bus.bytes[0xa4]=255;d=decode(sample(bus.reader(),0));CHECK(!d.raw_percent);
    bus=Bus{};bus.bytes[0x18]=10;
    for(unsigned phase=0;phase<8;++phase){
        bus.bytes[1]=static_cast<std::uint8_t>(phase|0x20);d=decode(sample(bus.reader(),0));text=labels(d);
        if(phase<=3)CHECK(std::strstr(text.power.data(),"Charging (PMU status)"));
        else if(phase==4)CHECK(std::strstr(text.power.data(),"Charge complete"));
        else if(phase==5)CHECK(std::strstr(text.power.data(),"Charging enabled; waiting"));
        else CHECK(std::strstr(text.power.data(),"Charge state unknown"));
        bus.bytes[0x18]=8;CHECK(std::strstr(labels(decode(sample(bus.reader(),0))).power.data(),"Charging disabled"));
        bus.bytes[0x18]=10;
    }
    bus.bytes[0]=8;bus.bytes[1]=2;d=decode(sample(bus.reader(),0));
    CHECK(!d.vbus_mv&&std::strstr(labels(d).power.data(),"Charge state unknown"));
    CHECK(!d.charging);
    Snapshot empty=sample({},9);CHECK(!empty.valid_mask&&!decode(empty).raw_percent&&!decode(empty).battery_mv);
    CHECK(!empty.get(Register::Count));
    CHECK(std::strstr(labels(decode(empty)).power.data(),"USB state unknown"));
    std::cout<<"Read-only PMU transactions, partial failures, ADC/gauge validity, charge limits and honest observed-charging labels passed\n";
}
