// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/settings_store.hpp"
#include <cstdlib>
#include <iostream>
#include <optional>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace field_ui;
struct Disk final:SettingsIo{
    std::array<std::optional<SettingsBytes>,2> slots;
    bool read_error=false,write_error=false,torn=false,corrupt_readback=false;
    unsigned writes=0;
    SettingsRead read(unsigned slot,SettingsBytes& bytes)override{
        if(read_error)return SettingsRead::Error;
        if(!slots[slot])return SettingsRead::Missing;
        bytes=*slots[slot];if(corrupt_readback)bytes[0]^=1;return SettingsRead::Ok;
    }
    bool write(unsigned slot,const SettingsBytes& bytes)override{
        ++writes;if(write_error)return false;
        slots[slot]=bytes;
        if(torn){(*slots[slot])[10]^=1;return false;}
        return true;
    }
};
int main(){
    Disk disk;SettingsStore store(disk);PublicSettings value;bool durable=true;
    CHECK(!store.save(value)&&disk.writes==0);
    CHECK(store.load(value,durable)&&!durable&&store.sequence()==0);
    for(unsigned theme=0;theme<theme_names.size();++theme)for(unsigned size:{100,125,150}){
        value.theme=static_cast<Theme>(theme);value.text_percent=static_cast<std::uint8_t>(size);
        value.metric=(theme&1)!=0;value.reduced_motion=(theme&2)!=0;
        CHECK(store.save(value));
        SettingsStore reboot(disk);PublicSettings restored;
        CHECK(reboot.load(restored,durable)&&durable&&restored==value);
        CHECK(reboot.sequence()==store.sequence());
    }
    const auto before=value;const auto sequence=store.sequence();
    value.text_percent=125;disk.torn=true;CHECK(!store.save(value));disk.torn=false;
    SettingsStore recovered(disk);PublicSettings restored;
    CHECK(recovered.load(restored,durable)&&durable&&restored==before&&recovered.sequence()==sequence);
    disk.write_error=true;CHECK(!recovered.save(value));disk.write_error=false;
    disk.corrupt_readback=true;CHECK(!recovered.save(value));disk.corrupt_readback=false;
    CHECK(recovered.sequence()==sequence);
    CHECK(recovered.save(value));
    disk.read_error=true;SettingsStore unavailable(disk);
    CHECK(!unavailable.load(restored,durable)&&!unavailable.save(value));disk.read_error=false;
    PublicSettings invalid=value;invalid.text_percent=101;
    const auto writes=disk.writes;CHECK(!recovered.save(invalid)&&disk.writes==writes);
    SettingsBytes bytes;CHECK(encode_settings(value,UINT64_MAX,bytes));
    for(unsigned i=0;i<bytes.size();++i){
        auto changed=bytes;changed[i]^=1;PublicSettings unchanged=before;std::uint64_t old=7;
        CHECK(!decode_settings(changed,unchanged,old)&&unchanged==before&&old==7);
    }
    disk.slots[0]=bytes;disk.slots[1].reset();SettingsStore exhausted(disk);
    CHECK(exhausted.load(restored,durable)&&!exhausted.save(value));
    disk.slots[0]->fill(0);SettingsStore corrupt(disk);
    CHECK(!corrupt.load(restored,durable)&&!corrupt.save(value));
    std::cout<<"Public settings CRC, all themes/sizes, reboot, torn-slot recovery, failure/readback and exhaustion passed\n";
}
