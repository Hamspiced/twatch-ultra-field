// SPDX-License-Identifier: GPL-3.0-only
#include "adapters/arduino/sd_session_worker.hpp"
#include <functional>
using namespace field::arduino;
void await(const std::function<bool()>& predicate) {
    for (unsigned i = 0; i < 3000; ++i) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "finite SD field-work deadline");
}
struct Probe {
    std::atomic<unsigned> steps{0}, closes{0};
    std::atomic<bool> finish{false}, allow_close{true}, fail{false}, opened{false}, cancelled{false};
    static WorkStep step(void* c, unsigned budget) {
        auto& self = *static_cast<Probe*>(c);
        assert(budget == 2 && !fake::fs_spi_locked);
        if (!self.opened.exchange(true)) ++fake::field_handles;
        ++self.steps;
        if (self.fail.load()) throw 42;
        return self.finish.load() ? WorkStep::Done : WorkStep::Pending;
    }
    static bool close(void* c, bool cancelled) {
        auto& self = *static_cast<Probe*>(c);
        assert(!fake::fs_spi_locked);
        ++self.closes; self.cancelled.store(cancelled);
        if (!self.allow_close.load()) return false;
        if (self.opened.exchange(false)) --fake::field_handles;
        return true;
    }
    SdWorkRequest request(std::uint32_t id) { fake::field_test_id.store(id); return {id, this, step, close}; }
};
int main() {
    UltraBoard board;
    SdSessionWorker logger(board);
    assert(logger.begin());
    await([&] { return logger.poll_reap() && logger.lifecycle().completed_generation; });
    SdWorkSnapshot work;
    {
        Probe probe;
        fake::paused.store(true);
        assert(logger.submit_work(probe.request(1)));
        assert(logger.work_snapshot(work) && work.id == 1 && !work.closed);
        assert(!logger.submit_work(probe.request(2))); // Bounded descriptor slot is not overwritten.
        assert(!logger.request_open(1));
        assert(!logger.request_close()); // No active logger: must NOT cancel an idle map/query job.
        fake::paused.store(false);
        await([&] { return probe.steps.load() >= 3; });
        assert(logger.work_snapshot(work) && work.media_generation != 0 && !work.closed);
        assert(!logger.poll_reap());
        probe.finish.store(true);
        await([&] { return logger.work_snapshot(work) && work.id == 1 && work.closed && logger.poll_reap(); });
        assert(work.state == SdWorkState::Done && !probe.cancelled.load());
    }
    {
        Probe probe;
        const auto mounts = fake::sd_mounts.load();
        fake::paused.store(true);
        assert(logger.submit_work(probe.request(2)));
        logger.cancel_work(2); // Cancel before first task publication/step.
        fake::paused.store(false);
        await([&] { return logger.work_snapshot(work) && work.id == 2 && work.closed && logger.poll_reap(); });
        assert(probe.steps.load() == 0 && probe.cancelled.load());
        assert(work.state == SdWorkState::Cancelled && fake::sd_mounts.load() == mounts);
    }
    await([&] { return logger.request_open(123); });
    SdWorkerSnapshot session;
    await([&] { return logger.snapshot(session) && session.session.state == field::sessions::State::recording; });
    {
        Probe probe;
        const auto mounts = fake::sd_mounts.load(), seals = fake::sd_seals.load();
        assert(logger.submit_work(probe.request(3)));
        await([&] { return probe.steps.load() >= 2; });
        wardrive::Observation observation;
        observation.key = "aa:bb:cc:dd:ee:ff"; observation.name = "dummy";
        unsigned accepted = 0;
        for (unsigned i = 0; i < 16; ++i) accepted += logger.record(observation);
        await([&] { return logger.snapshot(session) && session.session.written == accepted; });
        assert(accepted != 0 && fake::sd_mounts.load() == mounts); // Borrowed mount, logger remains operational.
        probe.allow_close.store(false);
        assert(logger.request_close());
        await([&] { return probe.closes.load() >= 2; });
        assert(logger.work_snapshot(work) && !work.closed);
        assert(!logger.poll_reap() && fake::sd_seals.load() == seals);
        logger.request_upload_hold();
        assert(!logger.upload_hold_acknowledged());
        probe.allow_close.store(true);
        await([&] { return logger.work_snapshot(work) && work.id == 3 && work.closed && logger.poll_reap(); });
        assert(probe.cancelled.load() && logger.upload_hold_acknowledged());
        logger.release_upload_hold();
    }
    {
        Probe probe;
        probe.allow_close.store(false); probe.fail.store(true);
        assert(logger.submit_work(probe.request(4)));
        await([&] { return probe.closes.load() >= 2; });
        assert(logger.work_snapshot(work) && work.state == SdWorkState::Failed && !work.closed);
        assert(!logger.poll_reap() && fake::field_handles.load() == 1);
        probe.allow_close.store(true);
        await([&] { return logger.work_snapshot(work) && work.id == 4 && work.closed && logger.poll_reap(); });
        assert(work.state == SdWorkState::Failed);
    }
    await([&] { return logger.request_open(456); });
    await([&] { return logger.snapshot(session) && session.session.state == field::sessions::State::recording; });
    {
        Probe probe;
        probe.allow_close.store(false);
        assert(logger.submit_work(probe.request(5)));
        await([&] { return probe.steps.load() >= 2; });
        fake::sd_present.store(false);
        await([&] { return probe.closes.load() >= 2; });
        assert(logger.work_snapshot(work) && !work.closed);
        assert(!logger.poll_reap());
        probe.allow_close.store(true);
        await([&] { return logger.work_snapshot(work) && work.id == 5 && work.closed && logger.poll_reap(); });
        assert(work.state == SdWorkState::Failed && fake::field_handles.load() == 0);
        fake::sd_present.store(true);
    }
    {
        Probe probe;
        probe.finish.store(true);
        assert(logger.submit_work(probe.request(6)));
        await([&] { return logger.work_snapshot(work) && work.id == 6 && work.closed && logger.poll_reap(); });
        assert(work.state == SdWorkState::Done);
    }
    assert(fake::field_handles.load() == 0);
}
