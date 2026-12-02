// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "credential_session/session.hpp"
#include "adapters/arduino/vault_crypto.hpp"
#include "internal_worker_task.hpp"
#include <Arduino.h>
#include <Preferences.h>
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace field::arduino {
struct VaultActorSnapshot {
    credential_session::Snapshot session;
    bool initialized = false;
    bool busy = false;
    bool lock_pending = false;
    bool worker_fault = false;
    bool persistent_available = false;
    std::uint32_t completed_request_id = 0;
    std::uint32_t stack_free_bytes = 0;
};
static_assert(std::is_trivially_copyable<VaultActorSnapshot>::value);
class NvsVaultBlobStore final : public credential_session::BlobStore {
public:
    // Worker only. The namespace contains one encrypted 960-byte "blob" only.
    credential_session::ReadStatus load(provisioning::VaultBlob&) override;
    bool store(const provisioning::VaultBlob&) override;
private:
    bool open();
    Preferences preferences_;
    bool opened_ = false;
};
// Firmware-lifetime singleton; never destroy after begin. Seed the supplied
// VaultCrypto via begin_before_radios ON THE SETUP TASK before board.begin/RF.
// This actor never seeds/reseeds entropy hardware and never disables watchdogs.
class VaultActor {
public:
    explicit VaultActor(VaultCrypto& crypto) : session_(crypto, store_) {}
    VaultActor(const VaultActor&) = delete;
    VaultActor& operator=(const VaultActor&) = delete;
    // Pass the setup task's actual begin_before_radios() result. False still
    // starts bounded RAM-only handling, never a KDF or encrypted mutation.
    bool begin(bool crypto_seeded);
    static bool safe_scheduler_configuration();
    // 0ms admission. No RTOS queue stores secret commands. On false the caller
    // retains ownership and must wipe/retry its copy. Lock replaces a pending
    // command and immediately blocks copies; an in-flight KDF finishes then locks.
    bool submit(const credential_session::Command&);
    bool snapshot(VaultActorSnapshot&) const; // 0ms metadata-only read
    // 0ms; clears on failure. Caller must cancel/wipe already-owned upload copies
    // on Lock; this actor cannot revoke credential copies outside its ownership.
    bool copy_for_upload(provisioning::Credentials&);
    bool request_retire() { worker_task_.request_retire(); worker_task_.notify(); return true; }
    bool poll_reap() { return worker_task_.poll_reap(); }
    WorkerLifecycleSnapshot lifecycle() const { return worker_task_.lifecycle(); }
    bool hold_dormant(bool hold) { worker_task_.hold_dormant(hold); worker_task_.notify(); return true; }
    AllocationSnapshot allocation_snapshot() const { return worker_task_.allocation_snapshot(); }
private:
    static void entry(void*);
    void worker();
    void publish();
    void update_busy();
    static std::atomic<bool> claimed_;
    NvsVaultBlobStore store_;
    credential_session::Session session_;
    credential_session::Mailbox mailbox_;
    StaticSemaphore_t mailbox_mutex_storage_{}, session_mutex_storage_{};
    SemaphoreHandle_t mailbox_mutex_ = nullptr, session_mutex_ = nullptr;
    StaticQueue_t snapshot_storage_{};
    alignas(4) std::array<std::uint8_t, sizeof(VaultActorSnapshot)> snapshot_bytes_{};
    QueueHandle_t snapshots_ = nullptr;
    InternalWorkerTask worker_task_;
    std::atomic<bool> initialized_{false}, busy_{false}, lock_requested_{false};
    std::atomic<bool> persistent_available_{false}, fault_{false};
    VaultActorSnapshot state_{};
};
}
