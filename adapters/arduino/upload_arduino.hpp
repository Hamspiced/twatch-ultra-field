// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "wardrive_upload/upload.hpp"
#include <NetworkClientSecure.h>
#include <array>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace field::arduino {
// Resolved addresses are injected by the network owner, avoiding an unbounded
// synchronous getaddrinfo inside upload. TLS still validates the FIXED hostname.
struct UploadAddresses {
    std::array<std::uint8_t, 4> wigle{}, wdgwars{};
};
class ArduinoTlsChannel final : public upload::TlsChannel {
public:
    explicit ArduinoTlsChannel(UploadAddresses addresses) : addresses_(addresses) {}
    bool connect(const char*, const char*, std::uint32_t) override;
    std::size_t write(const std::uint8_t*, std::size_t) override;
    upload::Read read(std::uint8_t*, std::size_t) override;
    void close() override;
private:
    NetworkClientSecure client_;
    UploadAddresses addresses_;
};
// Requires external SD mount + power lease throughout the job, plus exclusive
// filesystem ownership. Acquires only the vendor finite SPI lock per operation.
class MountedSdReader final : public upload::FrozenReader {
public:
    bool open(const sessions::FrozenFile&) override;
    upload::Read read(std::uint8_t*, std::size_t) override;
    bool rewind() override;
    void close() override;
private:
    int fd_{-1};
};
// Static-lifetime worker: start explicitly after configuration, then send bounded
// commands. No WiFi.begin/mode, SD.begin/end, PMU changes or credential logging.
// After set_gates(disabled), retain leases until quiescent()==true. Alternatively
// request_stop() and retain leases until running()==false. Task start is one-shot.
class UploadWorker {
public:
    struct View {
        sessions::FrozenFile file;
        upload::Outcome outcome;
    };
    explicit UploadWorker(upload::Transport&, sessions::UploadQueue&);
    bool start();
    bool set_gates(upload::Gates);
    bool enqueue(const sessions::Snapshot&, bool upload_policy_approved);
    bool cancel(std::uint64_t job_id);
    void request_stop() { stopping_.store(true); }
    bool running() const { return running_.load(); }
    bool quiescent() const { return quiescent_.load(); }
    std::uint64_t last_enqueued_id() const { return last_id_.load(); }
    View snapshot() const;
private:
    enum class Kind { gates, enqueue, cancel };
    struct Command {
        Kind kind{};
        upload::Gates gates{};
        sessions::Snapshot session{};
        std::uint64_t id{0};
        bool approved{false};
    };
    upload::Transport& transport_;
    sessions::UploadQueue& queue_;
    std::array<std::uint8_t, 4 * sizeof(Command)> commands_{};
    std::array<StackType_t, 4096> stack_{};
    StaticQueue_t queue_buffer_{};
    StaticTask_t task_buffer_{};
    QueueHandle_t mailbox_{nullptr};
    TaskHandle_t task_{nullptr};
    std::atomic<bool> running_{false}, stopping_{false};
    std::atomic<bool> quiescent_{true};
    std::atomic<std::uint64_t> last_id_{0};
    mutable portMUX_TYPE view_mutex_ = portMUX_INITIALIZER_UNLOCKED;
    View view_{};
    static void entry(void*);
};
std::uint64_t upload_monotonic_ms(void*);
} // namespace field::arduino
