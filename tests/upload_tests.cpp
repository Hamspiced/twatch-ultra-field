// SPDX-License-Identifier: GPL-3.0-only
#include "wardrive_upload/upload.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <new>
#include <string>

namespace {
using namespace field;
using namespace upload;
std::size_t checks{0};
std::atomic<std::size_t> allocations{0};
void check(bool condition, const char* expression, int line) {
    ++checks;
    if (!condition) { std::cerr << line << ": " << expression << '\n'; std::exit(1); }
}

#define CHECK(x) check((x), #x, __LINE__)
template<std::size_t N> void assign(std::array<char, N>& destination, const char* text) {
    CHECK(std::strlen(text) < N);
    destination.fill(0); std::strcpy(destination.data(), text);
}
Config configuration(Provider provider = Provider::wigle) {
    Config c;
    c.provider = provider;
    assign(c.api_name, "fixture-name"); assign(c.api_token, "fixture-token");
    assign(c.api_key, "fixture-key");
    assign(c.ca_pem, "-----BEGIN CERTIFICATE-----\nFAKE-TEST-ONLY\n-----END CERTIFICATE-----\n");
    return c;
}
std::uint32_t crc(std::string_view text) {
    std::uint32_t value = 0xffffffffU;
    for (unsigned char c : text) {
        value ^= c;
        for (unsigned n = 0; n < 8; ++n) value = (value & 1) ? (value >> 1) ^ 0xedb88320U : value >> 1;
    }
    return ~value;
}
sessions::FrozenFile manifest(std::string_view text) {
    sessions::FrozenFile f;
    assign(f.path, "/session-0000000000000001.csv"); f.bytes = text.size(); f.crc32 = crc(text);
    return f;
}
std::string response(unsigned status, std::string_view body) {
    return "HTTP/1.1 " + std::to_string(status) + " Fixture\r\nContent-Type: application/json\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n" + std::string(body);
}
struct File : FrozenReader {
    std::string bytes;
    std::size_t offset{0}, chunk{31};
    unsigned opens{0}, rewinds{0}, closes{0};
    bool allow_open{true}, pending{false}, fail{false}, mutate{false}, eof_with_data{false};
    explicit File(std::string text) : bytes(std::move(text)) {}
    bool open(const sessions::FrozenFile&) override { ++opens; offset = 0; return allow_open; }
    Read read(std::uint8_t* out, std::size_t bound) override {
        if (fail) return {0, IoState::error};
        if (pending) return {0, IoState::pending};
        const auto count = std::min({bytes.size() - offset, bound, chunk});
        if (count) std::memcpy(out, bytes.data() + offset, count);
        offset += count;
        return {count, count == 0 || (eof_with_data && offset == bytes.size()) ? IoState::eof : IoState::data};
    }
    bool rewind() override { offset = 0; ++rewinds; if (mutate) bytes[0] ^= 1; return true; }
    void close() override { ++closes; }
};
struct Channel : TlsChannel {
    std::array<std::uint8_t, 32768> sent{};
    std::size_t used{0}, offset{0}, write_chunk{17}, read_chunk{13};
    std::string incoming{response(200, "{\"success\":true}")};
    unsigned connects{0}, closes{0};
    bool allow_connect{true}, fail_write{false}, fail_read{false}, pending{false};
    bool connect(const char* host, const char* ca, std::uint32_t ms) override {
        ++connects;
        CHECK(std::string_view(host) == "api.wigle.net" || std::string_view(host) == "wdgwars.pl");
        CHECK(std::string_view(ca).find("BEGIN CERTIFICATE") != std::string_view::npos);
        CHECK(ms > 0 && ms <= 10000);
        return allow_connect;
    }
    std::size_t write(const std::uint8_t* data, std::size_t count) override {
        if (fail_write) return 0;
        count = std::min(count, write_chunk);
        CHECK(count <= 512 && used + count <= sent.size());
        std::copy_n(data, count, sent.data() + used); used += count;
        return count;
    }
    Read read(std::uint8_t* data, std::size_t bound) override {
        if (fail_read) return {0, IoState::error};
        if (pending) return {0, IoState::pending};
        const auto count = std::min({bound, read_chunk, incoming.size() - offset});
        if (count) std::memcpy(data, incoming.data() + offset, count);
        offset += count;
        return {count, count == 0 ? IoState::eof : IoState::data};
    }
    void close() override { ++closes; }
};
std::uint64_t clock_now(void* pointer) { return *static_cast<std::uint64_t*>(pointer); }
constexpr Gates enabled{true, true, true, true, true};
void run(Transport& transport, std::uint64_t& now) {
    for (unsigned i = 0; i < 10000; ++i) {
        ++now;
        if (transport.poll() != sessions::UploadPoll::pending) return;
    }
    CHECK(false);
}
void request_gates() {
    auto c = configuration();
    auto f = manifest("csv");
    Request r;
    CHECK(build_request(c, f, r));
    CHECK(std::string_view(r.headers.data()).find("POST /api/v2/file/upload HTTP/1.1") == 0);
    CHECK(std::string_view(r.headers.data()).find("Authorization: Basic Zml4dHVyZS1uYW1lOmZpeHR1cmUtdG9rZW4=") != std::string_view::npos);
    CHECK(r.content_length == f.bytes + r.preamble_size + r.trailer_size);
    c.donate = true; CHECK(build_request(c, f, r));
    CHECK(std::string_view(r.preamble.data()).find("name=\"donate\"\r\n\r\non") != std::string_view::npos);
    c.provider = Provider::wdgwars; CHECK(build_request(c, f, r));
    CHECK(std::string_view(r.headers.data()).find("X-API-Key: fixture-key") != std::string_view::npos);
    CHECK(std::string_view(r.headers.data()).find("Authorization") == std::string_view::npos);
    CHECK(std::string_view(r.preamble.data()).find("donate") == std::string_view::npos);
    assign(c.api_key, "bad\r\nheader"); CHECK(!build_request(c, f, r));
    c = configuration(); assign(c.api_name, "bad:name"); CHECK(!build_request(c, f, r));
    c = configuration(); c.ca_pem.fill(0); CHECK(!build_request(c, f, r));
    c = configuration(); assign(f.path, "/x\".csv"); CHECK(!build_request(c, f, r));
    assign(f.path, "/../x.csv"); CHECK(!build_request(c, f, r));
    assign(f.path, "/x\r\n.csv"); CHECK(!build_request(c, f, r));
}
void acceptance_parser() {
    for (auto provider : {Provider::wigle, Provider::wdgwars}) {
        const std::string key = provider == Provider::wigle ? "success" : "ok";
        const auto good = "{\"" + key + "\":true,\"results\":[{\"transid\":\"fixture\"}]}";
        CHECK(parse_response(provider, response(200, good)).result == sessions::UploadPoll::success);
        for (const auto& body : {"{}", "[]", "true", "{\"success\":\"true\"}", "{\"ok\":false}",
             "{\"nested\":{\"success\":true}}", "{\"success\":true,\"success\":false}",
             "{\"success\":true}garbage", "{\"success\":true,}", "{\"success\":tru}",
             "{\"success\":true,\"\\u0073uccess\":false}"}) {
            CHECK(parse_response(provider, response(200, body)).result != sessions::UploadPoll::success);
        }
        for (unsigned code : {400U, 401U, 403U, 404U, 408U, 302U})
            CHECK(parse_response(provider, response(code, good)).result == sessions::UploadPoll::fatal_error);
        for (unsigned code : {429U, 500U, 502U, 503U})
            CHECK(parse_response(provider, response(code, "")).result == sessions::UploadPoll::retryable_error);
    }
    CHECK(parse_response(Provider::wigle,
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n10\r\n{\"success\":true}\r\n0\r\n\r\n").result == sessions::UploadPoll::success);
    for (const auto& raw : {
        "HTTP/1.1 200 OK\r\nContent-Length: 16\r\nContent-Length: 16\r\n\r\n{\"success\":true}",
        "HTTP/1.1 200 OK\r\nContent-Length: 15\r\n\r\n{\"success\":true}",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nContent-Length: 16\r\n\r\n{\"success\":true}",
        "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nfffffff\r\nx",
        "HTTP/1.1 200 OK\r\nContent-Encoding: gzip\r\n\r\n{\"success\":true}"})
        CHECK(parse_response(Provider::wigle, raw).result != sessions::UploadPoll::success);
}
void verified_exchange() {
    std::string body = "MAC,SSID\r\n";
    body.append(1400, 'a'); body[300] = '\0';
    for (bool eof_with_data : {false, true}) {
        File file(body); file.eof_with_data = eof_with_data;
        Channel channel;
        auto config = configuration(); config.donate = true;
        const auto f = manifest(body);
        std::uint64_t now = 0;
        Transport transport(config, file, channel, clock_now, &now);
        transport.gates(enabled);
        CHECK(transport.begin(f));
        CHECK(channel.connects == 0);
        const auto before = allocations.load();
        run(transport, now);
        CHECK(allocations.load() == before);
        CHECK(transport.outcome().result == sessions::UploadPoll::success);
        transport.cancel();
        CHECK(transport.outcome().result == sessions::UploadPoll::success);
        CHECK(file.rewinds == 1 && file.closes == 1 && channel.closes == 1);
        Request request;
        CHECK(build_request(config, f, request));
        std::string expected(request.headers.data(), request.header_size);
        expected.append(request.preamble.data(), request.preamble_size);
        expected += body; expected.append(request.trailer.data(), request.trailer_size);
        CHECK(channel.used == expected.size());
        CHECK(std::equal(expected.begin(), expected.end(), channel.sent.begin(),
                         [](char a, std::uint8_t b) { return static_cast<std::uint8_t>(a) == b; }));
    }
}
void faults() {
    const std::string body = "fixture,csv\n";
    auto f = manifest(body);
    std::uint64_t now = 0;
    {
        File file(body); Channel channel; Transport t(configuration(), file, channel, clock_now, &now);
        CHECK(t.begin(f)); CHECK(t.poll() == sessions::UploadPoll::fatal_error);
        CHECK(t.outcome().failure == Failure::ownership && file.opens == 0);
    }
    for (unsigned fault = 0; fault < 9; ++fault) {
        File file(body); Channel channel;
        auto frozen = f;
        Transport t(configuration(), file, channel, clock_now, &now); t.gates(enabled);
        if (fault == 0) ++frozen.crc32;
        if (fault == 1) ++frozen.bytes;
        if (fault == 2) --frozen.bytes;
        if (fault == 3) file.fail = true;
        if (fault == 4) channel.allow_connect = false;
        if (fault == 5) channel.fail_write = true;
        if (fault == 6) channel.fail_read = true;
        if (fault == 7) file.mutate = true;
        if (fault == 8) channel.incoming = response(200, "{\"success\":false}");
        CHECK(t.begin(frozen)); run(t, now);
        CHECK(t.outcome().result != sessions::UploadPoll::success);
        if (fault <= 3) CHECK(channel.connects == 0 && channel.used == 0);
        if (fault == 5 || fault == 6 || fault == 7) CHECK(t.outcome().delivery_ambiguous);
        CHECK(file.closes == 1);
    }
    {
        File file(body); file.pending = true; Channel channel;
        Transport t(configuration(), file, channel, clock_now, &now); t.gates(enabled);
        CHECK(t.begin(f)); now += 10000;
        CHECK(t.poll() == sessions::UploadPoll::retryable_error && channel.connects == 0);
        CHECK(!t.outcome().delivery_ambiguous);
    }
    {
        File file(body); Channel channel;
        Transport t(configuration(), file, channel, clock_now, &now); t.gates(enabled); CHECK(t.begin(f));
        while (channel.used == 0) { ++now; t.poll(); }
        t.cancel(); CHECK(t.outcome().failure == Failure::cancelled && t.outcome().delivery_ambiguous);
        CHECK(file.closes == 1 && channel.closes == 1);
    }
    {
        File file(body); Channel channel;
        Transport t(configuration(), file, channel, clock_now, &now); t.gates(enabled); CHECK(t.begin(f));
        auto revoked = enabled; revoked.sd_exclusive = false; t.gates(revoked);
        CHECK(t.poll() == sessions::UploadPoll::fatal_error && file.closes == 1 && channel.connects == 0);
    }
}
void provider_retry_and_bounds() {
    const std::string body = "fixture,csv\n";
    const auto f = manifest(body);
    for (auto provider : {Provider::wigle, Provider::wdgwars}) {
        for (bool retry : {false, true}) {
            File file(body); Channel channel;
            channel.incoming = response(503, "{}");
            auto c = configuration(provider); c.retry_ambiguous = retry;
            std::uint64_t now = 0;
            Transport t(c, file, channel, clock_now, &now); t.gates(enabled);
            CHECK(t.begin(f)); run(t, now);
            CHECK(t.outcome().retryable && t.outcome().delivery_ambiguous);
            CHECK(t.outcome().retry_suppressed == !retry);
            CHECK(t.outcome().result == (retry ? sessions::UploadPoll::retryable_error : sessions::UploadPoll::fatal_error));
        }
    }
    {
        File file(body); Channel channel; channel.incoming = response(201, "{\"ok\":true,\"imported\":1}");
        std::uint64_t now = 0;
        Transport t(configuration(Provider::wdgwars), file, channel, clock_now, &now); t.gates(enabled);
        CHECK(t.begin(f)); run(t, now);
        CHECK(t.outcome().result == sessions::UploadPoll::success && t.outcome().http_status == 201);
    }
    {
        File file(body); Channel channel; channel.incoming = response(429, "{}");
        std::uint64_t now = 0;
        Transport t(configuration(), file, channel, clock_now, &now); t.gates(enabled);
        CHECK(t.begin(f)); run(t, now);
        CHECK(t.outcome().result == sessions::UploadPoll::retryable_error && !t.outcome().delivery_ambiguous);
    }
    {
        File file(body); Channel channel; channel.incoming.assign(9000, 'x');
        std::uint64_t now = 0;
        Transport t(configuration(), file, channel, clock_now, &now); t.gates(enabled);
        CHECK(t.begin(f)); run(t, now);
        CHECK(t.outcome().failure == Failure::response_too_large && t.outcome().delivery_ambiguous);
    }
    {
        auto boundary_file = manifest(std::string(64, 'a')); boundary_file.crc32 = 0;
        Request request;
        CHECK(build_request(configuration(), boundary_file, request));
        std::string content(request.boundary.data()); content.resize(64, 'x');
        File file(content); file.chunk = 3; Channel channel;
        std::uint64_t now = 0;
        Transport t(configuration(), file, channel, clock_now, &now); t.gates(enabled);
        CHECK(t.begin(boundary_file)); run(t, now);
        CHECK(t.outcome().failure == Failure::boundary_collision && channel.connects == 0);
    }
}

void parser_fuzz() {
    std::uint32_t state = 0xabc123U;
    std::array<char, 4096> bytes{};
    for (unsigned round = 0; round < 3000; ++round) {
        for (auto& c : bytes) {
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            c = static_cast<char>(state);
        }
        const auto parsed = parse_response(Provider::wigle, std::string_view(bytes.data(), state % bytes.size()));
        CHECK(parsed.result != sessions::UploadPoll::success);
    }
}
}
void* operator new(std::size_t size) {
    if (void* p = std::malloc(size == 0 ? 1 : size)) { ++allocations; return p; }
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { ::operator delete(p); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* p) noexcept { ::operator delete(p); }
void operator delete[](void* p, std::size_t) noexcept { ::operator delete[](p); }
int main() {
    request_gates(); acceptance_parser(); verified_exchange(); faults(); parser_fuzz(); provider_retry_and_bounds();
    std::cout << checks << " deterministic checks passed; sizeof(Transport)=" << sizeof(Transport) << '\n';
}
