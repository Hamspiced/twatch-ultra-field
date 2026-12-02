// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <cstdint>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace field::arduino {
enum class AllocationCheckpoint : std::uint8_t {
    BeforeBoard, AfterBoard, BeforeDisplay, AfterDisplay, BeforeUi, AfterUi,
    BeforeWorkerStart, AfterWorkerStart, WorkerParked, WorkerReaped,
    BeforeBleInit, AfterBleInit, BeforeBleDeinit, AfterBleDeinit,
    BeforeSdr, AfterSdrStart, AfterSdrStop
};
struct HeapCapabilitySnapshot {
    std::uint32_t free_bytes = 0, largest_bytes = 0, minimum_free_bytes = 0;
};
struct AllocationSnapshot {
    AllocationCheckpoint checkpoint{};
    std::uint32_t worker_generation = 0, current_stack_free_bytes = 0;
    HeapCapabilitySnapshot internal, dma, psram;
};
inline HeapCapabilitySnapshot allocation_capability(std::uint32_t caps) {
    return {
        static_cast<std::uint32_t>(heap_caps_get_free_size(caps)),
        static_cast<std::uint32_t>(heap_caps_get_largest_free_block(caps)),
        static_cast<std::uint32_t>(heap_caps_get_minimum_free_size(caps))
    };
}
// Task context only. Numeric metadata only; callers decide whether/where to log.
// Individual capability reads are observations, not an atomic admission proof.
inline AllocationSnapshot sample_allocation(AllocationCheckpoint checkpoint,
                                            std::uint32_t generation = 0) {
    return {checkpoint, generation, static_cast<std::uint32_t>(uxTaskGetStackHighWaterMark(nullptr)),
        allocation_capability(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        allocation_capability(MALLOC_CAP_DMA | MALLOC_CAP_8BIT),
        allocation_capability(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)};
}
}
