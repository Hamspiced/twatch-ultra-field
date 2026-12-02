// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "worker_memory/lifecycle.hpp"
#include "allocation_telemetry.hpp"
#include <esp_idf_version.h>
#include <esp_memory_utils.h>
#include <new>

namespace field::arduino {
using worker_memory::WorkerPhase;
using worker_memory::WorkerLifecycleSnapshot;
// Firmware-lifetime control object. Only its serialized owner starts/reaps.
// Worker parks itself after teardown; no caller may resume the parked handle.
class InternalWorkerTask {
public:
    bool start(TaskFunction_t entry, const char* name, std::uint32_t bytes,
               void* context, UBaseType_t priority) {
        if (xPortInIsrContext() || !esp_ptr_internal(this)) return false;
        poll_reap();
        if (handle_.load()) return state_.admit();
        if (!state_.admit() || !state_.start(bytes)) return false;
        stack_free_bytes_.store(0);
        last_allocation_ = sample_allocation(AllocationCheckpoint::BeforeWorkerStart, state_.generation());
        stack_ = static_cast<StackType_t*>(heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        tcb_ = static_cast<StaticTask_t*>(heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (!stack_ || !tcb_ || !esp_ptr_internal(stack_) || !esp_ptr_internal(tcb_)) {
            release(); state_.start_failed(); return false;
        }
        new (tcb_) StaticTask_t{};
        const auto task = xTaskCreateStaticPinnedToCore(entry, name, bytes, context, priority, stack_, tcb_, 0);
        if (!task) { release(); state_.start_failed(); return false; }
        handle_.store(task);
        last_allocation_ = sample_allocation(AllocationCheckpoint::AfterWorkerStart, state_.generation());
        return true;
    }
    bool request_retire() { return state_.request_retire(); }
    bool hold_dormant(bool hold) { return state_.hold_dormant(hold); }
    bool admission() const { return state_.admit(); }
    bool retirement_requested() const { return state_.retiring(); }
    bool exists() const { return handle_.load() != nullptr; }
    void ready(bool busy) {
        stack_free_bytes_.store(uxTaskGetStackHighWaterMark(nullptr));
        state_.ready(busy);
    }
    std::uint32_t stack_free_bytes() const { return stack_free_bytes_.load(); }
    void notify() { const auto task = handle_.load(); if (task) xTaskNotifyGive(task); }
    WorkerLifecycleSnapshot lifecycle() const { return state_.snapshot(); }
    // Call only after every stack-owned RAII object/secret has left scope.
    [[noreturn]] void park(std::uint32_t generation) {
        state_.parked(generation);
        for (;;) vTaskSuspend(nullptr);
    }
    bool poll_reap() {
        if (xPortInIsrContext() || !esp_ptr_internal(this)) return false;
        const auto task = handle_.load();
        if (!task) return state_.snapshot().physically_reaped;
        const auto generation = state_.generation();
        if (!state_.can_reap(generation) || task == xTaskGetCurrentTaskHandle() ||
            eTaskGetState(task) != eSuspended) return false;
        // IDF5.5.4 tasks.c eTaskGetState checks BOTH running cores before
        // eSuspended; vTaskDelete then synchronously unlinks a nonrunning task.
        // The task has no resume path; only this serialized owner can delete it.
        static_assert(ESP_IDF_VERSION == ESP_IDF_VERSION_VAL(5, 5, 4), "Re-audit task reaping for SDK changes");
        vTaskDelete(task);
        handle_.store(nullptr);
        release();
        state_.reaped(generation);
        last_allocation_ = sample_allocation(AllocationCheckpoint::WorkerReaped, generation);
        return true;
    }
    AllocationSnapshot allocation_snapshot() const { return last_allocation_; }
private:
    void release() {
        if (stack_) {
            auto* p = reinterpret_cast<volatile std::uint8_t*>(stack_);
            const auto bytes = state_.snapshot().stack_bytes;
            for (std::uint32_t i = 0; i < bytes; ++i) p[i] = 0;
        }
        if (tcb_) {
            auto* p = reinterpret_cast<volatile std::uint8_t*>(tcb_);
            for (std::size_t i = 0; i < sizeof(StaticTask_t); ++i) p[i] = 0;
        }
        heap_caps_free(stack_); heap_caps_free(tcb_); stack_ = nullptr; tcb_ = nullptr;
    }
    worker_memory::Lifecycle state_;
    std::atomic<TaskHandle_t> handle_{nullptr};
    StackType_t* stack_ = nullptr;
    StaticTask_t* tcb_ = nullptr;
    AllocationSnapshot last_allocation_{};
    std::atomic<std::uint32_t> stack_free_bytes_{0};
};
}
