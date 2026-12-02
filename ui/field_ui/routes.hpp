// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <array>
#include <cstdint>
#include <cstring>
#include <string_view>

namespace field_ui {
enum class Route : std::uint8_t {
    Dashboard, Radar, Observations, Detail, History, Statistics, Map,
    Privacy, ZoneEdit, Blacklist, Sessions, SessionDetail, Import, Recovery,
    Export, Delete, Providers, ProviderSearch, ProviderStats, Leaderboard,
    Gnss, Satellites, Sources, Analysis, Themes, ProviderDetail, Filters, Channels, MapLayers,
    Tools,LiveObservations,LiveDetail,Count
};
inline const char* title(Route route) {
    constexpr std::array<const char*,static_cast<unsigned>(Route::Count)> names{
        "Field dashboard","RSSI radar","Observations","Observation detail","Signal history",
        "Persistent statistics","Geographic SD map","Privacy rules","Edit exclusion zone","Blocked identifiers",
        "Stored sessions","Session detail","Import CSV","Interrupted run recovery","Export session",
        "Confirm deletion","Providers","Provider search","Provider statistics","Leaderboards",
        "GNSS status","Satellites","Sources and diagnostics","Analysis controls","Themes and display","Provider result detail","Observation filters","Observed AP channels","Geographic map layers",
        "Wardrive tools","Live observations","Live observation detail"};
    const auto i=static_cast<unsigned>(route);
    return i<names.size()?names[i]:"Field tools";
}
enum class Kind : std::uint8_t {
    Navigate, Back, Home, Refresh, Previous, Next, Select, EditText, EditChoice,
    Toggle, Start, Stop, Cancel, SaveZone, DeleteZone, Block, Unblock,
    ImportCsv, Recover, PrepareExport, ConfirmExport, PrepareDelete, ConfirmDelete,
    ServiceQuery, SourceSelect, SourceReconnect, AnalysisOption, SetTheme,
    MapPan, MapZoomIn, MapZoomOut, MapFollow, MapLayers, MapSelect, SelectKey, MapApplyLayers, RetryOwner,
    EnterRoute,SavePublicSettings,OpenServices,OpenSpectrum,BlockKey
};
enum class Field : std::uint8_t {
    Search, Type, Sort, Run, Key, Channel, MinimumRssi, Source, Layer,
    ZoneName, Latitude, Longitude, Radius, ZoneEnabled, BlockKey,
    ImportPath, ExportPrivate, Provider, ServiceOperation, Group, Cursor,
    Theme, Units, TextScale, ReducedMotion, SourceOption, AnalysisOption,
    Board, South, North, West, East, ImportRun, ImportClock, ImportOffset, LocatedOnly, RadarPage, ChannelPage, CategoryLayer,
    Background
};
struct Action {
    Kind kind=Kind::Navigate;
    Route route=Route::Dashboard;
    Field field=Field::Search;
    std::uint64_t generation=0, privacy_revision=0, id=0, token=0;
    std::uint64_t ui_scope=0,ui_command=0;
    std::int32_t value=0, dy=0;
    std::array<char,193> text{};
    void assign(std::string_view s) {
        auto n=s.size()<text.size()-1?s.size():text.size()-1;
        while(n && n<s.size() && (static_cast<unsigned char>(s[n])&0xc0)==0x80) --n;
        std::memset(text.data(),0,text.size());
        if(n)std::memcpy(text.data(),s.data(),n);
    }
};
struct Actions { bool(*enqueue)(void*,const Action&)=nullptr; void* context=nullptr; };
}
