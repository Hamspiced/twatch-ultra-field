// SPDX-License-Identifier: GPL-3.0-only
#include "field_ui/settings_store.hpp"
#include <algorithm>

namespace field_ui {
namespace {
std::uint32_t checksum(const SettingsBytes& bytes){
    std::uint32_t crc=~0u;
    for(unsigned i=0;i<20;++i){
        crc^=bytes[i];
        for(unsigned b=0;b<8;++b)crc=(crc>>1)^(0xedb88320u&(0u-(crc&1)));
    }
    return ~crc;
}
std::uint64_t get(const SettingsBytes& b,unsigned at,unsigned count){
    std::uint64_t value=0;
    for(unsigned i=0;i<count;++i)value|=std::uint64_t(b[at+i])<<(i*8);
    return value;
}
void put(SettingsBytes& b,unsigned at,unsigned count,std::uint64_t value){
    for(unsigned i=0;i<count;++i)b[at+i]=static_cast<std::uint8_t>(value>>(i*8));
}
}
bool encode_settings(const PublicSettings& value,std::uint64_t sequence,SettingsBytes& out){
    if(!valid(value)||!sequence)return false;
    out.fill(0);out[0]='F';out[1]='P';out[2]='S';out[3]=1;
    out[4]=static_cast<std::uint8_t>(value.theme);out[5]=value.text_percent;
    out[6]=static_cast<std::uint8_t>((value.metric?1:0)|(value.reduced_motion?2:0));
    put(out,8,8,sequence);put(out,20,4,checksum(out));return true;
}
bool decode_settings(const SettingsBytes& bytes,PublicSettings& value,std::uint64_t& sequence){
    if(bytes[0]!='F'||bytes[1]!='P'||bytes[2]!='S'||bytes[3]!=1||bytes[6]>3||bytes[7]||
       get(bytes,16,4)||get(bytes,20,4)!=checksum(bytes)||!get(bytes,8,8))return false;
    PublicSettings candidate;
    candidate.theme=static_cast<Theme>(bytes[4]);candidate.text_percent=bytes[5];
    candidate.metric=(bytes[6]&1)!=0;candidate.reduced_motion=(bytes[6]&2)!=0;
    if(!valid(candidate))return false;
    value=candidate;sequence=get(bytes,8,8);return true;
}
bool SettingsStore::load(PublicSettings& value,bool& durable){
    loaded_=false;durable=false;std::uint64_t best=0;bool exists=false;
    PublicSettings chosen;
    for(unsigned slot=0;slot<2;++slot){
        SettingsBytes bytes;const auto result=io_.read(slot,bytes);
        if(result==SettingsRead::Error)return false;
        if(result==SettingsRead::Missing)continue;
        exists=true;PublicSettings candidate;std::uint64_t sequence=0;
        if(result==SettingsRead::Corrupt)continue;
        if(decode_settings(bytes,candidate,sequence)&&sequence>best){
            best=sequence;chosen=candidate;
        }
    }
    if(exists&&!best)return false;
    value=chosen;sequence_=best;durable=best!=0;loaded_=true;return true;
}
bool SettingsStore::save(const PublicSettings& value){
    if(!loaded_||sequence_==UINT64_MAX)return false;
    SettingsBytes bytes,readback;const auto sequence=sequence_+1;
    if(!encode_settings(value,sequence,bytes)||!io_.write(static_cast<unsigned>(sequence&1),bytes)||
       io_.read(static_cast<unsigned>(sequence&1),readback)!=SettingsRead::Ok||readback!=bytes)return false;
    sequence_=sequence;return true;
}
}
