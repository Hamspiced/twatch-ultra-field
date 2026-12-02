# SPDX-License-Identifier: GPL-3.0-only
set(WORKER_ADAPTER_SUBJECT_FILES
    adapters/arduino/vault_actor.cpp
    adapters/arduino/vault_actor.hpp
    adapters/arduino/complete_upload_actor.cpp
    adapters/arduino/complete_upload_actor.hpp
    adapters/arduino/sd_session_worker.cpp
    adapters/arduino/sd_session_worker.hpp
    adapters/arduino/esp_ble_backend.cpp
    adapters/arduino/esp_ble_backend.hpp
    adapters/arduino/internal_worker_task.hpp
    adapters/arduino/psram_payload_queue.hpp
    adapters/arduino/allocation_telemetry.hpp
    core/worker_memory/lifecycle.hpp
    core/worker_memory/slot_pool.hpp
    core/worker_memory/retirement_fence.hpp)
