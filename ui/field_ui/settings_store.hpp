// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "field_ui/settings.hpp"
#include <cstddef>

namespace field_ui {
using SettingsBytes=std::array<std::uint8_t,24>;
enum class SettingsRead {Missing,Ok,Corrupt,Error};
class SettingsIo {
public:
    virtual ~SettingsIo()=default;
    virtual SettingsRead read(unsigned slot,SettingsBytes&)=0;
    virtual bool write(unsigned slot,const SettingsBytes&)=0;
};
bool encode_settings(const PublicSettings&,std::uint64_t sequence,SettingsBytes&);
bool decode_settings(const SettingsBytes&,PublicSettings&,std::uint64_t& sequence);
class SettingsStore {
public:
    explicit SettingsStore(SettingsIo& io):io_(io){}
    bool load(PublicSettings&,bool& durable);
    bool save(const PublicSettings&);
    std::uint64_t sequence()const{return sequence_;}
private:
    SettingsIo& io_;
    std::uint64_t sequence_=0;
    bool loaded_=false;
};
}
