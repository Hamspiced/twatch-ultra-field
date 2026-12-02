// SPDX-License-Identifier: GPL-3.0-only
#include "worker_memory/lifecycle.hpp"
#include "worker_memory/retirement_fence.hpp"
#include <cassert>
using namespace field::worker_memory;
int main() {
    for (unsigned flags = 0; flags < 64; ++flags) {
        RetirementFence fence{
            bool(flags & 1), bool(flags & 2), bool(flags & 4),
            bool(flags & 8), bool(flags & 16), bool(flags & 32)
        };
        assert(fence.ready() == (flags == 1)); // DNS callback lease alone blocks retirement.
    }
    Lifecycle state;
    assert(state.admit() && state.snapshot().physically_reaped);
    state.request_retire(); assert(state.admit());
    state.hold_dormant(true); assert(!state.start(20480));
    state.hold_dormant(false); assert(state.start(20480));
    const auto first = state.generation();
    assert(!state.admit() && !state.reaped(first));
    state.ready(true); assert(state.admit());
    state.request_retire(); assert(!state.admit());
    assert(state.snapshot().phase == WorkerPhase::Draining);
    assert(!state.parked(first + 1));
    assert(state.parked(first));
    assert(state.snapshot().retirement_ack && !state.snapshot().physically_reaped);
    assert(!state.reaped(first + 1)); assert(state.reaped(first));
    assert(state.snapshot().physically_reaped && state.admit());
    assert(state.start(24576)); assert(!state.parked(first)); state.start_failed();
    assert(state.snapshot().physically_reaped);
    for (unsigned n = 0; n < 10000; ++n) {
        assert(state.start(12288)); const auto gen = state.generation();
        state.ready(true); state.hold_dormant(true);
        state.ready(false); assert(state.snapshot().phase == WorkerPhase::Draining);
        assert(state.parked(gen)); assert(state.reaped(gen)); assert(!state.admit());
        state.hold_dormant(false); assert(state.admit());
    }
}
