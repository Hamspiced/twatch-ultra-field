// SPDX-License-Identifier: GPL-3.0-only
#include "board_logic.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace field::arduino {
namespace {
bool leap(unsigned y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }
unsigned days(unsigned y, unsigned m) {
    constexpr unsigned lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    return lengths[m - 1] + (m == 2 && leap(y) ? 1 : 0);
}
int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
struct Field { const char* data = nullptr; std::size_t size = 0; };
bool digits(Field f, std::size_t offset, std::size_t n, unsigned& out) {
    if (offset + n > f.size) return false;
    out = 0;
    for (std::size_t i = offset; i < offset + n; ++i) {
        if (f.data[i] < '0' || f.data[i] > '9') return false;
        out = out * 10 + unsigned(f.data[i] - '0');
    }
    return true;
}
std::optional<double> coordinate(Field f, Field direction, bool latitude) {
    const std::size_t degrees = latitude ? 2 : 3;
    unsigned d, whole;
    if (f.size < degrees + 2 || !digits(f, 0, degrees, d) ||
        !digits(f, degrees, 2, whole) || whole > 59 || direction.size != 1)
        return {};
    double minutes = whole, scale = 0.1;
    if (f.size > degrees + 2) {
        if (f.data[degrees + 2] != '.' || f.size == degrees + 3) return {};
        for (std::size_t i = degrees + 3; i < f.size; ++i) {
            if (f.data[i] < '0' || f.data[i] > '9') return {};
            minutes += (f.data[i] - '0') * scale; scale *= 0.1;
        }
    }
    double value = d + minutes / 60;
    const char pos = latitude ? 'N' : 'E', neg = latitude ? 'S' : 'W';
    if (direction.data[0] == neg) value = -value;
    else if (direction.data[0] != pos) return {};
    if (std::abs(value) > (latitude ? 90 : 180)) return {};
    return value;
}
}
std::optional<std::int64_t> utc_seconds(Calendar c) {
    if (c.year < 2000 || c.year > 2099 || c.month < 1 || c.month > 12 ||
        c.day < 1 || c.day > days(c.year, c.month) ||
        c.hour > 23 || c.minute > 59 || c.second > 59) return {};
    std::int64_t day = 10957;
    for (unsigned y = 2000; y < c.year; ++y) day += leap(y) ? 366 : 365;
    for (unsigned m = 1; m < c.month; ++m) day += days(c.year, m);
    day += c.day - 1;
    return day * 86400 + c.hour * 3600 + c.minute * 60 + c.second;
}
std::optional<Calendar> utc_calendar(std::int64_t epoch) {
    if (epoch < 946684800LL || epoch > 4102444799LL) return {};
    Calendar c;
    c.second = epoch % 60; c.minute = epoch / 60 % 60; c.hour = epoch / 3600 % 24;
    auto day = epoch / 86400 - 10957;
    c.year = 2000;
    while (day >= (leap(c.year) ? 366 : 365)) {
        day -= leap(c.year) ? 366 : 365; ++c.year;
    }
    c.month = 1;
    while (day >= days(c.year, c.month)) { day -= days(c.year, c.month); ++c.month; }
    c.day = static_cast<unsigned>(day + 1);
    return c;
}
std::optional<std::int64_t> decode_pcf85063(const std::uint8_t* raw, std::size_t size) {
    // STOP, 12-hour mode or oscillator-stop invalidates the UTC calendar.
    if (!raw || size != 11 || (raw[0] & 0x22) || (raw[4] & 0x80)) return {};
    const auto unbcd = [](std::uint8_t v) -> std::optional<unsigned> {
        if ((v & 15) > 9 || (v >> 4) > 9) return {};
        return (v >> 4) * 10 + (v & 15);
    };
    const auto s = unbcd(raw[4] & 0x7f), m = unbcd(raw[5] & 0x7f);
    const auto h = unbcd(raw[6] & 0x3f), d = unbcd(raw[7] & 0x3f);
    const auto mo = unbcd(raw[9] & 0x1f), y = unbcd(raw[10]);
    if (!s || !m || !h || !d || !mo || !y) return {};
    return utc_seconds({2000 + *y, *mo, *d, *h, *m, *s});
}
std::optional<std::array<std::uint8_t, 8>> encode_pcf85063(std::int64_t utc, std::uint8_t control) {
    const auto c = utc_calendar(utc);
    if (!c || (control & 0x22)) return {};
    const auto bcd = [](unsigned v) { return static_cast<std::uint8_t>((v / 10) * 16 + v % 10); };
    return std::array<std::uint8_t, 8>{4, bcd(c->second), bcd(c->minute), bcd(c->hour),
        bcd(c->day), static_cast<std::uint8_t>((utc / 86400 + 4) % 7),
        bcd(c->month), bcd(c->year % 100)};
}
std::optional<Fix> parse_rmc(const char* s, std::size_t n, std::uint64_t now) {
    if (!s || n < 15 || n >= 128 || s[0] != '$') return {};
    std::size_t star = 1;
    unsigned checksum = 0;
    for (; star < n && s[star] != '*'; ++star) checksum ^= static_cast<unsigned char>(s[star]);
    if (star + 3 != n || hex(s[star + 1]) < 0 || hex(s[star + 2]) < 0 ||
        checksum != unsigned(hex(s[star + 1]) * 16 + hex(s[star + 2]))) return {};
    std::array<Field, 16> fields{};
    std::size_t begin = 1, count = 0;
    for (std::size_t i = 1; i <= star; ++i) {
        if (i == star || s[i] == ',') {
            if (count == fields.size()) return {};
            fields[count++] = {s + begin, i - begin}; begin = i + 1;
        }
    }
    if (count < 10 || fields[0].size != 5 ||
        std::memcmp(fields[0].data + 2, "RMC", 3) ||
        fields[2].size != 1 || fields[2].data[0] != 'A') return {};
    if (count > 12 && fields[12].size &&
        (fields[12].size != 1 ||
         (fields[12].data[0] != 'A' && fields[12].data[0] != 'D' &&
          fields[12].data[0] != 'R' && fields[12].data[0] != 'F'))) return {};
    Calendar c;
    unsigned year;
    if (fields[1].size < 6 || fields[9].size != 6 ||
        !digits(fields[1], 0, 2, c.hour) || !digits(fields[1], 2, 2, c.minute) ||
        !digits(fields[1], 4, 2, c.second) || !digits(fields[9], 0, 2, c.day) ||
        !digits(fields[9], 2, 2, c.month) || !digits(fields[9], 4, 2, year)) return {};
    if (fields[1].size > 6) {
        if (fields[1].data[6] != '.' || fields[1].size == 7) return {};
        for (std::size_t i = 7; i < fields[1].size; ++i)
            if (fields[1].data[i] < '0' || fields[1].data[i] > '9') return {};
    }
    c.year = 2000 + year;
    const auto epoch = utc_seconds(c);
    const auto lat = coordinate(fields[3], fields[4], true);
    const auto lon = coordinate(fields[5], fields[6], false);
    if (!epoch || !lat || !lon) return {};
    Fix fix;
    fix.utc = *epoch; fix.location.latitude = *lat; fix.location.longitude = *lon;
    fix.location.captured_ms = now;
    return fix;
}
std::optional<Fix> RmcReceiver::feed(char c, std::uint64_t now) {
    if (c == '$') { used_ = 0; collecting_ = true; }
    if (!collecting_) return {};
    if (c == '\r' || c == '\n') {
        collecting_ = false;
        return parse_rmc(sentence_.data(), used_, now);
    }
    if (used_ == sentence_.size() - 1) { clear(); return {}; }
    sentence_[used_++] = c;
    return {};
}
Context AcceptedContext::context_at(std::uint64_t now) const {
    Context result;
    if (utc_ && now >= accepted_ms_) {
        const auto elapsed = (now - accepted_ms_) / 1000;
        if (now - accepted_ms_ <= 172800000 && *utc_ >= 946684800LL &&
            *utc_ <= 4102444799LL - static_cast<std::int64_t>(elapsed))
            result.utc = *utc_ + static_cast<std::int64_t>(elapsed);
    }
    if (location_ && now >= location_->captured_ms &&
        now - location_->captured_ms <= 5000 &&
        std::isfinite(location_->latitude) && std::isfinite(location_->longitude) &&
        std::abs(location_->latitude) <= 90 && std::abs(location_->longitude) <= 180)
        result.location = location_;
    return result;
}
WifiMetadata wifi_advertised_metadata(
    std::uint8_t phy, int primary, unsigned width, WifiSecondary secondary) {
    WifiMetadata metadata;
    // Android/upstream scan-standard codes. No SDK 11be/60-GHz evidence exists.
    if (phy & WifiPhyAx) metadata.wifi_standard = 6;
    else if (phy & WifiPhyAc) metadata.wifi_standard = 5;
    else if (phy & WifiPhyN) metadata.wifi_standard = 4;
    else if (phy & (WifiPhyA | WifiPhyB | WifiPhyG)) metadata.wifi_standard = 1;
    if (metadata.wifi_standard) metadata.flags |= wardrive::WifiStandardKnown;
    if (primary < 1 || primary > 14) return metadata;
    const auto primary_mhz = primary == 14 ? 2484 : 2407 + 5 * primary;
    int center_mhz = 0;
    if (width == 20 && secondary == WifiSecondary::None) center_mhz = primary_mhz;
    else if (width == 40 && primary <= 13) {
        if (secondary == WifiSecondary::Above && primary <= 9) center_mhz = primary_mhz + 10;
        else if (secondary == WifiSecondary::Below && primary >= 5) center_mhz = primary_mhz - 10;
    }
    // Missing/contradictory secondary information and non-2.4-GHz widths do not
    // establish an operating width or center for this internal scan source.
    if (center_mhz) {
        metadata.channel_width_mhz = static_cast<std::uint16_t>(width);
        metadata.center_frequency_mhz = static_cast<std::uint16_t>(center_mhz);
        metadata.flags |= wardrive::ChannelWidthKnown | wardrive::CenterFrequencyKnown;
    }
    return metadata;
}
wardrive::SourceInfo WifiSource::info() const {
    return {id_, wardrive::SourceKind::InternalWifi, "Internal passive Wi-Fi", id_ < 64};
}
bool WifiSource::start() {
    if (active_) return true;
    if (id_ >= 64) return false;
    active_ = true; first_ = true; scanning_ = false; count_ = next_ = 0;
    return true;
}
void WifiSource::stop() {
    if (scanning_) io_.stop();
    scanning_ = active_ = false; count_ = next_ = 0;
}
std::optional<wardrive::Observation> WifiSource::poll(std::uint64_t now) {
    if (!active_) return {};
    if (next_ < count_) {
        const auto& r = records_[next_++];
        wardrive::Observation o;
        char key[18];
        std::snprintf(key, sizeof(key), "%02X:%02X:%02X:%02X:%02X:%02X",
            r.bssid[0], r.bssid[1], r.bssid[2], r.bssid[3], r.bssid[4], r.bssid[5]);
        o.key = key; o.name.assign(r.ssid.data(),
            std::find(r.ssid.begin(), r.ssid.end(), '\0') - r.ssid.begin());
        o.auth = r.auth == 0 ? "OPEN" : "SECURED";
        o.rssi = r.rssi; o.channel = r.channel;
        if (r.channel >= 1 && r.channel <= 13) o.frequency_mhz = 2407 + 5 * r.channel;
        else if (r.channel == 14) o.frequency_mhz = 2484;
        o.source_id = id_; o.observed_ms = receipt_;
        o.utc_seconds = batch_context_.utc; o.location = batch_context_.location;
        o.metadata.source_kind = wardrive::SourceKind::InternalWifi;
        o.metadata.flags = wardrive::SourceKindKnown | (r.metadata.flags &
            (wardrive::WifiStandardKnown | wardrive::ChannelWidthKnown | wardrive::CenterFrequencyKnown));
        if (o.metadata.flags & wardrive::WifiStandardKnown) o.metadata.wifi_standard = r.metadata.wifi_standard;
        if (o.metadata.flags & wardrive::ChannelWidthKnown) o.metadata.channel_width_mhz = r.metadata.channel_width_mhz;
        if (o.metadata.flags & wardrive::CenterFrequencyKnown) o.metadata.center_frequency_mhz = r.metadata.center_frequency_mhz;
        return o;
    }
    if (scanning_) {
        const auto status = io_.status();
        if (status == ScanStatus::Busy) return {};
        if (status == ScanStatus::Ready) {
            count_ = std::min(records_.size(), io_.collect(records_.data(), records_.size(), receipt_));
            if (receipt_ > now) { count_ = 0; ++failures_; }
            batch_context_ = context_.context_at(receipt_);
            next_ = 0;
        } else ++failures_;
        io_.stop(); scanning_ = false;
        next_scan_ = now > std::numeric_limits<std::uint64_t>::max() - 5000
            ? std::numeric_limits<std::uint64_t>::max() : now + 5000;
        return {};
    }
    if (first_ || now >= next_scan_) {
        first_ = false;
        scanning_ = io_.start();
        if (!scanning_) { ++failures_; next_scan_ = now + 5000; }
    }
    return {};
}
}
