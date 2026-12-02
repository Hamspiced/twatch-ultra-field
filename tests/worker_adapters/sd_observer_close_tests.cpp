// SPDX-License-Identifier: GPL-3.0-only
#include "adapters/arduino/sd_session_worker.hpp"
#include <functional>
using namespace field::arduino;
void await(const std::function<bool()>& predicate) {
    for (unsigned i = 0; i < 3000; ++i) {
        if (predicate()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(false && "finite observer close deadline");
}
struct Observer {
    std::atomic<unsigned> records{0}, closes{0};
    std::atomic<bool> finish{false}, fail{false}, open_on_record{true}, opened{false};
    std::atomic<bool> allow_close{false}, throw_close{false};
    static WorkStep record(void* c, std::uint64_t, const wardrive::Observation&) {
        auto& self = *static_cast<Observer*>(c);
        assert(fake::current && !fake::fs_spi_locked);
        ++self.records;
        if (self.open_on_record.load() && !self.opened.exchange(true)) ++fake::canonical_handles;
        if (!self.finish.load()) return WorkStep::Pending;
        return self.fail.load() ? WorkStep::Error : WorkStep::Done;
    }
    static bool close(void* c) {
        auto& self = *static_cast<Observer*>(c);
        assert(fake::current && !fake::fs_spi_locked && self.finish.load());
        assert(fake::field_handles.load() == 0); // Field callback closure precedes canonical closure.
        ++self.closes;
        if (self.throw_close.load()) throw 42;
        if (!self.allow_close.load()) return false;
        if (self.opened.exchange(false)) --fake::canonical_handles;
        return true;
    }
};
struct Field {
    std::atomic<unsigned> steps{0}, closes{0};
    std::atomic<bool> opened{false}, allow_close{false};
    static WorkStep step(void* c, unsigned budget) {
        auto& self = *static_cast<Field*>(c);
        assert(budget == 2 && !fake::fs_spi_locked);
        if (!self.opened.exchange(true)) ++fake::field_handles;
        ++self.steps; return WorkStep::Pending;
    }
    static bool close(void* c, bool) {
        auto& self = *static_cast<Field*>(c);
        assert(!fake::fs_spi_locked); ++self.closes;
        if (!self.allow_close.load()) return false;
        if (self.opened.exchange(false)) --fake::field_handles;
        return true;
    }
};
int main() {
    UltraBoard board;
    Observer observer;
    SdSessionWorker logger(board);
    assert(logger.set_record_observer(&observer, Observer::record, Observer::close));
    assert(logger.begin());
    await([&] { return logger.poll_reap() && logger.lifecycle().completed_generation; });
    assert(observer.closes.load() == 0); // No rows: no invented external-FD ownership.
    SdWorkerSnapshot status;
    const auto open = [&](std::uint64_t id) {
        await([&] { return logger.request_open(id); });
        await([&] { return logger.snapshot(status) && status.session.state == field::sessions::State::recording; });
    };
    wardrive::Observation row; row.key = "aa:bb:cc:dd:ee:ff"; row.name = "dummy";
    open(11); assert(logger.record(row));
    await([&] { return observer.records.load() >= 3; });
    assert(logger.request_close());
    const auto record_calls = observer.records.load();
    await([&] { return observer.records.load() >= record_calls + 2; });
    assert(observer.closes.load() == 0 && !logger.poll_reap());
    observer.finish.store(true);
    await([&] { return observer.closes.load() >= 3; });
    logger.request_upload_hold(); logger.hold_dormant(true);
    assert(!logger.upload_hold_acknowledged() && !logger.poll_reap());
    assert(logger.snapshot(status) && status.canonical_close_pending && !status.session.sealed);
    observer.throw_close.store(true);
    const auto close_calls = observer.closes.load();
    await([&] { return observer.closes.load() >= close_calls + 2; });
    assert(logger.snapshot(status) && status.canonical_failures == 1 && status.canonical_close_pending);
    observer.throw_close.store(false); observer.allow_close.store(true);
    await([&] { return logger.poll_reap(); });
    assert(logger.snapshot(status) && !status.canonical_close_pending && !status.resources_held);
    assert(status.canonical_written == 1 && logger.upload_hold_acknowledged());
    logger.release_upload_hold(); logger.hold_dormant(false);
    const auto no_row_closes = observer.closes.load();
    open(22); logger.request_close();
    await([&] { return logger.poll_reap(); });
    assert(observer.closes.load() == no_row_closes);
    // An Error with no acquired FD still requires an explicit close ACK, even if close throws.
    observer.open_on_record.store(false); observer.fail.store(true);
    observer.allow_close.store(false); observer.throw_close.store(true);
    open(33); assert(logger.record(row));
    await([&] { return logger.snapshot(status) && status.canonical_failures >= 2; });
    logger.request_close();
    await([&] { return observer.closes.load() >= no_row_closes + 2; });
    assert(fake::canonical_handles.load() == 0 && !logger.poll_reap());
    assert(logger.snapshot(status) && status.canonical_close_pending && !status.session.sealed);
    observer.throw_close.store(false); observer.allow_close.store(true);
    await([&] { return logger.poll_reap(); });
    observer.open_on_record.store(true); observer.fail.store(false); observer.allow_close.store(false);
    open(44); assert(logger.record(row));
    await([&] { return logger.snapshot(status) && status.canonical_written == 2; });
    Field field;
    assert(logger.submit_work({77, &field, Field::step, Field::close}));
    await([&] { return field.steps.load() >= 2; });
    const auto before_field_close = observer.closes.load();
    logger.request_close();
    await([&] { return field.closes.load() >= 2; });
    assert(observer.closes.load() == before_field_close && !logger.poll_reap());
    field.allow_close.store(true);
    await([&] { return observer.closes.load() >= before_field_close + 2; });
    assert(fake::field_handles.load() == 0 && !logger.poll_reap());
    observer.allow_close.store(true);
    await([&] { return logger.poll_reap(); });
    observer.allow_close.store(false);
    open(55); assert(logger.record(row));
    await([&] { return logger.snapshot(status) && status.canonical_written == 3; });
    fake::sd_present.store(false);
    const auto before_removal_close = observer.closes.load();
    await([&] { return observer.closes.load() >= before_removal_close + 2; });
    assert(logger.snapshot(status) && status.canonical_close_pending && status.resources_held);
    assert(!logger.poll_reap() && fake::canonical_handles.load() == 1);
    observer.allow_close.store(true);
    await([&] { return logger.poll_reap(); });
    assert(fake::canonical_handles.load() == 0 && fake::field_handles.load() == 0);
    fake::sd_present.store(true);
}
