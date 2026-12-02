// SPDX-License-Identifier: GPL-3.0-only
#include "adapters/arduino/sd_session_worker.hpp"
#include <functional>
#include <esp_timer.h>
using namespace field::arduino;
void await(const std::function<bool()>& predicate) {
    for (unsigned i = 0; i < 3000; ++i) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "finite SD lifecycle deadline");
}
int main() {
    UltraBoard board;
    SdSessionWorker logger(board);
    fake::paused.store(true);
    assert(logger.begin());
    assert(fake::last_priority == 1 && fake::last_stack_bytes == 12288);
    assert(!logger.request_open(1));
    logger.request_abort(); // Non-droppable before first snapshot.
    fake::paused.store(false);
    await([&] { return logger.poll_reap() && logger.lifecycle().completed_generation; });
    SdWorkerSnapshot status;
    assert(logger.snapshot(status) && status.initialized && status.responsive && !status.command_pending);
    fake::timer_offset_us.store(60000000);
    assert(logger.snapshot(status) && status.responsive); // Dormant is not a missed heartbeat.
    logger.request_abort(); // Dormant abort must not strand future admission.
    assert(logger.try_upload_hold_idle() && logger.upload_hold_acknowledged());
    assert(!logger.request_open(2)); logger.release_upload_hold();
    await([&] { return logger.request_open(2); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    wardrive::Observation observation;
    observation.key = "aa:bb:cc:dd:ee:ff"; observation.name = "dummy";
    observation.auth = "[WPA2]"; observation.channel = 1; observation.frequency_mhz = 2412;
    observation.metadata.flags = wardrive::SourceKindKnown | wardrive::ChannelWidthKnown;
    observation.metadata.channel_width_mhz = 40;
    observation.metadata.service_uuid_count = 1;
    observation.metadata.service_uuids[0][0] = 0xab;
    observation.metadata.manufacturer_size = 1;
    observation.metadata.manufacturer_data[0] = 0xcd;
    fake::sd_block.store(true);
    unsigned accepted = 0;
    for (unsigned i = 0; i < 100; ++i) accepted += logger.record(observation);
    assert(accepted >= 16);
    assert(logger.snapshot(status) && status.producer_dropped > 0);
    fake::sd_block.store(false);
    assert(logger.request_retire()); // Drain/seal; never delete the active transaction.
    assert(!logger.poll_reap()); assert(!logger.record(observation));
    await([&] { return logger.poll_reap(); });
    assert(logger.snapshot(status));
    assert(status.session.sealed && status.session.written == accepted);
    assert(!status.resources_held && status.initialized && status.responsive);
    unsigned decoded = 0;
    field::storage::JournalReader reader({}, [](void* ctx, const wardrive::Observation& record) {
        ++*static_cast<unsigned*>(ctx);
        assert(record.metadata.channel_width_mhz == 40);
        assert(record.metadata.service_uuid_count == 1 && record.metadata.service_uuids[0][0] == 0xab);
        assert(record.metadata.manufacturer_size == 1 && record.metadata.manufacturer_data[0] == 0xcd);
        return true;
    }, &decoded);
    assert(reader.feed(fake::sd_journal.data(), fake::sd_journal.size()) == field::storage::Result::ok);
    assert(reader.finish() == field::storage::Result::finished && decoded == accepted);
    const auto generation = logger.lifecycle().generation;
    logger.hold_dormant(true); assert(!logger.request_open(3));
    logger.hold_dormant(false);
    await([&] { return logger.request_open(3); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    assert(logger.record(observation));
    fake::sd_present.store(false); // Card removal must drain/reconcile all ingress slots.
    await([&] { return logger.poll_reap(); });
    assert(logger.snapshot(status) && !status.resources_held && !status.command_pending);
    fake::sd_present.store(true);
    await([&] { return logger.request_open(4); });
    await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    assert(logger.lifecycle().generation > generation);
    logger.request_abort();
    await([&] { return logger.poll_reap(); });
    assert(logger.snapshot(status) && !status.resources_held && status.responsive);
}
