// SPDX-License-Identifier: GPL-3.0-only
#include "services.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace field::services {
namespace {
template<std::size_t N> std::optional<std::string_view> bounded(const std::array<char, N>& text) {
    const auto* end = static_cast<const char*>(std::memchr(text.data(), 0, N));
    if (!end) return {};
    return std::string_view(text.data(), static_cast<std::size_t>(end - text.data()));
}
bool printable(std::string_view text) {
    for (const unsigned char c : text) if (c < 32 || c > 126) return false;
    return true;
}
struct Builder {
    char* data;
    std::size_t capacity, size = 0;
    bool append(std::string_view text) {
        if (!data || text.size() >= capacity - size) return false;
        std::copy(text.begin(), text.end(), data + size);
        size += text.size();
        data[size] = 0;
        return true;
    }
    bool number(std::uint32_t number) {
        std::array<char, 16> text{};
        const auto size = std::snprintf(text.data(), text.size(), "%lu", static_cast<unsigned long>(number));
        return size > 0 && append({text.data(), static_cast<std::size_t>(size)});
    }
    bool encoded(std::string_view text) {
        constexpr char hex[] = "0123456789ABCDEF";
        for (const unsigned char c : text) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
                const char byte = static_cast<char>(c);
                if (!append({&byte, 1})) return false;
            } else {
                const char escaped[] = {'%', hex[c >> 4], hex[c & 15]};
                if (!append({escaped, 3})) return false;
            }
        }
        return true;
    }
    bool basic(std::string_view name, std::string_view token) {
        constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        const auto length = name.size() + 1 + token.size();
        const auto get = [&](std::size_t at) -> unsigned char {
            return at < name.size() ? name[at] : at == name.size() ? ':' : token[at - name.size() - 1];
        };
        for (std::size_t i = 0; i < length; i += 3) {
            const auto a = get(i);
            const auto b = i + 1 < length ? get(i + 1) : 0;
            const auto c = i + 2 < length ? get(i + 2) : 0;
            const char encoded[] = {alphabet[a >> 2], alphabet[((a & 3) << 4) | (b >> 4)],
                i + 1 < length ? alphabet[((b & 15) << 2) | (c >> 6)] : '=',
                i + 2 < length ? alphabet[c & 63] : '='};
            if (!append({encoded, 4})) return false;
        }
        return true;
    }
};
}
upload::Provider provider(Operation operation) {
    if (operation == Operation::wdgw_me || operation == Operation::wdgw_leaderboard)
        return upload::Provider::wdgwars;
    return operation == Operation::wardrift_statistics ? upload::Provider::wardrift : upload::Provider::wigle;
}
bool build_request(const Query& query, const upload::Config& config, char* data,
                   std::size_t capacity, std::size_t& size) {
    size = 0;
    bool completed = false;
    struct Guard {
        char* data;
        std::size_t capacity;
        const bool& completed;
        ~Guard() {
            if (completed || !data) return;
            volatile char* cursor = data;
            for (std::size_t i = 0; i < capacity; ++i) cursor[i] = 0;
        }
    } guard{data, capacity, completed};
    if (data && capacity) data[0] = 0;
    if (!data || !capacity || !query.generation || query.local_page.snapshot_token ||
        query.local_page.row_offset || query.page_size < 1 || query.page_size > 20 ||
        query.operation > Operation::wardrift_statistics || query.operation == Operation::wardrift_statistics ||
        query.board > Board::Cells || config.provider != provider(query.operation) ||
        query.offset > 1000000000U) return false;
    const auto cursor = bounded(query.cursor), group = bounded(query.group);
    const auto name = bounded(config.api_name), token = bounded(config.api_token), key = bounded(config.api_key);
    if (!cursor || !group || !name || !token || !key || !printable(*cursor) || !printable(*group)) return false;
    const bool wigle = provider(query.operation) == upload::Provider::wigle;
    if ((wigle && (name->empty() || token->empty() || !printable(*name) || !printable(*token) ||
                   name->find(':') != std::string_view::npos)) ||
        (!wigle && (key->empty() || !printable(*key)))) return false;
    Builder b{data, capacity};
    bool ok = b.append("GET ");
    switch (query.operation) {
    case Operation::wigle_search:
        ok = ok && b.append("/api/v2/network/search?onlymine=true&resultsPerPage=") &&
             b.number(std::min<unsigned>(8, query.page_size));
        if (!cursor->empty()) ok = ok && b.append("&searchAfter=") && b.encoded(*cursor);
        if (query.bounds) {
            const auto& v = *query.bounds;
            if (!std::isfinite(v.south) || !std::isfinite(v.north) || !std::isfinite(v.west) ||
                !std::isfinite(v.east) || v.south < -90 || v.north > 90 || v.south > v.north ||
                v.west < -180 || v.east > 180 || v.west > v.east) return false;
            std::array<char, 192> text{};
            const auto n = std::snprintf(text.data(), text.size(),
                "&latrange1=%.7f&latrange2=%.7f&longrange1=%.7f&longrange2=%.7f",
                v.south, v.north, v.west, v.east);
            ok = ok && n > 0 && static_cast<std::size_t>(n) < text.size() &&
                 b.append({text.data(), static_cast<std::size_t>(n)});
        }
        break;
    case Operation::wigle_user: ok = ok && b.append("/api/v2/stats/user"); break;
    case Operation::wigle_standings:
        if (query.board != Board::AllTime && query.board != Board::Month) return false;
        ok = ok && b.append("/api/v2/stats/standings?sort=") &&
             b.append(query.board == Board::Month ? "monthcount" : "discovered") &&
             b.append("&pagestart=") && b.number(query.offset) && b.append("&pageend=") &&
             b.number(query.offset + std::min<unsigned>(8, query.page_size) - 1);
        break;
    case Operation::wigle_groups: ok = ok && b.append("/api/v2/stats/group"); break;
    case Operation::wigle_members:
        if (group->empty()) return false;
        ok = ok && b.append("/api/v2/group/groupMembers?groupid=") && b.encoded(*group);
        break;
    case Operation::wdgw_me: ok = ok && b.append("/api/me"); break;
    case Operation::wdgw_leaderboard: ok = ok && b.append("/api/leaderboard"); break;
    default: return false;
    }
    ok = ok && b.append(wigle ? " HTTP/1.1\r\nHost: api.wigle.net\r\nAuthorization: Basic "
                             : " HTTP/1.1\r\nHost: wdgwars.pl\r\nX-API-Key: ");
    ok = ok && (wigle ? b.basic(*name, *token) : b.append(*key));
    ok = ok && b.append("\r\nAccept: application/json\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n");
    if (!ok) return false;
    size = b.size;
    completed = true;
    return true;
}
}
