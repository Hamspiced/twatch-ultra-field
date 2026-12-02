// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive/csv.hpp"
#include <array>
#include <ctime>
#include <iomanip>
#include <locale>
#include <sstream>

namespace wardrive {
namespace {
std::string escape(std::string_view s) {
    if (s.find_first_of(",\"\r\n") == std::string_view::npos) return std::string(s);
    std::string out = "\"";
    for (char c : s) { if (c == '"') out += '"'; out += c; }
    return out + '"';
}
std::string timestamp(std::optional<std::int64_t> seconds) {
    if (!seconds) return {};
    const auto t = static_cast<std::time_t>(*seconds);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &t) != 0) return {};
#else
    if (!gmtime_r(&t, &utc)) return {};
#endif
    char out[32]{};
    std::strftime(out, sizeof(out), "%Y-%m-%d %H:%M:%S", &utc);
    return out;
}
template <typename T> std::string number(std::optional<T> n) {
    if (!n) return {};
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(10) << *n;
    return out.str();
}
}
ExportResult export_csv(const ObservationStore& store, const PrivacyPolicy& privacy,
                        const WriteChunk& write, ExportMode mode) {
    if (!write || !write(
        "WigleWifi-1.6,appRelease=0.1.0,model=T-Watch-Ultra,release=native,"
        "device=twatch-ultra,display=410x502,board=esp32s3,brand=LILYGO\n"
        "MAC,SSID,AuthMode,FirstSeen,Channel,Frequency,RSSI,CurrentLatitude,"
        "CurrentLongitude,AltitudeMeters,AccuracyMeters,RCOIs,MfgrId,Type\n"))
        return {false, 0};
    std::size_t rows = 0;
    for (const auto& c : store.contacts()) {
        const auto& o = c.latest;
        if (!privacy.allows(o) ||
            (mode == ExportMode::Upload && !privacy.uploadable(o))) continue;
        const std::array<std::string, 14> fields = {
            o.key, o.name, o.auth, timestamp(c.first_seen_utc),
            std::to_string(o.channel.value_or(0)),
            std::to_string(o.frequency_mhz.value_or(0)), std::to_string(o.rssi),
            o.location ? number(std::optional<double>(o.location->latitude)) : "",
            o.location ? number(std::optional<double>(o.location->longitude)) : "",
            o.location ? number(o.location->altitude_m) : "",
            o.location ? number(o.location->accuracy_m) : "", "",
            number(o.manufacturer_id),
            o.type == SignalType::Cell ? (o.auth.empty() ? "LTE" : o.auth) : type_name(o.type)};
        std::string row;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            if (i) row += ',';
            row += escape(fields[i]);
        }
        row += '\n';
        if (!write(row)) return {false, rows};
        ++rows;
    }
    return {true, rows};
}
}
