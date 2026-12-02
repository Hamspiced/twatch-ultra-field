// SPDX-License-Identifier: GPL-3.0-only
#include "services.hpp"
#include <algorithm>
#include <charconv>
#include <cstring>

namespace field::services {
namespace {
void wipe(char* data, std::size_t count) {
    volatile char* cursor = data;
    while (count--) *cursor++ = 0;
}
bool equal_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        const auto lower = [](char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; };
        if (lower(a[i]) != lower(b[i])) return false;
    }
    return true;
}
std::string_view trim(std::string_view v) {
    while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.remove_prefix(1);
    while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.remove_suffix(1);
    return v;
}
}
Client::Client(const upload::Config& config, upload::TlsChannel& tls,
               upload::Now now, void* clock, Workspace& workspace, ServerPageCache* cache)
    : config_(config), tls_(tls), now_(now), clock_(clock), workspace_(workspace), cache_(cache) {}
Client::~Client() {
    if (busy()) finish(Status::Cancelled);
    wipe(workspace_.request.data(), workspace_.request.size());
    wipe(workspace_.response.data(), workspace_.response.size());
}
bool Client::allowed() const {
    return gates_.enabled && gates_.network_connected && gates_.wifi_exclusive &&
        gates_.system_utc_trusted && gates_.dns_ready && gates_.credential_lease &&
        gates_.generation == query_.generation && query_.generation != 0 &&
        gates_.page_access.credential_epoch == request_access_.credential_epoch &&
        gates_.page_access.privacy_revision == request_access_.privacy_revision &&
        (config_.sdk_trust_bundle ||
         (config_.ca_pem[0] && std::memchr(config_.ca_pem.data(), 0, config_.ca_pem.size()))) &&
        config_.call_timeout_ms > 0 && config_.call_timeout_ms <= 10000 &&
        config_.idle_timeout_ms >= config_.call_timeout_ms &&
        config_.total_timeout_ms >= config_.idle_timeout_ms &&
        (!cache_ || (request_access_.credential_epoch && request_access_.privacy_revision));
}
bool Client::local_allowed() const {
    return cache_ && gates_.enabled && gates_.credential_lease && query_.generation &&
        gates_.generation == query_.generation && config_.provider == provider(query_.operation) &&
        request_access_.credential_epoch && request_access_.privacy_revision &&
        gates_.page_access.credential_epoch == request_access_.credential_epoch &&
        gates_.page_access.privacy_revision == request_access_.privacy_revision;
}
bool Client::begin(const Query& query) {
    if (busy()) return false;
    query_ = query;
    request_access_ = gates_.page_access;
    if (cache_ && !query.local_page.snapshot_token) cache_->invalidate();
    reset_result(workspace_.result);
    auto& out = workspace_.result;
    out.provider = provider(query.operation);
    out.operation = query.operation;
    out.generation = query.generation;
    if (query.local_page.snapshot_token) {
        if (!local_allowed() || !cache_->valid_for(query, request_access_)) {
            finish(Status::Denied); return false;
        }
        if (!decode_response(query, {}, workspace_.result, cache_, request_access_)) {
            const auto status = workspace_.result.status;
            finish(status == Status::TooLarge || status == Status::Denied ? status : Status::InvalidResponse);
            return false;
        }
        finish(Status::Success);
        return true;
    }
    if (query.operation == Operation::wardrift_statistics) { finish(Status::Unsupported); return false; }
    if (!now_ || !allowed()) { finish(Status::Denied); return false; }
    if (!build_request(query_, config_, workspace_.request.data(), workspace_.request.size(), request_size_)) {
        finish(Status::InvalidQuery); return false;
    }
    sent_ = received_ = 0;
    started_ = progress_ = now_(clock_);
    workspace_.result.status = Status::Pending;
    phase_ = Phase::Connect;
    return true;
}
void Client::finish(Status status) {
    tls_.close();
    phase_ = Phase::Idle;
    if (status != Status::Success) {
        if (cache_) cache_->invalidate();
        const auto http = workspace_.result.http_status;
        reset_result(workspace_.result);
        workspace_.result.provider = provider(query_.operation);
        workspace_.result.operation = query_.operation;
        workspace_.result.generation = query_.generation;
        workspace_.result.http_status = http;
    }
    workspace_.result.status = status;
    wipe(workspace_.request.data(), workspace_.request.size());
    wipe(workspace_.response.data(), workspace_.response.size());
}
void Client::cancel(std::uint64_t generation) {
    if (generation == query_.generation && (busy() || cache_)) finish(Status::Cancelled);
}
Status Client::poll() {
    if (!busy()) return workspace_.result.status;
    if (!allowed()) { finish(Status::Cancelled); return workspace_.result.status; }
    const auto now = now_(clock_);
    if (now < started_ || now < progress_ || now - started_ >= config_.total_timeout_ms ||
        now - progress_ >= config_.idle_timeout_ms) {
        finish(Status::Timeout); return workspace_.result.status;
    }
    switch (phase_) {
    case Phase::Connect: {
        const auto host = provider(query_.operation) == upload::Provider::wigle ? "api.wigle.net" : "wdgwars.pl";
        if (!tls_.connect(host, config_.sdk_trust_bundle ? nullptr : config_.ca_pem.data(),
                          config_.call_timeout_ms)) finish(Status::NetworkError);
        else { phase_ = Phase::Write; progress_ = now; }
        break;
    }
    case Phase::Write: {
        const auto count = std::min<std::size_t>(512, request_size_ - sent_);
        const auto wrote = tls_.write(reinterpret_cast<const std::uint8_t*>(workspace_.request.data() + sent_), count);
        if (wrote > count) { finish(Status::NetworkError); break; }
        if (wrote) { sent_ += wrote; progress_ = now; }
        if (sent_ == request_size_) {
            wipe(workspace_.request.data(), workspace_.request.size());
            phase_ = Phase::Read;
        }
        break;
    }
    case Phase::Read: {
        const auto capacity = std::min<std::size_t>(512, workspace_.response.size() - received_);
        if (!capacity) { finish(Status::TooLarge); break; }
        const auto read = tls_.read(reinterpret_cast<std::uint8_t*>(workspace_.response.data() + received_), capacity);
        if (read.bytes > capacity || (read.state == upload::IoState::pending && read.bytes)) {
            finish(Status::NetworkError); break;
        }
        received_ += read.bytes;
        if (read.bytes) progress_ = now;
        if (read.state == upload::IoState::error) finish(Status::NetworkError);
        else if (read.state == upload::IoState::eof) response();
        break;
    }
    default: break;
    }
    return workspace_.result.status;
}
Status Client::response() {
    const auto invalid = [&] { finish(Status::InvalidResponse); return workspace_.result.status; };
    auto raw = std::string_view(workspace_.response.data(), received_);
    const auto header_end = raw.find("\r\n\r\n"), status_end = raw.find("\r\n");
    if (header_end == std::string_view::npos || header_end > 4096 || status_end < 12 ||
        status_end == std::string_view::npos || raw.substr(0, 7) != "HTTP/1." ||
        (raw[7] != '0' && raw[7] != '1') || raw[8] != ' ') return invalid();
    unsigned code = 0;
    const auto parsed = std::from_chars(raw.data() + 9, raw.data() + 12, code);
    if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + 12 || code < 100 || code > 599 ||
        (status_end > 12 && raw[12] != ' ')) return invalid();
    workspace_.result.http_status = code;
    bool has_length = false, chunked = false, content_type = false;
    std::size_t length = 0;
    for (auto at = status_end + 2; at < header_end;) {
        const auto end = raw.find("\r\n", at);
        if (end == std::string_view::npos || end > header_end) return invalid();
        const auto line = raw.substr(at, end - at);
        const auto colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0 || line.front() == ' ' || line.front() == '\t')
            return invalid();
        const auto name = line.substr(0, colon), value = trim(line.substr(colon + 1));
        for (const unsigned char c : name)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '-')) return invalid();
        for (const unsigned char c : value) if ((c < 32 && c != '\t') || c == 127) return invalid();
        if (equal_ci(name, "Content-Length")) {
            if (has_length) return invalid();
            const auto n = std::from_chars(value.data(), value.data() + value.size(), length);
            if (n.ec != std::errc{} || n.ptr != value.data() + value.size()) return invalid();
            has_length = true;
        } else if (equal_ci(name, "Transfer-Encoding")) {
            if (chunked || !equal_ci(value, "chunked")) return invalid();
            chunked = true;
        } else if (equal_ci(name, "Content-Encoding") && !equal_ci(value, "identity")) return invalid();
        else if (equal_ci(name, "Content-Type")) {
            if (content_type || !equal_ci(trim(value.substr(0, value.find(';'))), "application/json"))
                return invalid();
            content_type = true;
        }
        at = end + 2;
    }
    if (has_length && chunked) return invalid();
    if (code < 200 || code >= 300) { finish(Status::HttpError); return workspace_.result.status; }
    if (!content_type) return invalid();
    auto body = raw.substr(header_end + 4);
    std::size_t used = 0;
    if (chunked) {
        while (true) {
            const auto end = body.find("\r\n");
            if (end == std::string_view::npos || !end || end > 8) return invalid();
            std::size_t count;
            const auto n = std::from_chars(body.data(), body.data() + end, count, 16);
            if (n.ec != std::errc{} || n.ptr != body.data() + end) return invalid();
            body.remove_prefix(end + 2);
            if (!count) { if (body != "\r\n") return invalid(); break; }
            if (count > body.size() || body.size() - count < 2 || body.substr(count, 2) != "\r\n")
                return invalid();
            std::memmove(workspace_.response.data() + used, body.data(), count);
            used += count;
            body.remove_prefix(count + 2);
        }
        body = {workspace_.response.data(), used};
    } else if (has_length && length != body.size()) return invalid();
    if (!allowed()) { finish(Status::Cancelled); return workspace_.result.status; }
    if (!decode_response(query_, body, workspace_.result, cache_, request_access_)) {
        const auto status = workspace_.result.status;
        if (status == Status::TooLarge || status == Status::Denied || status == Status::InvalidQuery) {
            finish(status); return workspace_.result.status;
        }
        return invalid();
    }
    finish(Status::Success);
    return workspace_.result.status;
}
}
