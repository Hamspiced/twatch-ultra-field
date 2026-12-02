// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "sd_filesystem.hpp"
#include "internal_worker_task.hpp"
#include "psram_payload_queue.hpp"
#include <Arduino.h>
#include <atomic>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <optional>
#include <type_traits>

namespace field::arduino {
enum class WorkStep : std::uint8_t { Pending, Done, Error };
enum class SdWorkState : std::uint8_t { Idle, Pending, Running, Closing, Done, Cancelled, Failed };
struct SdWorkRequest {
    std::uint32_t id = 0;
    void* context = nullptr;
    WorkStep (*step)(void*, unsigned budget) = nullptr;
    bool (*close)(void*, bool cancelled) = nullptr;
};
struct SdWorkSnapshot {
    std::uint32_t id = 0, worker_generation = 0, media_generation = 0;
    SdWorkState state = SdWorkState::Idle;
    bool closed = true;
};
struct SdWorkerSnapshot {
    sessions::Snapshot session;
    std::uint64_t dropped_ingress = 0, invalid_records = 0, open_failures = 0;
    std::uint32_t producer_dropped = 0, queued = 0, stack_free_bytes = 0;
    bool initialized = false, worker_fault = false, resources_held = false;
    bool command_pending = false, responsive = false;
    bool canonical_enabled = false, canonical_pending = false;
    bool canonical_close_pending = false;
    std::uint64_t canonical_written = 0, canonical_failures = 0;
};
// Firmware-lifetime singleton; board outlives this object. begin after board.begin.
// Exactly one serialized application task produces commands/filtered observations.
// All SessionService/Filesystem/SD-power calls run on the private worker only.
class SdSessionWorker {
public:
    explicit SdSessionWorker(UltraBoard& board) : board_(board), power_(board), fs_(board, power_, 0) {}
    SdSessionWorker(const SdSessionWorker&) = delete;
    SdSessionWorker& operator=(const SdSessionWorker&) = delete;
    bool begin();
    using RecordObserver = WorkStep (*)(void*, std::uint64_t actual_run_id, const wardrive::Observation&);
    using RecordObserverClose = bool (*)(void*);
    bool set_record_observer(void* context, RecordObserver observer, RecordObserverClose close = nullptr) {
        if (xPortInIsrContext() || snapshots_ || !observer) return false;
        observer_context_ = context; record_observer_ = observer; observer_close_ = close; return true;
    }
    // True means queued, not opened/durable. Observe copied session state for ACK.
    bool request_open(std::uint64_t initial_id);
    bool record(const wardrive::Observation& already_filtered);
    bool request_close(); // Drain ingress before requesting service close.
    void request_abort(); // Non-droppable; may leave an unsealed journal.
    bool snapshot(SdWorkerSnapshot& output) const;
    // Task callbacks run on this worker, never GUI. They may take finite SPI
    // locks per I/O operation, but MUST NOT mount/unmount SD or retain SPI locks.
    // Context remains owned by the caller until matching work_snapshot.closed.
    bool submit_work(const SdWorkRequest&);
    void cancel_work(std::uint32_t id = 0); // Zero cancels whichever request is owned.
    bool work_snapshot(SdWorkSnapshot&) const;
    bool request_retire() {
        accepting_.store(false); close_.store(true); worker_task_.request_retire();
        return true;
    }
    bool poll_reap() { return worker_task_.poll_reap(); }
    WorkerLifecycleSnapshot lifecycle() const { return worker_task_.lifecycle(); }
    bool hold_dormant(bool hold) {
        worker_task_.hold_dormant(hold);
        if (hold) request_retire();
        return true;
    }
    AllocationSnapshot allocation_snapshot() const { return worker_task_.allocation_snapshot(); }
    bool try_upload_hold_idle() {
        if (!initialized_.load() || abort_.load() || external_hold_.load() || work_owned_.load()) return false;
        auto idle = Admission::Idle;
        if (!admission_.compare_exchange_strong(idle, Admission::Held)) return false;
        external_hold_.store(true); external_ack_.store(false);
        accepting_.store(false); close_.store(true);
        if (worker_task_.lifecycle().physically_reaped ||
            worker_task_.lifecycle().retirement_ack) external_ack_.store(true);
        return true;
    }
    void request_upload_hold() {
        external_hold_.store(true); accepting_.store(false); close_.store(true);
        auto idle = Admission::Idle;
        admission_.compare_exchange_strong(idle, Admission::Held);
        if (initialized_.load() && (worker_task_.lifecycle().physically_reaped ||
            worker_task_.lifecycle().retirement_ack)) external_ack_.store(true);
    }
    bool upload_hold_acknowledged() const { return external_ack_.load(); }
    void release_upload_hold() {
        external_hold_.store(false); external_ack_.store(false);
        auto held = Admission::Held;
        admission_.compare_exchange_strong(held, Admission::Idle);
    }
private:
    enum class Admission : std::uint8_t { Idle, Pending, Active, Held, Working };
    static constexpr std::size_t ingress_capacity = 16, service_capacity = 8, text_capacity = 256;
    struct Open { std::uint64_t id = 0; std::uint32_t generation = 0; };
    struct WorkCommand { SdWorkRequest request; std::uint32_t generation = 0; };
    class SessionFilesystem final : public sessions::Filesystem {
    public:
        explicit SessionFilesystem(SdSessionWorker& owner) : owner_(owner) {}
        bool lock(std::uint32_t timeout) override { return owner_.fs_.lock(timeout); }
        void unlock() override { owner_.fs_.unlock(); }
        bool mount() override { return owner_.fs_.mount(); }
        bool present() override { return owner_.fs_.present(); }
        sessions::OpenResult open_unique(const char* a, const char* b) override { return owner_.fs_.open_unique(a, b); }
        std::size_t write(sessions::FileKind k, const std::uint8_t* p, std::size_t n) override { return owner_.fs_.write(k, p, n); }
        bool seal() override;
        void abort_close() override;
    private:
        SdSessionWorker& owner_;
    };
    struct Record {
        std::uint32_t generation = 0;
        wardrive::SignalType type = wardrive::SignalType::Wifi;
        std::array<char, text_capacity> key{}, name{}, auth{};
        std::uint16_t key_size = 0, name_size = 0, auth_size = 0;
        int rssi = -100;
        std::optional<int> channel, frequency;
        std::optional<unsigned> manufacturer;
        std::uint8_t source = 0;
        bool wifi_client = false;
        std::uint64_t observed_ms = 0;
        std::optional<std::int64_t> utc;
        std::optional<wardrive::Location> location;
        wardrive::ObservationMetadata metadata{};
    };
    static_assert(std::is_trivially_copyable<Record>::value);
    static_assert(std::is_trivially_copyable<SdWorkerSnapshot>::value);
    static_assert(std::is_trivially_copyable<Open>::value);
    static void entry(void*);
    static std::atomic<bool> singleton_claimed_;
    void worker();
    void discard_ingress();
    void publish();
    void consume();
    void receive_work();
    void tick_work(bool force_close);
    void publish_work();
    void observe_media();
    void tick_observer();
    void tick_observer_close();
    static void decode_record(const Record&, wardrive::Observation&);
    bool session_run_id(std::uint64_t&) const;
    UltraBoard& board_;
    SdPowerDomain power_;
    ArduinoSdFilesystem fs_;
    SessionFilesystem session_fs_{*this};
    std::optional<sessions::SessionService> service_;
    PsramPayloadQueue<Record, ingress_capacity> data_;
    StaticQueue_t open_storage_{}, snapshot_storage_{};
    alignas(4) std::array<std::uint8_t, sizeof(Open)> open_bytes_{};
    alignas(4) std::array<std::uint8_t, sizeof(SdWorkerSnapshot)> snapshot_bytes_{};
    QueueHandle_t open_ = nullptr, snapshots_ = nullptr;
    InternalWorkerTask worker_task_;
    StaticQueue_t work_command_storage_{}, work_snapshot_storage_{};
    alignas(4) std::array<std::uint8_t, sizeof(WorkCommand)> work_command_bytes_{};
    alignas(4) std::array<std::uint8_t, sizeof(SdWorkSnapshot)> work_snapshot_bytes_{};
    QueueHandle_t work_commands_ = nullptr, work_snapshots_ = nullptr;
    std::atomic<bool> work_owned_{false};
    std::atomic<std::uint32_t> work_id_{0}, cancel_work_id_{0};
    SdWorkRequest current_work_{};
    SdWorkSnapshot work_state_{};
    bool work_active_ = false, work_closing_ = false, work_handles_closed_ = false;
    bool work_cancelled_ = false, work_failed_ = false, work_mount_owned_ = false;
    std::uint32_t media_generation_ = 0;
    bool media_mounted_ = false;
    bool storage_teardown_pending_ = false;
    RecordObserver record_observer_ = nullptr;
    RecordObserverClose observer_close_ = nullptr;
    void* observer_context_ = nullptr;
    storage::ByteBuffer observer_bytes_{storage::ByteAllocator{psram_payload_allocate, psram_payload_free, nullptr}};
    Record* observer_record_ = nullptr;
    bool observer_pending_ = false;
    bool observer_close_needed_ = false, observer_close_faulted_ = false;
    std::uint64_t observer_run_id_ = 0;
    std::atomic<bool> initialized_{false}, accepting_{false};
    std::atomic<Admission> admission_{Admission::Idle};
    std::atomic<bool> close_{false}, abort_{false};
    std::atomic<bool> external_hold_{false}, external_ack_{false};
    std::atomic<std::uint32_t> generation_{0}, producer_dropped_{0}, heartbeat_{0};
    std::uint32_t current_generation_ = 0;
    SdWorkerSnapshot state_{};
};
}
