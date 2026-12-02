// SPDX-License-Identifier: GPL-3.0-only
#include "adapters/arduino/complete_upload_actor.hpp"
#include "adapters/arduino/sd_session_worker.hpp"
#include <WiFi.h>
#include <functional>
extern const std::uint8_t test_bundle_start[] asm("_binary_x509_crt_bundle_start") = {0};
extern const std::uint8_t test_bundle_end[] asm("_binary_x509_crt_bundle_end") = {0};
using namespace field::arduino;
void await(const std::function<bool()>& predicate) {
    for (unsigned i = 0; i < 3000; ++i) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "finite upload lifecycle deadline");
}
int main() {
    static UltraBoard board;
    static SdSessionWorker logger(board);
    static wardrive::PrivacyPolicy policy({psram_payload_allocate, psram_payload_free, nullptr});
    static CompleteUploadActor actor(board, logger, policy);
    assert(logger.begin());
    await([&] { return logger.poll_reap() && logger.lifecycle().completed_generation; });
    fake::allocations_until_failure.store(0);
    assert(!actor.begin()); // Root initial View PSRAM allocation fails closed.
    field::upload_flow::View not_started;
    assert(!actor.snapshot(not_started));
    std::uint32_t untouched = 0x1234;
    assert(!actor.request_runs(0, &untouched) && untouched == 0x1234);
    assert(!actor.pause_requested() && actor.lifecycle().physically_reaped);
    fake::allocations_until_failure.store(-1);
    assert(actor.begin() && actor.lifecycle().physically_reaped);
    std::uint32_t previous = 0;
    fake::paused.store(true);
    assert(actor.request_runs(0, &previous));
    fake::allocations_until_failure.store(0); // Fail Work allocation AFTER task admission.
    fake::paused.store(false);
    await([&] {
        field::upload_flow::View view;
        return actor.snapshot(view) && view.operation_id == previous &&
            view.state == field::upload_flow::State::failed && actor.poll_reap();
    });
    assert(actor.take_restore_request() && !actor.pause_requested());
    fake::allocations_until_failure.store(-1);
    std::size_t retained = 0;
    for (unsigned cycle = 0; cycle < 20; ++cycle) {
        fake::paused.store(true);
        std::uint32_t operation = 0;
        const bool accepted = cycle % 2 ? actor.request_prepare(123, &operation) : actor.request_runs(0, &operation);
        assert(accepted && operation > previous);
        assert(fake::last_stack_bytes == 24576 && fake::last_priority == 1);
        field::upload_flow::View before;
        assert(actor.snapshot(before) && before.operation_id != operation);
        actor.cancel(); // Cancellation before the first publication still targets this operation.
        actor.hold_dormant(true);
        assert(!actor.request_runs());
        assert(!actor.poll_reap());
        fake::paused.store(false);
        await([&] {
            field::upload_flow::View view;
            return actor.snapshot(view) && view.operation_id == operation &&
                view.state == field::upload_flow::State::cancelled && view.resources_released && actor.poll_reap();
        });
        assert(!actor.pause_requested() && actor.take_restore_request());
        assert(actor.lifecycle().completed_generation == cycle + 2);
        assert(fake::network_submissions == 0);
        for (const auto& allocation : fake::allocations)
            assert(!(allocation.second.caps & MALLOC_CAP_INTERNAL));
        if (!cycle) retained = fake::allocations.size();
        else assert(fake::allocations.size() == retained); // Retained PSRAM Work is reused, not leaked per task.
        actor.hold_dormant(false); previous = operation;
    }
    const wardrive::PrivacySnapshot old_policy(policy);
    assert(policy.block("aa:bb:cc:dd:ee:ff"));
    actor.policy_changed(policy.revision());
    assert(actor.privacy_revision() == policy.revision());
    assert(!actor.request_runs() && !actor.set_policy(old_policy));
    assert(actor.set_policy(wardrive::PrivacySnapshot(policy)));
    fake::paused.store(true);
    std::uint32_t stale_operation = 0;
    assert(actor.request_runs(0, &stale_operation));
    assert(policy.block("11:22:33:44:55:66"));
    actor.policy_changed(policy.revision()); // Changes after admission, before worker sees command.
    const wardrive::PrivacySnapshot newest(policy);
    assert(!actor.set_policy(newest)); // Cannot replace a snapshot borrowed by an un-reaped worker.
    fake::paused.store(false);
    await([&] {
        field::upload_flow::View view;
        return actor.snapshot(view) && view.operation_id == stale_operation &&
            view.state == field::upload_flow::State::cancelled && actor.poll_reap();
    });
    assert(fake::network_submissions == 0);
    assert(actor.set_policy(newest));
    actor.policy_changed(0); // Missing publication always fails closed.
    assert(!actor.request_runs());
}
