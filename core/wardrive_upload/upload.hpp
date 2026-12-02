// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "sd_sessions/upload_queue.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace field::upload {
enum class Provider { wigle, wdgwars, wardrift };
struct Config {
    Provider provider{Provider::wigle};
    std::array<char, 129> api_name{}, api_token{};
    std::array<char, 257> api_key{};
    std::array<char, 8193> ca_pem{};
    bool donate{false};
    bool sdk_trust_bundle{false};
    bool retry_ambiguous{false};
    std::uint32_t call_timeout_ms{2000}, idle_timeout_ms{10000}, total_timeout_ms{120000};
    std::uint64_t max_file_bytes{32 * 1024 * 1024};
};
struct Gates {
    bool enabled{false}, network_connected{false}, wifi_exclusive{false};
    bool sd_exclusive{false}, system_utc_trusted{false};
};
struct Request {
    const char* host{nullptr};
    std::array<char, 64> boundary{};
    std::array<char, 2048> headers{};
    std::array<char, 512> preamble{};
    std::array<char, 96> trailer{};
    std::size_t header_size{0}, preamble_size{0}, trailer_size{0};
    std::uint64_t content_length{0};
};
bool build_request(const Config&, const sessions::FrozenFile&, Request&);
enum class IoState { data, pending, eof, error };
struct Read {
    std::size_t bytes{0};
    IoState state{IoState::error};
};
// Caller supplies already-mounted, exclusively leased SD and an immutable file
// handle. Opening MUST enforce a regular file of the frozen path; no symlinks.
class FrozenReader {
public:
    virtual ~FrozenReader() = default;
    virtual bool open(const sessions::FrozenFile&) = 0;
    virtual Read read(std::uint8_t*, std::size_t) = 0;
    virtual bool rewind() = 0;
    virtual void close() = 0;
};
class TlsChannel {
public:
    virtual ~TlsChannel() = default;
    virtual bool connect(const char* hostname, const char* ca, std::uint32_t timeout_ms) = 0;
    virtual std::size_t write(const std::uint8_t*, std::size_t) = 0;
    virtual Read read(std::uint8_t*, std::size_t) = 0;
    virtual void close() = 0;
};
enum class Failure {
    none, configuration, ownership, file_changed, file_io, boundary_collision,
    tls_or_connect, network_io, timeout, response_too_large, invalid_response,
    rejected, cancelled
};
struct Outcome {
    sessions::UploadPoll result{sessions::UploadPoll::pending};
    Failure failure{Failure::none};
    unsigned http_status{0};
    bool delivery_ambiguous{false};
    bool retryable{false}, retry_suppressed{false};
    bool duplicate{false};
};
Outcome parse_response(Provider, std::string_view raw_http);
using Now = std::uint64_t (*)(void*);
class Transport final : public sessions::UploadTransport {
public:
    Transport(Config, FrozenReader&, TlsChannel&, Now, void*);
    ~Transport();
    Transport(const Transport&) = delete;
    Transport& operator=(const Transport&) = delete;
    void gates(Gates value) { gates_ = value; }
    bool begin(const sessions::FrozenFile&) override;
    sessions::UploadPoll poll() override;
    void cancel() override;
    const Outcome& outcome() const { return outcome_; }
    const sessions::FrozenFile& frozen_file() const { return frozen_; }
private:
    enum class Phase { idle, verify, connect, headers, preamble, file, trailer, response, done };
    Config config_;
    Gates gates_;
    FrozenReader& file_;
    TlsChannel& tls_;
    Now now_;
    void* clock_;
    Request request_;
    sessions::FrozenFile frozen_;
    Outcome outcome_;
    Phase phase_{Phase::idle};
    std::array<std::uint8_t, 512> chunk_{};
    std::array<char, 64> window_{};
    std::array<char, 8192> response_{};
    std::size_t chunk_size_{0}, offset_{0}, response_size_{0}, window_size_{0};
    std::uint64_t file_bytes_{0}, started_{0}, progress_{0};
    std::uint32_t crc_{0xffffffffU};
    bool file_open_{false}, tls_open_{false}, sent_{false};
    bool allowed() const;
    void finish(sessions::UploadPoll, Failure);
    bool send(const std::uint8_t*, std::size_t);
};
} // namespace field::upload
