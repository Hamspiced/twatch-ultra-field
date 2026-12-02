// SPDX-License-Identifier: GPL-3.0-only
#include "adapters/arduino/internal_worker_task.hpp"
#include "adapters/arduino/psram_payload_queue.hpp"
#include "adapters/arduino/vault_actor.hpp"
#include <functional>

using namespace field::arduino;
void await(const std::function<bool()>& predicate) {
    for (unsigned i = 0; i < 2000; ++i) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "finite lifecycle deadline");
}
void parked_worker(void* context) {
    auto& worker = *static_cast<InternalWorkerTask*>(context);
    const auto generation = worker.lifecycle().generation;
    worker.ready(false);
    worker.park(generation);
}
void worker_tests() {
    InternalWorkerTask worker;
    fake::allocations_until_failure.store(0);
    assert(!worker.start(parked_worker, "test", 12288, &worker, 1));
    assert(worker.lifecycle().physically_reaped && fake::allocations.empty());
    fake::allocations_until_failure.store(1);
    assert(!worker.start(parked_worker, "test", 12288, &worker, 1));
    assert(fake::allocations.empty());
    fake::allocations_until_failure.store(-1);
    fake::task_fail = true;
    assert(!worker.start(parked_worker, "test", 12288, &worker, 1));
    fake::task_fail = false;
    assert(fake::allocations.empty());
    fake::paused.store(true);
    assert(worker.start(parked_worker, "test", 12288, &worker, 1));
    const auto generation = worker.lifecycle().generation;
    assert(!worker.poll_reap()); assert(!worker.lifecycle().physically_reaped);
    assert(fake::allocations.size() == 2);
    worker.hold_dormant(true);
    fake::paused.store(false);
    await([&] { return worker.lifecycle().retirement_ack && eTaskGetState(fake::last_task) == eSuspended; });
    assert(!worker.lifecycle().physically_reaped);
    // Metadata ACK alone is insufficient if kernel still reports a running task.
    fake::last_task->state.store(eRunning); assert(!worker.poll_reap());
    fake::last_task->state.store(eSuspended);
    assert(worker.poll_reap()); assert(fake::allocations.empty());
    assert(worker.lifecycle().completed_generation == generation);
    assert(!worker.start(parked_worker, "held", 12288, &worker, 1));
    worker.hold_dormant(false);
    assert(worker.start(parked_worker, "restart", 12288, &worker, 1));
    await([&] { return worker.poll_reap(); });
    assert(worker.lifecycle().completed_generation > generation);
}
struct Payload { std::uint32_t value = 0; char bytes[256]{}; };
void queue_tests() {
    PsramPayloadQueue<Payload, 16> queue;
    fake::allocations_until_failure.store(0);
    assert(!queue.begin());
    fake::allocations_until_failure.store(-1);
    assert(queue.begin());
    Payload payload;
    for (unsigned i = 0; i < 16; ++i) { payload.value = i; assert(queue.send(payload)); }
    assert(!queue.send(payload)); assert(queue.in_use() == 16);
    fake::isr = true;
    assert(!queue.send(payload)); assert(!queue.receive(payload)); queue.reset();
    assert(queue.waiting() == 16); assert(queue.in_use() == 16);
    fake::isr = false;
    for (unsigned i = 0; i < 16; ++i) { assert(queue.receive(payload)); assert(payload.value == i); }
    fake::fail_send = true;
    assert(!queue.send(payload)); assert(!queue.in_use());
    fake::fail_send = false;
    for (unsigned cycle = 0; cycle < 100; ++cycle) {
        for (unsigned i = 0; i < 16; ++i) assert(queue.send(payload));
        queue.reset(); assert(queue.waiting() == 0); assert(queue.in_use() == 0);
    }
}
void vault_tests() {
    VaultCrypto crypto;
    VaultActor actor(crypto);
    fake::paused.store(true);
    assert(actor.begin(true));
    credential_session::Command edit;
    edit.kind = credential_session::Kind::Edit;
    edit.group = credential_session::Group::Network;
    edit.storage = credential_session::Storage::RamOnly;
    edit.request_id = 1;
    provisioning::set(edit.fields.wifi_ssid, "dummy-local-network");
    provisioning::set(edit.fields.wifi_password, "dummy-test-password");
    assert(!actor.submit(edit)); // Before first publication never takes ownership.
    assert(fake::last_priority == 0 && fake::last_stack_bytes == 20480);
    fake::paused.store(false);
    await([&] { return actor.poll_reap() && actor.lifecycle().completed_generation != 0; });
    assert(fake::nvs_loads == 1);
    await([&] { return actor.submit(edit); });
    await([&] {
        VaultActorSnapshot status;
        return actor.snapshot(status) && status.completed_request_id == 1 && actor.poll_reap();
    });
    provisioning::Credentials owned;
    assert(actor.copy_for_upload(owned));
    assert(provisioning::text(owned.wifi_ssid) == "dummy-local-network");
    owned.clear();
    const auto generation = actor.lifecycle().generation;
    actor.hold_dormant(true);
    assert(!actor.submit(edit));
    assert(actor.copy_for_upload(owned)); owned.clear(); // Holding SDR does not erase RAM overlays.
    actor.hold_dormant(false);
    edit.request_id = 2;
    await([&] { return actor.submit(edit); });
    await([&] {
        VaultActorSnapshot status;
        return actor.snapshot(status) && status.completed_request_id == 2 && actor.poll_reap();
    });
    assert(actor.lifecycle().generation > generation && fake::nvs_loads == 1);
    assert(actor.copy_for_upload(owned)); owned.clear();
    actor.hold_dormant(true);
    credential_session::Command lock;
    lock.kind = credential_session::Kind::Lock; lock.request_id = 3;
    assert(actor.submit(lock)); // Resident bounded wipe works even during held dormancy.
    assert(!actor.copy_for_upload(owned));
    assert(actor.lifecycle().physically_reaped && fake::nvs_loads == 1);
    actor.hold_dormant(false);
    credential_session::Command create;
    create.kind = credential_session::Kind::Create; create.request_id = 4;
    provisioning::set(create.passphrase, "dummy-long-test-passphrase");
    fake::kdf_block.store(true);
    await([&] { return actor.submit(create); });
    await([&] { return fake::kdf_started.load(); });
    assert(fake::last_priority == 0);
    actor.hold_dormant(true);
    lock.request_id = 5;
    assert(actor.submit(lock)); // A draining KDF still accepts non-droppable Lock.
    assert(!actor.copy_for_upload(owned) && !actor.poll_reap());
    fake::kdf_release.store(true);
    await([&] {
        VaultActorSnapshot status;
        return actor.snapshot(status) && status.completed_request_id == 5 && actor.poll_reap();
    });
    assert(!actor.copy_for_upload(owned));
    create.clear();
    edit.clear();
}
int main() {
    worker_tests();
    queue_tests();
    assert(fake::allocations.empty());
    vault_tests();
    assert(fake::allocations.empty());
    assert(fake::deletion_count.load() >= 5 && fake::stack_wipes.load() >= 5);
}
