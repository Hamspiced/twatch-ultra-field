// SPDX-License-Identifier: GPL-3.0-only
#include "core/sdr_runtime/router.hpp"
#include <cassert>
#include <deque>
#include <cmath>
#include <iostream>
#ifdef TEST_ROUTER_RENDER
#include "sdr_history_frame.hpp"
#endif
using namespace watch;
namespace {
struct Clock {
    std::uint64_t now = 0;
    static std::uint64_t read(void* p) { return static_cast<Clock*>(p)->now; }
    SpectrumClock port() { return {read, this}; }
};
struct LoRa : SpectrumPort {
    bool free = true, good = true, start_ok = true;
    unsigned starts = 0, stops = 0;
    bool start(SpectrumMode m) override { assert(m == SpectrumMode::LoRaSurvey); ++starts; free = false; return start_ok; }
    void stop() override { ++stops; }
    void tick(std::uint64_t) override {}
    bool released() const override { return free; }
    bool healthy() const override { return good; }
};
struct Lease : RfLease {
    bool paused = false, restored = true, error = false;
    unsigned pauses = 0, resumes = 0;
    void request_quiesce() override { ++pauses; restored = false; }
    bool quiescent() const override { return paused; }
    void request_resume() override { ++resumes; }
    bool resumed() const override { return restored; }
    bool faulted() const override { return error; }
};
struct Snapshot : SnapshotIo {
    bool free = true, start_ok = true, begin_ok = true;
    unsigned starts = 0, stops = 0;
    SnapshotStatus value;
    std::deque<field::sdr::Frame> records;
    bool begin() override { return begin_ok; }
    bool start(SdrSettings c) override { assert(c.channel == 6); ++starts; free = false; return start_ok; }
    void stop() override { ++stops; }
    bool released() const override { return free; }
    bool poll(field::sdr::Frame& out) override {
        if (records.empty()) return false;
        out = records.front(); records.pop_front(); return true;
    }
    SnapshotStatus status() const override { return value; }
};
field::sdr::Frame frame(std::uint64_t sequence, std::uint64_t trigger) {
    field::sdr::Frame f;
    f.dbfs.fill(-10); f.sequence = sequence; f.trigger_us = trigger;
    f.completed_us = trigger + 128; f.center_hz = 2437000000u;
    return f;
}
}
int main() {
    Clock clock; LoRa lora; Lease lease; Snapshot source;
    SpectrumRouter router(lora, &source, &lease, clock.port());
    assert(router.select(SpectrumMode::EspSdr) && source.starts == 0);
    assert(router.configure({6,100}) && source.starts == 0);
    assert(router.start(SpectrumMode::EspSdr) && !router.released());
#ifdef TEST_ROUTER_RENDER
    spectrum_view::Frame visual;
    spectrum_view::sdr_history_frame(router,0,true,visual);
    assert(!visual.has_samples && visual.selected_source == spectrum_view::SelectedSource::EspSdr);
#endif
    router.maintain(); assert(source.starts == 0);
    router.stop(); router.maintain();
    assert(lease.resumes == 1 && !router.released() && source.starts == 0);
    lease.restored = true; router.maintain(); assert(router.released());
    assert(router.start(SpectrumMode::EspSdr));
    lease.paused = true; router.maintain();
    assert(source.starts == 1 && !router.released());
    source.value.phase = SnapshotPhase::Receiving;
    clock.now = 200000; source.records.push_back(frame(1,100000));
    router.tick(200);
    assert(router.metrics().frames == 1 && router.metrics().nominal_observed_us == 128);
    auto q = router.history()->query(router.segment(),0,{0,200000});
    assert(q.has_observations && std::abs(q.observed_us - 128) < 1e-8);
    assert(std::abs(q.mean_linear_power - 0.1) < 1e-8);
    assert(!router.history()->query(router.segment(),0,{1,99999}).has_observations);
#ifdef TEST_ROUTER_RENDER
    spectrum_view::sdr_history_frame(router,200,true,visual);
    assert(visual.has_samples && visual.source == spectrum_view::Source::Fft);
    assert(visual.trace[0].level > 200 && visual.trace[0].level < 255);
    std::size_t observed = 0, gaps = 0;
    for (const auto cell : visual.waterfall) { if (cell.coverage) ++observed; else ++gaps; }
    assert(observed > 0 && gaps > 0);
    spectrum_view::sdr_history_frame(router,200,false,visual);
    assert(visual.has_samples && !visual.logarithmic_time);
#endif
    clock.now = 400000; source.records.push_back(frame(3,300000)); router.tick(400);
    assert(router.metrics().skipped_frames == 1);
    q = router.history()->query(router.segment(),0,{0,400000});
    assert(q.observed_us == 256);
    assert(!router.configure({7,100}));
    router.stop(); router.maintain(); assert(!router.released());
    source.free = true; router.maintain(); assert(!router.released());
    lease.restored = true; router.maintain(); assert(router.released());
    assert(router.configure({7,100}) && router.history() == nullptr);
    assert(!router.configure({14,100}));
    assert(router.configure({6,100}) && router.start(SpectrumMode::EspSdr));
    router.maintain(); source.value.phase = SnapshotPhase::Receiving;
    auto corrupt = frame(4,500000); corrupt.dbfs[100] = NAN;
    clock.now = 600000; source.records.push_back(corrupt); router.tick(600);
    assert(!router.healthy() && router.metrics().rejected_frames == 1 && !router.released());
    source.free = true; router.maintain(); lease.restored = true; router.maintain();
    assert(router.released() && !router.healthy());
    SpectrumRouter disabled(lora,nullptr,nullptr,{});
    assert(!disabled.start(SpectrumMode::EspSdr) && !disabled.select(SpectrumMode::EspSdr));
    assert(disabled.start(SpectrumMode::LoRaSurvey));
    disabled.stop(); assert(!disabled.released());
    lora.free = true; disabled.maintain(); assert(disabled.released());
    lease.paused = false; source.value.phase = SnapshotPhase::Idle; clock.now = 1000000;
    assert(router.start(SpectrumMode::EspSdr));
    clock.now += 5000000; router.maintain();
    assert(!router.healthy() && !router.released());
    lease.restored = true; router.maintain(); assert(router.released());
    source.begin_ok = false;
    assert(!router.start(SpectrumMode::EspSdr) && !router.healthy() && router.released());
    assert(router.metrics().backend_error == -1);
    source.begin_ok = true; lease.paused = true;
    assert(router.start(SpectrumMode::EspSdr)); router.maintain();
    source.value.phase = SnapshotPhase::Starting;
    clock.now += 15000000; router.maintain();
    assert(!router.healthy() && !router.released());
    source.free = true; router.maintain(); lease.restored = true; router.maintain();
    assert(router.released());
    std::cout << "Router ownership/late ACK/cancel/disabled/fault/sequence/128us coverage tests passed\n";
}
