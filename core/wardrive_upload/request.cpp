// SPDX-License-Identifier: GPL-3.0-only
#include "upload.hpp"
#include <cstdio>
#include <cstring>

namespace field::upload {
namespace {
template<std::size_t N> std::string_view bounded(const std::array<char, N>& text) {
    if (text.back() != 0) return {};
    return std::string_view(text.data(), std::strlen(text.data()));
}
bool printable(std::string_view text, bool no_colon = false) {
    if (text.empty()) return false;
    for (unsigned char c : text) {
        if (c < 33 || c > 126 || (no_colon && c == ':')) return false;
    }
    return true;
}
bool safe_path(std::string_view path) {
    if (path.size() < 6 || path.front() != '/' || path.substr(path.size() - 4) != ".csv") return false;
    if (path.find("..") != std::string_view::npos) return false;
    for (char c : path.substr(1)) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return false;
    }
    return true;
}
bool pem(std::string_view value) {
    return value.substr(0, 27) == "-----BEGIN CERTIFICATE-----" &&
           value.find("-----END CERTIFICATE-----") != std::string_view::npos;
}
std::size_t base64(std::string_view value, char* out) {
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::size_t n = 0;
    for (std::size_t i = 0; i < value.size(); i += 3) {
        const unsigned a = static_cast<unsigned char>(value[i]);
        const unsigned b = i + 1 < value.size() ? static_cast<unsigned char>(value[i + 1]) : 0;
        const unsigned c = i + 2 < value.size() ? static_cast<unsigned char>(value[i + 2]) : 0;
        out[n++] = alphabet[a >> 2];
        out[n++] = alphabet[((a & 3) << 4) | (b >> 4)];
        out[n++] = i + 1 < value.size() ? alphabet[((b & 15) << 2) | (c >> 6)] : '=';
        out[n++] = i + 2 < value.size() ? alphabet[c & 63] : '=';
    }
    out[n] = 0;
    return n;
}
}
bool build_request(const Config& config, const sessions::FrozenFile& file, Request& request) {
    request = {};
    const auto path = bounded(file.path);
    if (!safe_path(path) || file.bytes == 0 || file.bytes > config.max_file_bytes ||
        config.max_file_bytes > 1024ULL * 1024 * 1024 ||
        (!config.sdk_trust_bundle && !pem(bounded(config.ca_pem))) ||
        config.call_timeout_ms == 0 || config.call_timeout_ms > 10000 ||
        config.idle_timeout_ms < config.call_timeout_ms || config.total_timeout_ms < config.idle_timeout_ms)
        return false;
    const char* endpoint = nullptr;
    std::array<char, 512> authorization{};
    if (config.provider == Provider::wigle) {
        const auto name = bounded(config.api_name), token = bounded(config.api_token);
        if (!printable(name, true) || !printable(token)) return false;
        std::array<char, 260> plain{};
        std::snprintf(plain.data(), plain.size(), "%s:%s", config.api_name.data(), config.api_token.data());
        std::array<char, 352> encoded{};
        base64(plain.data(), encoded.data());
        std::snprintf(authorization.data(), authorization.size(), "Authorization: Basic %s\r\n", encoded.data());
        // Scrub transient copies; the injected configuration remains in RAM.
        volatile char* p = plain.data();
        for (std::size_t i = 0; i < plain.size(); ++i) p[i] = 0;
        request.host = "api.wigle.net"; endpoint = "/api/v2/file/upload";
    } else if (config.provider == Provider::wdgwars || config.provider == Provider::wardrift) {
        if (!printable(bounded(config.api_key))) return false;
        std::snprintf(authorization.data(), authorization.size(), "X-API-Key: %s\r\n", config.api_key.data());
        if (config.provider == Provider::wardrift) {
            if (file.bytes > 10ULL * 1024 * 1024) return false;
            request.host = "wardrift.net"; endpoint = "/v1/ingest/signals";
        } else { request.host = "wdgwars.pl"; endpoint = "/api/upload-csv"; }
    } else return false;
    if (config.provider == Provider::wardrift) {
        request.content_length = file.bytes;
        const int headers = std::snprintf(request.headers.data(), request.headers.size(),
            "POST %s HTTP/1.1\r\nHost: %s\r\n%sAccept: application/json\r\n"
            "Content-Type: text/csv\r\nX-File-Name: %s\r\nContent-Length: %llu\r\n"
            "Connection: close\r\n\r\n", endpoint, request.host, authorization.data(),
            file.path.data() + 1, static_cast<unsigned long long>(file.bytes));
        if (headers < 0 || static_cast<std::size_t>(headers) >= request.headers.size()) return false;
        request.header_size = static_cast<std::size_t>(headers);
        return true;
    }
    std::snprintf(request.boundary.data(), request.boundary.size(), "----SessionUpload%08x%016llx",
                  file.crc32, static_cast<unsigned long long>(file.bytes));
    const char* donate = config.provider == Provider::wigle && config.donate ?
        "Content-Disposition: form-data; name=\"donate\"\r\n\r\non\r\n" : "";
    int pre = 0;
    if (*donate) pre = std::snprintf(request.preamble.data(), request.preamble.size(),
        "--%s\r\n%s", request.boundary.data(), donate);
    if (pre < 0 || static_cast<std::size_t>(pre) >= request.preamble.size()) return false;
    const int rest = std::snprintf(request.preamble.data() + pre, request.preamble.size() - pre,
        "--%s\r\nContent-Disposition: form-data; name=\"file\"; filename=\"%s\"\r\n"
        "Content-Type: text/csv\r\n\r\n", request.boundary.data(), file.path.data() + 1);
    if (rest < 0 || static_cast<std::size_t>(rest) >= request.preamble.size() - pre) return false;
    request.preamble_size = static_cast<std::size_t>(pre + rest);
    const int tail = std::snprintf(request.trailer.data(), request.trailer.size(), "\r\n--%s--\r\n", request.boundary.data());
    if (tail < 0 || static_cast<std::size_t>(tail) >= request.trailer.size()) return false;
    request.trailer_size = static_cast<std::size_t>(tail);
    request.content_length = file.bytes + request.preamble_size + request.trailer_size;
    const int headers = std::snprintf(request.headers.data(), request.headers.size(),
        "POST %s HTTP/1.1\r\nHost: %s\r\n%sAccept: application/json\r\n"
        "Content-Type: multipart/form-data; boundary=%s\r\nContent-Length: %llu\r\n"
        "Connection: close\r\n\r\n", endpoint, request.host, authorization.data(), request.boundary.data(),
        static_cast<unsigned long long>(request.content_length));
    if (headers < 0 || static_cast<std::size_t>(headers) >= request.headers.size()) return false;
    request.header_size = static_cast<std::size_t>(headers);
    return true;
}
} // namespace field::upload
