// SPDX-License-Identifier: GPL-3.0-only
#include "upload.hpp"
#include <algorithm>
#include <charconv>

namespace field::upload {
namespace {
using View = std::string_view;
bool equal_ci(View a, View b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c; };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}
View trim(View text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.remove_suffix(1);
    return text;
}
struct Json {
    View text, wanted;
    std::size_t at{0}, tokens{0};
    bool found{false}, accepted{false}, duplicate{false};
    bool file_duplicate{false}, root_error{false}, item_count_valid{false};
    std::uint64_t item_count{0};
    std::array<View, 32> root_keys{};
    std::size_t root_key_count{0};
    void space() { while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\r' || text[at] == '\n')) ++at; }
    bool literal(View value) {
        if (text.substr(at, value.size()) != value) return false;
        at += value.size(); return true;
    }
    bool string(View& value) {
        if (at == text.size() || text[at++] != '"') return false;
        const auto start = at;
        while (at < text.size()) {
            const unsigned char c = static_cast<unsigned char>(text[at++]);
            if (c == '"') { value = text.substr(start, at - start - 1); return true; }
            if (c < 32) return false;
            if (c != '\\') continue;
            if (at == text.size()) return false;
            const char e = text[at++];
            if (e == 'u') {
                for (unsigned i = 0; i < 4; ++i) {
                    if (at == text.size()) return false;
                    const char hex = text[at++];
                    if (!((hex >= '0' && hex <= '9') || (hex >= 'a' && hex <= 'f') ||
                          (hex >= 'A' && hex <= 'F'))) return false;
                }
            } else if (View("\"\\/bfnrt").find(e) == View::npos) return false;
        }
        return false;
    }
    bool value(unsigned depth, bool root = false) {
        if (depth > 8 || ++tokens > 256) return false;
        space();
        if (at == text.size()) return false;
        if (text[at] == '{') {
            ++at; space();
            if (at < text.size() && text[at] == '}') { ++at; return true; }
            while (at < text.size()) {
                View key;
                if (!string(key)) return false;
                if (key.find('\\') != View::npos) return false;
                if (root) {
                    if (root_key_count == root_keys.size()) return false;
                    for (std::size_t k = 0; k < root_key_count; ++k)
                        if (root_keys[k] == key) return false;
                    root_keys[root_key_count++] = key;
                }
                space(); if (at == text.size() || text[at++] != ':') return false;
                space();
                const auto value_start = at;
                if (root && key == wanted) {
                    if (found) duplicate = true;
                    found = true;
                    const auto saved = at;
                    accepted = literal("true");
                    at = saved;
                }
                if (!value(depth + 1)) return false;
                if (root) {
                    const auto scalar = text.substr(value_start, at - value_start);
                    if ((key == "ok" || key == "success") && scalar != "true") root_error = true;
                    if ((key == "error" || key == "errors") &&
                        scalar != "null" && scalar != "false" && scalar != "\"\"" && scalar != "[]") root_error = true;
                    if (key == "error_code" && scalar != "null" && scalar != "0" && scalar != "\"\"") root_error = true;
                    if (key == "accepted" && scalar == "false") root_error = true;
                    if (key == "status" && scalar != "\"ok\"" && scalar != "\"success\"" &&
                        scalar != "\"accepted\"" && scalar != "\"duplicate\"" && scalar != "\"complete\"") root_error = true;
                    if (key == "duplicate") file_duplicate = scalar == "true";
                    if (key == "item_count") {
                        const auto count = std::from_chars(scalar.data(), scalar.data() + scalar.size(), item_count);
                        item_count_valid = count.ec == std::errc{} && count.ptr == scalar.data() + scalar.size();
                    }
                }
                space(); if (at == text.size()) return false;
                const char delimiter = text[at++];
                if (delimiter == '}') return true;
                if (delimiter != ',') return false;
                space();
            }
            return false;
        }
        if (text[at] == '[') {
            ++at; space();
            if (at < text.size() && text[at] == ']') { ++at; return true; }
            while (at < text.size()) {
                if (!value(depth + 1)) return false;
                space(); if (at == text.size()) return false;
                const char delimiter = text[at++];
                if (delimiter == ']') return true;
                if (delimiter != ',') return false;
            }
            return false;
        }
        if (text[at] == '"') { View ignored; return string(ignored); }
        if (literal("true") || literal("false") || literal("null")) return true;
        const auto start = at;
        if (text[at] == '-') ++at;
        if (at == text.size()) return false;
        if (text[at] == '0') ++at;
        else {
            if (text[at] < '1' || text[at] > '9') return false;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
        }
        if (at < text.size() && text[at] == '.') {
            ++at; const auto digits = at;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
            if (digits == at) return false;
        }
        if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
            ++at;
            if (at < text.size() && (text[at] == '+' || text[at] == '-')) ++at;
            const auto digits = at;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9') ++at;
            if (digits == at) return false;
        }
        return at > start;
    }
};
bool accepted_json(Provider provider, View body, bool& duplicate_file) {
    Json parser{body, provider == Provider::wigle ? "success" : "ok"};
    parser.space();
    if (parser.at == body.size() || body[parser.at] != '{' || !parser.value(0, true)) return false;
    parser.space();
    if (parser.at != body.size() || parser.root_error || parser.duplicate) return false;
    duplicate_file = parser.file_duplicate;
    if (provider == Provider::wardrift)
        return parser.file_duplicate || (parser.item_count_valid && parser.item_count > 0);
    return parser.found && parser.accepted;
}
}
Outcome parse_response(Provider provider, std::string_view raw) {
    Outcome out{sessions::UploadPoll::fatal_error, Failure::invalid_response, 0, false};
    if (raw.size() > 8192) return out;
    const auto end_headers = raw.find("\r\n\r\n");
    const auto status_end = raw.find("\r\n");
    if (end_headers == View::npos || end_headers > 4096 || status_end == View::npos ||
        status_end < 12 || raw.substr(0, 7) != "HTTP/1." ||
        (raw[7] != '0' && raw[7] != '1') || raw[8] != ' ') return out;
    unsigned status = 0;
    const auto parsed = std::from_chars(raw.data() + 9, raw.data() + 12, status);
    if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + 12 ||
        status < 100 || status > 599 || (status_end > 12 && raw[12] != ' ')) return out;
    out.http_status = status;
    bool chunked = false, has_length = false;
    std::size_t length = 0;
    auto cursor = status_end + 2;
    while (cursor < end_headers) {
        const auto line_end = raw.find("\r\n", cursor);
        if (line_end == View::npos || line_end > end_headers) return out;
        const auto line = raw.substr(cursor, line_end - cursor);
        const auto colon = line.find(':');
        if (colon == View::npos || colon == 0 || line.front() == ' ' || line.front() == '\t') return out;
        const auto name = line.substr(0, colon), value = trim(line.substr(colon + 1));
        for (char c : name) {
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-')) return out;
        }
        for (unsigned char c : value) if ((c < 32 && c != '\t') || c == 127) return out;
        if (equal_ci(name, "Content-Length")) {
            if (has_length) return out;
            const auto count = std::from_chars(value.data(), value.data() + value.size(), length);
            if (count.ec != std::errc{} || count.ptr != value.data() + value.size()) return out;
            has_length = true;
        } else if (equal_ci(name, "Transfer-Encoding")) {
            if (chunked || !equal_ci(value, "chunked")) return out;
            chunked = true;
        } else if (equal_ci(name, "Content-Encoding") && !equal_ci(value, "identity")) return out;
        cursor = line_end + 2;
    }
    if (has_length && chunked) return out;
    if (status == 429 || status >= 500) {
        out.result = sessions::UploadPoll::retryable_error; out.failure = Failure::rejected;
        out.retryable = true;
        return out;
    }
    View body = raw.substr(end_headers + 4);
    std::array<char, 4096> decoded{};
    std::size_t used = 0;
    if (chunked) {
        while (true) {
            const auto line_end = body.find("\r\n");
            if (line_end == View::npos || line_end == 0 || line_end > 8) return out;
            std::size_t size = 0;
            const auto count = std::from_chars(body.data(), body.data() + line_end, size, 16);
            if (count.ec != std::errc{} || count.ptr != body.data() + line_end) return out;
            body.remove_prefix(line_end + 2);
            if (size == 0) { if (body != "\r\n") return out; break; }
            if (size > decoded.size() - used || size > body.size() || body.size() - size < 2 ||
                body.substr(size, 2) != "\r\n") return out;
            std::copy_n(body.data(), size, decoded.data() + used); used += size;
            body.remove_prefix(size + 2);
        }
        body = View(decoded.data(), used);
    } else if ((has_length && body.size() != length) || body.size() > decoded.size()) return out;
    out.failure = Failure::rejected;
    if (status == 429 || status >= 500) out.result = sessions::UploadPoll::retryable_error;
    else if (status >= 200 && status < 300 &&
             (provider != Provider::wardrift || status == 200) && accepted_json(provider, body, out.duplicate)) {
        out.result = sessions::UploadPoll::success; out.failure = Failure::none;
    }
    return out;
}
} // namespace field::upload
