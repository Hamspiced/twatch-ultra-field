// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstdint>
namespace field_ui {
enum class Theme : std::uint8_t { Teal, Amber, SonarBlue, Crimson, Toxic, Plasma, Wigle, Wighoul, Bbs, Pro, Slate, Clarity };
struct PublicSettings {
    Theme theme=Theme::Teal;
    std::uint8_t text_percent=100;
    bool metric=true, reduced_motion=false;
};
inline bool valid(const PublicSettings& value){
    return static_cast<unsigned>(value.theme)<12&&
        (value.text_percent==100||value.text_percent==125||value.text_percent==150);
}
inline bool operator==(const PublicSettings& a,const PublicSettings& b){
    return a.theme==b.theme&&a.text_percent==b.text_percent&&a.metric==b.metric&&a.reduced_motion==b.reduced_motion;
}
inline bool operator!=(const PublicSettings& a,const PublicSettings& b){return !(a==b);}
inline constexpr std::array<const char*,12> theme_names{
    "Teal","Amber","Sonar Blue","Crimson","Toxic","Plasma",
    "WiGLE","WiGhoul","BBS","Pro","Slate","Clarity"};
inline constexpr std::array<std::uint32_t,12> theme_accents{
    0x37eccb,0xe0a53c,0x2e9dff,0xff3b57,0x5cf55c,0xb266ff,
    0xffffff,0xff9900,0x00e5e5,0x8aa0ff,0x93a0a0,0xffffff};
}
