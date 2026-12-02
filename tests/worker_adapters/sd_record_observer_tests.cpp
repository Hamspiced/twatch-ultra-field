// SPDX-License-Identifier: GPL-3.0-only
#include "adapters/arduino/sd_session_worker.hpp"
#include <functional>
using namespace field::arduino;
void await(const std::function<bool()>& predicate) {
    for (unsigned i = 0; i < 3000; ++i) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "finite canonical observer deadline");
}
struct Observer {
    std::atomic<unsigned> calls{0};
    std::atomic<std::uint64_t> run{0};
    std::atomic<bool> finish{false}, fail{false}, throwing{false};
    static WorkStep invoke(void* c, std::uint64_t run_id, const wardrive::Observation& observation) {
        auto& self = *static_cast<Observer*>(c);
        assert(fake::current && !fake::fs_spi_locked);
        assert(observation.key == "aa:bb:cc:dd:ee:ff");
        assert(observation.metadata.service_uuid_count == 1 && observation.metadata.service_uuids[0][0] == 0xab);
        ++self.calls; self.run.store(run_id);
        if (self.throwing.load()) throw 42;
        if (!self.finish.load()) return WorkStep::Pending;
        return self.fail.load() ? WorkStep::Error : WorkStep::Done;
    }
};
int main() {
    UltraBoard board;
    SdSessionWorker logger(board);
    Observer observer;
    assert(logger.set_record_observer(&observer, Observer::invoke));
    fake::allocations_until_failure.store(0);
    assert(!logger.begin()); // No internal fallback if the retained PSRAM payload cannot be allocated.
    fake::allocations_until_failure.store(-1);
    assert(logger.begin());
    assert(!logger.set_record_observer(&observer, Observer::invoke));
    await([&] { return logger.poll_reap() && logger.lifecycle().completed_generation; });
    SdWorkerSnapshot status;
    assert(logger.snapshot(status) && status.canonical_enabled);
    wardrive::Observation observation;
    observation.key = "aa:bb:cc:dd:ee:ff"; observation.name = "dummy";
    observation.metadata.service_uuid_count = 1; observation.metadata.service_uuids[0][0] = 0xab;
    fake::sd_existing_names.store(1);
    await([&] { return logger.request_open(0x1234); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    assert(logger.record(observation));
    await([&] { return observer.calls.load() >= 3 && logger.snapshot(status) && status.session.written == 1; });
    assert(observer.run.load() == 0x1235); // Existing file collision selected a different actual run ID.
    assert(status.session.accepted == 1 && status.canonical_pending && !status.canonical_written);
    assert(logger.request_close() && !logger.poll_reap());
    assert(logger.snapshot(status) && !status.session.sealed);
    observer.finish.store(true);
    await([&] { return logger.poll_reap(); });
    assert(logger.snapshot(status) && status.session.written == 1 && status.session.sealed);
    assert(status.canonical_written == 1 && status.canonical_failures == 0 && !status.canonical_pending);
    unsigned decoded = 0;
    field::storage::JournalReader reader({}, [](void* c, const wardrive::Observation&) {
        ++*static_cast<unsigned*>(c); return true;
    }, &decoded);
    assert(reader.feed(fake::sd_journal.data(), fake::sd_journal.size()) == field::storage::Result::ok);
    assert(reader.finish() == field::storage::Result::finished && decoded == 1);
    observer.fail.store(true);
    await([&] { return logger.request_open(0x2000); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    assert(logger.record(observation));
    await([&] { return logger.snapshot(status) && status.canonical_failures == 1; });
    assert(!status.worker_fault && status.canonical_written == 1);
    logger.request_retire();
    await([&] { return logger.poll_reap(); });
    observer.finish.store(false); observer.fail.store(false);
    await([&] { return logger.request_open(0x3000); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    assert(logger.record(observation));
    await([&] { return logger.snapshot(status) && status.canonical_pending && status.session.written == 1; });
    logger.request_abort(); logger.request_upload_hold(); logger.hold_dormant(true);
    assert(!logger.poll_reap() && !logger.upload_hold_acknowledged());
    observer.fail.store(true); observer.finish.store(true);
    await([&] { return logger.poll_reap(); });
    assert(logger.snapshot(status) && status.canonical_failures == 2 && !status.canonical_pending);
    assert(logger.upload_hold_acknowledged());
    logger.release_upload_hold(); logger.hold_dormant(false);
    observer.finish.store(false); observer.fail.store(false);
    await([&] { return logger.request_open(0x4000); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    assert(logger.record(observation));
    await([&] { return logger.snapshot(status) && status.canonical_pending; });
    fake::sd_present.store(false);
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::fault; });
    assert(status.resources_held && !logger.poll_reap()); // Media failure still cannot unmount until canonical ACK.
    observer.fail.store(true); observer.finish.store(true);
    await([&] { return logger.poll_reap(); });
    assert(logger.snapshot(status) && status.canonical_failures == 3 && !status.resources_held);
    fake::sd_present.store(true);
    observer.throwing.store(true);
    await([&] { return logger.request_open(0x5000); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    assert(logger.record(observation));
    await([&] { return logger.snapshot(status) && status.canonical_failures == 4; });
    assert(!status.worker_fault && status.canonical_written == 1);
    logger.request_close();
    await([&] { return logger.poll_reap(); });
}
