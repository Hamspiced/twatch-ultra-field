// SPDX-License-Identifier: GPL-3.0-only
#include "json_view.hpp"
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace field::services::json {
namespace {
using View = std::string_view;
int hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
struct Scanner {
    View text;
    std::size_t at = 0, tokens = 0;
    void space() {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\t' ||
               text[at] == '\r' || text[at] == '\n')) ++at;
    }
    bool take(char c) {
        space();
        if (at == text.size() || text[at] != c) return false;
        ++at;
        return true;
    }
    bool codepoint(std::uint32_t& code) {
        code = 0;
        for (unsigned i = 0; i < 4; ++i) {
            if (at == text.size() || hex(text[at]) < 0) return false;
            code = code * 16 + static_cast<unsigned>(hex(text[at++]));
        }
        return true;
    }
    bool quoted(View& result) {
        if (!take('"')) return false;
        const auto start = at;
        while (at < text.size()) {
            const auto c = static_cast<unsigned char>(text[at++]);
            if (c == '"') { result = text.substr(start, at - start - 1); return true; }
            if (c < 32) return false;
            if (c == '\\') {
                if (at == text.size()) return false;
                const auto escape = text[at++];
                if (escape != 'u') {
                    if (View("\"\\/bfnrt").find(escape) == View::npos) return false;
                    continue;
                }
                std::uint32_t code;
                if (!codepoint(code)) return false;
                if (code >= 0xd800 && code <= 0xdbff) {
                    if (at + 2 > text.size() || text.substr(at, 2) != "\\u") return false;
                    at += 2;
                    if (!codepoint(code) || code < 0xdc00 || code > 0xdfff) return false;
                } else if (code >= 0xdc00 && code <= 0xdfff) return false;
            } else if (c >= 128) {
                unsigned need = 0;
                std::uint32_t code = 0, minimum = 0;
                if (c >= 0xc2 && c <= 0xdf) { need = 1; code = c & 31; minimum = 0x80; }
                else if (c >= 0xe0 && c <= 0xef) { need = 2; code = c & 15; minimum = 0x800; }
                else if (c >= 0xf0 && c <= 0xf4) { need = 3; code = c & 7; minimum = 0x10000; }
                else return false;
                for (unsigned i = 0; i < need; ++i) {
                    if (at == text.size()) return false;
                    const auto next = static_cast<unsigned char>(text[at++]);
                    if ((next & 0xc0) != 0x80) return false;
                    code = (code << 6) | (next & 63);
                }
                if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
                    return false;
            }
        }
        return false;
    }
    bool value(unsigned depth) {
        space();
        if (++tokens > 4096 || depth > 8 || at == text.size()) return false;
        const auto first = text[at];
        if (first == '{' || first == '[') {
            ++at;
            const auto close = first == '{' ? '}' : ']';
            space();
            if (take(close)) return true;
            std::array<View, 64> keys{};
            std::size_t key_count = 0;
            do {
                if (first == '{') {
                    View key;
                    if (!quoted(key) || key.find('\\') != View::npos || key_count == keys.size())
                        return false;
                    for (std::size_t i = 0; i < key_count; ++i) if (keys[i] == key) return false;
                    keys[key_count++] = key;
                    if (!take(':')) return false;
                }
                if (!value(depth + 1)) return false;
                if (take(close)) return true;
            } while (take(','));
            return false;
        }
        if (first == '"') { View result; return quoted(result); }
        for (auto literal : {"true", "false", "null"}) {
            const View candidate(literal);
            if (text.substr(at, candidate.size()) == candidate) { at += candidate.size(); return true; }
        }
        if (first == '-') ++at;
        if (at == text.size()) return false;
        if (text[at] == '0') ++at;
        else {
            if (text[at] < '1' || text[at] > '9') return false;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
        }
        if (at < text.size() && text[at] == '.') {
            const auto start = ++at;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
            if (start == at) return false;
        }
        if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
            ++at;
            if (at < text.size() && (text[at] == '+' || text[at] == '-')) ++at;
            const auto start = at;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
            if (start == at) return false;
        }
        return true;
    }
};
}
Value parse(std::string_view text) {
    if (text.size() > 32768) return {};
    Scanner scan{text};
    scan.space();
    const auto begin = scan.at;
    if (!scan.value(0)) return {};
    const auto end = scan.at;
    scan.space();
    return scan.at == text.size() ? Value{text.substr(begin, end - begin)} : Value{};
}
Value Value::member(std::string_view key) const {
    if (!object()) return {};
    Scanner scan{raw};
    scan.at = 1;
    while (scan.at < raw.size() && !scan.take('}')) {
        View found;
        if (!scan.quoted(found) || !scan.take(':')) return {};
        scan.space();
        const auto start = scan.at;
        if (!scan.value(0)) return {};
        if (found == key) return {raw.substr(start, scan.at - start)};
        if (!scan.take(',')) break;
    }
    return {};
}
Value Value::element(std::size_t wanted) const {
    if (!array()) return {};
    Scanner scan{raw};
    scan.at = 1;
    std::size_t index = 0;
    while (scan.at < raw.size() && !scan.take(']')) {
        scan.space();
        const auto start = scan.at;
        if (!scan.value(0)) return {};
        if (index++ == wanted) return {raw.substr(start, scan.at - start)};
        if (!scan.take(',')) break;
    }
    return {};
}
std::size_t Value::count() const {
    if (!array()) return 0;
    Scanner scan{raw};
    scan.at = 1;
    std::size_t size = 0;
    while (scan.at < raw.size() && !scan.take(']')) {
        if (!scan.value(0)) return 0;
        ++size;
        if (!scan.take(',')) break;
    }
    return size;
}
std::optional<std::uint64_t> Value::unsigned_integer() const {
    if (raw.empty()) return {};
    std::uint64_t out = 0;
    const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), out);
    if (raw.empty() || parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size()) return {};
    return out;
}
std::optional<double> Value::number() const {
    if (raw.empty() || raw.size() > 63 || (raw[0] != '-' && (raw[0] < '0' || raw[0] > '9'))) return {};
    std::array<char, 64> text{};
    std::memcpy(text.data(), raw.data(), raw.size());
    char* end = nullptr;
    const auto result = std::strtod(text.data(), &end);
    if (end != text.data() + raw.size() || !std::isfinite(result)) return {};
    return result;
}
std::optional<bool> Value::boolean() const {
    if (raw == "true") return true;
    if (raw == "false") return false;
    return {};
}
bool Value::string(char* output, std::size_t capacity) const {
    if (!output || !capacity) return false;
    output[0] = '\0';
    if (raw.size() < 2 || raw.front() != '"' || raw.back() != '"') return false;
    Scanner validation{raw};
    View validated;
    if (!validation.quoted(validated) || validation.at != raw.size()) return false;
    std::size_t used = 0;
    const auto append = [&](unsigned char c) {
        if (used + 1 >= capacity || c < 32 || c == 127) return false;
        output[used++] = static_cast<char>(c);
        return true;
    };
    Scanner scan{raw};
    scan.at = 1;
    while (scan.at < raw.size() - 1) {
        unsigned char c = raw[scan.at++];
        if (c != '\\') { if (!append(c)) { output[0] = 0; return false; } continue; }
        const auto escape = raw[scan.at++];
        if (escape == '"' || escape == '/' || escape == '\\') {
            if (!append(escape)) { output[0] = 0; return false; }
            continue;
        }
        if (escape != 'u') { output[0] = 0; return false; }
        std::uint32_t code;
        if (!scan.codepoint(code)) { output[0] = 0; return false; }
        if (code >= 0xd800 && code <= 0xdbff) {
            scan.at += 2;
            std::uint32_t tail;
            if (!scan.codepoint(tail)) { output[0] = 0; return false; }
            code = 0x10000 + ((code - 0xd800) << 10) + tail - 0xdc00;
        }
        bool ok;
        if (code < 0x80) ok = append(code);
        else if (code < 0x800) ok = append(0xc0 | (code >> 6)) && append(0x80 | (code & 63));
        else if (code < 0x10000) ok = append(0xe0 | (code >> 12)) &&
            append(0x80 | ((code >> 6) & 63)) && append(0x80 | (code & 63));
        else ok = append(0xf0 | (code >> 18)) && append(0x80 | ((code >> 12) & 63)) &&
            append(0x80 | ((code >> 6) & 63)) && append(0x80 | (code & 63));
        if (!ok) { output[0] = 0; return false; }
    }
    output[used] = '\0';
    return true;
}
}
