// SPDX-License-Identifier: GPL-3.0-only
#include "sd_session_worker.hpp"
#include "ultra_board.hpp"
#include <esp_timer.h>
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <charconv>

namespace field::arduino {
std::atomic<bool> SdSessionWorker::singleton_claimed_{false};
namespace {
std::uint32_t milliseconds() { return static_cast<std::uint32_t>(esp_timer_get_time() / 1000); }
void* sd_payload_allocate(void*, std::size_t bytes) {
    // Fixed worker config: journal/writer2060B, CSV3072B. No internal fallback.
    if (!bytes || bytes > 3072) return nullptr;
    void* result = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (result && !esp_ptr_external_ram(result)) {
        heap_caps_free(result);
        return nullptr;
    }
    return result;
}
void sd_payload_deallocate(void*, void* pointer, std::size_t) noexcept {
    heap_caps_free(pointer);
}
}
bool SdSessionWorker::begin() {
    if (xPortInIsrContext() || !esp_ptr_internal(this)) return false;
    if (snapshots_) return true;
    if (!board_.ready()) return false;
    bool expected = false;
    if (!singleton_claimed_.compare_exchange_strong(expected, true)) return false;
    bool observer_ready = true;
    if (record_observer_ && !observer_record_) {
        try {
            observer_bytes_.resize(sizeof(Record));
            observer_record_ = new (observer_bytes_.data()) Record{};
        } catch (...) { observer_ready = false; }
    }
    const bool data_ready = data_.begin();
    open_ = xQueueCreateStatic(1, sizeof(Open), open_bytes_.data(), &open_storage_);
    snapshots_ = xQueueCreateStatic(1, sizeof(SdWorkerSnapshot), snapshot_bytes_.data(), &snapshot_storage_);
    work_commands_ = xQueueCreateStatic(1, sizeof(WorkCommand), work_command_bytes_.data(), &work_command_storage_);
    work_snapshots_ = xQueueCreateStatic(1, sizeof(SdWorkSnapshot), work_snapshot_bytes_.data(), &work_snapshot_storage_);
    if (work_snapshots_) xQueueOverwrite(work_snapshots_, &work_state_);
    if (!observer_ready || !data_ready || !open_ || !snapshots_ || !work_commands_ || !work_snapshots_ ||
        !worker_task_.start(entry, "sd-session", 12288, this, 1)) {
        if (open_) vQueueDelete(open_);
        if (snapshots_) vQueueDelete(snapshots_);
        if (work_commands_) vQueueDelete(work_commands_);
        if (work_snapshots_) vQueueDelete(work_snapshots_);
        open_ = nullptr; snapshots_ = nullptr;
        work_commands_ = nullptr; work_snapshots_ = nullptr;
        singleton_claimed_.store(false);
        return false;
    }
    return true;
}
bool SdSessionWorker::SessionFilesystem::seal() {
    if (!owner_.work_owned_.load() && !owner_.observer_pending_ && !owner_.observer_close_needed_) return owner_.fs_.seal();
    abort_close(); return false;
}
void SdSessionWorker::SessionFilesystem::abort_close() {
    if (!owner_.work_owned_.load() && !owner_.observer_pending_ && !owner_.observer_close_needed_) { owner_.fs_.abort_close(); return; }
    // SessionService may invoke abort_close synchronously from tick() while it
    // owns SPI. Only latch here: callback closure must run AFTER tick unlocks.
    owner_.storage_teardown_pending_ = true;
    if (owner_.work_owned_.load())
        owner_.work_failed_ = owner_.work_cancelled_ = owner_.work_closing_ = true;
}
bool SdSessionWorker::submit_work(const SdWorkRequest& request) {
    if (xPortInIsrContext() || !request.id || !request.step || !request.close ||
        !initialized_.load() || !work_commands_ || abort_.load() || external_hold_.load()) return false;
    worker_task_.poll_reap();
    if (!worker_task_.admission()) return false;
    bool expected = false;
    if (!work_owned_.compare_exchange_strong(expected, true)) return false;
    auto admission = admission_.load();
    bool claimed_idle = false;
    if (admission == Admission::Idle) {
        claimed_idle = admission_.compare_exchange_strong(admission, Admission::Working);
        if (claimed_idle) close_.store(false);
    }
    if ((!claimed_idle && admission != Admission::Active && admission != Admission::Pending) ||
        (!claimed_idle && close_.load())) { work_owned_.store(false); return false; }
    work_id_.store(request.id); cancel_work_id_.store(0);
    if (!worker_task_.start(entry, "sd-session", 12288, this, 1)) {
        work_owned_.store(false);
        if (claimed_idle) admission_.store(Admission::Idle);
        return false;
    }
    const WorkCommand command{request, worker_task_.lifecycle().generation};
    if (xQueueSend(work_commands_, &command, 0) == pdTRUE) return true;
    work_owned_.store(false);
    if (claimed_idle) admission_.store(Admission::Idle);
    return false;
}
void SdSessionWorker::cancel_work(std::uint32_t id) {
    if (work_owned_.load() && (!id || id == work_id_.load())) cancel_work_id_.store(work_id_.load());
}
bool SdSessionWorker::work_snapshot(SdWorkSnapshot& output) const {
    if (!work_snapshots_ || xQueuePeek(work_snapshots_, &output, 0) != pdTRUE) return false;
    if (work_owned_.load() && (output.id != work_id_.load() || output.closed)) {
        output.id = work_id_.load(); output.worker_generation = worker_task_.lifecycle().generation;
        output.state = SdWorkState::Pending; output.closed = false;
    }
    return true;
}
bool SdSessionWorker::request_open(std::uint64_t id) {
    worker_task_.poll_reap();
    if (!initialized_.load() || abort_.load() || external_hold_.load() || work_owned_.load() ||
        !worker_task_.admission() ||
        generation_.load() == std::numeric_limits<std::uint32_t>::max()) return false;
    auto expected = Admission::Idle;
    if (!admission_.compare_exchange_strong(expected, Admission::Pending)) return false;
    if (!worker_task_.start(entry, "sd-session", 12288, this, 1)) {
        admission_.store(Admission::Idle); return false;
    }
    const Open command{id, generation_.fetch_add(1) + 1};
    close_.store(false);
    accepting_.store(!external_hold_.load());
    if (xQueueSend(open_, &command, 0) == pdTRUE) return true;
    accepting_.store(false); admission_.store(Admission::Idle);
    return false;
}
bool SdSessionWorker::request_close() {
    const auto admission = admission_.load();
    if (!initialized_.load() || admission == Admission::Idle ||
        admission == Admission::Held || admission == Admission::Working) return false;
    accepting_.store(false);
    close_.store(true);
    return true;
}
void SdSessionWorker::request_abort() {
    accepting_.store(false);
    const auto life = worker_task_.lifecycle();
    if (initialized_.load() && (life.physically_reaped || life.retirement_ack) &&
        (admission_.load() == Admission::Idle || admission_.load() == Admission::Held)) {
        // No transaction/queued producer can exist after a retirement ACK.
        // Do not leave an unserviceable abort latch on an intentionally dormant task.
        abort_.store(false); close_.store(false);
        return;
    }
    abort_.store(true);
}
bool SdSessionWorker::record(const wardrive::Observation& observation) {
    if (!initialized_.load() || !accepting_.load()) return false;
    if (observation.key.size() > text_capacity || observation.name.size() > text_capacity ||
        observation.auth.size() > text_capacity) { ++producer_dropped_; return false; }
    Record r;
    r.generation = generation_.load();
    r.type = observation.type;
    r.key_size = observation.key.size(); r.name_size = observation.name.size(); r.auth_size = observation.auth.size();
    std::copy(observation.key.begin(), observation.key.end(), r.key.begin());
    std::copy(observation.name.begin(), observation.name.end(), r.name.begin());
    std::copy(observation.auth.begin(), observation.auth.end(), r.auth.begin());
    r.rssi = observation.rssi; r.channel = observation.channel; r.frequency = observation.frequency_mhz;
    r.manufacturer = observation.manufacturer_id; r.source = observation.source_id;
    r.wifi_client = observation.wifi_client; r.observed_ms = observation.observed_ms;
    r.utc = observation.utc_seconds; r.location = observation.location; r.metadata = observation.metadata;
    // A close/abort may win during the bounded copy. Generations also guard late sends.
    if (!accepting_.load() || r.generation != generation_.load()) return false;
    if (data_.send(r)) return true;
    ++producer_dropped_;
    return false;
}
bool SdSessionWorker::snapshot(SdWorkerSnapshot& out) const {
    if (!snapshots_ || xQueuePeek(snapshots_, &out, 0) != pdTRUE) return false;
    out.producer_dropped = producer_dropped_.load();
    const auto life = worker_task_.lifecycle();
    out.responsive = (out.initialized && !out.worker_fault && !out.resources_held &&
        !out.command_pending && !out.queued && (life.physically_reaped || life.retirement_ack)) ||
        static_cast<std::uint32_t>(milliseconds() - heartbeat_.load()) <= 15000;
    return true;
}
void SdSessionWorker::entry(void* self) { static_cast<SdSessionWorker*>(self)->worker(); }
void SdSessionWorker::discard_ingress() {
    Record discarded;
    for (std::size_t n = 0; n < ingress_capacity && data_.receive(discarded); ++n)
        ++state_.dropped_ingress;
}
void SdSessionWorker::consume() {
    if (observer_pending_ || !service_ || service_->snapshot().state != sessions::State::recording) return;
    Record r;
    for (unsigned budget = 0; budget < 2 && service_->snapshot().queued < service_capacity; ++budget) {
        if (!data_.receive(r)) break;
        if (r.generation != current_generation_) { ++state_.dropped_ingress; continue; }
        wardrive::Observation o;
        decode_record(r, o);
        if (service_->record(o) != sessions::RecordResult::accepted) { ++state_.invalid_records; continue; }
        if (record_observer_) {
            if (observer_close_) { observer_close_needed_ = true; observer_close_faulted_ = false; }
            if (!observer_record_ || !session_run_id(observer_run_id_)) ++state_.canonical_failures;
            else {
                *observer_record_ = r; observer_pending_ = true;
                return; // One retained accepted record; never enqueue it to primary service twice.
            }
        }
    }
}
void SdSessionWorker::decode_record(const Record& r, wardrive::Observation& o) {
    o.type = r.type; o.key.assign(r.key.data(), r.key_size);
    o.name.assign(r.name.data(), r.name_size); o.auth.assign(r.auth.data(), r.auth_size);
    o.rssi = r.rssi; o.channel = r.channel; o.frequency_mhz = r.frequency;
    o.manufacturer_id = r.manufacturer; o.source_id = r.source;
    o.wifi_client = r.wifi_client; o.observed_ms = r.observed_ms;
    o.utc_seconds = r.utc; o.location = r.location; o.metadata = r.metadata;
}
bool SdSessionWorker::session_run_id(std::uint64_t& result) const {
    if (!service_) return false;
    const auto& path = service_->snapshot().journal_path;
    if (std::memcmp(path.data(), "/session-", 9) != 0 ||
        std::memcmp(path.data() + 25, ".jrn", 5) != 0) return false;
    const auto parsed = std::from_chars(path.data() + 9, path.data() + 25, result, 16);
    return parsed.ec == std::errc{} && parsed.ptr == path.data() + 25;
}
void SdSessionWorker::tick_observer() {
    if (!observer_pending_ || !observer_record_ || !record_observer_) return;
    WorkStep result = WorkStep::Error;
    try {
        wardrive::Observation observation;
        decode_record(*observer_record_, observation);
        result = record_observer_(observer_context_, observer_run_id_, observation);
    } catch (...) {}
    if (result == WorkStep::Pending) return;
    if (result == WorkStep::Done) ++state_.canonical_written;
    else ++state_.canonical_failures;
    *observer_record_ = {};
    observer_pending_ = false;
}
void SdSessionWorker::tick_observer_close() {
    if (!observer_close_needed_ || observer_pending_ ||
        (work_owned_.load() && !work_handles_closed_)) return;
    const bool teardown = close_.load() || abort_.load() || external_hold_.load() ||
        worker_task_.retirement_requested() || storage_teardown_pending_ || work_mount_owned_;
    if (!teardown || (!abort_.load() && !storage_teardown_pending_ && data_.waiting() != 0)) return;
    try {
        // Outer worker only, after record completion and field callback closure.
        // False/throw retains the mount/context/task; never call under SPI.
        if (!observer_close_ || observer_close_(observer_context_)) {
            observer_close_needed_ = false; observer_close_faulted_ = false;
        }
    } catch (...) {
        if (!observer_close_faulted_) ++state_.canonical_failures;
        observer_close_faulted_ = true;
    }
}
void SdSessionWorker::publish_work() {
    if (work_snapshots_) xQueueOverwrite(work_snapshots_, &work_state_);
}
void SdSessionWorker::observe_media() {
    const bool mounted = fs_.resources_held();
    if (mounted && !media_mounted_) {
        if (media_generation_ == std::numeric_limits<std::uint32_t>::max()) state_.worker_fault = true;
        else ++media_generation_;
    }
    media_mounted_ = mounted;
}
void SdSessionWorker::receive_work() {
    if (work_active_ || !work_owned_.load()) return;
    WorkCommand command;
    if (xQueueReceive(work_commands_, &command, 0) != pdTRUE) return;
    current_work_ = command.request;
    work_active_ = true; work_closing_ = work_handles_closed_ = false;
    work_cancelled_ = false;
    work_failed_ = command.generation != worker_task_.lifecycle().generation;
    if (work_failed_) work_closing_ = work_cancelled_ = true;
    work_state_ = {current_work_.id, command.generation, media_generation_, SdWorkState::Running, false};
    publish_work();
}
void SdSessionWorker::tick_work(bool force_close) {
    if (!work_active_) return;
    if (force_close || cancel_work_id_.load() == current_work_.id) {
        work_closing_ = work_cancelled_ = true;
    }
    if (!work_closing_) {
        const auto session_state = service_ ? service_->snapshot().state : sessions::State::idle;
        const bool logger_active = session_state == sessions::State::opening ||
            session_state == sessions::State::recording || session_state == sessions::State::draining;
        if (!fs_.resources_held() && logger_active) return; // Logger owns its mount transition.
        if (!fs_.lock(5)) return;
        bool mounted = fs_.resources_held();
        if (!mounted) {
            work_mount_owned_ = true;
            mounted = fs_.mount();
        }
        const bool present = mounted && fs_.present();
        fs_.unlock();
        observe_media();
        work_state_.media_generation = media_generation_;
        if (!present || state_.worker_fault) {
            work_failed_ = work_cancelled_ = work_closing_ = true;
            if (!work_mount_owned_) abort_.store(true);
            if (media_generation_ != std::numeric_limits<std::uint32_t>::max()) ++media_generation_;
            work_state_.media_generation = media_generation_;
        } else {
            // No SPI lock spans a callback. Its injected VFS takes a finite lock
            // for EACH operation, so scans/display/LoRa can interleave with I/O.
            publish_work();
            try {
                const auto result = current_work_.step(current_work_.context, 2);
                if (result != WorkStep::Pending) {
                    work_closing_ = true;
                    work_failed_ = result == WorkStep::Error;
                }
            } catch (...) {
                work_failed_ = work_closing_ = true;
            }
        }
    }
    if (!work_closing_) { publish_work(); return; }
    work_state_.state = work_failed_ ? SdWorkState::Failed : SdWorkState::Closing;
    if (!work_handles_closed_) {
        try { work_handles_closed_ = current_work_.close(current_work_.context, work_cancelled_ || work_failed_); }
        catch (...) { work_failed_ = true; }
        if (!work_handles_closed_) { publish_work(); return; }
    }
    if (work_mount_owned_) {
        if (observer_close_needed_) { publish_work(); return; }
        if (!fs_.lock(5)) { publish_work(); return; }
        fs_.abort_close(); fs_.unlock();
        power_.idle_tick(); observe_media();
        if (fs_.resources_held() || power_.powered()) { publish_work(); return; }
        work_mount_owned_ = false;
    }
    work_state_.state = work_failed_ ? SdWorkState::Failed :
        work_cancelled_ ? SdWorkState::Cancelled : SdWorkState::Done;
    work_state_.closed = true;
    current_work_ = {};
    work_active_ = work_closing_ = work_handles_closed_ = false;
    auto working = Admission::Working;
    admission_.compare_exchange_strong(working, external_hold_.load() ? Admission::Held : Admission::Idle);
    publish_work();
    work_owned_.store(false);
}
void SdSessionWorker::publish() {
    if (service_) state_.session = service_->snapshot();
    state_.initialized = initialized_.load();
    state_.canonical_enabled = record_observer_ != nullptr;
    state_.canonical_pending = observer_pending_;
    state_.canonical_close_pending = observer_close_needed_;
    state_.queued = data_.waiting();
    state_.resources_held = fs_.resources_held() || power_.powered() || storage_teardown_pending_ || observer_close_needed_;
    const auto admission = admission_.load();
    state_.command_pending = observer_pending_ || observer_close_needed_ || work_owned_.load() ||
        (admission != Admission::Idle && admission != Admission::Held);
    external_ack_.store(external_hold_.load() && initialized_.load() &&
        !state_.worker_fault && !state_.resources_held && !state_.command_pending &&
        state_.queued == 0 && uxQueueMessagesWaiting(open_) == 0 && !work_owned_.load() && !work_mount_owned_);
    state_.stack_free_bytes = uxTaskGetStackHighWaterMark(nullptr);
    heartbeat_.store(milliseconds());
    xQueueOverwrite(snapshots_, &state_);
}
void SdSessionWorker::worker() {
    const auto generation = worker_task_.lifecycle().generation;
    try {
        sessions::Config config;
        config.queued_records = service_capacity;
        config.records_per_tick = 2;
        config.max_text_bytes = text_capacity;
        config.max_payload_bytes = 2048;
        config.journal_version = sessions::JournalWriteVersion::v2;
        config.byte_allocator = {sd_payload_allocate, sd_payload_deallocate, nullptr};
        if (!service_) service_.emplace(session_fs_, config);
        initialized_.store(true);
        worker_task_.ready(false);
    } catch (...) {
        state_.worker_fault = true;
    }
    for (;;) {
        tick_observer();
        receive_work();
        const bool force_close_work = work_owned_.load() && (abort_.load() || close_.load() ||
            external_hold_.load() || worker_task_.retirement_requested() ||
            cancel_work_id_.load() == work_id_.load());
        const bool closing_work = work_owned_.load() && (work_closing_ || force_close_work);
        if (closing_work) tick_work(force_close_work);
        const bool defer_storage_teardown = closing_work && work_owned_.load();
        if (service_ && !defer_storage_teardown) {
            try {
                if (abort_.load() && !work_owned_.load() && !observer_pending_ && !observer_close_needed_) {
                    admission_.store(Admission::Active);
                    abort_.store(false);
                    accepting_.store(false); close_.store(false);
                    xQueueReset(open_);
                    service_->request_abort();
                    discard_ingress();
                }
                Open command;
                if (!state_.worker_fault && xQueueReceive(open_, &command, 0) == pdTRUE) {
                    current_generation_ = command.generation;
                    if (!service_->request_open(command.id)) {
                        ++state_.open_failures;
                        accepting_.store(false);
                        discard_ingress();
                    }
                    admission_.store(Admission::Active);
                }
                consume();
                if (external_hold_.load()) { accepting_.store(false); close_.store(true); }
                if (close_.load() && !work_owned_.load() && !observer_pending_ && !observer_close_needed_ && data_.waiting() == 0 &&
                    service_->snapshot().state == sessions::State::recording) {
                    service_->request_close(); close_.store(false);
                }
                service_->tick();
                observe_media();
                power_.idle_tick(); // Retry failed finite PMU lock/rail-off operations.
                const auto s = service_->snapshot().state;
                if ((s == sessions::State::fault || s == sessions::State::sealed || s == sessions::State::idle) &&
                    admission_.load() == Admission::Active) {
                    accepting_.store(false);
                    discard_ingress();
                    if (!observer_pending_ && !observer_close_needed_ && !fs_.resources_held() && !power_.powered() && uxQueueMessagesWaiting(open_) == 0) {
                        auto expected = Admission::Active;
                        admission_.compare_exchange_strong(expected,
                            external_hold_.load() ? Admission::Held : Admission::Idle);
                    }
                }
            } catch (...) {
                // Allocation/encoding failures never cross the RTOS task boundary.
                state_.worker_fault = true;
                initialized_.store(false); accepting_.store(false);
                service_->request_abort();
                if (!work_owned_.load() && !observer_pending_ && !observer_close_needed_) fs_.abort_close();
                else {
                    storage_teardown_pending_ = true;
                    work_failed_ = work_cancelled_ = work_closing_ = true;
                    abort_.store(true);
                }
                fs_.unlock();
                discard_ingress();
            }
        }
        if (work_owned_.load() && !closing_work) tick_work(false);
        tick_observer_close();
        if (storage_teardown_pending_ && !work_owned_.load() && !observer_pending_ && !observer_close_needed_ && fs_.lock(5)) {
            fs_.abort_close(); fs_.unlock(); power_.idle_tick(); observe_media();
            if (!fs_.resources_held() && !power_.powered()) storage_teardown_pending_ = false;
        }
        publish();
        const auto admission = admission_.load();
        const bool idle = (admission == Admission::Idle || admission == Admission::Held) &&
            !state_.resources_held && !state_.queued && !data_.in_use() &&
            uxQueueMessagesWaiting(open_) == 0 && !abort_.load() && !work_owned_.load() &&
            !observer_pending_ && !observer_close_needed_ && !work_mount_owned_ && !storage_teardown_pending_ &&
            uxQueueMessagesWaiting(work_commands_) == 0;
        worker_task_.ready(!idle);
        if (idle) {
            worker_task_.request_retire();
            // Admission CAS prevents a concurrent open between idle detection and park.
            auto expected = Admission::Idle;
            const bool claimed = admission == Admission::Held ||
                admission_.compare_exchange_strong(expected, Admission::Held);
            if (claimed) {
                publish();
                if (!external_hold_.load()) {
                    auto held = Admission::Held;
                    admission_.compare_exchange_strong(held, Admission::Idle);
                }
                worker_task_.park(generation);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
}
