// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <atomic>
#include <cstdint>
#include <limits>

namespace field::worker_memory {
enum class WorkerPhase : std::uint8_t { Dormant, Starting, Ready, Busy, Draining, Retiring, Fault };
struct WorkerLifecycleSnapshot {
    WorkerPhase phase = WorkerPhase::Dormant;
    std::uint32_t generation = 0, completed_generation = 0, stack_bytes = 0;
    bool retirement_ack = false, physically_reaped = true;
};
class Lifecycle {
public:
    bool start(std::uint32_t bytes) {
        if (held_.load() || phase_.load() != WorkerPhase::Dormant ||
            generation_.load() == std::numeric_limits<std::uint32_t>::max()) return false;
        generation_.fetch_add(1); bytes_.store(bytes); retire_.store(false); ack_.store(0);
        phase_.store(WorkerPhase::Starting);
        return true;
    }
    void start_failed() { bytes_.store(0); phase_.store(WorkerPhase::Dormant); }
    bool admit() const {
        const auto phase = phase_.load();
        return !held_.load() && !retire_.load() &&
            (phase == WorkerPhase::Dormant || phase == WorkerPhase::Ready || phase == WorkerPhase::Busy);
    }
    void ready(bool busy) {
        phase_.store(retire_.load() ? WorkerPhase::Draining : busy ? WorkerPhase::Busy : WorkerPhase::Ready);
    }
    bool request_retire() {
        const auto phase = phase_.load();
        retire_.store(phase != WorkerPhase::Dormant || held_.load());
        if (phase != WorkerPhase::Dormant && phase != WorkerPhase::Retiring && phase != WorkerPhase::Fault)
            phase_.store(WorkerPhase::Draining);
        return true;
    }
    bool hold_dormant(bool hold) {
        held_.store(hold);
        if (hold) request_retire();
        else if (phase_.load() == WorkerPhase::Dormant) retire_.store(false);
        return true;
    }
    bool retiring() const { return retire_.load(); }
    std::uint32_t generation() const { return generation_.load(); }
    bool parked(std::uint32_t generation) {
        if (!generation || generation != generation_.load()) return false;
        retire_.store(true); phase_.store(WorkerPhase::Retiring); ack_.store(generation);
        return true;
    }
    bool can_reap(std::uint32_t generation) const {
        return generation && generation_.load() == generation && ack_.load() == generation &&
            phase_.load() == WorkerPhase::Retiring;
    }
    bool reaped(std::uint32_t generation) {
        if (!can_reap(generation)) return false;
        completed_.store(generation); bytes_.store(0);
        retire_.store(held_.load()); phase_.store(WorkerPhase::Dormant);
        return true;
    }
    WorkerLifecycleSnapshot snapshot() const {
        WorkerLifecycleSnapshot s;
        s.phase = phase_.load(); s.generation = generation_.load();
        s.completed_generation = completed_.load(); s.stack_bytes = bytes_.load();
        s.retirement_ack = ack_.load() != 0 && ack_.load() == s.generation;
        s.physically_reaped = s.phase == WorkerPhase::Dormant && s.stack_bytes == 0;
        return s;
    }
private:
    std::atomic<WorkerPhase> phase_{WorkerPhase::Dormant};
    std::atomic<std::uint32_t> generation_{0}, completed_{0}, bytes_{0}, ack_{0};
    std::atomic<bool> held_{false}, retire_{false};
};
}
