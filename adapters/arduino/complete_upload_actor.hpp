// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "upload_flow/flow.hpp"
#include "upload_flow/actor_operation.hpp"
#include "wardrive/privacy.hpp"
#include "internal_worker_task.hpp"
#include <Arduino.h>
#include <atomic>
#include <optional>
#include <type_traits>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace field::arduino {
class UltraBoard;
class SdSessionWorker;
// Firmware lifetime. The app suppresses new scanner/logger starts whenever
// pause_requested() is true, stops current tools, then acknowledges their idle
// state. Only the actor worker performs SD, STA, DNS and HTTP operations.
class CompleteUploadActor {
public:
    CompleteUploadActor(UltraBoard&, SdSessionWorker&, const wardrive::PrivacyPolicy&);
    bool begin();
    // Refuses while logging owns SD; explicit confirmed upload may seal logging.
    bool request_runs(std::uint64_t before_id = 0, std::uint32_t* operation_id = nullptr);
    // Storage-only selection precheck: refuses active/pending logging; no credentials.
    bool request_prepare(std::uint64_t run_id, std::uint32_t* operation_id = nullptr);
    bool upload(upload_flow::Selection, const upload_flow::Credentials&,
                std::uint32_t* operation_id = nullptr);
    void cancel() { cancel_.store(true); }
    bool pause_requested() const { return pause_.load(); }
    void acknowledge_tools_idle(bool idle) { tools_idle_.store(idle); }
    bool take_restore_request() { return restore_.exchange(false); }
    bool snapshot(upload_flow::View&) const;
    bool request_retire() { return worker_task_.request_retire(); }
    bool poll_reap() { return worker_task_.poll_reap(); }
    WorkerLifecycleSnapshot lifecycle() const { return worker_task_.lifecycle(); }
    bool hold_dormant(bool hold) { return worker_task_.hold_dormant(hold); }
    AllocationSnapshot allocation_snapshot() const { return worker_task_.allocation_snapshot(); }
    std::uint32_t stack_free_bytes() const { return worker_task_.stack_free_bytes(); }
    // Serialized owner: invalidate immediately on policy edits, then retry
    // installation only after the prior operation and worker have fully drained.
    void policy_changed(std::uint64_t actual_revision) {
        policy_ready_.store(false); published_policy_revision_.store(actual_revision);
        cancel_.store(true);
    }
    bool set_policy(const wardrive::PrivacySnapshot&);
    std::uint64_t privacy_revision() const { return published_policy_revision_.load(); }
private:
    struct Command {
        bool list{true};
        bool prepare_only{false};
        upload_flow::Selection selection{};
        upload_flow::Credentials credentials{};
        std::uint64_t before_id{0};
        std::uint64_t run_id{0};
        std::uint32_t operation_id{0};
        std::uint32_t worker_generation{0};
        std::uint64_t privacy_revision{0};
    };
    static_assert(std::is_trivially_copyable<Command>::value);
    static_assert(std::is_trivially_copyable<upload_flow::View>::value);
    struct Work;
    UltraBoard& board_;
    SdSessionWorker& logging_;
    const wardrive::PrivacyPolicy& initial_policy_; // Setup owner only; never read by worker.
    std::optional<wardrive::PrivacySnapshot> policy_;
    std::atomic<std::uint64_t> published_policy_revision_{0};
    std::atomic<bool> policy_ready_{false};
    StaticQueue_t commands_storage_{}, view_storage_{};
    alignas(4) std::array<std::uint8_t, sizeof(Command)> command_bytes_{};
    alignas(4) std::array<std::uint8_t, sizeof(upload_flow::View)> view_bytes_{};
    QueueHandle_t commands_{nullptr}, views_{nullptr};
    InternalWorkerTask worker_task_;
    std::atomic<bool> ready_{false}, busy_{false}, pause_{false}, tools_idle_{false};
    std::atomic<bool> cancel_{false}, restore_{false};
    Work* work_{nullptr};
    upload_flow::OperationSequence operations_;
    static std::atomic<bool> singleton_claimed_;
    static void entry(void*);
};
} // namespace field::arduino
