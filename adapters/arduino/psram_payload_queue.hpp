// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "worker_memory/slot_pool.hpp"
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/portmacro.h>

namespace field::arduino {
inline void* psram_payload_allocate(void*, std::size_t bytes) {
    void* p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p && !esp_ptr_external_ram(p)) { heap_caps_free(p); return nullptr; }
    return p;
}
inline void psram_payload_free(void*, void* p, std::size_t) noexcept { heap_caps_free(p); }
template<class T, std::size_t Capacity> class PsramPayloadQueue {
    using Pool = worker_memory::SlotPool<T, Capacity>;
    using Token = typename Pool::Token;
public:
    PsramPayloadQueue() : pool_({psram_payload_allocate, psram_payload_free, nullptr}) {}
    bool begin() {
        if (xPortInIsrContext() || !esp_ptr_internal(this)) return false;
        if (queue_) return true;
        if (!pool_.begin()) return false;
        queue_ = xQueueCreateStatic(Capacity, sizeof(Token), indices_.data(), &control_);
        return queue_ != nullptr;
    }
    bool send(const T& value) {
        if (xPortInIsrContext() || !queue_) return false;
        Token token;
        if (!pool_.acquire(token)) return false;
        *pool_.owned(token) = value;
        if (xQueueSend(queue_, &token, 0) == pdTRUE) return true;
        pool_.release(token); return false;
    }
    bool receive(T& value) {
        if (xPortInIsrContext() || !queue_) return false;
        Token token;
        if (xQueueReceive(queue_, &token, 0) != pdTRUE) return false;
        auto* p = pool_.owned(token);
        if (!p) return false;
        value = *p; pool_.release(token); return true;
    }
    void reset() {
        if (xPortInIsrContext() || !queue_) return;
        Token token;
        for (std::size_t i = 0; i < Capacity && xQueueReceive(queue_, &token, 0) == pdTRUE; ++i)
            pool_.release(token);
    }
    std::size_t waiting() const { return queue_ ? uxQueueMessagesWaiting(queue_) : 0; }
    std::size_t in_use() const { return pool_.in_use(); }
private:
    Pool pool_;
    StaticQueue_t control_{};
    alignas(4) std::array<std::uint8_t, sizeof(Token) * Capacity> indices_{};
    QueueHandle_t queue_ = nullptr;
};
}
