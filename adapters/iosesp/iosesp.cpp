// SPDX-License-Identifier: GPL-3.0-only
#include "iosesp.hpp"

#include <algorithm>
#include <charconv>
#include <cstring>

namespace iosesp {
namespace {
using View = std::string_view;
struct Field { View key; View value; };
struct Fields {
    std::array<Field, 24> items{};
    std::size_t count = 0;
    bool valid = true;
    explicit Fields(View text) {
        while (!text.empty()) {
            if (text.front() == ' ') { text.remove_prefix(1); continue; }
            auto end = text.find(' ');
            auto token = text.substr(0, end);
            auto equal = token.find('=');
            if (equal == View::npos || equal == 0 || count == items.size()) {
                valid = false;
                return;
            }
            auto key = token.substr(0, equal);
            for (std::size_t i = 0; i < count; ++i) {
                if (items[i].key == key) { valid = false; return; }
            }
            items[count++] = {key, token.substr(equal + 1)};
            if (end == View::npos) break;
            text.remove_prefix(end + 1);
        }
    }
    bool has(View key) const {
        for (std::size_t i = 0; i < count; ++i) if (items[i].key == key) return true;
        return false;
    }
    View get(View key) const {
        for (std::size_t i = 0; i < count; ++i) {
            if (items[i].key == key) return items[i].value;
        }
        return {};
    }
};
template<class T> bool integer(View text, T& value) {
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
bool bit(View text, bool& value) {
    if (text == "0") { value = false; return true; }
    if (text == "1") { value = true; return true; }
    return false;
}
template<std::size_t N> bool copy(View text, std::array<char, N>& out) {
    if (text.empty() || text.size() >= N) return false;
    std::copy(text.begin(), text.end(), out.begin());
    out[text.size()] = '\0';
    return true;
}
bool decimal(View text, double& value, double low, double high) {
    if (text.empty() || text.size() > 24) return false;
    bool negative = text.front() == '-';
    if (negative) text.remove_prefix(1);
    if (text.empty()) return false;
    double result = 0;
    bool fraction = false;
    unsigned digits = 0;
    unsigned fractional_digits = 0;
    double scale = 0.1;
    for (const char c : text) {
        if (c == '.' && !fraction && digits != 0) { fraction = true; continue; }
        if (c < '0' || c > '9' || ++digits > 18) return false;
        if (fraction) {
            if (++fractional_digits > 9) return false;
            result += (c - '0') * scale;
            scale *= 0.1;
        } else {
            result = result * 10 + c - '0';
        }
    }
    if (!digits || (fraction && !fractional_digits)) return false;
    value = negative ? -result : result;
    return value >= low && value <= high;
}
int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
bool channels(View text, Channels& out) {
    if (text.empty()) return false;
    while (!text.empty()) {
        const auto comma = text.find(',');
        unsigned channel = 0;
        if (!integer(text.substr(0, comma), channel) || channel == 0 || channel > 255 ||
            out.count == out.values.size()) return false;
        for (std::size_t i = 0; i < out.count; ++i) {
            if (out.values[i] == channel) return false;
        }
        out.values[out.count++] = static_cast<std::uint8_t>(channel);
        if (comma == View::npos) return true;
        text.remove_prefix(comma + 1);
        if (text.empty()) return false;
    }
    return false;
}
bool ap(const Fields& f, Ap& out) {
    int rssi = 0;
    unsigned channel = 0;
    const auto bssid = f.get("bssid");
    const auto ssid = f.get("ssid_hex");
    if (!integer(f.get("ts"), out.node_uptime_ms) || bssid.size() != 17 ||
        !f.has("ssid_hex") || ssid.size() % 2 || ssid.size() > out.ssid.size() * 2 ||
        !integer(f.get("rssi"), rssi) || rssi < -128 || rssi > 0 ||
        !integer(f.get("ch"), channel) || channel == 0 || channel > 255 ||
        !copy(f.get("auth"), out.auth) || !bit(f.get("hidden"), out.hidden)) return false;
    for (std::size_t i = 0; i < out.bssid.size(); ++i) {
        const auto offset = i * 3;
        const int a = hex(bssid[offset]), b = hex(bssid[offset + 1]);
        if (a < 0 || b < 0 || (i != 5 && bssid[offset + 2] != ':')) return false;
        out.bssid[i] = static_cast<std::uint8_t>(a * 16 + b);
    }
    out.ssid_size = ssid.size() / 2;
    for (std::size_t i = 0; i < out.ssid_size; ++i) {
        const int a = hex(ssid[i * 2]), b = hex(ssid[i * 2 + 1]);
        if (a < 0 || b < 0) return false;
        out.ssid[i] = static_cast<std::uint8_t>(a * 16 + b);
    }
    out.rssi_dbm = static_cast<std::int16_t>(rssi);
    out.channel = static_cast<std::uint8_t>(channel);
    return true;
}
std::uint32_t id(const std::uint8_t* frame) {
    return static_cast<std::uint32_t>(frame[6]) |
        (static_cast<std::uint32_t>(frame[7]) << 8) |
        (static_cast<std::uint32_t>(frame[8]) << 16) |
        (static_cast<std::uint32_t>(frame[9]) << 24);
}
std::size_t length(const std::uint8_t* frame) {
    return frame[10] | (static_cast<std::size_t>(frame[11]) << 8);
}
} // namespace

Parser::Parser(EventSink sink, void* context) : sink_(sink), context_(context) {}
void Parser::reset() {
    frame_size_ = line_size_ = 0;
    dropping_line_ = false;
    line_id_ = 0;
}
void Parser::emit(const Event& value) { if (sink_) sink_(context_, value); }
void Parser::malformed(std::uint32_t frame_id) {
    ++stats_.malformed;
    Event value;
    value.frame_id = frame_id;
    emit(value);
}
void Parser::feed(const std::uint8_t* bytes, std::size_t size) {
    if (!bytes && size) { malformed(0); return; }
    for (std::size_t i = 0; i < size; ++i) {
        frame_[frame_size_++] = bytes[i];
        while (frame_size_) {
            bool invalid = frame_[0] != 'G' || (frame_size_ > 1 && frame_[1] != 'B');
            if (!invalid && frame_size_ >= header_size) {
                invalid = frame_[2] != 1 || (frame_[3] != 2 && frame_[3] != 3) ||
                          length(frame_.data()) > max_payload ||
                          (frame_[3] == 2 && length(frame_.data()) != 0);
                if (invalid) {
                    malformed(id(frame_.data()));
                    line_size_ = 0;
                    dropping_line_ = false;
                }
            }
            if (invalid) {
                ++stats_.discarded_bytes;
                --frame_size_;
                std::memmove(frame_.data(), frame_.data() + 1, frame_size_);
                continue;
            }
            if (frame_size_ < header_size) break;
            if (frame_size_ == header_size + length(frame_.data())) {
                ++stats_.frames;
                process_frame();
                frame_size_ = 0;
            }
            break;
        }
    }
}
void Parser::process_frame() {
    const auto frame_id = id(frame_.data());
    if (frame_[3] == 2) {
        Event value;
        value.kind = Kind::Ack;
        value.frame_id = frame_id;
        value.status = frame_[4];
        emit(value);
        return;
    }
    const auto size = length(frame_.data());
    const auto* data = frame_.data() + header_size;
    if (frame_[4] != 0) {
        malformed(frame_id);
        line_size_ = 0;
        dropping_line_ = false;
        return;
    }
    // Recover from a truncated node line when a fresh WD record starts.
    if ((line_size_ || dropping_line_) &&
        (line_id_ != frame_id || (size >= 3 && std::memcmp(data, "WD:", 3) == 0))) {
        malformed(line_id_);
        line_size_ = 0;
        dropping_line_ = false;
    }
    line_id_ = frame_id;
    for (std::size_t i = 0; i < size; ++i) {
        const auto c = data[i];
        if (c == '\n') {
            if (!dropping_line_ && line_size_) {
                if (line_[line_size_ - 1] == '\r') --line_size_;
                line(View(line_.data(), line_size_), frame_id);
            }
            line_size_ = 0;
            dropping_line_ = false;
        } else if (!dropping_line_) {
            if (line_size_ == line_.size() || (c < 32 && c != '\r') || c > 126) {
                malformed(frame_id);
                line_size_ = 0;
                dropping_line_ = true;
            } else {
                line_[line_size_++] = static_cast<char>(c);
            }
        }
    }
}
void Parser::line(View text, std::uint32_t frame_id) {
    for (const auto c : text) {
        if (c < 32 || c > 126) { malformed(frame_id); return; }
    }
    Event value;
    value.frame_id = frame_id;
    const auto space = text.find(' ');
    const auto tag = text.substr(0, space);
    Fields fields(space == View::npos ? View{} : text.substr(space + 1));
    bool ok = fields.valid;
    if (tag == "WD:AP") {
        value.kind = Kind::Ap;
        ok = ok && ap(fields, value.ap);
    } else if (tag == "WD:GPS") {
        value.kind = Kind::Gps;
        ok = ok && integer(fields.get("ts"), value.gps.node_uptime_ms) &&
            decimal(fields.get("lat"), value.gps.latitude, -90, 90) &&
            decimal(fields.get("lon"), value.gps.longitude, -180, 180) &&
            decimal(fields.get("alt"), value.gps.altitude_m, -20000, 100000) &&
            bit(fields.get("fix"), value.gps.fix) &&
            integer(fields.get("sats"), value.gps.satellites);
    } else if (tag == "WD:CAPS") {
        value.kind = Kind::Caps;
        const auto bands = fields.get("bands");
        value.caps.band_2g = bands == "2g" || bands == "2g,5g" || bands == "5g,2g";
        value.caps.band_5g = bands == "5g" || bands == "2g,5g" || bands == "5g,2g";
        ok = ok && copy(fields.get("fw"), value.caps.firmware) &&
            copy(fields.get("chip"), value.caps.chip) &&
            (value.caps.band_2g || value.caps.band_5g) &&
            bit(fields.get("ota"), value.caps.ota) &&
            bit(fields.get("bt"), value.caps.bluetooth) &&
            bit(fields.get("gps"), value.caps.gps) &&
            bit(fields.get("cap"), value.caps.capture) &&
            channels(fields.get("chans"), value.caps.channels);
    } else if (tag == "WD:PLAN") {
        value.kind = Kind::Plan;
        ok = ok && channels(fields.get("chans"), value.plan);
    } else if (tag == "WD:STATUS") {
        value.kind = Kind::Status;
        ok = ok && integer(fields.get("aps"), value.aps) &&
            integer(fields.get("scans"), value.scans);
    } else if (tag == "WD:BEGIN") {
        value.kind = Kind::Begin;
        ok = ok && fields.get("type") == "wifi";
    } else if (tag == "WD:END") {
        value.kind = Kind::End;
        ok = ok && copy(fields.get("reason"), value.detail);
    } else if (tag == "WD:MODE") {
        value.kind = Kind::Mode;
        ok = ok && copy(fields.get("mode"), value.detail);
    } else {
        value.kind = Kind::Unknown;
        ++stats_.unknown_lines;
        emit(value);
        return;
    }
    if (ok) emit(value);
    else malformed(frame_id);
}

Client::Client(EventSink sink, void* context)
    : parser_(&Client::receive, this), sink_(sink), context_(context) {}
void Client::connected() {
    parser_.reset();
    pending_.reset();
    state_ = State::Ready;
}
void Client::disconnected() {
    parser_.reset();
    pending_.reset();
    state_ = State::Disconnected;
}
void Client::feed(const std::uint8_t* bytes, std::size_t size) {
    if (state_ != State::Disconnected) parser_.feed(bytes, size);
}
void Client::receive(void* context, const Event& event) {
    auto& self = *static_cast<Client*>(context);
    if (event.kind == Kind::Ack && self.pending_ && event.frame_id == self.pending_id_) {
        if (event.status != 0) self.state_ = self.before_command_;
        self.pending_.reset();
    } else if (event.kind == Kind::Begin) {
        self.state_ = State::Streaming;
        if (self.pending_ == Command::Start) self.pending_.reset();
    } else if (event.kind == Kind::End) {
        self.state_ = State::Ready;
        if (self.pending_ == Command::Stop) self.pending_.reset();
    }
    if (self.sink_) self.sink_(self.context_, event);
}
std::optional<CommandFrame> Client::command(Command command, Channels channel_list) {
    if (state_ == State::Disconnected || pending_ || channel_list.count > max_channels) {
        return std::nullopt;
    }
    for (std::size_t i = 0; i < channel_list.count; ++i) {
        if (channel_list.values[i] == 0) return std::nullopt;
        for (std::size_t j = 0; j < i; ++j) {
            if (channel_list.values[i] == channel_list.values[j]) return std::nullopt;
        }
    }
    CommandFrame result;
    result.size = header_size;
    auto append = [&](View text) {
        if (result.size + text.size() > result.bytes.size()) return false;
        for (char c : text) result.bytes[result.size++] = static_cast<std::uint8_t>(c);
        return true;
    };
    View text;
    switch (command) {
    case Command::Start: text = "wdstream start -wifi"; break;
    case Command::Stop: text = "wdstream stop"; break;
    case Command::Channels: text = "ch"; break;
    case Command::Caps: text = "caps"; break;
    default: return std::nullopt;
    }
    if (!append(text)) return std::nullopt;
    if (command == Command::Channels || (command == Command::Start && channel_list.count)) {
        if (!append(command == Command::Start ? " -ch " : " ")) return std::nullopt;
        if (!channel_list.count && !append("all")) return std::nullopt;
        for (std::size_t i = 0; i < channel_list.count; ++i) {
            if (i && !append(",")) return std::nullopt;
            std::array<char, 3> number{};
            auto end = std::to_chars(number.data(), number.data() + number.size(),
                                     channel_list.values[i]).ptr;
            if (!append(View(number.data(), static_cast<std::size_t>(end - number.data())))) {
                return std::nullopt;
            }
        }
    }
    result.id = next_id_++;
    if (!next_id_) next_id_ = 1;
    result.bytes[0] = 'G';
    result.bytes[1] = 'B';
    result.bytes[2] = 1;
    result.bytes[3] = 1;
    for (unsigned i = 0; i < 4; ++i) {
        result.bytes[6 + i] = static_cast<std::uint8_t>(result.id >> (8 * i));
    }
    const auto payload = result.size - header_size;
    result.bytes[10] = static_cast<std::uint8_t>(payload);
    result.bytes[11] = static_cast<std::uint8_t>(payload >> 8);
    before_command_ = state_;
    pending_ = command;
    pending_id_ = result.id;
    if (command == Command::Start && state_ != State::Streaming) state_ = State::Starting;
    if (command == Command::Stop && state_ != State::Ready) state_ = State::Stopping;
    return result;
}
} // namespace iosesp
