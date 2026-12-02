// SPDX-License-Identifier: GPL-3.0-only
#include "vault_actor.hpp"
#include <esp_idf_version.h>

namespace field::arduino {
std::atomic<bool> VaultActor::claimed_{false};
namespace {
struct CommandWipe {
    credential_session::Command& command;
    ~CommandWipe() { command.clear(); }
};
}
bool NvsVaultBlobStore::open() {
    if (!opened_) opened_ = preferences_.begin("service-vault", false);
    return opened_;
}
credential_session::ReadStatus NvsVaultBlobStore::load(provisioning::VaultBlob& output) {
    output.fill(0);
    if (!open()) return credential_session::ReadStatus::Error;
    if (!preferences_.isKey("blob")) return credential_session::ReadStatus::Missing;
    if (preferences_.getBytesLength("blob") != output.size() ||
        preferences_.getBytes("blob", output.data(), output.size()) != output.size()) {
        output.fill(0);
        return credential_session::ReadStatus::Error;
    }
    return credential_session::ReadStatus::Ok;
}
bool NvsVaultBlobStore::store(const provisioning::VaultBlob& blob) {
    return open() && preferences_.putBytes("blob", blob.data(), blob.size()) == blob.size();
}
bool VaultActor::safe_scheduler_configuration() {
    // IDF5.5.4 tasks.c: tick equal-priority switch3370-3384, SMP move-to-tail
    // selection3561-3644; idle early-yield4313-4333 is optional, not time slicing.
#if defined(configUSE_PREEMPTION) && configUSE_PREEMPTION == 1 && \
    defined(configUSE_TIME_SLICING) && configUSE_TIME_SLICING == 1 && \
    defined(CONFIG_FREERTOS_HZ) && CONFIG_FREERTOS_HZ == 1000 && \
    defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && CONFIG_FREERTOS_NUMBER_OF_CORES == 2 && \
    defined(configUSE_PORT_OPTIMISED_TASK_SELECTION) && configUSE_PORT_OPTIMISED_TASK_SELECTION == 0 && \
    ESP_IDF_VERSION == ESP_IDF_VERSION_VAL(5, 5, 4)
    return true;
#else
    return false;
#endif
}
bool VaultActor::begin(bool crypto_seeded) {
    if (xPortInIsrContext() || !esp_ptr_internal(this)) return false;
    if (mailbox_mutex_) return true;
    persistent_available_.store(crypto_seeded && safe_scheduler_configuration());
    bool expected = false;
    if (!claimed_.compare_exchange_strong(expected, true)) return false;
    mailbox_mutex_ = xSemaphoreCreateMutexStatic(&mailbox_mutex_storage_);
    session_mutex_ = xSemaphoreCreateMutexStatic(&session_mutex_storage_);
    snapshots_ = xQueueCreateStatic(1, sizeof(VaultActorSnapshot), snapshot_bytes_.data(), &snapshot_storage_);
    // A CPU-bound SDK PBKDF2 must time-slice WITH core0 idle, never outrank it.
    if (!mailbox_mutex_ || !session_mutex_ || !snapshots_ ||
        !worker_task_.start(entry, "credential-vault", 20480, this, tskIDLE_PRIORITY)) {
        if (snapshots_) vQueueDelete(snapshots_);
        if (session_mutex_) vSemaphoreDelete(session_mutex_);
        if (mailbox_mutex_) vSemaphoreDelete(mailbox_mutex_);
        snapshots_ = nullptr; session_mutex_ = nullptr; mailbox_mutex_ = nullptr;
        claimed_.store(false);
        return false;
    }
    return true;
}
bool VaultActor::submit(const credential_session::Command& command) {
    if (fault_.load() && command.kind != credential_session::Kind::Lock) return false;
    if (!initialized_.load() || !mailbox_mutex_ || xSemaphoreTake(mailbox_mutex_, 0) != pdTRUE) return false;
    worker_task_.poll_reap();
    const bool locking = command.kind == credential_session::Kind::Lock;
    const auto life = worker_task_.lifecycle();
    if (locking && life.physically_reaped) {
        // Lock is bounded RAM-only wiping, never a KDF/NVS transaction. A
        // physically reaped worker cannot race this resident-state operation.
        if (xSemaphoreTake(session_mutex_, 0) != pdTRUE) { xSemaphoreGive(mailbox_mutex_); return false; }
        lock_requested_.store(true);
        mailbox_.clear(); session_.lock(); state_.session = session_.snapshot();
        state_.completed_request_id = command.request_id;
        busy_.store(false); lock_requested_.store(false);
        publish();
        xSemaphoreGive(session_mutex_); xSemaphoreGive(mailbox_mutex_);
        return true;
    }
    const bool draining_lock = locking && worker_task_.exists() && life.phase != WorkerPhase::Retiring;
    if (!draining_lock && !worker_task_.admission()) { xSemaphoreGive(mailbox_mutex_); return false; }
    const bool previously_busy = busy_.load();
    busy_.store(true);
    if (!draining_lock && !worker_task_.start(entry, "credential-vault", 20480, this, tskIDLE_PRIORITY)) {
        busy_.store(previously_busy || mailbox_.pending() || lock_requested_.load());
        xSemaphoreGive(mailbox_mutex_); return false;
    }
    const bool accepted = mailbox_.put(command);
    if (accepted) {
        busy_.store(true);
        if (command.kind == credential_session::Kind::Lock) lock_requested_.store(true);
    } else busy_.store(previously_busy || mailbox_.pending() || lock_requested_.load());
    xSemaphoreGive(mailbox_mutex_);
    if (accepted) worker_task_.notify();
    return accepted;
}
bool VaultActor::snapshot(VaultActorSnapshot& output) const {
    if (!snapshots_ || xQueuePeek(snapshots_, &output, 0) != pdTRUE) return false;
    output.busy = busy_.load();
    output.lock_pending = lock_requested_.load();
    output.worker_fault = fault_.load();
    output.persistent_available = persistent_available_.load() && !fault_.load();
    if (output.busy || output.lock_pending || output.worker_fault)
        for (auto& group : output.session.groups) group.usable = false;
    return true;
}
bool VaultActor::copy_for_upload(provisioning::Credentials& output) {
    output.clear();
    if (!initialized_.load() || busy_.load() || lock_requested_.load() || fault_.load() ||
        !session_mutex_ || xSemaphoreTake(session_mutex_, 0) != pdTRUE) return false;
    bool copied = false;
    if (!busy_.load() && !lock_requested_.load() && !fault_.load()) copied = session_.copy_for_upload(output);
    xSemaphoreGive(session_mutex_);
    // A Lock observed during this copy discards it. Already-issued upload copies
    // remain the caller's responsibility to cancel/wipe on a later Lock.
    if (busy_.load() || lock_requested_.load() || fault_.load()) { output.clear(); return false; }
    return copied;
}
void VaultActor::entry(void* self) { static_cast<VaultActor*>(self)->worker(); }
void VaultActor::publish() {
    state_.initialized = initialized_.load();
    state_.busy = busy_.load();
    state_.lock_pending = lock_requested_.load();
    state_.worker_fault = fault_.load();
    state_.persistent_available = persistent_available_.load() && !fault_.load();
    if (worker_task_.exists()) state_.stack_free_bytes = uxTaskGetStackHighWaterMark(nullptr);
    xQueueOverwrite(snapshots_, &state_); // Metadata only, never a credential DTO.
}
void VaultActor::update_busy() {
    if (xSemaphoreTake(mailbox_mutex_, pdMS_TO_TICKS(20)) != pdTRUE) return;
    // Set under admission mutex so a racing submit cannot lose its busy flag.
    busy_.store(mailbox_.pending() || lock_requested_.load());
    xSemaphoreGive(mailbox_mutex_);
}
void VaultActor::worker() {
    const auto generation = worker_task_.lifecycle().generation;
    if (!initialized_.load()) {
        try {
            session_.load(); // Once only: dormancy must retain RAM-only overlays.
        } catch (...) {
            session_.lock();
            fault_.store(true);
        }
        state_.session = session_.snapshot();
        initialized_.store(true);
    }
    worker_task_.ready(busy_.load());
    publish();
    for (;;) {
        if (xSemaphoreTake(mailbox_mutex_, pdMS_TO_TICKS(20)) == pdTRUE) {
            const bool idle = !mailbox_.pending() && !busy_.load() && !lock_requested_.load();
            if (idle) worker_task_.request_retire();
            const bool retire = idle && worker_task_.retirement_requested();
            if (retire) publish();
            xSemaphoreGive(mailbox_mutex_);
            if (retire) worker_task_.park(generation);
        }
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
        credential_session::Command command;
        CommandWipe wipe{command};
        bool have = false;
        if (xSemaphoreTake(mailbox_mutex_, pdMS_TO_TICKS(20)) == pdTRUE) {
            have = mailbox_.take(command); // Slot zeroed before mutex release.
            xSemaphoreGive(mailbox_mutex_);
        }
        if (!have) { update_busy(); publish(); continue; }
        busy_.store(true);
        if (xSemaphoreTake(session_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
            try {
                if (lock_requested_.load() || fault_.load()) {
                    session_.lock();
                    state_.session = session_.snapshot();
                }
                else {
                    const bool persistent = command.kind == credential_session::Kind::Create ||
                        command.kind == credential_session::Kind::Unlock ||
                        ((command.kind == credential_session::Kind::Edit || command.kind == credential_session::Kind::Erase) &&
                         command.storage == credential_session::Storage::EncryptedVault);
                    if (persistent && !persistent_available_.load()) {
                        state_.session = session_.snapshot();
                        state_.session.result = credential_session::Result::CryptoUnavailable;
                    } else {
                        session_.execute(command);
                        state_.session = session_.snapshot();
                    }
                }
                // Lock accepted during expensive KDF/NVS always discards its result.
                if (lock_requested_.exchange(false)) {
                    session_.lock();
                    state_.session = session_.snapshot();
                }
            } catch (...) {
                session_.lock();
                state_.session = session_.snapshot();
                fault_.store(true);
            }
            xSemaphoreGive(session_mutex_);
        } else {
            // Only a finite upload copy can hold this lock; timeout is an actor fault.
            fault_.store(true);
        }
        state_.completed_request_id = command.request_id;
        command.clear(); // Do not retain passphrase in this worker's loop frame.
        update_busy();
        worker_task_.ready(busy_.load());
        publish();
        taskYIELD();
    }
}
}
