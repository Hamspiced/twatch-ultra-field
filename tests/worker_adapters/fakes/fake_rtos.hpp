// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <thread>
#include <vector>
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define tskIDLE_PRIORITY 0
#define pdMS_TO_TICKS(x) (x)
#define configUSE_PREEMPTION 1
#define configUSE_TIME_SLICING 1
#define CONFIG_FREERTOS_HZ 1000
#define CONFIG_FREERTOS_NUMBER_OF_CORES 2
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 0
using BaseType_t = int;
using UBaseType_t = unsigned;
using StackType_t = std::uint8_t;
using TaskFunction_t = void (*)(void*);
enum eTaskState { eRunning, eReady, eBlocked, eSuspended, eDeleted };
struct StaticTask_t {
    std::thread thread;
    std::atomic<eTaskState> state{eRunning};
};
using TaskHandle_t = StaticTask_t*;
struct StaticQueue_t {
    std::mutex mutex;
    std::deque<std::vector<std::uint8_t>> entries;
    std::size_t capacity = 0, size = 0;
};
using QueueHandle_t = StaticQueue_t*;
struct StaticSemaphore_t { std::timed_mutex mutex; };
using SemaphoreHandle_t = StaticSemaphore_t*;
namespace fake {
struct Park {};
inline thread_local TaskHandle_t current = nullptr;
inline thread_local bool isr = false;
inline bool task_fail = false;
inline std::atomic<bool> paused{false};
inline std::atomic<int> allocations_until_failure{-1};
inline std::mutex allocation_mutex;
struct Allocation { std::size_t bytes; unsigned caps; };
inline std::map<void*, Allocation> allocations;
inline std::atomic<unsigned> deletion_count{0}, stack_wipes{0};
inline UBaseType_t last_priority = 99;
inline std::uint32_t last_stack_bytes = 0;
inline TaskHandle_t last_task = nullptr;
inline bool fail_send = false;
}
inline bool xPortInIsrContext() { return fake::isr; }
inline TaskHandle_t xTaskGetCurrentTaskHandle() { return fake::current; }
inline TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t entry, const char*, std::uint32_t bytes,
                                                void* context, UBaseType_t priority,
                                                StackType_t* stack, StaticTask_t* task, int core) {
    assert(core == 0); assert(stack);
    if (fake::task_fail) return nullptr;
    fake::last_priority = priority; fake::last_stack_bytes = bytes; fake::last_task = task;
    task->thread = std::thread([=] {
        fake::current = task;
        while (fake::paused.load()) std::this_thread::yield();
        try { entry(context); assert(false); }
        catch (const fake::Park&) { task->state.store(eSuspended); }
    });
    return task;
}
inline void vTaskSuspend(TaskHandle_t task) {
    assert(!task); assert(fake::current);
    throw fake::Park{};
}
inline eTaskState eTaskGetState(TaskHandle_t task) { return task->state.load(); }
inline void vTaskDelete(TaskHandle_t task) {
    assert(task != fake::current && task->state.load() == eSuspended);
    task->thread.join(); task->~StaticTask_t(); ++fake::deletion_count;
}
inline void xTaskNotifyGive(TaskHandle_t) {}
inline std::uint32_t ulTaskNotifyTake(BaseType_t, std::uint32_t) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1)); return 0;
}
inline void vTaskDelay(std::uint32_t) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
inline void taskYIELD() { std::this_thread::yield(); }
inline std::uint32_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 1024; }
inline QueueHandle_t xQueueCreateStatic(std::size_t capacity, std::size_t bytes,
                                       std::uint8_t*, StaticQueue_t* q) {
    q->capacity = capacity; q->size = bytes; q->entries.clear(); return q;
}
inline BaseType_t xQueueSend(QueueHandle_t q, const void* value, std::uint32_t) {
    std::lock_guard<std::mutex> lock(q->mutex);
    if (fake::fail_send || q->entries.size() == q->capacity) return pdFALSE;
    const auto* p = static_cast<const std::uint8_t*>(value);
    q->entries.emplace_back(p, p + q->size); return pdTRUE;
}
inline BaseType_t xQueueReceive(QueueHandle_t q, void* value, std::uint32_t) {
    std::lock_guard<std::mutex> lock(q->mutex);
    if (q->entries.empty()) return pdFALSE;
    std::memcpy(value, q->entries.front().data(), q->size); q->entries.pop_front(); return pdTRUE;
}
inline BaseType_t xQueuePeek(QueueHandle_t q, void* value, std::uint32_t) {
    std::lock_guard<std::mutex> lock(q->mutex);
    if (q->entries.empty()) return pdFALSE;
    std::memcpy(value, q->entries.front().data(), q->size); return pdTRUE;
}
inline BaseType_t xQueueOverwrite(QueueHandle_t q, const void* value) {
    std::lock_guard<std::mutex> lock(q->mutex);
    q->entries.clear(); const auto* p = static_cast<const std::uint8_t*>(value);
    q->entries.emplace_back(p, p + q->size); return pdTRUE;
}
inline std::size_t uxQueueMessagesWaiting(QueueHandle_t q) {
    std::lock_guard<std::mutex> lock(q->mutex); return q->entries.size();
}
inline void xQueueReset(QueueHandle_t q) { std::lock_guard<std::mutex> lock(q->mutex); q->entries.clear(); }
inline void vQueueDelete(QueueHandle_t q) { xQueueReset(q); }
inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* storage) { return storage; }
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, std::uint32_t timeout) {
    return timeout ? s->mutex.try_lock_for(std::chrono::milliseconds(timeout)) : s->mutex.try_lock();
}
inline void xSemaphoreGive(SemaphoreHandle_t s) { s->mutex.unlock(); }
inline void vSemaphoreDelete(SemaphoreHandle_t) {}
constexpr unsigned MALLOC_CAP_INTERNAL = 1, MALLOC_CAP_8BIT = 2, MALLOC_CAP_SPIRAM = 4, MALLOC_CAP_DMA = 8;
inline void* heap_caps_malloc(std::size_t bytes, unsigned caps) {
    const auto remaining = fake::allocations_until_failure.load();
    if (remaining == 0) return nullptr;
    if (remaining > 0) --fake::allocations_until_failure;
    auto* p = std::malloc(bytes);
    if (p) {
        std::memset(p, 0xa5, bytes);
        std::lock_guard<std::mutex> lock(fake::allocation_mutex); fake::allocations[p] = {bytes, caps};
    }
    return p;
}
inline void heap_caps_free(void* p) {
    if (!p) return;
    std::lock_guard<std::mutex> lock(fake::allocation_mutex);
    assert(fake::allocations.count(p));
    const auto a = fake::allocations.at(p);
    if ((a.caps & MALLOC_CAP_INTERNAL) && a.bytes >= 12288) {
        const auto* b = static_cast<std::uint8_t*>(p);
        for (std::size_t i = 0; i < a.bytes; ++i) assert(b[i] == 0);
        ++fake::stack_wipes;
    }
    fake::allocations.erase(p); std::free(p);
}
inline bool esp_ptr_internal(const void* p) {
    std::lock_guard<std::mutex> lock(fake::allocation_mutex);
    const auto found = fake::allocations.find(const_cast<void*>(p));
    return found == fake::allocations.end() || (found->second.caps & MALLOC_CAP_INTERNAL);
}
inline bool esp_ptr_external_ram(const void* p) {
    std::lock_guard<std::mutex> lock(fake::allocation_mutex);
    return fake::allocations.at(const_cast<void*>(p)).caps & MALLOC_CAP_SPIRAM;
}
inline std::size_t heap_caps_get_free_size(unsigned) { return 100000; }
inline std::size_t heap_caps_get_largest_free_block(unsigned) { return 50000; }
inline std::size_t heap_caps_get_minimum_free_size(unsigned) { return 20000; }
