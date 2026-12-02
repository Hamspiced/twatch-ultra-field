// SPDX-License-Identifier: GPL-3.0-only
#include "charging.hpp"
#include <array>
#include <cstdlib>
#include <iostream>
#include <vector>
#define CHECK(x)do{if(!(x)){std::cerr<<__LINE__<<": "#x"\n";std::exit(1);}}while(false)
using namespace field::power;
struct Bus{
    std::array<std::uint8_t,256> bytes{};
    struct Write{unsigned address,value;};
    std::vector<Write> writes;
    int operations=0,fail_at=-1,ignore=-1;
    bool ignore_enable=false;
    static int read(void* c,std::uint8_t reg){
        auto& b=*static_cast<Bus*>(c);if(++b.operations==b.fail_at)return -1;
        return b.bytes[reg];
    }
    static bool write(void* c,std::uint8_t reg,std::uint8_t value){
        auto& b=*static_cast<Bus*>(c);b.writes.push_back({reg,value});
        if(++b.operations==b.fail_at)return false;
        if(reg!=b.ignore&&!(b.ignore_enable&&reg==0x18&&(value&2)))b.bytes[reg]=value;
        return true;
    }
    ChargerIo io(){return {this,read,write};}
    Bus(){
        bytes.fill(0xc0);bytes[0x18]=0x89;bytes[0x30]=0x1f;
        bytes[0x54]=0x29;bytes[0x55]=0x58;
    }
};
int main(){
    Bus good;const auto before=good.bytes;auto result=configure_cell_charger(good.io());
    CHECK(result.code==ChargerCode::Ready&&!result.disabled_verified);
    CHECK(good.writes.front().address==0x18&&!(good.writes.front().value&2));
    CHECK(good.writes.back().address==0x18&&(good.writes.back().value&2));
    for(std::size_t i=0;i+1<good.writes.size();++i)
        CHECK(good.writes[i].address!=0x18||!(good.writes[i].value&2));
    CHECK(good.bytes[0x18]==(before[0x18]|2)&&!(good.bytes[0x18]&4));
    CHECK((good.bytes[0x61]&15)==4&&(good.bytes[0x62]&31)==8);
    CHECK((good.bytes[0x63]&31)==0x11&&(good.bytes[0x64]&7)==3);
    CHECK((good.bytes[0x65]&3)==0&&(good.bytes[0x67]&0xf7)==0x54&&(good.bytes[0x50]&31)==6);
    for(unsigned reg=0;reg<256;++reg){
        bool written=false;for(const auto& w:good.writes)written|=w.address==reg;
        if(!written)CHECK(good.bytes[reg]==before[reg]);
    }
    for(int at=1;at<=good.operations;++at){
        Bus failed;failed.fail_at=at;auto r=configure_cell_charger(failed.io());
        CHECK(r.code!=ChargerCode::Ready&&r.disabled_verified&&!(failed.bytes[0x18]&2));
    }
    Bus mismatch;mismatch.ignore=0x61;result=configure_cell_charger(mismatch.io());
    CHECK(result.code==ChargerCode::ReadbackFailure&&result.disabled_verified);
    Bus ignored;ignored.ignore_enable=true;result=configure_cell_charger(ignored.io());
    CHECK(result.code==ChargerCode::ReadbackFailure&&result.disabled_verified);
    for(unsigned reg:{0x30,0x54,0x55}){
        Bus unsafe;unsafe.bytes[reg]=0;result=configure_cell_charger(unsafe.io());
        CHECK(result.code==ChargerCode::ProtectionMismatch&&result.disabled_verified);
        for(const auto& w:unsafe.writes)CHECK(w.address!=0x18||!(w.value&2));
    }
    CHECK(configure_cell_charger({}).code!=ChargerCode::Ready);
    std::cout<<"Verified cell charging order/limits, unrelated-bit preservation, every-operation fault rollback and NTC protection passed\n";
}
